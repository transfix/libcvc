// cvc::state on deep trees. A write builds the node's full path (fullName()) and signals every
// ancestor (childChanged, the root's slots first); listing descendants (children()) walks the
// subtree; destroying a node destroys its subtree; json()/save() and their loaders, traverse()
// and reset() walk it too. None of that may recurse once per tree level, or a deep tree
// overflows the native stack. Each body runs on a thread with a small fixed stack (kStackKiB,
// wasm's 64 KiB), so per-level recursion fails here on every platform.
//
// For probing, CVC_STATE_DEEP_DEPTH overrides the depth and CVC_STATE_DEEP_STACK_KIB the stack
// (0 runs the body on the calling thread). CVC_STATE_BENCH=1 runs the write benchmark.

#include "temp_path.h"

#include <algorithm>
#include <boost/chrono.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/thread/thread.hpp>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_distributed_admin.h>
#include <cvc/state/state_json.h>
#include <exception>
#include <filesystem>
#include <functional>
#include <gtest/gtest.h>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr std::size_t kDepth = 100000;
constexpr std::size_t kStackKiB = 64;

std::size_t env_size(const char *name, std::size_t fallback) {
  const char *s = std::getenv(name);
  return s && *s ? static_cast<std::size_t>(std::strtoull(s, nullptr, 10)) : fallback;
}

std::size_t depth() { return env_size("CVC_STATE_DEEP_DEPTH", kDepth); }

// Run `body` on a thread with a kStackKiB stack and rethrow what it throws.
void on_small_stack(const std::function<void()> &body) {
  const std::size_t kib = env_size("CVC_STATE_DEEP_STACK_KIB", kStackKiB);
  if (kib == 0) {
    body();
    return;
  }
  std::exception_ptr error;
  boost::thread::attributes attrs;
  attrs.set_stack_size(kib * 1024);
  boost::thread t(attrs, [&] {
    try {
      body();
    } catch (...) {
      error = std::current_exception();
    }
  });
  t.join();
  if (error)
    std::rethrow_exception(error);
}

// A chain of `n` nodes named "n" under `top`, built one level per call; returns the deepest.
cvc::state &chain(cvc::state &top, std::size_t n) {
  cvc::state *node = &top;
  for (std::size_t i = 0; i < n; ++i)
    node = &(*node)("n");
  return *node;
}

std::string repeat_path(const std::string &prefix, std::size_t n) {
  std::string out = prefix;
  out.reserve(prefix.size() + 2 * n);
  for (std::size_t i = 0; i < n; ++i)
    out += ".n";
  return out;
}

class StateDeepTree : public ::testing::Test {
protected:
  cvc::app ctx;
  cvc::state &root = cvc::state::instance(ctx);
};

} // namespace

TEST_F(StateDeepTree, WriteDeepInTheTree) {
  const std::size_t n = depth();
  cvc::state &top = root("deep");
  cvc::state &leaf = chain(top, n);
  std::vector<std::string> at_root, at_top, at_parent;
  auto c1 = root.childChanged.connect([&](const std::string &p) { at_root.push_back(p); });
  auto c2 = top.childChanged.connect([&](const std::string &p) { at_top.push_back(p); });
  auto c3 =
      const_cast<cvc::state *>(leaf.parent())->childChanged.connect([&](const std::string &p) {
        at_parent.push_back(p);
      });
  std::string full;
  on_small_stack([&] {
    leaf.value("x");
    full = leaf.fullName();
  });
  const std::string expected = repeat_path("deep", n);
  EXPECT_EQ(full, expected);
  ASSERT_EQ(at_root.size(), 1u);
  EXPECT_EQ(at_root[0], expected);
  ASSERT_EQ(at_top.size(), 1u);
  EXPECT_EQ(at_top[0], expected.substr(std::string("deep.").size()));
  ASSERT_EQ(at_parent.size(), 1u);
  EXPECT_EQ(at_parent[0], "n");
  c1.disconnect();
  c2.disconnect();
  c3.disconnect();
  on_small_stack([&] { root("deep").reset(false); }); // destroys the chain
  EXPECT_EQ(root("deep").findDescendant("n"), nullptr);
}

TEST_F(StateDeepTree, DestroyDeepSubtree) {
  cvc::state &top = root("gone");
  chain(top, depth()).value("x");
  on_small_stack([&] { top.reset(false); });
  EXPECT_EQ(top.findDescendant("n"), nullptr);
  // The app's teardown destroys a deep tree too.
  chain(root("left_for_teardown"), depth());
}

