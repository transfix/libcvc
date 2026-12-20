// DSL coverage from the registry to a report (coverage.h, coverage_report.h): a program joined of
// several recorded texts (a scope's functions ahead of a script, a body wrapped in a loop) credited
// run by run; the registry's counts as a shard's `dsl` layer (collect); and the static model of
// DSL text with the layer's counts as lcov's lines, branches and functions.

#include <atomic>
#include <cstdint>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/coverage.h>
#include <cvc/state/state_exec/coverage_file.h>
#include <cvc/state/state_exec/coverage_report.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/types.h>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace se = cvc::state_exec;

namespace {

se::parse_options with(se::coverage_registry &reg, se::coverage_registry::origin_id origin = 0) {
  se::parse_options o;
  o.coverage = &reg;
  o.origin = origin;
  return o;
}

// The lists of `forms`, in pre-order.
std::vector<const void *> lists_of(const std::vector<se::value_t> &forms) {
  std::vector<const void *> out;
  std::vector<const se::value_t *> todo;
  for (std::size_t i = forms.size(); i-- > 0;)
    todo.push_back(&forms[i]);
  while (!todo.empty()) {
    const se::value_t *v = todo.back();
    todo.pop_back();
    const auto *lp = std::get_if<se::list_ptr>(&v->v);
    if (!lp || !*lp)
      continue;
    out.push_back(lp->get());
    for (std::size_t i = (*lp)->size(); i-- > 0;)
      todo.push_back(&(**lp)[i]);
  }
  return out;
}

// "file line:column" of each key `reg` has for `list`, or "-" for none.
std::string where(const se::coverage_registry &reg, const void *list) {
  std::string out;
  for (const se::coverage_key &k : reg.keys_of(list))
    out += (out.empty() ? "" : " ") + k.file + " " + std::to_string(k.line) + ":" +
           std::to_string(k.column) + (k.shared ? " shared" : "");
  return out.empty() ? "-" : out;
}

// Run `src` (parsed into `reg` with `po`) on an evaluator counting into a shard, and merge it.
se::value_t run_covered(se::coverage_registry &reg, const std::string &src,
                        const se::parse_options &po) {
  se::stackless_evaluator ev(se::builtins::make_default_environment());
  se::coverage_shard shard;
  ev.context().coverage = &shard;
  se::evaluator_state st = ev.create_state(src, nullptr, po);
  const se::value_t v = ev.run(st);
  reg.merge(shard);
  return v;
}

// The `dsl` layer's records as "kind line:column counter=n ...", in key order.
std::vector<std::string> records(const se::coverage_layers &layers) {
  std::vector<std::string> out;
  const auto it = layers.find("dsl");
  if (it == layers.end())
    return out;
  for (const se::coverage_record &r : it->second) {
    std::string s =
        r.key.kind + " " + std::to_string(r.key.line) + ":" + std::to_string(r.key.column);
    for (const auto &[name, n] : r.counts)
      s += " " + name + "=" + std::to_string(n);
    out.push_back(s);
  }
  return out;
}
std::vector<std::string> records(const se::coverage_file &f) { return records(f.layers); }

} // namespace