TEST_F(StateDeepTree, ListDeepDescendants) {
  // Every descendant's full name: quadratic in depth by nature, so a shorter chain.
  const std::size_t n = std::min<std::size_t>(depth(), 3000);
  cvc::state &top = root("listed");
  chain(top, n);
  std::vector<std::string> names;
  on_small_stack([&] { names = top.children(); });
  ASSERT_EQ(names.size(), n);
  EXPECT_EQ(names.front(), "listed.n");
  EXPECT_EQ(names.back(), repeat_path("listed", n));
}

TEST_F(StateDeepTree, SignalsReachAncestorsRootFirst) {
  // One write signals the written node and each ancestor, the ROOT's slots first and the
  // parent's last, each with the path relative to it.
  cvc::state &leaf = root("o.p.q.r");
  std::vector<std::string> seen;
  auto connect = [&](cvc::state &s, const char *tag) {
    return s.childChanged.connect(
        [&seen, tag](const std::string &p) { seen.push_back(std::string(tag) + ":" + p); });
  };
  auto c1 = connect(root, "root");
  auto c2 = connect(root("o"), "o");
  auto c3 = connect(root("o.p"), "p");
  auto c4 = connect(root("o.p.q"), "q");
  auto c5 = leaf.valueChanged.connect([&] { seen.push_back("r:value"); });
  leaf.value("v");
  EXPECT_EQ(seen, (std::vector<std::string>{"r:value", "root:o.p.q.r", "o:p.q.r", "p:q.r", "q:r"}));
  for (auto *c : {&c1, &c2, &c3, &c4, &c5})
    c->disconnect();
}

TEST_F(StateDeepTree, NamesAndListsAreUnchanged) {
  EXPECT_EQ(root.fullName(), "");
  EXPECT_EQ(root("a").fullName(), "a");
  EXPECT_EQ(root("a.b.c").fullName(), "a.b.c");
  EXPECT_EQ(root("a.b.c").parentName(), "a.b");
  EXPECT_EQ(root("a").parentName(), "");
  root("a.b.d").value("1");
  root("a.e").value("2");
  EXPECT_EQ(root("a").children(),
            (std::vector<std::string>{"a.b", "a.b.c", "a.b.d", "a.e"})); // pre-order, map order
  EXPECT_EQ(root("a").children(".*d"), (std::vector<std::string>{"a.b.d"}));
  EXPECT_EQ(root("a").numChildren(), 2u);
}

TEST_F(StateDeepTree, PinnedDescendantKeepsItsSubtree) {
  chain(root("pinned"), 50).value("leaf");
  cvc::state::state_ptr mid = root("pinned").findDescendantShared(repeat_path("n", 9));
  ASSERT_TRUE(mid);
  root("pinned").reset(false); // drops the tree's ownership; `mid` still owns its part
  EXPECT_EQ(root("pinned").findDescendant("n"), nullptr);
  cvc::state *leaf = mid->findDescendant(repeat_path("n", 39));
  ASSERT_NE(leaf, nullptr);
  EXPECT_EQ(leaf->value(), "leaf");
}

// ---- links -------------------------------------------------------------------

namespace {
// `n` link nodes links.l0 -> links.l1 -> ... -> links.l<n-1> -> links.end (a value), or, with
// `cyclic`, l<n-1> -> l0.
void link_chain(cvc::state &root, std::size_t n, bool cyclic) {
  for (std::size_t i = 0; i < n; ++i) {
    const std::string next = i + 1 < n ? "links.l" + std::to_string(i + 1)
                                       : (cyclic ? std::string("links.l0") : "links.end");
    root("links.l" + std::to_string(i)).linkTo(next);
  }
  if (!cyclic)
    root("links.end").value("end");
}
} // namespace

TEST_F(StateDeepTree, LongLinkChainResolvesAndIsChecked) {
  // Following a chain of links (resolveLink, its hop budget raised to cover it) and finding the
  // cycles in the link graph (state_distributed_admin::link_cycles) walk link by link.
  const std::size_t n = std::min<std::size_t>(depth(), 20000);
  link_chain(root, n, false);
  cvc::state::link_resolution r;
  cvc::state_distributed_admin::link_cycles_result cycles;
  on_small_stack([&] {
    r = root("links.l0").resolveLink(n + 1);
    cycles = cvc::state_distributed_admin::link_cycles(root);
  });
  EXPECT_EQ(r.kind, cvc::state::link_resolution_kind::resolved);
  ASSERT_NE(r.target, nullptr);
  EXPECT_EQ(r.target->value(), "end");
  EXPECT_EQ(r.hops, n);
  EXPECT_EQ(cycles.link_nodes_scanned, n);
  EXPECT_TRUE(cycles.cycles.empty());
}