// A scope's functions run ahead of a script (Ariadne's prelude): each function, recorded where it
// is written, and the script, where it is, are credited apart, each at its own place in its file.
TEST(StateExecCoverageReport, AJoinedProgramIsCreditedRunByRun) {
  se::coverage_registry reg;
  const auto twice = reg.add_origin({"doc.ari", 3, 3, se::source_style::literal, "functions"});
  const auto never = reg.add_origin({"doc.ari", 5, 3, se::source_style::literal, "functions"});
  const auto init = reg.add_origin({"doc.ari", 6, 7, se::source_style::plain, "init"});
  const std::string f1 = "(defun twice (x)\n  (* 2 x))", f2 = "(defun never (y) y)";
  const std::string script = "(state-set \"a\" (twice 1))";
  reg.add_text(f1, twice);
  reg.add_text(f2, never);
  reg.add_text(script, init);

  const auto forms = se::parse_all(f1 + "\n" + f2 + "\n" + script, with(reg));
  const auto lists = lists_of(forms);
  ASSERT_EQ(lists.size(), 7u);
  EXPECT_TRUE(reg.program(0).origins.empty());
  EXPECT_EQ(reg.program(0).segments, 3u);
  EXPECT_EQ(where(reg, lists[0]), "doc.ari 3:3");  // (defun twice ...)
  EXPECT_EQ(where(reg, lists[1]), "doc.ari 3:16"); // (x)
  EXPECT_EQ(where(reg, lists[2]), "doc.ari 4:5");  // (* 2 x): the block's next line
  EXPECT_EQ(where(reg, lists[3]), "doc.ari 5:3");  // (defun never (y) y)
  EXPECT_EQ(where(reg, lists[5]), "doc.ari 6:7");  // the script
  EXPECT_EQ(where(reg, lists[6]), "doc.ari 6:22"); // (twice 1)

  // The whole block recorded too (the functions: scalar): the longest run is credited to it, at
  // the same places.
  se::coverage_registry whole;
  const auto block = whole.add_origin({"doc.ari", 3, 3, se::source_style::literal, "functions"});
  whole.add_text(f1 + "\n" + f2 + "\n", block);
  whole.add_text(script, whole.add_origin({"doc.ari", 6, 7, se::source_style::plain, "init"}));
  const auto again = se::parse_all(f1 + "\n" + f2 + "\n" + script, with(whole));
  const auto l2 = lists_of(again);
  EXPECT_EQ(whole.program(0).segments, 2u);
  EXPECT_EQ(where(whole, l2[2]), "doc.ari 4:5");
  EXPECT_EQ(where(whole, l2[3]), "doc.ari 5:3");
  EXPECT_EQ(where(whole, l2[5]), "doc.ari 6:7");
}

// A text with leading comments and blank lines, and a trailing newline, is found by its forms,
// and keyed where its first form is.
TEST(StateExecCoverageReport, ARecordedTextIsMatchedTrimmed) {
  se::coverage_registry reg;
  const auto o = reg.add_origin({"doc.ari", 10, 5, se::source_style::literal, "on"});
  reg.add_text("; a note\n\n  (begin\n    (go))\n", o);
  const auto forms = se::parse_all("(defun go (q) 1)\n(begin\n    (go))", with(reg));
  const auto lists = lists_of(forms);
  ASSERT_EQ(lists.size(), 4u);
  EXPECT_EQ(where(reg, lists[0]), "-") << "written nowhere";
  EXPECT_EQ(where(reg, lists[2]), "doc.ari 12:7"); // text 3:3
  EXPECT_EQ(where(reg, lists[3]), "doc.ari 13:9"); // text 4:5
}

// A body a host wraps in a form of its own (a resident's loop) is credited where it is written,
// when it runs to the wrapper's end; a form inside another that merely equals a recorded text is
// not.
TEST(StateExecCoverageReport, AWrappedBodyIsCreditedAtTheWrappersEnd) {
  se::coverage_registry reg;
  const auto o = reg.add_origin({"doc.ari", 9, 9, se::source_style::plain, "on_tick"});
  const std::string body = "(state-set \"seen\" event) (state-set \"n\" 1)";
  reg.add_text(body, o);
  const auto forms =
      se::parse_all("(while t (let ((event (msg-recv \"ch\"))) " + body + "))", with(reg));
  const auto lists = lists_of(forms);
  ASSERT_EQ(lists.size(), 7u);
  EXPECT_EQ(where(reg, lists[0]), "-");            // the loop
  EXPECT_EQ(where(reg, lists[1]), "-");            // the let
  EXPECT_EQ(where(reg, lists[5]), "doc.ari 9:9");  // the body's first form
  EXPECT_EQ(where(reg, lists[6]), "doc.ari 9:34"); // and its second
  EXPECT_EQ(reg.program(0).segments, 1u);

  se::coverage_registry other;
  other.add_text("(state-set \"n\" 1)",
                 other.add_origin({"doc.ari", 4, 7, se::source_style::plain, "init"}));
  const auto inner = se::parse_all("(list (state-set \"n\" 1) 2)", with(other));
  EXPECT_EQ(where(other, lists_of(inner)[1]), "-") << "not at the form's end";
  EXPECT_EQ(other.program(0).segments, 0u);
}

// Hits on the runs credited count where they are written; hits on the rest are anonymous.
TEST(StateExecCoverageReport, OnlyTheUncreditedPartIsAnonymous) {
  se::coverage_registry reg;
  reg.add_text("(+ 1 2)", reg.add_origin({"doc.ari", 2, 7, se::source_style::plain, "init"}));
  EXPECT_EQ(std::get<std::int64_t>(run_covered(reg, "(* 2 2)\n(+ 1 2)", with(reg)).v), 3);
  EXPECT_EQ(reg.anonymous_hits(), 1u); // (* 2 2)
  se::coverage_file f;
  reg.collect(f);
  EXPECT_EQ(records(f), (std::vector<std::string>{"code 2:7 hits=1"}));
}

// The registry's counts as a shard's `dsl` layer: each form that ran, each arm taken, each
// function called, by where it is written; nothing for what never ran.
TEST(StateExecCoverageReport, CollectGivesTheDslLayer) {
  se::coverage_registry reg;
  se::coverage_file empty;
  reg.collect(empty);
  ASSERT_EQ(empty.layers.count("dsl"), 1u) << "measured, though nothing ran";
  EXPECT_TRUE(empty.layers["dsl"].empty());

  const auto o = reg.add_origin({"s.sx", 1, 1, se::source_style::none, ""});
  const std::string src = "(defun f (x)\n  (if (> x 0) 1 2))\n(f 1)\n(f 2)\n(lambda (y) y)";
  run_covered(reg, src, with(reg, o));
  se::coverage_file f;
  reg.collect(f);
  EXPECT_EQ(records(f), (std::vector<std::string>{
                            "code 1:1 hits=1",
                            "function 1:1 calls=2",
                            "branch 2:3 0=2",
                            "code 2:3 hits=2",
                            "code 2:7 hits=2",
                            "code 3:1 hits=1",
                            "code 4:1 hits=1",
                            "code 5:1 hits=1",
                        }));
  EXPECT_EQ(f.unmapped, 0u) << "collect leaves the shard's counts alone";
}

// The static model of a text, and the layer's counts, as lcov's lines, branches and functions:
// an arm never taken is 0, a decision never reached is `-`, a function never called is 0, and a
// name used twice is told apart by its place.
TEST(StateExecCoverageReport, TheReportPutsTheModelAndTheCountsTogether) {
  const std::string src = "(defun f (x)\n  (if (> x 0) 1 2))\n(defun g () (if t 1 2))\n(f 1)\n"
                          "(lambda (y) y)\n(lambda (z) z)\n'(data (list))";
  const se::source_origin origin{"s.sx", 1, 1, se::source_style::none, ""};
  se::dsl_model model;
  ASSERT_TRUE(model.add(src, origin));
  EXPECT_FALSE(model.add("(unclosed", origin));
  EXPECT_EQ(model.decisions, (std::map<se::file_at, std::uint32_t>{{{2, 3}, 2}, {{3, 13}, 2}}));
  EXPECT_EQ(model.functions.size(), 4u);
  EXPECT_EQ(model.forms.count({7, 1}), 1u) << "the quote form";
  EXPECT_EQ(model.forms.count({7, 2}), 0u) << "quoted data is no form";

  se::coverage_registry reg;
  run_covered(reg, src, with(reg, reg.add_origin(origin)));
  se::coverage_file f;
  reg.collect(f);
  se::dsl_counts counts;
  for (const se::coverage_record &r : f.layers["dsl"])
    counts.add(r.key, r.counts);
  const se::dsl_lcov lcov = se::dsl_report(model, counts);

  EXPECT_EQ(lcov.lines, (std::map<std::uint32_t, std::uint64_t>{
                            {1, 1}, {2, 1}, {3, 1}, {4, 1}, {5, 1}, {6, 1}, {7, 1}}));
  ASSERT_EQ(lcov.branches.size(), 2u);
  EXPECT_EQ(lcov.branches[0].line, 2u);
  EXPECT_TRUE(lcov.branches[0].reached);
  EXPECT_EQ(lcov.branches[0].arms, (std::vector<std::uint64_t>{1, 0}));
  EXPECT_EQ(lcov.branches[1].line, 3u);
  EXPECT_FALSE(lcov.branches[1].reached) << "g never ran";
  ASSERT_EQ(lcov.functions.size(), 4u);
  EXPECT_EQ(lcov.functions[0].name, "f");
  EXPECT_EQ(lcov.functions[0].calls, 1u);
  EXPECT_EQ(lcov.functions[1].name, "g");
  EXPECT_EQ(lcov.functions[1].calls, 0u);
  EXPECT_EQ(lcov.functions[2].name, "lambda@5:1");
  EXPECT_EQ(lcov.functions[3].name, "lambda@6:1");
}