TEST_F(StateDeepTree, LongLinkCycleIsFound) {
  const std::size_t n = std::min<std::size_t>(depth(), 20000);
  link_chain(root, n, true);
  cvc::state_distributed_admin::link_cycles_result cycles;
  on_small_stack([&] { cycles = cvc::state_distributed_admin::link_cycles(root); });
  ASSERT_EQ(cycles.cycles.size(), 1u);
  EXPECT_EQ(cycles.cycles[0].size(), n);
  EXPECT_EQ(cycles.cycles[0].front(), "links.l0");
}

TEST_F(StateDeepTree, WriteThroughALinkSignalsTheTargetsAncestors) {
  // A writable transparent link routes a write to its target, deep in the tree: the target's
  // ancestors are signaled (the root's slots first), the link's are not.
  const std::size_t n = std::min<std::size_t>(depth(), 20000);
  cvc::state &target = chain(root("far"), n);
  cvc::state &link = root("near.alias");
  link.linkTo(target.fullName(), cvc::state::link_mode::transparent);
  link.setLinkWritable(true);
  std::vector<std::string> at_root, at_near;
  auto c1 = root.childChanged.connect([&](const std::string &p) { at_root.push_back(p); });
  auto c2 = root("near").childChanged.connect([&](const std::string &p) { at_near.push_back(p); });
  on_small_stack([&] { link.value("through"); });
  EXPECT_EQ(target.value(), "through");
  EXPECT_EQ(link.resolvedValue(), "through");
  ASSERT_EQ(at_root.size(), 1u);
  EXPECT_EQ(at_root[0], repeat_path("far", n));
  EXPECT_TRUE(at_near.empty());
  c1.disconnect();
  c2.disconnect();
}

// ---- json / save / restore -----------------------------------------------------

namespace {
// The values down the chain of "n" nodes under `top`, top first. Creates nothing.
std::vector<std::string> chain_values(cvc::state &top) {
  std::vector<std::string> out;
  for (cvc::state *node = &top; node; node = node->findDescendant("n"))
    out.push_back(node->value());
  return out;
}

// The entries of a json() document, in order, as (key, value). An entry that nests fails.
std::vector<std::pair<std::string, std::string>> json_entries(const std::string &j) {
  std::stringstream ss(j);
  boost::property_tree::ptree pt;
  boost::property_tree::read_json(ss, pt);
  std::vector<std::pair<std::string, std::string>> out;
  for (const boost::property_tree::ptree::value_type &kv : pt) {
    EXPECT_TRUE(kv.second.empty()) << kv.first << " nests";
    out.emplace_back(kv.first, kv.second.data());
  }
  return out;
}
} // namespace

TEST_F(StateDeepTree, JsonRoundTripsADeepTree) {
  // Every node is keyed by its whole path from the saved node, so the document is quadratic in
  // depth, and loading it resolves each key from that node: a shorter chain. json() and save()
  // write it, json(j) and restore() read it into the same node of a fresh app.
  const std::size_t n = std::min<std::size_t>(depth(), 1000);
  cvc::state *node = &root("saved");
  node->value("0");
  for (std::size_t i = 1; i <= n; ++i) {
    node = &(*node)("n");
    node->value(std::to_string(i));
  }
  const std::vector<std::string> expected = chain_values(root("saved"));
  ASSERT_EQ(expected.size(), n + 1);
  cvc_test::TempFiles files;
  const std::string file = files.add("state_deep_tree_save.json").string();
  std::string j;
  on_small_stack([&] {
    j = root("saved").json();
    root("saved").save(file);
  });
  cvc::app from_json, from_file;
  cvc::state &r1 = cvc::state::instance(from_json);
  cvc::state &r2 = cvc::state::instance(from_file);
  on_small_stack([&] {
    r1("saved").json(j);
    r2("saved").restore(file);
  });
  std::error_code ec;
  std::filesystem::remove(file, ec);
  EXPECT_EQ(chain_values(r1("saved")), expected);
  EXPECT_EQ(chain_values(r2("saved")), expected);
}