// A list the evaluator builds (a program's (begin ...), a loop's body) goes when its frame does,
// and a list registered after it can have its address. The shard keeps each list it counted until
// it merges, so a hit is never credited to a list registered after it that did not run.
TEST(StateExecCoverageReport, AShardKeepsTheListsItCountedUntilItMerges) {
  se::coverage_shard shard;
  std::weak_ptr<std::vector<se::value_t>> built;
  {
    const se::list_ptr begin = std::make_shared<std::vector<se::value_t>>(std::vector<se::value_t>{
        se::value_t{se::symbol{"begin"}}, se::value_t{static_cast<std::int64_t>(1)}});
    shard.evaluator_form(begin);
    shard.evaluator_form(begin);
    shard.arm(begin, 0);
    built = begin;
  }
  EXPECT_FALSE(built.expired()) << "kept by the shard that counted it";
  EXPECT_EQ(shard.kept(), 2u); // once a table: as an evaluator form, as a decision
  se::coverage_registry reg;
  reg.merge(shard);
  EXPECT_TRUE(built.expired()) << "let go as it merged";
  EXPECT_EQ(shard.kept(), 0u);
  EXPECT_EQ(reg.evaluator_hits(), 2u);
  EXPECT_EQ(reg.unmapped(), 1u) << "the arm of a list never registered";

  // The evaluator's hooks: a program of several forms runs as a (begin ...) it builds, which the
  // shard holds until it merges.
  se::stackless_evaluator ev(se::builtins::make_default_environment());
  se::coverage_shard evaluated;
  ev.context().coverage = &evaluated;
  {
    se::evaluator_state st = ev.create_state("(set a 1) (set b 2)", nullptr, with(reg));
    (void)ev.run(st);
  }
  EXPECT_GT(evaluated.kept(), 0u);
  reg.merge(evaluated);
  EXPECT_EQ(evaluated.kept(), 0u);
}