TEST_F(StateDeepTree, JsonIsOneLevelOfRelativePaths) {
  // One entry per node, keyed by its path relative to the node json() was called on ("" for
  // that node), in pre-order (children in name order): the node's value, or "" for a node with
  // neither a value nor children. json(j) reads keys relative to its node too, so a document
  // goes back into the node it came from, or into another node as a copy.
  root("j").value("1");
  root("j.b.c").value("3");
  root("j.b.e").value("5");
  root("j.d");
  const std::vector<std::pair<std::string, std::string>> expected{
      {"", "1"}, {"b.c", "3"}, {"b.e", "5"}, {"d", ""}};
  const std::string doc = root("j").json();
  EXPECT_EQ(json_entries(doc), expected);
  boost::property_tree::ptree pt = root("j").ptree();
  ASSERT_EQ(pt.size(), expected.size());
  for (const boost::property_tree::ptree::value_type &kv : pt)
    EXPECT_TRUE(kv.second.empty()) << kv.first << " nests";

  // The root's document is keyed by full names.
  std::vector<std::pair<std::string, std::string>> under_j;
  for (const auto &kv : json_entries(root.json()))
    if (kv.first == "j" || kv.first.rfind("j.", 0) == 0)
      under_j.push_back(kv);
  EXPECT_EQ(under_j, (std::vector<std::pair<std::string, std::string>>{
                         {"j", "1"}, {"j.b.c", "3"}, {"j.b.e", "5"}, {"j.d", ""}}));

  // Back into the same node of another app, and into a different node as a copy. The loader
  // skips empty values, so d is not recreated.
  const std::vector<std::pair<std::string, std::string>> loaded{
      {"", "1"}, {"b.c", "3"}, {"b.e", "5"}};
  cvc::app other;
  cvc::state &r = cvc::state::instance(other);
  r("j").json(doc);
  EXPECT_EQ(json_entries(r("j").json()), loaded);
  root("k").json(doc);
  EXPECT_EQ(json_entries(root("k").json()), loaded);
  EXPECT_EQ(root("k.b.c").value(), "3");

  // A nested document, as older versions wrote for the root, still loads into the root.
  const std::string nested =
      R"({"j": "1", "j.b": {"j.b.c": {"j.b.c": "3"}, "j.b.e": {"j.b.e": "5"}}, "j.d": ""})";
  cvc::app legacy;
  cvc::state &l = cvc::state::instance(legacy);
  l.json(nested);
  EXPECT_EQ(json_entries(l("j").json()), loaded);
}

// ---- traverse ------------------------------------------------------------------

TEST_F(StateDeepTree, TraverseVisitsEachNodeOnce) {
  // Pre-order, children in name order, each node once. A node's traverseEnter fires before func
  // sees it and its traverseExit after everything under it. With a pattern: the node traverse()
  // was called on, then the descendants whose full names match; the walk still goes under the
  // ones that do not.
  const std::vector<std::string> paths{"t", "t.b", "t.b.c", "t.b.d", "t.e"};
  std::vector<std::string> seen;
  std::vector<boost::signals2::connection> conns;
  for (const std::string &p : paths) {
    const std::string tag = p.substr(p.rfind('.') + 1);
    conns.push_back(root(p).traverseEnter.connect([&seen, tag] { seen.push_back("+" + tag); }));
    conns.push_back(root(p).traverseExit.connect([&seen, tag] { seen.push_back("-" + tag); }));
  }
  const auto record = [&seen](std::string name) { seen.push_back(name); };
  root("t").traverse(record);
  EXPECT_EQ(seen, (std::vector<std::string>{"+t", "t", "+b", "t.b", "+c", "t.b.c", "-c", "+d",
                                            "t.b.d", "-d", "-b", "+e", "t.e", "-e", "-t"}));
  seen.clear();
  root("t").traverse(record, ".*[ce]");
  EXPECT_EQ(seen,
            (std::vector<std::string>{"+t", "t", "+c", "t.b.c", "-c", "+e", "t.e", "-e", "-t"}));
  for (boost::signals2::connection &c : conns)
    c.disconnect();
}

TEST_F(StateDeepTree, TraverseADeepTree) {
  // func gets every node's full name, quadratic in depth by nature: a shorter chain.
  const std::size_t n = std::min<std::size_t>(depth(), 3000);
  cvc::state &top = root("walked");
  chain(top, n);
  std::size_t visits = 0, enters = 0, exits = 0;
  std::string last;
  auto c1 = top.traverseEnter.connect([&] { ++enters; });
  auto c2 = top.traverseExit.connect([&] { ++exits; });
  on_small_stack([&] {
    top.traverse([&](std::string name) {
      ++visits;
      last = std::move(name);
    });
  });
  EXPECT_EQ(visits, n + 1);
  EXPECT_EQ(last, repeat_path("walked", n));
  EXPECT_EQ(enters, 1u);
  EXPECT_EQ(exits, 1u);
  c1.disconnect();
  c2.disconnect();
}

// ---- reset ---------------------------------------------------------------------

TEST_F(StateDeepTree, ResetADeepTree) {
  cvc::state &top = root("cleared");
  top.value("top");
  cvc::state &leaf = chain(top, depth());
  leaf.value("leaf");
  on_small_stack([&] { top.reset(true, false); });
  EXPECT_EQ(top.value(), "");
  EXPECT_EQ(leaf.value(), "");
  EXPECT_FALSE(leaf.initialized());
  EXPECT_FALSE(leaf.parent()->initialized());
  // reset(true) keeps every node.
  EXPECT_EQ(top.findDescendant(repeat_path("n", depth() - 1)), &leaf);
}