// ACV-8: a shard that follows a registry's context (a scheduler's does) counts each hit in the
// context in force as it counts it. collect() gives the totals as before, and each context's part
// of them as that context's test; what ran in no context is in the totals alone.
TEST(StateExecCoverageReport, EachHitGoesToTheContextInForce) {
  se::coverage_registry reg;
  const std::string def = "(defun f (x)\n  (if (> x 0) 1 2))";
  reg.add_text(def, reg.add_origin({"s.sx", 1, 1, se::source_style::none, ""}));
  const std::uint32_t pos = reg.add_context("/d/doc.ari", "positive");
  const std::uint32_t neg = reg.add_context("/d/doc.ari", "negative");
  EXPECT_EQ(reg.add_context("/d/doc.ari", "positive"), pos) << "the same pair, the same id";
  EXPECT_NE(pos, neg);
  EXPECT_EQ(reg.context_of(neg), (se::coverage_registry::context_info{"/d/doc.ari", "negative"}));
  EXPECT_EQ(reg.context_of(0), se::coverage_registry::context_info{});
  EXPECT_EQ(reg.context(), 0u);

  se::scheduler sched;
  sched.set_coverage(&reg);
  se::execute_options eo; // one environment, so the calls find f
  eo.env = se::environment::extend(se::builtins::make_default_environment());
  const auto run = [&sched, &eo](const std::string &src) {
    sched.execute(src, eo);
    sched.run();
  };
  run(def); // in no context
  reg.set_context(pos);
  run("(f 1)");
  run("(f 2)");
  reg.set_context(neg);
  run("(f -1)");
  reg.set_context(0);
  run("(f 3)");
  sched.merge_coverage();

  se::coverage_file f;
  reg.collect(f);
  EXPECT_EQ(records(f), (std::vector<std::string>{
                            "code 1:1 hits=1",
                            "function 1:1 calls=4",
                            "branch 2:3 0=3 1=1",
                            "code 2:3 hits=4",
                            "code 2:7 hits=4",
                        }));
  ASSERT_EQ(f.tests.size(), 2u);
  EXPECT_EQ(records(f.tests[{"/d/doc.ari", "positive"}]), (std::vector<std::string>{
                                                              "function 1:1 calls=2",
                                                              "branch 2:3 0=2",
                                                              "code 2:3 hits=2",
                                                              "code 2:7 hits=2",
                                                          }));
  EXPECT_EQ(records(f.tests[{"/d/doc.ari", "negative"}]), (std::vector<std::string>{
                                                              "function 1:1 calls=1",
                                                              "branch 2:3 1=1",
                                                              "code 2:3 hits=1",
                                                              "code 2:7 hits=1",
                                                          }));

  // A shard that follows nothing counts every hit in no context; a reset keeps the contexts.
  se::coverage_shard alone;
  alone.form(static_cast<const void *>(&f));
  reg.set_context(pos);
  alone.form(static_cast<const void *>(&f));
  std::size_t contexts = 0;
  alone.for_each_context([&](std::uint32_t c, const se::coverage_shard::tables &t) {
    ++contexts;
    EXPECT_EQ(c, 0u);
    EXPECT_EQ(t.forms.get(&f), 2u);
  });
  EXPECT_EQ(contexts, 1u);
  reg.set_context(0);
  reg.reset();
  EXPECT_EQ(reg.add_context("/d/doc.ari", "negative"), neg);
}

// A shard switching back and forth keeps one table set per context, and empties them all at
// merge.
TEST(StateExecCoverageReport, AShardKeepsOneTableSetPerContext) {
  std::atomic<std::uint32_t> context{0};
  se::coverage_shard shard;
  shard.follow(&context);
  int a = 0, b = 0;
  shard.form(static_cast<const void *>(&a));
  context = 2;
  shard.form(static_cast<const void *>(&a));
  shard.form(static_cast<const void *>(&b));
  context = 0;
  shard.form(static_cast<const void *>(&b));
  context = 2;
  shard.form(static_cast<const void *>(&b));
  std::map<std::uint32_t, std::pair<std::uint64_t, std::uint64_t>> got;
  shard.for_each_context([&](std::uint32_t c, const se::coverage_shard::tables &t) {
    EXPECT_EQ(got.count(c), 0u) << "context " << c << " twice";
    got[c] = {t.forms.get(&a), t.forms.get(&b)};
  });
  EXPECT_EQ(got, (std::map<std::uint32_t, std::pair<std::uint64_t, std::uint64_t>>{{0, {1, 1}},
                                                                                   {2, {1, 2}}}));
  EXPECT_FALSE(shard.empty());
  shard.clear();
  EXPECT_TRUE(shard.empty());
}