TEST_F(StateDeepTree, ResetADeepTreeSignalsLeafFirst) {
  // Each touch signals every ancestor, quadratic in depth: a shorter chain.
  const std::size_t n = std::min<std::size_t>(depth(), 3000);
  cvc::state &top = root("touched");
  chain(top, n).value("leaf");
  std::vector<std::string> heard;
  auto c = root.childChanged.connect([&](const std::string &p) { heard.push_back(p); });
  on_small_stack([&] { top.reset(); });
  c.disconnect();
  ASSERT_EQ(heard.size(), n + 1);
  EXPECT_EQ(heard.front(), repeat_path("touched", n));
  EXPECT_EQ(heard.back(), "touched");
}

TEST_F(StateDeepTree, ResetClearsTopDownAndTouchesBottomUp) {
  // reset(true) clears a node before the nodes under it and touches it after them, a subtree at
  // a time: when c (the first leaf) is touched, its later sibling d is not cleared yet.
  const std::vector<std::string> paths{"r", "r.b", "r.b.c", "r.b.d", "r.e"};
  for (const std::string &p : paths)
    root(p).value(p);
  std::vector<std::string> seen;
  std::vector<boost::signals2::connection> conns;
  for (const std::string &p : paths)
    conns.push_back(root(p).valueChanged.connect([&seen, p] { seen.push_back(p); }));
  conns.push_back(
      root.childChanged.connect([&](const std::string &p) { seen.push_back("^" + p); }));
  cvc::state &d = root("r.b.d");
  std::string d_at_c;
  conns.push_back(root("r.b.c").valueChanged.connect([&] { d_at_c = d.value(); }));
  root("r").reset();
  EXPECT_EQ(seen, (std::vector<std::string>{"r.b.c", "^r.b.c", "r.b.d", "^r.b.d", "r.b", "^r.b",
                                            "r.e", "^r.e", "r", "^r"}));
  EXPECT_EQ(d_at_c, "r.b.d");
  for (boost::signals2::connection &c : conns)
    c.disconnect();
}

TEST_F(StateDeepTree, ResetSignalsWithoutTheAncestorsLocks) {
  // A slot that finds its node from the root (as the sync adapter's do) or reads an ancestor
  // takes the ancestors' locks, so reset() must not hold them while it signals. Nor while
  // reset(false) destroys the subtree and fires its destroyed() slots.
  root("w.b.c").value("c");
  root("w").value("w");
  std::string at_c = "unset";
  auto c1 = root("w.b.c").valueChanged.connect(
      [&] { at_c = root("w.b.c").value() + "|" + root("w.b").value() + "|" + root("w").value(); });
  root("z.k").value("k");
  root("z").value("z");
  std::string at_destroy = "unset";
  auto c2 = root("z.k").destroyed.connect([&] { at_destroy = root("z").value(); });
  boost::thread t([&] {
    root("w").reset();
    root("z").reset(false);
  });
  if (!t.try_join_for(boost::chrono::seconds(60))) {
    // Deadlocked on a lock it holds itself; nothing can unblock it.
    std::fprintf(stderr, "reset() deadlocked: it signals while holding an ancestor's lock\n");
    std::fflush(stderr);
    std::_Exit(1);
  }
  EXPECT_EQ(at_c, "||"); // its ancestors were cleared first
  EXPECT_EQ(at_destroy, "");
  c1.disconnect();
  c2.disconnect();
}

// ---- the JSON writer and reader (state_json.h) -----------------------------------

namespace {
// What json() used to return: boost's writer over ptree().
std::string boost_json(cvc::state &node) {
  std::stringstream ss;
  boost::property_tree::write_json(ss, node.ptree());
  return ss.str();
}

// What json(j) used to do: boost's parser, then ptree(pt).
void boost_load(cvc::state &node, const std::string &doc) {
  std::stringstream ss(doc);
  boost::property_tree::ptree pt;
  boost::property_tree::read_json(ss, pt);
  node.ptree(pt);
}

// Every value under `node`, as (path, value) pairs in pre-order: what a load left behind.
std::vector<std::pair<std::string, std::string>> tree_values(cvc::state &node) {
  std::vector<std::pair<std::string, std::string>> out{{"", node.value()}};
  for (const std::string &name : node.children()) {
    const std::string rel = name.substr(node.fullName().size() + 1);
    out.emplace_back(rel, node.findDescendant(rel)->value());
  }
  return out;
}
} // namespace

TEST_F(StateDeepTree, JsonIsWhatWriteJsonWrites) {
  // Every byte but '.' in a key and a value, a valued node, an empty childless one and one with
  // only children: the writer escapes and lays out the document exactly as write_json() does.
  cvc::state &top = root("bytes");
  top.value("top \"/\\ value");
  for (int c = 1; c < 256; ++c) {
    if (c == '.')
      continue;
    const std::string ch(1, static_cast<char>(c));
    top("k" + ch + "x").value("v" + ch + "w");
  }
  top("empty");
  top("only.children").value("x");
  top("utf8").value("\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
  EXPECT_EQ(top.json(), boost_json(top));
  EXPECT_EQ(root("bytes.only").json(), boost_json(root("bytes.only")));
  EXPECT_EQ(root.json(), boost_json(root));
  cvc::app empty_app;
  EXPECT_EQ(cvc::state::instance(empty_app)("none").json(), "{\n}\n");

  // A slice at a time, the same text.
  cvc::state_json_writer w(top);
  int calls = 1;
  while (!w.step(1))
    ++calls;
  EXPECT_EQ(w.text(), top.json());
  EXPECT_GT(calls, 250);
}

TEST_F(StateDeepTree, JsonLoadsWhatReadJsonLoads) {
  const std::vector<std::string> docs{
      R"({"a": "1", "b.c": "2", "": "self"})",
      R"({"j": "1", "j.b": {"j.b.c": {"j.b.c": "3"}, "j.b.e": {"j.b.e": "5"}}, "j.d": ""})",
      R"({"n": 1.50, "m": -0, "e": 1e5, "E": 2E-3, "x": -12.5e+3, "t": true, "f": false, "z": null})",
      R"({"arr": ["x", "y", {"in": "z"}], "deep": [[["w"]]], "empty": [], "o": {}})",
      "  {\"esc\": \"\\u00e9\\ud83d\\ude00\\/\\\"\\\\\\b\\f\\n\\r\\t\", \"k\\u0041\": \"v\"}\r\n ",
      "\xEF\xBB\xBF{\"bom\": \"1\"}",
      "{}",
      "\"top\"",
      "[]",
      "[\"own\"]",
      R"({"empty": "", "dup": "1", "dup": "2"})",
      "{\n\t\"a\" :\n\"b\" ,\"c\":{\"d\":\"e\"}}",
      "{\"utf8\": \"\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80\"}",
  };
  for (const std::string &doc : docs) {
    SCOPED_TRACE(doc);
    cvc::app a, b;
    cvc::state &na = cvc::state::instance(a)("t");
    cvc::state &nb = cvc::state::instance(b)("t");
    na.json(doc);
    boost_load(nb, doc);
    EXPECT_EQ(tree_values(na), tree_values(nb));

    // A value at a time, the same tree.
    cvc::app c;
    cvc::state &nc = cvc::state::instance(c)("t");
    cvc::state_json_reader r(nc, doc);
    while (!r.step(1)) {
    }
    EXPECT_EQ(tree_values(nc), tree_values(nb));
  }
}

// Each reader holds its writes' pins itself, so readers for two apps stepped in turn on one thread,
// in both orders, and readers for several apps on threads at once each load their own document
// into their own app.
// A typed value's type name goes in the document's last ".types" entry, by type, and loading the
// document gives the value that type again; text needs no entry. Readers that don't know the
// entry (boost's read_json with ptree(pt), as libcvc read before) skip it, since all its values
// are empty, and load every value as text.
TEST_F(StateDeepTree, JsonKeepsTypeNames) {
  cvc::state &top = root("typed");
  top("n").valueWithType("5", "int");
  top("x").value("text");
  top("x.y").valueWithType("2.5", "double");
  top("x.z").valueWithType("7", "int");
  top("flag").valueWithType("1", "bool");
  top("empty").valueWithType("", "int"); // no value, so no type to keep
  const char *text = "text";
  root("pointer").value(text);
  EXPECT_EQ(top("x").valueTypeName(), "std::string") << "a string literal is text";
  EXPECT_EQ(root("pointer").valueTypeName(), "std::string") << "so is a char pointer";
  const std::string doc = top.json();
  EXPECT_EQ(doc, "{\n"
                 "    \"empty\": \"\",\n"
                 "    \"flag\": \"1\",\n"
                 "    \"n\": \"5\",\n"
                 "    \"x\": \"text\",\n"
                 "    \"x.y\": \"2.5\",\n"
                 "    \"x.z\": \"7\",\n"
                 "    \".types\": {\n"
                 "        \"bool\": {\n"
                 "            \"flag\": \"\"\n"
                 "        },\n"
                 "        \"double\": {\n"
                 "            \"x.y\": \"\"\n"
                 "        },\n"
                 "        \"int\": {\n"
                 "            \"n\": \"\",\n"
                 "            \"x.z\": \"\"\n"
                 "        }\n"
                 "    }\n"
                 "}\n");
  // A slice at a time, the same text.
  cvc::state_json_writer w(top);
  while (!w.step(1)) {
  }
  EXPECT_EQ(w.text(), doc);

  const std::vector<std::pair<std::string, std::string>> values{
      {"", ""}, {"flag", "1"}, {"n", "5"}, {"x", "text"}, {"x.y", "2.5"}, {"x.z", "7"}};
  const auto types = [](cvc::state &n) {
    return std::vector<std::string>{n("flag").valueTypeName(), n("n").valueTypeName(),
                                    n("x").valueTypeName(), n("x.y").valueTypeName(),
                                    n("x.z").valueTypeName()};
  };
  const std::vector<std::string> typed{"bool", "int", "std::string", "double", "int"};
  // Loaded, each value has its type again, and the entry made no node.
  cvc::state &copy = root("copy");
  copy.json(doc);
  EXPECT_EQ(types(copy), typed);
  EXPECT_EQ(tree_values(copy), values);
  // A value read in slices of one, the same.
  cvc::state &sliced = root("sliced");
  cvc::state_json_reader r(sliced, doc);
  while (!r.step(1)) {
  }
  EXPECT_EQ(types(sliced), typed);
  EXPECT_EQ(tree_values(sliced), values);
  // An older reader: the same values, as text, and nothing for the entry.
  cvc::state &old = root("old");
  boost_load(old, doc);
  EXPECT_EQ(tree_values(old), values);
  EXPECT_EQ(types(old), std::vector<std::string>(5, "std::string"));
  // A document without the entry loads as text, as before.
  cvc::state &plain = root("plain");
  plain.json(R"({"n": "5"})");
  EXPECT_EQ(plain("n").valueTypeName(), "std::string");
  // The entry may come first: the reader reads it before it sets anything. A type for a path the
  // document has no value for, and one inside an array or below the top level, sets nothing.
  cvc::state &first = root("first");
  first.json(R"({".types": {"int": {"n": "", "gone": ""}, "x": ["int"]}, "n": "5",)"
             R"( "o": {".types": {"int": {"k": ""}}, "k": "3"}})");
  EXPECT_EQ(first("n").valueTypeName(), "int");
  EXPECT_EQ(first("k").valueTypeName(), "std::string");
  EXPECT_EQ(first.findDescendant("gone"), nullptr);
  EXPECT_EQ(first.findDescendant(".types"), nullptr);
  // A load over a typed node retypes it as the document says: text when the document has no type.
  copy("n").valueWithType("9", "int");
  copy.json(R"({"n": "5"})");
  EXPECT_EQ(copy("n").valueTypeName(), "std::string");

  // save() and restore() write and read the same document.
  cvc_test::TempFiles files;
  const std::string file = files.add("state_json_types.json").string();
  top.save(file);
  cvc::state &restored = root("restored");
  restored.restore(file);
  EXPECT_EQ(types(restored), typed);
  EXPECT_EQ(tree_values(restored), values);
}

TEST_F(StateDeepTree, JsonReadersOfSeveralAppsInterleave) {
  // A value is set at its own key (relative to the target): objects only nest.
  const auto doc_for = [](int i) {
    const std::string s = std::to_string(i);
    return "{\"who\": \"" + s + "\", \"deep\": {\"deep.a.b\": {\"deep.a.b.c\": \"" + s + s +
           "\"}}, \"arr\": [\"" + s + "\"]}";
  };
  for (int order = 0; order < 2; ++order) {
    cvc::app a, b;
    const std::string da = doc_for(1), db = doc_for(2);
    cvc::state_json_reader ra(cvc::state::instance(a)("t"), da);
    cvc::state_json_reader rb(cvc::state::instance(b)("t"), db);
    bool done_a = false, done_b = false;
    while (!done_a || !done_b) {
      if (order == 0) {
        done_a = done_a || ra.step(1);
        done_b = done_b || rb.step(1);
      } else {
        done_b = done_b || rb.step(1);
        done_a = done_a || ra.step(1);
      }
    }
    cvc::app ca, cb;
    boost_load(cvc::state::instance(ca)("t"), da);
    boost_load(cvc::state::instance(cb)("t"), db);
    EXPECT_EQ(tree_values(cvc::state::instance(a)("t")),
              tree_values(cvc::state::instance(ca)("t")));
    EXPECT_EQ(tree_values(cvc::state::instance(b)("t")),
              tree_values(cvc::state::instance(cb)("t")));
  }

  constexpr int kApps = 4;
  std::vector<std::string> who(kApps);
  std::vector<boost::thread> threads;
  for (int i = 0; i < kApps; ++i)
    threads.emplace_back([i, &who, &doc_for] {
      cvc::app app;
      const std::string doc = doc_for(i);
      cvc::state_json_reader r(cvc::state::instance(app)("t"), doc);
      while (!r.step(1)) {
      }
      who[i] = cvc::state::instance(app)("t.who").value() + "/" +
               cvc::state::instance(app)("t.deep.a.b.c").value();
    });
  for (boost::thread &t : threads)
    t.join();
  for (int i = 0; i < kApps; ++i) {
    const std::string s = std::to_string(i);
    EXPECT_EQ(who[i], s + "/" + s + s);
  }
}

TEST_F(StateDeepTree, AMalformedDocumentFailsAsReadJsonDoesAndSetsNothing) {
  // Each starts with a good entry, which must not be set: the document is checked first.
  const std::vector<std::string> bad{
      R"({"ok": "1", "a": })",
      R"({"ok": "1", "a" "b"})",
      R"({"ok": "1", "a": "b",})",
      R"({"ok": "1", "a": [1,]})",
      "{\"ok\": \"1\", \"a\": \"\x01\"}",
      R"({"ok": "1", "a": "\uD800"})",
      R"({"ok": "1", "a": "\uDC00"})",
      R"({"ok": "1", "a": "\uD800A"})",
      R"({"ok": "1", "a": tru})",
      R"({"ok": "1", "a": -})",
      R"({"ok": "1", "a": 01})",
      R"({"ok": "1", "a": 1.})",
      R"({"ok": "1", "a": 1e})",
      R"({"ok": "1", "a": "unterminated)",
      R"({"ok": "1"} x)",
      R"({"ok": "1", "a": "\q"})",
      "{\"ok\": \"1\", \"a\": \"\xC3\"}",
      "{\"ok\": \"1\", \"a\": \"\x80\"}",
      "{\"ok\": \"1\",\n\"a\":\n}",
      "",
      "{\"ok\": \"1\"",
  };
  using boost::property_tree::json_parser::json_parser_error;
  for (const std::string &doc : bad) {
    SCOPED_TRACE(doc);
    std::string want, got;
    unsigned long want_line = 0, got_line = 0;
    try {
      std::stringstream ss(doc);
      boost::property_tree::ptree pt;
      boost::property_tree::read_json(ss, pt);
      ADD_FAILURE() << "read_json accepted it";
    } catch (const json_parser_error &e) {
      want = e.message();
      want_line = e.line();
    }
    cvc::state &node = root("bad");
    try {
      node.json(doc);
      ADD_FAILURE() << "json(j) accepted it";
    } catch (const json_parser_error &e) {
      got = e.message();
      got_line = e.line();
    }
    EXPECT_EQ(got, want);
    EXPECT_EQ(got_line, want_line);
    EXPECT_EQ(node.findDescendant("ok"), nullptr);
  }
}

TEST_F(StateDeepTree, ADeeplyNestedDocumentLoads) {
  // read_json() recursed once per nesting level, and so did destroying the ptree it built. The
  // reader keeps its containers on the heap.
  const std::size_t n = depth();
  std::string objects, arrays;
  objects.reserve(8 * n + 8);
  arrays.reserve(2 * n + 8);
  for (std::size_t i = 0; i < n; ++i) {
    objects += "{\"k\": ";
    arrays += '[';
  }
  objects += "\"v\"";
  arrays += "\"w\"";
  objects.append(n, '}');
  arrays.append(n, ']');
  cvc::state &node = root("nested");
  on_small_stack([&] {
    node.json(objects);
    node.json(arrays);
  });
  EXPECT_EQ(root("nested.k").value(), "v");
  EXPECT_EQ(node.value(), "w"); // an array's values have no key: the node itself
}

TEST_F(StateDeepTree, WriteBench) {
  if (env_size("CVC_STATE_BENCH", 0) != 1) {
    SUCCEED();
    return;
  }
  // A write 30 levels deep with a listener on the root (as the sync adapter and pycvc's watch
  // have): fullName(), and the signal to every ancestor.
  cvc::state &leaf = chain(root("bench"), 30);
  std::size_t heard = 0;
  auto c = root.childChanged.connect([&](const std::string &) { ++heard; });
  constexpr int N = 200000;
  auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < N; ++i)
    leaf.value(std::to_string(i & 1));
  auto t1 = std::chrono::steady_clock::now();
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(t1 - t0).count();
  std::printf("BENCH state_write_depth30 N=%d wall_ns_total=%lld wall_ns_per_op=%lld\n", N,
              static_cast<long long>(ns), static_cast<long long>(ns / N));
  EXPECT_EQ(heard, static_cast<std::size_t>(N));
  c.disconnect();
}
