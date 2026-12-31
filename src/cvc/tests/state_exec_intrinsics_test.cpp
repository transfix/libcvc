/// @file state_exec_intrinsics_test.cpp
/// @brief Tests for Phase 5: Intrinsics, Resource Policy, Stdlib.

#include <algorithm>
#include <boost/any.hpp>
#include <boost/date_time/posix_time/posix_time.hpp>
#include <boost/thread/thread.hpp>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_exec/async_host.h> // HZ-4: a future
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/data_kind.h>
#include <cvc/state/state_exec/detail/lock_home.h> // HZ-4: a lock wait's type name
#include <cvc/state/state_exec/evaluator.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/exec_group.h>          // S3b (I): the forwarder's groups
#include <cvc/state/state_exec/group_scheduler_ref.h> // S3b (I)
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/printer.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/resource_policy.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/state_inspect.h> // SDK-8
#include <cvc/state/state_exec/state_value_codec.h> // @name parameters in a snapshot
#include <cvc/state/state_exec/stdlib.h>
#include <cvc/state/state_exec/value_cbor.h> // msg-send: a value on the state bus
#include <cvc/state/state_message.h>
#include <cvc/state/state_message_bus.h>
#include <cvc/volume/volume.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

using namespace cvc::state_exec;

// ===========================================================================
// IntrinsicsContextTest — verify intrinsics_context defaults
// ===========================================================================

class IntrinsicsContextTest : public ::testing::Test {};

TEST_F(IntrinsicsContextTest, DefaultValues) {
  intrinsics_context ctx;
  EXPECT_EQ(ctx.sched, nullptr);
  EXPECT_EQ(ctx.root, nullptr);
  EXPECT_EQ(ctx.tracker, nullptr);
  EXPECT_EQ(ctx.proc, nullptr);
  EXPECT_EQ(ctx.pid, -1);
  EXPECT_TRUE(ctx.uid.empty());
  EXPECT_TRUE(ctx.cluster_id.empty());
  EXPECT_TRUE(ctx.node_id.empty());
}

// ===========================================================================
// StateTreeIntrinsicsTest — state-get, state-set, state-exists, etc.
// ===========================================================================

class StateTreeIntrinsicsTest : public ::testing::Test {
protected:
  cvc::app app_ctx;
  scheduler sched;
  memory_tracker tracker;
  process_ptr proc = make_process();
  intrinsics_context ictx;
  environment_ptr env;

  void SetUp() override {
    proc->pid = 1;
    proc->status = process_status::ready;

    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app_ctx);
    ictx.tracker = &tracker;
    ictx.proc = proc;
    ictx.pid = 1;
    ictx.uid = "test-user";
    ictx.cluster_id = "cluster-1";
    ictx.node_id = "node-1";

    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
  }

  value_t call(const std::string &name, std::vector<value_t> args) {
    auto *fn_val = env->lookup(name);
    EXPECT_NE(fn_val, nullptr) << "Function not found: " << name;
    auto *fn = std::get_if<native_fn>(&fn_val->v);
    EXPECT_NE(fn, nullptr) << "Not a function: " << name;
    return (*fn)(std::span<const value_t>(args.data(), args.size()));
  }
};

TEST_F(StateTreeIntrinsicsTest, StateSetAndGet) {
  call("state-set", {std::string("test.key"), std::string("hello")});
  auto result = call("state-get", {std::string("test.key")});
  ASSERT_TRUE(std::holds_alternative<std::string>(result.v));
  EXPECT_EQ(std::get<std::string>(result.v), "hello");
}

TEST_F(StateTreeIntrinsicsTest, StateGetNonexistent) {
  auto result = call("state-get", {std::string("nonexistent.path")});
  EXPECT_TRUE(result.is_nil());
}

TEST_F(StateTreeIntrinsicsTest, StateExists) {
  call("state-set", {std::string("exists.test"), std::string("val")});
  auto yes = call("state-exists", {std::string("exists.test")});
  auto no = call("state-exists", {std::string("nope.path")});
  EXPECT_TRUE(std::get<bool>(yes.v));
  EXPECT_FALSE(std::get<bool>(no.v));
}

TEST_F(StateTreeIntrinsicsTest, StateChildren) {
  call("state-set", {std::string("parent.child1"), std::string("a")});
  call("state-set", {std::string("parent.child2"), std::string("b")});
  auto result = call("state-children", {std::string("parent")});
  auto *lst = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(lst, nullptr);
  EXPECT_GE((*lst)->size(), 2u);
}

TEST_F(StateTreeIntrinsicsTest, StateChildrenListsEveryDescendantByFullPath) {
  // The developer guide's example: every node under the node, in pre-order, by full path.
  call("state-set", {std::string("myapp.config.timeout"), std::string("30")});
  call("state-set", {std::string("myapp.users.ann.role"), std::string("admin")});
  const auto names = [&](const char *path) {
    const value_t got = call("state-children", {std::string(path)});
    std::vector<std::string> out;
    for (const value_t &v : *std::get<list_ptr>(got.v))
      out.push_back(std::get<std::string>(v.v));
    return out;
  };
  EXPECT_EQ(names("myapp.config"), std::vector<std::string>{"myapp.config.timeout"});
  EXPECT_EQ(names("myapp.users"),
            (std::vector<std::string>{"myapp.users.ann", "myapp.users.ann.role"}));
}

TEST_F(StateTreeIntrinsicsTest, StateChildrenNonexistent) {
  auto result = call("state-children", {std::string("no.such.path")});
  auto *lst = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(lst, nullptr);
  EXPECT_TRUE((*lst)->empty());
}

// --- SDK-8: the state inspector's reads and write-back (state_inspect.h) ---------------------

namespace {
std::vector<std::string> strings_of(const value_t &v) {
  std::vector<std::string> out;
  for (const value_t &e : *std::get<list_ptr>(v.v))
    out.push_back(std::get<std::string>(e.v));
  return out;
}
// The field `key` of the dict `d`, or nil.
value_t field_of(const value_t &d, const std::string &key) {
  for (const auto &[k, v] : *std::get<dict_ptr>(d.v))
    if (k == key)
      return v;
  return nil_value();
}
} // namespace

TEST_F(StateTreeIntrinsicsTest, StateChildNamesIsOneLevelInNameOrder) {
  call("state-set", {std::string("lib.b.x"), std::string("1")});
  call("state-set", {std::string("lib.a"), std::string("2")});
  call("state-set", {std::string("lib.c.y.z"), std::string("3")});
  EXPECT_EQ(strings_of(call("state-child-names", {std::string("lib")})),
            (std::vector<std::string>{"a", "b", "c"}))
      << "names, not full paths, and no grandchildren";
  EXPECT_TRUE(strings_of(call("state-child-names", {std::string("no.such")})).empty());
  EXPECT_TRUE(strings_of(call("state-child-names", {std::string("lib.a")})).empty());
  // Read as state-get reads: a transparent link lists its target's children.
  cvc::state &root = cvc::state::instance(app_ctx);
  root("hole").linkTo("lib", cvc::state::link_mode::transparent);
  EXPECT_EQ(strings_of(call("state-child-names", {std::string("hole")})),
            (std::vector<std::string>{"a", "b", "c"}));
  EXPECT_EQ(strings_of(call("state-child-names", {std::string("hole.c")})),
            std::vector<std::string>{"y"});
}

TEST_F(StateTreeIntrinsicsTest, StateInfoDescribesANode) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("rig.gain").value(3);
  root("rig.gain").comment("the gain");
  root("rig.gain").property("min", "0");
  root("rig.gain").property("unit", "dB");
  root("rig.gain.history").value(std::string("x"));
  root("rig.gain").data(boost::any(std::string("blob")));
  const value_t info = call("state-info", {std::string(" rig . gain ")});
  ASSERT_TRUE(std::holds_alternative<dict_ptr>(info.v)) << to_string(info);
  EXPECT_EQ(std::get<std::string>(field_of(info, "path").v), "rig.gain") << "normalized";
  EXPECT_EQ(std::get<std::string>(field_of(info, "name").v), "gain");
  EXPECT_EQ(std::get<std::string>(field_of(info, "value").v), "3");
  EXPECT_EQ(std::get<std::string>(field_of(info, "type").v), "int") << "a native wrote it typed";
  EXPECT_EQ(std::get<std::string>(field_of(info, "data_type").v), "std::string");
  EXPECT_EQ(std::get<std::string>(field_of(info, "comment").v), "the gain");
  EXPECT_FALSE(std::get<bool>(field_of(info, "read_only").v));
  EXPECT_FALSE(std::get<bool>(field_of(info, "hidden").v));
  EXPECT_EQ(std::get<int64_t>(field_of(info, "children").v), 1);
  const value_t props = field_of(info, "properties");
  EXPECT_EQ(std::get<std::string>(field_of(props, "min").v), "0");
  EXPECT_EQ(std::get<std::string>(field_of(props, "unit").v), "dB");
  EXPECT_GT(std::get<double>(field_of(info, "modified").v), 1.6e9) << "seconds since 1970";
  EXPECT_GT(std::get<int64_t>(field_of(info, "revision").v), 0);
  EXPECT_EQ(std::get<std::string>(field_of(info, "link").v), "");
  EXPECT_TRUE(field_of(info, "expires").is_nil());
  EXPECT_FALSE(std::get<bool>(field_of(info, "expired").v));
  // A node never written: no type, never modified. An absent node: nil.
  root("rig.empty");
  const value_t empty = call("state-info", {std::string("rig.empty")});
  EXPECT_EQ(std::get<std::string>(field_of(empty, "type").v), "");
  EXPECT_EQ(std::get<double>(field_of(empty, "modified").v), 0.0);
  EXPECT_EQ(std::get<std::string>(field_of(empty, "data_type").v), "");
  EXPECT_TRUE(call("state-info", {std::string("rig.none")}).is_nil());
  // The root itself.
  EXPECT_EQ(std::get<std::string>(field_of(call("state-info", {std::string("")}), "path").v), "");
}

TEST_F(StateTreeIntrinsicsTest, StateInfoGivesTheLinkAndReadsThroughIt) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("real").value(std::string("target value"));
  root("real.x").value(std::string("7"));
  root("hole").linkTo("real", cvc::state::link_mode::transparent).setLinkWritable(true);
  const value_t info = call("state-info", {std::string("hole")});
  EXPECT_EQ(std::get<std::string>(field_of(info, "link").v), "real");
  EXPECT_EQ(std::get<std::string>(field_of(info, "link_mode").v), "transparent");
  EXPECT_TRUE(std::get<bool>(field_of(info, "link_writable").v));
  EXPECT_EQ(std::get<std::string>(field_of(info, "value").v), "target value") << "read through";
  EXPECT_EQ(std::get<int64_t>(field_of(info, "children").v), 1);
  EXPECT_EQ(std::get<std::string>(field_of(info, "name").v), "hole") << "the last hop's name";
  // A hop through the link to a child: the child, which is no link.
  const value_t x = call("state-info", {std::string("hole.x")});
  EXPECT_EQ(std::get<std::string>(field_of(x, "value").v), "7");
  EXPECT_EQ(std::get<std::string>(field_of(x, "link").v), "");
  // An opaque link: its own value, and the link named.
  root("op").value(std::string("own")).linkTo("real", cvc::state::link_mode::opaque);
  const value_t op = call("state-info", {std::string("op")});
  EXPECT_EQ(std::get<std::string>(field_of(op, "value").v), "own");
  EXPECT_EQ(std::get<std::string>(field_of(op, "link_mode").v), "opaque");
  // Expiry, in seconds since 1970.
  root("lease").value(std::string("v")).expireAfter(boost::posix_time::seconds(3600));
  const value_t lease = call("state-info", {std::string("lease")});
  EXPECT_GT(std::get<double>(field_of(lease, "expires").v),
            std::get<double>(field_of(lease, "modified").v) + 3000.0);
  EXPECT_FALSE(std::get<bool>(field_of(lease, "expired").v));
}

TEST_F(StateTreeIntrinsicsTest, StateSetTypedKeepsTheNodesType) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("t.i").value(5);
  root("t.d").value(0.5);
  root("t.b").value(true);
  root("t.u").value(5u);
  call("state-set", {std::string("t.s"), std::string("text")});
  const auto set = [&](const char *path, value_t text) {
    return std::get<std::string>(call("state-set-typed", {std::string(path), text}).v);
  };
  EXPECT_EQ(set("t.i", std::string("-42")), "-42");
  EXPECT_EQ(set("t.i", value_t(int64_t{7})), "7") << "a number is its text";
  EXPECT_EQ(set("t.d", std::string("2.50")), "2.5") << "shortest form";
  EXPECT_EQ(set("t.b", std::string("False")), "0");
  EXPECT_EQ(set("t.b", value_t(true)), "1");
  EXPECT_EQ(set("t.u", std::string("+9")), "9");
  EXPECT_EQ(set("t.s", std::string("anything at all")), "anything at all");
  EXPECT_EQ(root("t.i").valueTypeName(), "int");
  EXPECT_EQ(root("t.d").valueTypeName(), "double");
  EXPECT_EQ(root("t.b").valueTypeName(), "bool");
  EXPECT_EQ(root("t.b").value<bool>(), true) << "the stored 1 reads back as a bool";
  EXPECT_EQ(root("t.u").valueTypeName(), "unsigned int");
  EXPECT_EQ(root("t.s").valueTypeName(), "std::string");
  // A new node: a string, as state-set makes it; with a type, that type.
  EXPECT_EQ(set("t.new", std::string("x")), "x");
  EXPECT_EQ(root("t.new").valueTypeName(), "std::string");
  call("state-set-typed", {std::string("t.n"), std::string("12"), std::string("int")});
  EXPECT_EQ(root("t.n").valueTypeName(), "int");
  EXPECT_EQ(root("t.n").value<int>(), 12);
  // A declared type replaces the one it held.
  call("state-set-typed", {std::string("t.s"), std::string("1"), std::string("bool")});
  EXPECT_EQ(root("t.s").valueTypeName(), "bool");
}

TEST_F(StateTreeIntrinsicsTest, StateSetTypedRefusesWhatIsNotOfTheType) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("t.i").value(5);
  root("t.b").value(true);
  root("t.u").value(5u);
  root("t.c").value('c');
  const auto refuses = [&](std::vector<value_t> args, const std::string &cls,
                           const std::string &what) {
    try {
      call("state-set-typed", args);
      ADD_FAILURE() << "accepted " << to_string(args[1]);
    } catch (const dsl_error &e) {
      EXPECT_EQ(e.class_name(), cls) << e.what();
      EXPECT_NE(std::string(e.what()).find(what), std::string::npos) << e.what();
    }
  };
  refuses({std::string("t.i"), std::string("4.5")}, "ValueError", "not an integer");
  refuses({std::string("t.i"), std::string("")}, "ValueError", "not an integer");
  refuses({std::string("t.i"), std::string("3000000000")}, "ValueError", "out of range for int");
  refuses({std::string("t.u"), std::string("-1")}, "ValueError", "out of range");
  refuses({std::string("t.b"), std::string("yes")}, "ValueError", "not a bool");
  refuses({std::string("t.c"), std::string("ab")}, "ValueError", "not one character");
  refuses({std::string("t.new"), std::string("x"), std::string("double")}, "ValueError",
          "not a number");
  refuses({std::string("t.i"), make_list({value_t(int64_t{1})})}, "TypeError", "scalar");
  EXPECT_EQ(root("t.i").value(), "5") << "a refused write writes nothing";
  EXPECT_EQ(root.findDescendant("t.new"), nullptr) << "nor makes the node";
  root("t.i").readOnly(true);
  refuses({std::string("t.i"), std::string("6")}, "PermissionError", "read-only");
  EXPECT_EQ(root("t.i").value(), "5");
  EXPECT_THROW(call("state-set-typed", {std::string("t.i")}), dsl_error);
}

// A typed write that changes only the type is a change: it fires, so replication carries it.
// state-set, which writes text, keeps the rule that an equal text changes nothing.
TEST_F(StateTreeIntrinsicsTest, StateSetTypedChangesTheTypeAloneAsAChange) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("t.n").value(1);
  ASSERT_EQ(root("t.n").valueTypeName(), "int");
  int fired = 0;
  boost::signals2::scoped_connection c(root("t.n").valueChanged.connect([&] { ++fired; }));
  call("state-set", {std::string("t.n"), std::string("1")});
  EXPECT_EQ(root("t.n").valueTypeName(), "int") << "an equal text written as text keeps the type";
  EXPECT_EQ(fired, 0);
  call("state-set-typed", {std::string("t.n"), std::string("1"), std::string("std::string")});
  EXPECT_EQ(root("t.n").valueTypeName(), "std::string");
  EXPECT_EQ(fired, 1);
  call("state-set-typed", {std::string("t.n"), std::string("1"), std::string("int")});
  EXPECT_EQ(root("t.n").valueTypeName(), "int");
  EXPECT_EQ(fired, 2);
  call("state-set-typed", {std::string("t.n"), std::string("1")}); // its own type: no change
  call("state-set-typed", {std::string("t.n"), std::string("1"), std::string("int")});
  EXPECT_EQ(fired, 2);
}

// state-fetch-incr (x++ on @path) is state-incr giving the number the node held before.
TEST_F(StateTreeIntrinsicsTest, FetchIncrGivesTheNumberBefore) {
  cvc::state &root = cvc::state::instance(app_ctx);
  EXPECT_EQ(std::get<int64_t>(call("state-fetch-incr", {std::string("f.n")}).v), 0);
  EXPECT_EQ(root("f.n").value(), "1");
  EXPECT_EQ(
      std::get<int64_t>(call("state-fetch-incr", {std::string("f.n"), value_t(int64_t{4})}).v), 1);
  EXPECT_EQ(std::get<int64_t>(call("state-incr", {std::string("f.n")}).v), 6);
  EXPECT_EQ(std::get<int64_t>(call("state-fetch-incr", {std::string("f.n"), value_t(0.5)}).v), 6)
      << "the number before, as it was";
  EXPECT_EQ(root("f.n").value(), "6.5");
  root("f.s").value(std::string("x"));
  EXPECT_THROW(call("state-fetch-incr", {std::string("f.s")}), dsl_error);
  EXPECT_EQ(root("f.s").value(), "x") << "left as it was";
}

// state-incr, state-swap and state-cas keep a node's type when the new text is that type's stored
// form, and make it text otherwise, as they made every node before.
TEST_F(StateTreeIntrinsicsTest, AtomicUpdatesKeepATypeTheValueFits) {
  cvc::state &root = cvc::state::instance(app_ctx);
  const auto type_of = [&](const char *path) { return root(path).valueTypeName(); };
  root("c.i").value(5);
  call("state-incr", {std::string("c.i")});
  EXPECT_EQ(root("c.i").value(), "6");
  EXPECT_EQ(type_of("c.i"), "int") << "an int counter stays an int";
  call("state-incr", {std::string("c.i"), value_t(int64_t{-10})});
  EXPECT_EQ(type_of("c.i"), "int");
  call("state-incr", {std::string("c.i"), value_t(0.5)});
  EXPECT_EQ(root("c.i").value(), "-3.5");
  EXPECT_EQ(type_of("c.i"), "std::string") << "not an int: text";

  root("c.d").value(0.5);
  call("state-incr", {std::string("c.d")});
  EXPECT_EQ(root("c.d").value(), "1.5");
  EXPECT_EQ(type_of("c.d"), "double");
  call("state-incr", {std::string("c.d"), value_t(0.5)});
  EXPECT_EQ(root("c.d").value(), "2");
  EXPECT_EQ(type_of("c.d"), "double") << "a whole double is still a double";

  root("c.big").value(2147483647);
  call("state-incr", {std::string("c.big")});
  EXPECT_EQ(root("c.big").value(), "2147483648");
  EXPECT_EQ(type_of("c.big"), "std::string") << "past int's range: text";

  root("c.b").value(true);
  call("state-swap", {std::string("c.b"), std::string("0")});
  EXPECT_EQ(type_of("c.b"), "bool");
  call("state-swap", {std::string("c.b"), value_t(true)});
  EXPECT_EQ(root("c.b").value(), "1") << "#t on a bool node stores its 1";
  EXPECT_EQ(type_of("c.b"), "bool");
  call("state-swap", {std::string("c.b"), std::string("true")});
  EXPECT_EQ(type_of("c.b"), "std::string") << "the text true is text: only a bool takes 1";

  root("c.u").value(5u);
  EXPECT_TRUE(std::get<bool>(
      call("state-cas", {std::string("c.u"), std::string("5"), std::string("6")}).v));
  EXPECT_EQ(type_of("c.u"), "unsigned int");
  EXPECT_TRUE(std::get<bool>(
      call("state-cas", {std::string("c.u"), std::string("6"), std::string("-1")}).v));
  EXPECT_EQ(type_of("c.u"), "std::string") << "out of range: text";

  call("state-incr", {std::string("c.new")});
  EXPECT_EQ(type_of("c.new"), "std::string") << "a node never written is made text";
  call("state-swap", {std::string("c.s"), std::string("7")});
  call("state-swap", {std::string("c.s"), std::string("8")});
  EXPECT_EQ(type_of("c.s"), "std::string") << "text stays text";
}

// A bool in state-cas and state-swap takes the form the node's type keeps it in: 1 or 0 on a bool
// node, which stays a bool, and true or false on a text node, as state-set stores it.
TEST_F(StateTreeIntrinsicsTest, AtomicBoolsTakeTheNodesForm) {
  cvc::state &root = cvc::state::instance(app_ctx);
  const auto type_of = [&](const char *path) { return root(path).valueTypeName(); };
  const auto cas = [&](const char *path, value_t expected, value_t desired) {
    return std::get<bool>(
        call("state-cas", {std::string(path), std::move(expected), std::move(desired)}).v);
  };
  root("f.b").value(false);
  ASSERT_EQ(type_of("f.b"), "bool");
  EXPECT_TRUE(cas("f.b", value_t(false), value_t(true))) << "#f matches a bool node's 0";
  EXPECT_EQ(root("f.b").value(), "1");
  EXPECT_EQ(type_of("f.b"), "bool");
  EXPECT_FALSE(cas("f.b", value_t(false), value_t(true))) << "it holds 1 now";
  EXPECT_TRUE(cas("f.b", value_t(true), value_t(false)));
  EXPECT_EQ(root("f.b").value(), "0");
  EXPECT_EQ(type_of("f.b"), "bool");
  EXPECT_EQ(std::get<std::string>(call("state-swap", {std::string("f.b"), value_t(true)}).v), "0");
  EXPECT_EQ(root("f.b").value(), "1");
  EXPECT_EQ(type_of("f.b"), "bool");

  // On a text node a bool is true or false, as state-set stores it.
  root("f.t").value(std::string("false"));
  EXPECT_TRUE(cas("f.t", value_t(false), value_t(true)));
  EXPECT_EQ(root("f.t").value(), "true");
  EXPECT_EQ(type_of("f.t"), "std::string");

  // A node whose type doesn't take a bool becomes text, as for any value its type doesn't take.
  root("f.i").value(3);
  call("state-swap", {std::string("f.i"), value_t(true)});
  EXPECT_EQ(root("f.i").value(), "true");
  EXPECT_EQ(type_of("f.i"), "std::string");
}

TEST(StateInspect, TypedValueText) {
  EXPECT_EQ(typed_value_text("bool", "TRUE"), "1");
  EXPECT_EQ(typed_value_text("bool", "0"), "0");
  EXPECT_EQ(typed_value_text("short", "-32768"), "-32768");
  EXPECT_THROW(typed_value_text("short", "32768"), std::invalid_argument);
  EXPECT_EQ(typed_value_text("unsigned short", "65535"), "65535");
  EXPECT_EQ(typed_value_text("int64", "-9223372036854775808"), "-9223372036854775808");
  EXPECT_EQ(typed_value_text("uint64", "18446744073709551615"), "18446744073709551615");
  EXPECT_THROW(typed_value_text("uint64", "18446744073709551616"), std::invalid_argument);
  EXPECT_THROW(typed_value_text("int", "12abc"), std::invalid_argument);
  EXPECT_THROW(typed_value_text("int", " 12"), std::invalid_argument);
  EXPECT_EQ(typed_value_text("float", "1e3"), "1000");
  EXPECT_EQ(typed_value_text("double", "-0.125"), "-0.125");
  EXPECT_THROW(typed_value_text("double", "1.2.3"), std::invalid_argument);
  EXPECT_EQ(typed_value_text("char", "x"), "x");
  EXPECT_EQ(typed_value_text("std::string", ""), "");
  EXPECT_EQ(typed_value_text("cvc::bounding_box", "0 0 0 1 1 1"), "0 0 0 1 1 1") << "no rule";
  EXPECT_EQ(typed_value_text("", "as is"), "as is");
  // The Itanium codes an unregistered type's typeid gives.
  EXPECT_EQ(typed_value_text("l", "-3"), "-3");
  EXPECT_THROW(typed_value_text("i", "x"), std::invalid_argument);
}

TEST(StateInspect, AtomicValueType) {
  EXPECT_EQ(atomic_value_type("int", "7"), "int");
  EXPECT_EQ(atomic_value_type("int", "-7"), "int");
  EXPECT_EQ(atomic_value_type("int", "7.5"), "std::string");
  EXPECT_EQ(atomic_value_type("int", "3000000000"), "std::string") << "out of range";
  EXPECT_EQ(atomic_value_type("int", "+7"), "std::string") << "not int's stored form";
  EXPECT_EQ(atomic_value_type("double", "2.5"), "double");
  EXPECT_EQ(atomic_value_type("double", "2.50"), "std::string") << "not the shortest form";
  EXPECT_EQ(atomic_value_type("bool", "1"), "bool");
  EXPECT_EQ(atomic_value_type("bool", "true"), "std::string");
  EXPECT_EQ(atomic_value_type("char", "x"), "char");
  EXPECT_EQ(atomic_value_type("char", "xy"), "std::string");
  EXPECT_EQ(atomic_value_type("std::string", "7"), "std::string");
  EXPECT_EQ(atomic_value_type("", "7"), "std::string") << "never written: text";
  EXPECT_EQ(atomic_value_type("cvc::bounding_box", "anything"), "cvc::bounding_box")
      << "a type with no rule keeps its name";
}

// Two apps' inspectors read and write their own trees (no state outside the app).
TEST(StateInspect, EachAppHasItsOwnTree) {
  cvc::app a, b;
  cvc::state::instance(a)("k").value(1);
  cvc::state::instance(b)("k").value(std::string("b"));
  EXPECT_EQ(std::get<std::string>(field_of(state_info(cvc::state::instance(a), "k"), "type").v),
            "int");
  EXPECT_EQ(std::get<std::string>(field_of(state_info(cvc::state::instance(b), "k"), "type").v),
            "std::string");
  EXPECT_EQ(state_set_typed(cvc::state::instance(a), "k", "2"), "2");
  EXPECT_THROW(state_set_typed(cvc::state::instance(a), "k", "two"), std::invalid_argument);
  EXPECT_EQ(state_set_typed(cvc::state::instance(b), "k", "two"), "two");
  EXPECT_EQ(cvc::state::instance(a)("k").value(), "2");
  EXPECT_TRUE(state_info(cvc::state::instance(b), "only.a").is_nil());
}

// --- §7.8.3 read-through: a transparent link node is a "named hole" a read sees through -----

TEST_F(StateTreeIntrinsicsTest, TransparentLinkReadsThroughValueAndChildren) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("tgt").value(std::string("through"));
  root("tgt.a").value(std::string("1"));
  root("tgt.b").value(std::string("2"));
  root("hole").linkTo("tgt", cvc::state::link_mode::transparent);
  // state-get follows the transparent link to the TARGET's value.
  EXPECT_EQ(std::get<std::string>(call("state-get", {std::string("hole")}).v), "through");
  // state-children lists the TARGET's children, not the (childless) link node's own.
  auto ch = call("state-children", {std::string("hole")});
  auto *lst = std::get_if<list_ptr>(&ch.v);
  ASSERT_NE(lst, nullptr);
  ASSERT_NE(*lst, nullptr);
  EXPECT_EQ((*lst)->size(), 2u);
}

TEST_F(StateTreeIntrinsicsTest, OpaqueLinkReadsItsOwnValue) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("tgt_op").value(std::string("through"));
  root("hole_op").value(std::string("own")).linkTo("tgt_op", cvc::state::link_mode::opaque);
  // Opaque link -> the node's OWN value, not the target's (only transparent reads through).
  EXPECT_EQ(std::get<std::string>(call("state-get", {std::string("hole_op")}).v), "own");
}

TEST_F(StateTreeIntrinsicsTest, BrokenTransparentLinkFallsBackToOwnValue) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("hole_broken")
      .value(std::string("fallback"))
      .linkTo("no.such.target", cvc::state::link_mode::transparent);
  EXPECT_EQ(std::get<std::string>(call("state-get", {std::string("hole_broken")}).v), "fallback");
}

TEST_F(StateTreeIntrinsicsTest, TransparentLinkReadsThroughData) {
  cvc::state &root = cvc::state::instance(app_ctx);
  call("state-data-set", {std::string("dtgt"), value_t(std::string("dv"))});
  root("dhole").linkTo("dtgt", cvc::state::link_mode::transparent);
  auto d = call("state-data-get", {std::string("dhole")});
  ASSERT_TRUE(std::holds_alternative<std::string>(d.v));
  EXPECT_EQ(std::get<std::string>(d.v), "dv");
}

// A volume or a mesh on a node is a value of the language (volumes and meshes as values, V0):
// type-of names its kind, print and str give its size, and it is named as the verbs that make one
// name it. Any other host value is a data object, as before.
TEST_F(StateTreeIntrinsicsTest, AVolumeOrAMeshIsAValue) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("v").data(boost::any(
      std::make_shared<const cvc::volume>(app_ctx, cvc::dimension(4, 3, 2), cvc::Float)));
  auto mesh = std::make_shared<cvc::geometry>(app_ctx);
  mesh->points() = {{{0, 0, 0}}, {{1, 0, 0}}, {{0, 1, 0}}, {{0, 0, 1}}};
  mesh->tris().push_back({{0, 1, 2}});
  mesh->tris().push_back({{0, 1, 3}});
  mesh->lines().push_back({{0, 3}});
  root("m").data(boost::any(mesh));
  root("o").data(boost::any(std::make_shared<const std::vector<int>>(3, 1)));
  root("n").data(boost::any(std::shared_ptr<const cvc::volume>()));

  const value_t v = call("state-data-get", {std::string("v")});
  ASSERT_TRUE(std::holds_alternative<data_object_ptr>(v.v));
  EXPECT_EQ(v.type_name(), "volume");
  EXPECT_EQ(to_string(v), "#<volume 4x3x2 float>");
  EXPECT_EQ(std::get<data_object_ptr>(v.v)->type_name, "cvc::volume");
  EXPECT_EQ(kind_of(*std::get<data_object_ptr>(v.v)), data_kind::volume);
  // Shared with the node, not copied.
  EXPECT_EQ(
      boost::any_cast<std::shared_ptr<const cvc::volume>>(std::get<data_object_ptr>(v.v)->payload),
      boost::any_cast<std::shared_ptr<const cvc::volume>>(root("v").data()));

  const value_t m = call("state-data-get", {std::string("m")});
  EXPECT_EQ(m.type_name(), "mesh");
  EXPECT_EQ(to_string(m), "#<mesh 4 points 1 line 2 tris>");
  EXPECT_EQ(std::get<data_object_ptr>(m.v)->type_name, "cvc::geometry");
  auto empty = std::make_shared<data_object>();
  empty->payload = std::shared_ptr<const cvc::geometry>(std::make_shared<cvc::geometry>());
  EXPECT_EQ(to_string(value_t(empty)), "#<mesh 0 points>");

  // In a list, as print shows it; the strict printer (ari fmt, state-set) names the kind it
  // refuses.
  EXPECT_EQ(to_string(make_list({v, m})), "(#<volume 4x3x2 float> #<mesh 4 points 1 line 2 tris>)");
  try {
    (void)print_source(v);
    ADD_FAILURE() << "a volume was written as text";
  } catch (const std::invalid_argument &e) {
    EXPECT_EQ(std::string(e.what()), "a volume can't be written as text");
  }
  try {
    (void)print_source(m);
    ADD_FAILURE() << "a mesh was written as text";
  } catch (const std::invalid_argument &e) {
    EXPECT_EQ(std::string(e.what()), "a mesh can't be written as text");
  }

  // Any other host value, and a null volume pointer, are data objects as before.
  for (const char *path : {"o", "n"}) {
    const value_t o = call("state-data-get", {std::string(path)});
    ASSERT_TRUE(std::holds_alternative<data_object_ptr>(o.v)) << path;
    EXPECT_EQ(o.type_name(), "data_object") << path;
    EXPECT_EQ(to_string(o).rfind("<data_object:", 0), 0u) << to_string(o);
  }
}

// A hole on an interior node (an Ariadne `link:` on a subtree): a program chrooted to "mod" reads
// the target's descendants through it, writes them through a writable one, and keeps its writes
// local under a read-only one. Nothing outside the target's subtree becomes reachable.
TEST_F(StateTreeIntrinsicsTest, AHoleExposesTheTargetsDescendantsToReads) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("parent.res.packages.0.name").value(std::string("zstd"));
  root("parent.res.packages.1.name").value(std::string("lz4"));
  root("parent.secret").value(std::string("no"));
  root("mod.tree").linkTo("parent.res", cvc::state::link_mode::transparent);
  ictx.root = &root("mod");
  call("state-data-set", {std::string("tree.meta"), value_t(int64_t(3))}); // read-only: local
  root("parent.res.meta").data(boost::any(value_t(int64_t(4))));
  EXPECT_EQ(std::get<std::string>(call("state-get", {std::string("tree.packages.0.name")}).v),
            "zstd");
  auto ch = call("state-children", {std::string("tree.packages")});
  auto *lst = std::get_if<list_ptr>(&ch.v);
  ASSERT_NE(lst, nullptr);
  ASSERT_NE(*lst, nullptr);
  // The target's whole subtree by full name (state::children): packages.0, .0.name, .1, .1.name.
  ASSERT_EQ((*lst)->size(), 4u);
  EXPECT_EQ(std::get<std::string>((*lst)->at(3).v), "parent.res.packages.1.name");
  EXPECT_TRUE(std::get<bool>(call("state-exists", {std::string("tree.packages.1.name")}).v));
  EXPECT_FALSE(std::get<bool>(call("state-exists", {std::string("tree.packages.2")}).v));
  auto d = call("state-data-get", {std::string("tree.meta")});
  ASSERT_TRUE(std::holds_alternative<int64_t>(d.v));
  EXPECT_EQ(std::get<int64_t>(d.v), 4); // the target's, not the local write
  auto j = call("state-json", {std::string("tree.packages.1")});
  ASSERT_TRUE(std::holds_alternative<std::string>(j.v));
  EXPECT_NE(std::get<std::string>(j.v).find("lz4"), std::string::npos);
  // Default-deny: the parent outside the hole's target is still out of reach.
  EXPECT_TRUE(call("state-get", {std::string("parent.secret")}).is_nil());
  EXPECT_TRUE(call("state-get", {std::string("tree.secret")}).is_nil());
}

TEST_F(StateTreeIntrinsicsTest, AWritableHoleTakesDescendantWritesOnTheTarget) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("parent.res.a").value(std::string("1"));
  root("mod.tree").linkTo("parent.res", cvc::state::link_mode::transparent).setLinkWritable(true);
  ictx.root = &root("mod");
  call("state-set", {std::string("tree.a"), std::string("2")});
  call("state-set", {std::string("tree.new.leaf"), std::string("x")});
  call("state-data-set", {std::string("tree.d"), value_t(std::string("dv"))});
  call("state-incr", {std::string("tree.n")});
  EXPECT_TRUE(std::get<bool>(
      call("state-cas", {std::string("tree.a"), std::string("2"), std::string("3")}).v));
  EXPECT_EQ(root("parent.res.a").value(), "3");
  EXPECT_EQ(root("parent.res.new.leaf").value(), "x");
  EXPECT_EQ(root("parent.res.n").value(), "1");
  EXPECT_FALSE(root("parent.res.d").data().empty());
  EXPECT_TRUE(root("mod.tree").children().empty()); // nothing landed on the hole
}

TEST_F(StateTreeIntrinsicsTest, AReadOnlyHoleKeepsDescendantWritesLocal) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("parent.res.a").value(std::string("1"));
  root("mod.tree").linkTo("parent.res", cvc::state::link_mode::transparent); // read-only
  ictx.root = &root("mod");
  call("state-set", {std::string("tree.a"), std::string("2")});
  call("state-set", {std::string("tree.new"), std::string("x")});
  call("state-data-set", {std::string("tree.d"), value_t(std::string("dv"))});
  call("state-from-json", {std::string("tree.j"), std::string("{\"k\": \"v\"}")});
  EXPECT_EQ(root("parent.res.a").value(), "1");
  EXPECT_EQ(root.findDescendant("parent.res.new"), nullptr);
  EXPECT_EQ(root.findDescendant("parent.res.d"), nullptr);
  EXPECT_EQ(root.findDescendant("parent.res.j"), nullptr);
  EXPECT_EQ(root.findDescendant("mod.tree.a")->value(), "2"); // the hole's own child
  // A read still sees the target.
  EXPECT_EQ(std::get<std::string>(call("state-get", {std::string("tree.a")}).v), "1");
  // The atomics refuse: their write would not land on the node a read sees.
  EXPECT_ANY_THROW(call("state-incr", {std::string("tree.n")}));
  EXPECT_ANY_THROW(call("state-cas", {std::string("tree.a"), std::string("1"), std::string("5")}));
  EXPECT_ANY_THROW(call("state-swap", {std::string("tree.a"), std::string("5")}));
  EXPECT_EQ(root("parent.res.a").value(), "1");
  EXPECT_EQ(root.findDescendant("parent.res.n"), nullptr);
}

TEST_F(StateTreeIntrinsicsTest, StateDelete) {
  call("state-set", {std::string("del.target"), std::string("bye")});
  EXPECT_TRUE(std::get<bool>(call("state-exists", {std::string("del.target")}).v));
  call("state-delete", {std::string("del.target")});
  EXPECT_FALSE(std::get<bool>(call("state-exists", {std::string("del.target")}).v));
}

TEST_F(StateTreeIntrinsicsTest, StateDeleteNonexistent) {
  // Should not throw
  EXPECT_NO_THROW(call("state-delete", {std::string("nothing.here")}));
}

TEST_F(StateTreeIntrinsicsTest, StateDataRoundTripsTheValue) {
  // A DSL value set via state-data-set comes back from state-data-get transparently (the
  // original value_t, NOT an opaque data_object handle) — so structured data round-trips.
  call("state-data-set", {std::string("data.node"), std::string("data-val")});
  auto s = call("state-data-get", {std::string("data.node")});
  ASSERT_TRUE(std::holds_alternative<std::string>(s.v));
  EXPECT_EQ(std::get<std::string>(s.v), "data-val");

  // a structured value (a list) round-trips intact
  auto lst = make_list({value_t{int64_t{1}}, value_t{int64_t{2}}, value_t{int64_t{3}}});
  call("state-data-set", {std::string("data.list"), lst});
  auto got = call("state-data-get", {std::string("data.list")});
  auto *gl = std::get_if<list_ptr>(&got.v);
  ASSERT_NE(gl, nullptr);
  EXPECT_EQ((*gl)->size(), 3u);
}

TEST_F(StateTreeIntrinsicsTest, StateDataSetRejectsCallables) {
  // Storing a callable is a lifetime hazard (it captures a context/env that may not outlive
  // the node) and an invocation channel that bypasses env allowlists — refuse it.
  auto *fn = env->lookup("state-get"); // a native_fn value_t
  ASSERT_NE(fn, nullptr);
  EXPECT_THROW(call("state-data-set", {std::string("bad"), *fn}), std::runtime_error);
}

TEST_F(StateTreeIntrinsicsTest, StateDataGetReturnsPrivateCopy) {
  // The fetched structure must NOT alias the node's stored storage: mutating it must not
  // change what a later state-data-get returns (else a "read" could mutate persistent state).
  call("state-data-set",
       {std::string("dc"), make_list({value_t{int64_t{1}}, value_t{int64_t{2}}})});
  auto got = call("state-data-get", {std::string("dc")});
  auto *gl = std::get_if<list_ptr>(&got.v);
  ASSERT_NE(gl, nullptr);
  (*gl)->push_back(value_t{int64_t{99}}); // mutate the returned handle
  auto again = call("state-data-get", {std::string("dc")});
  auto *gl2 = std::get_if<list_ptr>(&again.v);
  ASSERT_NE(gl2, nullptr);
  EXPECT_EQ((*gl2)->size(), 2u); // stored data is untouched -> the get returned a private copy
}

TEST_F(StateTreeIntrinsicsTest, StateDataGetOfSharedDagIsBoundedAndPreservesSharing) {
  // A physically-tiny shared DAG (40 doublings = 2^40 logical) round-trips via a MEMOIZED
  // deep copy: bounded (no exponential unfold), and the returned copy preserves the DAG's
  // sharing (both children are the SAME copied node) while aliasing none of the stored value.
  value_t d{int64_t{0}};
  for (int i = 0; i < 40; ++i)
    d = make_list({d, d});
  call("state-data-set", {std::string("dag"), d});
  value_t got = call("state-data-get", {std::string("dag")}); // must not hang/OOM
  auto *gl = std::get_if<list_ptr>(&got.v);
  ASSERT_NE(gl, nullptr);
  ASSERT_EQ((*gl)->size(), 2u);
  auto *c0 = std::get_if<list_ptr>(&(**gl)[0].v);
  auto *c1 = std::get_if<list_ptr>(&(**gl)[1].v);
  ASSERT_NE(c0, nullptr);
  ASSERT_NE(c1, nullptr);
  EXPECT_EQ(c0->get(), c1->get()); // sharing preserved -> the copy is a DAG, not a 2^40 tree
}

TEST_F(StateTreeIntrinsicsTest, StateDataGetOfDeepValueCopies) {
  // The deep copy keeps its work on the heap, so depth has no cap: a value 100000 levels deep
  // copies on a 256 KiB stack, into a private copy equal to the original.
  value_t d{int64_t{0}};
  for (int i = 0; i < 100000; ++i)
    d = make_list({d});
  call("state-data-set", {std::string("deep"), d});
  value_t got;
  std::string error;
  boost::thread::attributes small_stack;
  small_stack.set_stack_size(256 * 1024);
  boost::thread t(small_stack, [&] {
    try {
      got = call("state-data-get", {std::string("deep")});
    } catch (const std::exception &e) {
      error = e.what();
    }
  });
  t.join();
  EXPECT_EQ(error, "");
  ASSERT_TRUE(std::holds_alternative<list_ptr>(got.v));
  EXPECT_NE(std::get<list_ptr>(got.v).get(), std::get<list_ptr>(d.v).get());
  EXPECT_TRUE(values_equal(got, d));
}

TEST_F(StateTreeIntrinsicsTest, StateSetCoercesScalarsToString) {
  // state-set stores string-typed scalars; non-string values are coerced to their natural
  // lexical form rather than throwing — (state-set "n" 10) stores "10".
  call("state-set", {std::string("c.int"), value_t{int64_t{10}}});
  EXPECT_EQ(std::get<std::string>(call("state-get", {std::string("c.int")}).v), "10");
  call("state-set", {std::string("c.dbl"), value_t{1.5}});
  EXPECT_EQ(std::get<std::string>(call("state-get", {std::string("c.dbl")}).v), "1.5");
  call("state-set", {std::string("c.bool"), value_t{true}});
  EXPECT_EQ(std::get<std::string>(call("state-get", {std::string("c.bool")}).v), "true");
  // a string is stored raw — NOT to_string's quoted form
  call("state-set", {std::string("c.str"), std::string("hi")});
  EXPECT_EQ(std::get<std::string>(call("state-get", {std::string("c.str")}).v), "hi");
}

TEST_F(StateTreeIntrinsicsTest, StateSetStoresAFloatInItsShortestRoundTripForm) {
  // A float stores the shortest text that reads back as it, as state-incr's sums do, not six
  // significant digits: a balance of 1234567.5 is "1234567.5", not "1.23457e+06".
  const auto stored = [&](const char *name, double d) {
    call(name, {std::string("f"), value_t{d}});
    return std::get<std::string>(call("state-get", {std::string("f")}).v);
  };
  EXPECT_EQ(stored("state-set", 1234567.5), "1234567.5");
  EXPECT_EQ(stored("state-set", 0.1), "0.1");
  EXPECT_EQ(stored("state-set", 1e21), "1e+21");
  EXPECT_EQ(stored("state-set", -2.5), "-2.5");
  // Of the fixed and scientific texts the shorter is written, so 100000.0 is "1e+05" (six
  // digits wrote "100000"), as state-incr writes it.
  EXPECT_EQ(stored("state-set", 1e5), "1e+05");
  // 0.1 + 0.2 is not 0.3: six digits stored "0.3", which reads back as a different number.
  EXPECT_EQ(stored("state-set", 0.1 + 0.2), "0.30000000000000004");
  for (const double d : {0.1 + 0.2, 1.0 / 3, 6.02214076e23, 5e-324, 123456789.123})
    EXPECT_EQ(std::strtod(stored("state-set", d).c_str(), nullptr), d) << d;
  // state-swap and state-cas store a float as state-set does.
  EXPECT_EQ(stored("state-swap", 1234567.5), "1234567.5");
  // str prints a float as state-set stores it, so (state-set k (str d)) stores the same text.
  for (const double d : {1234567.5, 0.1 + 0.2, 2.0, 1e5, 1e21})
    EXPECT_EQ(std::get<std::string>(call("str", {value_t{d}}).v), stored("state-set", d)) << d;
}

TEST_F(StateTreeIntrinsicsTest, StateDataGetNonexistent) {
  auto result = call("state-data-get", {std::string("no.data")});
  EXPECT_TRUE(result.is_nil());
}

TEST_F(StateTreeIntrinsicsTest, StateDataGetReadsRawStringBlobAsBytes) {
  // A RAW std::string parked on the data channel — what the ?data URI channel (uri_state.cpp) and
  // the §13.9 HTTP cache write — reads back as the DSL `bytes` type, NOT an opaque data_object.
  // This is the coherence the cache depends on: a byte blob is the same on both sides.
  cvc::state &root = cvc::state::instance(app_ctx);
  root("blob").data(boost::any(std::string("raw-octets")));
  auto got = call("state-data-get", {std::string("blob")});
  ASSERT_TRUE(std::holds_alternative<bytes_value>(got.v));
  EXPECT_EQ(std::get<bytes_value>(got.v).data, "raw-octets");
}

TEST_F(StateTreeIntrinsicsTest, StateDataSetBytesStoredAsRawStringForDataChannel) {
  // A `bytes` value set from the DSL is stored as a RAW std::string on the data channel (the ?data
  // / cache representation), so it round-trips as `bytes` AND is byte-serializable via
  // state://…?data.
  const std::string octets("A\0B\0C", 5); // embedded NULs prove byte transparency
  call("state-data-set", {std::string("b"), make_bytes(octets)});

  auto got = call("state-data-get", {std::string("b")}); // round-trips as bytes, byte-exact
  ASSERT_TRUE(std::holds_alternative<bytes_value>(got.v));
  EXPECT_EQ(std::get<bytes_value>(got.v).data, octets);

  // the on-node payload is a raw std::string — exactly what uri_state.cpp's ?data any_cast reads
  cvc::state *n = cvc::state::instance(app_ctx).findDescendant("b");
  ASSERT_NE(n, nullptr);
  const boost::any d = n->data();
  const std::string *raw = boost::any_cast<std::string>(&d);
  ASSERT_NE(raw, nullptr) << "a bytes value must land as a raw std::string for ?data compatibility";
  EXPECT_EQ(*raw, octets);
}

TEST_F(StateTreeIntrinsicsTest, StateDataStringAndBytesTracksAreDistinct) {
  // The text `string` track and the `bytes` track stay distinct through state-data-set/get: a text
  // string comes back a string (stored as a value_t), a bytes value comes back bytes.
  call("state-data-set", {std::string("t"), value_t(std::string("text"))});
  auto t = call("state-data-get", {std::string("t")});
  ASSERT_TRUE(std::holds_alternative<std::string>(t.v)); // string track (unchanged)
  EXPECT_EQ(std::get<std::string>(t.v), "text");

  call("state-data-set", {std::string("y"), make_bytes(std::string("bin"))});
  auto y = call("state-data-get", {std::string("y")});
  ASSERT_TRUE(std::holds_alternative<bytes_value>(y.v)); // bytes track
  EXPECT_EQ(std::get<bytes_value>(y.v).data, "bin");
}

TEST_F(StateTreeIntrinsicsTest, StateGetWrongArgCount) {
  EXPECT_THROW(call("state-get", {}), std::runtime_error);
  EXPECT_THROW(call("state-get", {std::string("a"), std::string("b")}), std::runtime_error);
}

TEST_F(StateTreeIntrinsicsTest, StateSetWrongArgCount) {
  EXPECT_THROW(call("state-set", {std::string("a")}), std::runtime_error);
}

// --- state-set-tree: a value of dicts, lists and scalars as a subtree --------------------------

TEST_F(StateTreeIntrinsicsTest, StateSetTreeWritesDictsListsAndScalars) {
  cvc::state &root = cvc::state::instance(app_ctx);
  call("state-set-tree",
       {std::string("t"),
        make_dict({{"s", value_t(std::string("text"))},
                   {"i", value_t(int64_t{-3})},
                   {"f", value_t(0.1 + 0.2)},
                   {"big", value_t(1234567.5)},
                   {"yes", value_t(true)},
                   {"no", value_t(false)},
                   {"none", nil_value()},
                   {"items", make_list({make_dict({{"text", value_t(std::string("a"))}}),
                                        make_dict({{"text", value_t(std::string("b"))}})})},
                   {"empty", make_list()}})});
  EXPECT_EQ(root("t.s").value(), "text");
  EXPECT_EQ(root("t.i").value(), "-3");
  EXPECT_EQ(root("t.f").value(), "0.30000000000000004"); // every digit, as state-set writes it
  EXPECT_EQ(root("t.big").value(), "1234567.5");
  EXPECT_EQ(root("t.yes").value(), "true");
  EXPECT_EQ(root("t.no").value(), "false");
  ASSERT_NE(root.findDescendant("t.none"), nullptr); // nil: the node, empty
  EXPECT_EQ(root("t.none").value(), "");
  EXPECT_EQ(root("t").value(), "");        // a dict's node
  EXPECT_EQ(root("t.items").value(), "2"); // a list's node holds its length, for repeat:
  EXPECT_EQ(root("t.items.0.text").value(), "a");
  EXPECT_EQ(root("t.items.1.text").value(), "b");
  EXPECT_EQ(root("t.empty").value(), "0");
  EXPECT_EQ(root("t.items").childNames(), (std::vector<std::string>{"0", "1"}));
}

TEST_F(StateTreeIntrinsicsTest, StateSetTreeReplacesTheSubtree) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("t").value(std::string("old text"));
  root("t.stale.deep").value(std::string("x"));
  const auto items = [](int n) {
    std::vector<value_t> v;
    for (int i = 0; i < n; ++i)
      v.push_back(make_dict({{"id", value_t(int64_t{i})}, {"extra", value_t(true)}}));
    return make_list(std::move(v));
  };
  call("state-set-tree",
       {std::string("t"), make_dict({{"items", items(12)}, {"error", nil_value()}})});
  EXPECT_EQ(root.findDescendant("t.stale"), nullptr);
  EXPECT_EQ(root("t").value(), "");
  EXPECT_EQ(root("t.items.11.id").value(), "11");
  // Fewer items, a key gone, an element that lost a key: only what the value has is left.
  call("state-set-tree",
       {std::string("t"), make_dict({{"items", make_list({make_dict({{"id", value_t(int64_t{7})}}),
                                                          value_t(std::string("plain"))})}})});
  EXPECT_EQ(root("t.items").value(), "2");
  EXPECT_EQ(root("t.items").childNames(), (std::vector<std::string>{"0", "1"}));
  EXPECT_EQ(root("t.items.0.id").value(), "7");
  EXPECT_EQ(root.findDescendant("t.items.0.extra"), nullptr);
  EXPECT_EQ(root("t.items.1").value(), "plain");
  EXPECT_EQ(root("t.items.1").numChildren(), 0u); // a scalar where a dict was
  EXPECT_EQ(root.findDescendant("t.error"), nullptr);
  // A scalar replaces the whole subtree; a list replaces a dict's keys.
  call("state-set-tree", {std::string("t"), value_t(int64_t{5})});
  EXPECT_EQ(root("t").value(), "5");
  EXPECT_EQ(root("t").numChildren(), 0u);
  call("state-set-tree",
       {std::string("t"), make_dict({{"10", value_t(true)}, {"x", nil_value()}})});
  call("state-set-tree", {std::string("t"), make_list({nil_value(), nil_value()})});
  EXPECT_EQ(root("t").childNames(), (std::vector<std::string>{"0", "1"})); // "10" isn't below 2
}

TEST_F(StateTreeIntrinsicsTest, StateSetTreeLeavesUnchangedNodesUnwritten) {
  cvc::state &root = cvc::state::instance(app_ctx);
  const value_t v = make_dict({{"a", value_t(std::string("same"))}, {"b", value_t(int64_t{1})}});
  call("state-set-tree", {std::string("t"), v});
  int a_writes = 0, b_writes = 0;
  auto ca = root("t.a").valueChanged.connect([&] { ++a_writes; });
  auto cb = root("t.b").valueChanged.connect([&] { ++b_writes; });
  call("state-set-tree", {std::string("t"), make_dict({{"a", value_t(std::string("same"))},
                                                       {"b", value_t(int64_t{2})}})});
  EXPECT_EQ(a_writes, 0);
  EXPECT_EQ(b_writes, 1);
  ca.disconnect();
  cb.disconnect();
}

TEST_F(StateTreeIntrinsicsTest, StateSetTreeChecksTheValueBeforeWritingAnything) {
  cvc::state &root = cvc::state::instance(app_ctx);
  const auto refuses = [&](const value_t &v, const std::string &cls, const std::string &what) {
    try {
      call("state-set-tree", {std::string("t"), v});
      ADD_FAILURE() << "accepted " << to_string(v);
    } catch (const dsl_error &e) {
      EXPECT_EQ(e.class_name(), cls) << e.what();
      EXPECT_NE(std::string(e.what()).find(what), std::string::npos) << e.what();
    }
    EXPECT_EQ(root.findDescendant("t"), nullptr) << "wrote part of " << to_string(v);
  };
  // The bad part comes last, after values that would have been written.
  const value_t good = make_dict({{"ok", value_t(int64_t{1})}});
  for (const char *key : {"", "a.b", " a", "a ", "  "})
    refuses(make_list({good, make_dict({{key, nil_value()}})}), "ValueError", "can't name a node");
  refuses(make_list({good, *env->lookup("+")}), "TypeError", "has no place in the state tree");
  refuses(make_list({good, make_bytes("x")}), "TypeError", "a bytes");
  value_t self = make_list({good});
  std::get<list_ptr>(self.v)->push_back(self);
  refuses(self, "ValueError", "a list that contains itself");
  std::get<list_ptr>(self.v)->pop_back();
  value_t deep = make_list();
  for (std::size_t i = 0; i < kJsonMaxDepth; ++i)
    deep = make_list({deep});
  refuses(make_list({good, deep}), "ValueError", "nested deeper than 512");
  // The path must name a node below the root.
  root("keep").value(std::string("me"));
  for (const char *path : {"", ".", " . "})
    EXPECT_THROW(call("state-set-tree", {std::string(path), make_dict()}), dsl_error) << path;
  EXPECT_EQ(root("keep").value(), "me");
  // A value held twice is written twice.
  call("state-set-tree", {std::string("t"), make_list({good, good})});
  EXPECT_EQ(root("t.1.ok").value(), "1");
}

TEST_F(StateTreeIntrinsicsTest, StateSetTreeWritesThroughAWritableLink) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("target"); // a link resolves to a node that exists
  root("hole").linkTo("target", cvc::state::link_mode::transparent);
  root("hole").setLinkWritable(true);
  call("state-set-tree", {std::string("hole"), make_dict({{"k", value_t(std::string("v"))}})});
  EXPECT_EQ(root("target.k").value(), "v");
}

// Under a writable hole too, as state-set writes there: every hop follows the link, so the
// subtree is the target's and replaces what it held.
TEST_F(StateTreeIntrinsicsTest, StateSetTreeUnderAWritableLinkWritesTheTarget) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("target.jobs.old").value(std::string("stale"));
  root("hole").linkTo("target", cvc::state::link_mode::transparent);
  root("hole").setLinkWritable(true);
  call("state-set-tree", {std::string("hole.jobs"), make_dict({{"a", value_t(int64_t{1})}})});
  EXPECT_EQ(root("target.jobs.a").value(), "1");
  EXPECT_EQ(root.findDescendant("target.jobs.old"), nullptr) << "the subtree is replaced";
  EXPECT_EQ(root.findDescendant("hole.jobs"), nullptr) << "nothing on the link node's own";
}

// Under a read-only hole the write stays on the link node's own children, as state-set's does,
// and the target is never touched.
TEST_F(StateTreeIntrinsicsTest, StateSetTreeUnderAReadOnlyLinkStaysLocal) {
  cvc::state &root = cvc::state::instance(app_ctx);
  root("target.jobs.old").value(std::string("kept"));
  root("hole").linkTo("target", cvc::state::link_mode::transparent); // read-only
  call("state-set-tree", {std::string("hole.jobs"), make_dict({{"a", value_t(int64_t{1})}})});
  EXPECT_EQ(root("target.jobs.old").value(), "kept");
  EXPECT_EQ(root.findDescendant("target.jobs.a"), nullptr);
  ASSERT_NE(root.findDescendant("hole.jobs.a"), nullptr);
  EXPECT_EQ(root.findDescendant("hole.jobs.a")->value(), "1");
}

// ===========================================================================
// SchedulerIntrinsicsTest
// ===========================================================================

class SchedulerIntrinsicsTest : public ::testing::Test {
protected:
  cvc::app app_ctx;
  scheduler sched;
  memory_tracker tracker;
  process_ptr proc = make_process();
  intrinsics_context ictx;
  environment_ptr env;

  void SetUp() override {
    proc->pid = 1;
    proc->status = process_status::running;

    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app_ctx);
    ictx.tracker = &tracker;
    ictx.proc = proc;
    ictx.pid = 1;
    ictx.uid = "admin";
    ictx.cluster_id = "c1";
    ictx.node_id = "n1";

    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
  }

  value_t call(const std::string &name, std::vector<value_t> args = {}) {
    auto *fn_val = env->lookup(name);
    EXPECT_NE(fn_val, nullptr) << "Function not found: " << name;
    auto *fn = std::get_if<native_fn>(&fn_val->v);
    EXPECT_NE(fn, nullptr) << "Not a function: " << name;
    return (*fn)(std::span<const value_t>(args.data(), args.size()));
  }
};

TEST_F(SchedulerIntrinsicsTest, SelfPid) {
  auto result = call("self-pid");
  EXPECT_EQ(std::get<int64_t>(result.v), 1);
}

TEST_F(SchedulerIntrinsicsTest, SelfUid) {
  auto result = call("self-uid");
  EXPECT_EQ(std::get<std::string>(result.v), "admin");
}

TEST_F(SchedulerIntrinsicsTest, ClusterId) {
  auto result = call("cluster-id");
  EXPECT_EQ(std::get<std::string>(result.v), "c1");
}

TEST_F(SchedulerIntrinsicsTest, NodeId) {
  auto result = call("node-id");
  EXPECT_EQ(std::get<std::string>(result.v), "n1");
}

TEST_F(SchedulerIntrinsicsTest, SpawnReturnsValidPid) {
  auto result = call("spawn", {std::string("(+ 1 2)")});
  auto pid = std::get<int64_t>(result.v);
  EXPECT_GT(pid, 0);
}

TEST_F(SchedulerIntrinsicsTest, SpawnWithName) {
  auto result = call("spawn", {std::string("(+ 1 2)"), std::string("adder")});
  auto pid = std::get<int64_t>(result.v);
  auto info = sched.get_process_info(static_cast<int>(pid));
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->name, "adder");
}

TEST_F(SchedulerIntrinsicsTest, KillProcess) {
  auto pid_val = call("spawn", {std::string("(+ 1 2)")});
  auto pid = std::get<int64_t>(pid_val.v);
  auto result = call("kill", {pid});
  EXPECT_TRUE(std::get<bool>(result.v));
}

TEST_F(SchedulerIntrinsicsTest, KillNonexistent) {
  auto result = call("kill", {int64_t(9999)});
  EXPECT_FALSE(std::get<bool>(result.v));
}

TEST_F(SchedulerIntrinsicsTest, PauseAndResume) {
  auto pid_val = call("spawn", {std::string("(+ 1 2)")});
  auto pid = std::get<int64_t>(pid_val.v);
  auto pause_result = call("pause", {pid});
  EXPECT_TRUE(std::get<bool>(pause_result.v));
  auto resume_result = call("resume", {pid});
  EXPECT_TRUE(std::get<bool>(resume_result.v));
}

TEST_F(SchedulerIntrinsicsTest, SleepPutsProcessToWaiting) {
  // Spawn a process in the actual scheduler so sleep can find it.
  auto pid_val = call("spawn", {std::string("(begin 1 2 3 4 5)")});
  auto pid = std::get<int64_t>(pid_val.v);
  // Step once to get the process started.
  sched.step();
  // Override ictx.pid so sleep() targets the spawned process.
  ictx.pid = static_cast<int>(pid);
  auto result = call("sleep", {0.01}); // 10ms
  EXPECT_TRUE(std::get<bool>(result.v));
  auto info = sched.get_process_info(static_cast<int>(pid));
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->status, process_status::waiting);
}

TEST_F(SchedulerIntrinsicsTest, PsList) {
  call("spawn", {std::string("(+ 1 2)")});
  auto result = call("ps");
  auto *lst = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(lst, nullptr);
  EXPECT_GE((*lst)->size(), 1u);
}

TEST_F(SchedulerIntrinsicsTest, InspectProcess) {
  auto pid_val = call("spawn", {std::string("(+ 1 2)"), std::string("inspectable")});
  auto pid = std::get<int64_t>(pid_val.v);
  auto result = call("inspect", {pid});
  auto *d = std::get_if<dict_ptr>(&result.v);
  ASSERT_NE(d, nullptr);
  // Verify has expected keys
  bool found_pid = false, found_name = false;
  for (auto &[k, v] : **d) {
    if (k == "pid") {
      EXPECT_EQ(std::get<int64_t>(v.v), pid);
      found_pid = true;
    }
    if (k == "name") {
      EXPECT_EQ(std::get<std::string>(v.v), "inspectable");
      found_name = true;
    }
  }
  EXPECT_TRUE(found_pid);
  EXPECT_TRUE(found_name);
}

TEST_F(SchedulerIntrinsicsTest, InspectNonexistent) {
  auto result = call("inspect", {int64_t(9999)});
  EXPECT_TRUE(result.is_nil());
}

// SDK-9: ps and inspect give each process's owner tag, which a spawned child keeps; an unowned
// process's is "".
TEST_F(SchedulerIntrinsicsTest, PsAndInspectGiveTheOwner) {
  const auto field = [](const value_t &d, const std::string &key) -> value_t {
    for (const auto &[k, v] : *std::get<dict_ptr>(d.v))
      if (k == key)
        return v;
    return nil_value();
  };
  const int64_t plain = std::get<int64_t>(call("spawn", {std::string("(+ 1 2)")}).v);
  EXPECT_EQ(std::get<std::string>(field(call("inspect", {plain}), "owner").v), "");
  proc->owner = "ari#7:ui.doc"; // this caller's owner, which its children keep
  const int64_t owned =
      std::get<int64_t>(call("spawn", {std::string("(+ 1 2)"), std::string("kid")}).v);
  EXPECT_EQ(std::get<std::string>(field(call("inspect", {owned}), "owner").v), "ari#7:ui.doc");
  // An owned caller lists only its owner's processes (S2-Q8), each with its owner.
  const value_t rows = call("ps");
  ASSERT_EQ(std::get<list_ptr>(rows.v)->size(), 1u) << to_string(rows);
  const value_t row = (*std::get<list_ptr>(rows.v))[0];
  EXPECT_EQ(std::get<int64_t>(field(row, "pid").v), owned);
  EXPECT_EQ(std::get<std::string>(field(row, "owner").v), "ari#7:ui.doc");
  EXPECT_EQ(std::get<std::string>(field(row, "name").v), "kid");
}

TEST_F(SchedulerIntrinsicsTest, SchedulerStats) {
  call("spawn", {std::string("(+ 1 2)")});
  auto result = call("scheduler-stats");
  auto *d = std::get_if<dict_ptr>(&result.v);
  ASSERT_NE(d, nullptr);
  bool found_total = false;
  for (auto &[k, v] : **d) {
    if (k == "total") {
      EXPECT_GE(std::get<int64_t>(v.v), int64_t(1));
      found_total = true;
    }
  }
  EXPECT_TRUE(found_total);
}

// ===========================================================================
// ResourceIntrinsicsTest
// ===========================================================================

class ResourceIntrinsicsTest : public ::testing::Test {
protected:
  cvc::app app_ctx;
  scheduler sched;
  memory_tracker tracker;
  process_ptr proc = make_process();
  intrinsics_context ictx;
  environment_ptr env;

  void SetUp() override {
    proc->pid = 1;
    proc->status = process_status::running;
    proc->max_memory = 1024 * 1024;
    proc->max_time = 60;
    proc->max_messages = 100;
    proc->message_count = 5;

    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app_ctx);
    ictx.tracker = &tracker;
    ictx.proc = proc;
    ictx.pid = 1;

    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
  }

  value_t call(const std::string &name, std::vector<value_t> args = {}) {
    auto *fn_val = env->lookup(name);
    auto *fn = std::get_if<native_fn>(&fn_val->v);
    return (*fn)(std::span<const value_t>(args.data(), args.size()));
  }
};

TEST_F(ResourceIntrinsicsTest, MemoryUsage) {
  auto result = call("memory-usage");
  EXPECT_EQ(std::get<int64_t>(result.v), 0);
}

TEST_F(ResourceIntrinsicsTest, MemoryLimit) {
  auto result = call("memory-limit");
  EXPECT_EQ(std::get<int64_t>(result.v), 1024 * 1024);
}

TEST_F(ResourceIntrinsicsTest, TimeElapsed) {
  auto result = call("time-elapsed");
  EXPECT_GE(std::get<double>(result.v), 0.0);
}

// (time-now) is the wall clock, seconds since the Unix epoch, not the program's budget clock.
TEST_F(ResourceIntrinsicsTest, TimeNowIsTheWallClock) {
  const double before =
      std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
  auto result = call("time-now");
  const double after =
      std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
  const double now = std::get<double>(result.v);
  EXPECT_GE(now, before);
  EXPECT_LE(now, after);
  EXPECT_GT(now, 1.7e9) << "past 2023: seconds since 1970, not since the program started";
}

TEST_F(ResourceIntrinsicsTest, TimeLimit) {
  auto result = call("time-limit");
  EXPECT_EQ(std::get<double>(result.v), 60.0);
}

TEST_F(ResourceIntrinsicsTest, MessageCount) {
  auto result = call("message-count");
  EXPECT_EQ(std::get<int64_t>(result.v), 5);
}

TEST_F(ResourceIntrinsicsTest, MessageLimit) {
  auto result = call("message-limit");
  EXPECT_EQ(std::get<int64_t>(result.v), 100);
}

TEST_F(ResourceIntrinsicsTest, StepCount) {
  auto result = call("step-count");
  EXPECT_GE(std::get<int64_t>(result.v), 0);
}

TEST_F(ResourceIntrinsicsTest, NullProcess) {
  // With no process bound, resource intrinsics return 0
  intrinsics_context ctx2;
  ctx2.sched = &sched;
  auto env2 = builtins::make_default_environment();
  register_intrinsics(env2, &ctx2);
  auto *fn_val = env2->lookup("memory-limit");
  auto *fn = std::get_if<native_fn>(&fn_val->v);
  auto result = (*fn)(std::span<const value_t>{});
  EXPECT_EQ(std::get<int64_t>(result.v), 0);
}

// ===========================================================================
// ExpiryIntrinsicsTest
// ===========================================================================

class ExpiryIntrinsicsTest : public ::testing::Test {
protected:
  cvc::app app_ctx;
  scheduler sched;
  intrinsics_context ictx;
  environment_ptr env;

  void SetUp() override {
    ictx.root = &cvc::state::instance(app_ctx);
    ictx.sched = &sched;
    ictx.pid = 1;

    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
  }

  value_t call(const std::string &name, std::vector<value_t> args) {
    auto *fn_val = env->lookup(name);
    auto *fn = std::get_if<native_fn>(&fn_val->v);
    return (*fn)(std::span<const value_t>(args.data(), args.size()));
  }
};

TEST_F(ExpiryIntrinsicsTest, HasExpiryFalseByDefault) {
  call("state-set", {std::string("exp.node"), std::string("val")});
  auto result = call("state-has-expiry", {std::string("exp.node")});
  EXPECT_FALSE(std::get<bool>(result.v));
}

TEST_F(ExpiryIntrinsicsTest, SetExpiry) {
  call("state-set", {std::string("exp.node2"), std::string("val")});
  call("state-expire", {std::string("exp.node2"), 3600.0}); // 1hr
  auto result = call("state-has-expiry", {std::string("exp.node2")});
  EXPECT_TRUE(std::get<bool>(result.v));
}

TEST_F(ExpiryIntrinsicsTest, ClearExpiry) {
  call("state-set", {std::string("exp.clear"), std::string("val")});
  call("state-expire", {std::string("exp.clear"), 100.0});
  EXPECT_TRUE(std::get<bool>(call("state-has-expiry", {std::string("exp.clear")}).v));
  call("state-clear-expiry", {std::string("exp.clear")});
  EXPECT_FALSE(std::get<bool>(call("state-has-expiry", {std::string("exp.clear")}).v));
}

TEST_F(ExpiryIntrinsicsTest, IsNotExpiredByDefault) {
  call("state-set", {std::string("exp.fresh"), std::string("val")});
  auto result = call("state-is-expired", {std::string("exp.fresh")});
  EXPECT_FALSE(std::get<bool>(result.v));
}

TEST_F(ExpiryIntrinsicsTest, IsNotExpiredForFutureExpiry) {
  call("state-set", {std::string("exp.future"), std::string("val")});
  call("state-expire", {std::string("exp.future"), 3600.0});
  auto result = call("state-is-expired", {std::string("exp.future")});
  EXPECT_FALSE(std::get<bool>(result.v));
}

TEST_F(ExpiryIntrinsicsTest, ExpireNonexistentThrows) {
  EXPECT_THROW(call("state-expire", {std::string("no.path"), 100.0}), std::runtime_error);
}

TEST_F(ExpiryIntrinsicsTest, SweepExpiredRoot) {
  auto result = call("state-sweep-expired", {});
  EXPECT_EQ(std::get<int64_t>(result.v), 0);
}

TEST_F(ExpiryIntrinsicsTest, SweepNonexistent) {
  auto result = call("state-sweep-expired", {std::string("no.path")});
  EXPECT_EQ(std::get<int64_t>(result.v), 0);
}

TEST_F(ExpiryIntrinsicsTest, HasExpiryNonexistent) {
  auto result = call("state-has-expiry", {std::string("no.path")});
  EXPECT_FALSE(std::get<bool>(result.v));
}

// ===========================================================================
// MsgSendIntrinsicsTest
// ===========================================================================

class MsgSendIntrinsicsTest : public ::testing::Test {
protected:
  cvc::app app_ctx;
  scheduler sched;
  process_ptr proc = make_process();
  intrinsics_context ictx;
  environment_ptr env;

  void SetUp() override {
    proc->pid = 1;
    proc->status = process_status::running;
    proc->message_count = 0;

    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app_ctx);
    ictx.proc = proc;
    ictx.pid = 1;

    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
  }

  value_t call(const std::string &name, std::vector<value_t> args) {
    auto *fn_val = env->lookup(name);
    auto *fn = std::get_if<native_fn>(&fn_val->v);
    return (*fn)(std::span<const value_t>(args.data(), args.size()));
  }
};

TEST_F(MsgSendIntrinsicsTest, SendMessage) {
  auto result = call("msg-send", {std::string("msg.target"), std::string("hello")});
  auto *d = std::get_if<dict_ptr>(&result.v);
  ASSERT_NE(d, nullptr);
  EXPECT_EQ(proc->message_count, 1u);
}

TEST_F(MsgSendIntrinsicsTest, SendWithContentType) {
  auto result = call("msg-send", {std::string("msg.typed"), std::string("{\"a\":1}"),
                                  std::string("application/json")});
  auto *d = std::get_if<dict_ptr>(&result.v);
  ASSERT_NE(d, nullptr);
}

TEST_F(MsgSendIntrinsicsTest, SendIncreasesCount) {
  call("msg-send", {std::string("msg.a"), std::string("1")});
  call("msg-send", {std::string("msg.b"), std::string("2")});
  call("msg-send", {std::string("msg.c"), std::string("3")});
  EXPECT_EQ(proc->message_count, 3u);
}

namespace {
const value_t *dict_field(const dict_ptr &d, const char *key) {
  for (const auto &kv : *d)
    if (kv.first == key)
      return &kv.second;
  return nullptr;
}
} // namespace

// msg-send accepts a BINARY payload (previously threw "expected string"), and a receiver on the
// channel gets an ENVELOPE {status, path, content_type, payload} with the bytes preserved as bytes.
TEST_F(MsgSendIntrinsicsTest, SendBytesDeliversBinaryEnvelope) {
  const std::string raw("\x00\x01\x02\xff"
                        "bin",
                        7); // arbitrary octets incl. NUL + high byte

  auto sent = call("msg-send", {std::string("msg.bin"), make_bytes(raw)});
  auto *sd = std::get_if<dict_ptr>(&sent.v);
  ASSERT_NE(sd, nullptr);
  // Return contract UNCHANGED: {status, path}, no payload.
  EXPECT_NE(dict_field(*sd, "status"), nullptr);
  EXPECT_NE(dict_field(*sd, "path"), nullptr);
  EXPECT_EQ(dict_field(*sd, "payload"), nullptr);

  // The receiver drains the delivered envelope (park_on_channel returns a pending message).
  auto recv = call("msg-recv", {std::string("msg.bin")});
  auto *rd = std::get_if<dict_ptr>(&recv.v);
  ASSERT_NE(rd, nullptr);

  const value_t *ct = dict_field(*rd, "content_type");
  ASSERT_NE(ct, nullptr);
  EXPECT_EQ(std::get<std::string>(ct->v), "application/octet-stream"); // defaulted for bytes

  const value_t *pl = dict_field(*rd, "payload");
  ASSERT_NE(pl, nullptr);
  auto *bv = std::get_if<bytes_value>(&pl->v);
  ASSERT_NE(bv, nullptr);   // preserved AS BYTES, not stringified
  EXPECT_EQ(bv->data, raw); // exact octets round-trip
}

// A text msg-send still delivers a text envelope (content_type text/plain, payload a string).
TEST_F(MsgSendIntrinsicsTest, SendStringDeliversTextEnvelope) {
  call("msg-send", {std::string("msg.txt"), std::string("hello")});
  auto recv = call("msg-recv", {std::string("msg.txt")});
  auto *rd = std::get_if<dict_ptr>(&recv.v);
  ASSERT_NE(rd, nullptr);
  const value_t *ct = dict_field(*rd, "content_type");
  ASSERT_NE(ct, nullptr);
  EXPECT_EQ(std::get<std::string>(ct->v), "text/plain");
  const value_t *pl = dict_field(*rd, "payload");
  ASSERT_NE(pl, nullptr);
  ASSERT_NE(std::get_if<std::string>(&pl->v), nullptr);
  EXPECT_EQ(std::get<std::string>(pl->v), "hello");
}

// msg-send carries any value that is data, not only a string or bytes: a receiver's payload is the
// value sent, with its type, and the envelope says application/cbor (how it crossed the state bus).
class MsgSendValueTest : public MsgSendIntrinsicsTest {
protected:
  // Send `v` on `ch`, then receive it there: the payload, and the content type beside it.
  value_t round_trip(const std::string &ch, const value_t &v, std::string *content_type = nullptr) {
    call("msg-send", {ch, v});
    const value_t got = call("msg-recv", {ch});
    const dict_ptr *d = std::get_if<dict_ptr>(&got.v);
    EXPECT_NE(d, nullptr);
    if (!d)
      return value_t();
    if (content_type) {
      const value_t *ct = dict_field(*d, "content_type");
      *content_type = ct ? std::get<std::string>(ct->v) : std::string();
    }
    const value_t *pl = dict_field(*d, "payload");
    EXPECT_NE(pl, nullptr);
    return pl ? *pl : value_t();
  }

  // The dsl_error msg-send raises for `args`, by class and message.
  std::pair<std::string, std::string> refusal(std::vector<value_t> args) {
    try {
      call("msg-send", std::move(args));
    } catch (const dsl_error &e) {
      return {e.class_name(), e.what()};
    }
    ADD_FAILURE() << "msg-send did not raise";
    return {};
  }
};

TEST_F(MsgSendValueTest, IntStaysInt) {
  std::string ct;
  const value_t got = round_trip("msg.int", value_t(int64_t{42}), &ct);
  ASSERT_TRUE(std::holds_alternative<int64_t>(got.v)) << got.type_name();
  EXPECT_EQ(std::get<int64_t>(got.v), 42);
  EXPECT_EQ(ct, "application/cbor");
  EXPECT_EQ(proc->message_count, 1u);
}

TEST_F(MsgSendValueTest, FloatStaysFloat) {
  const value_t got = round_trip("msg.float", value_t(2.0));
  ASSERT_TRUE(std::holds_alternative<double>(got.v)) << got.type_name(); // 2.0 is not the int 2
  EXPECT_EQ(std::get<double>(got.v), 2.0);
  const value_t neg = round_trip("msg.float", value_t(-0.125));
  ASSERT_TRUE(std::holds_alternative<double>(neg.v));
  EXPECT_EQ(std::get<double>(neg.v), -0.125);
}

TEST_F(MsgSendValueTest, SymbolStaysSymbol) {
  const value_t got = round_trip("msg.sym", value_t(symbol{"ready"}));
  ASSERT_TRUE(std::holds_alternative<symbol>(got.v)) << got.type_name();
  EXPECT_EQ(std::get<symbol>(got.v).name, "ready");
}

TEST_F(MsgSendValueTest, NilAndBoolCross) {
  EXPECT_TRUE(std::holds_alternative<std::monostate>(round_trip("msg.nil", value_t()).v));
  const value_t f = round_trip("msg.bool", value_t(false));
  ASSERT_TRUE(std::holds_alternative<bool>(f.v));
  EXPECT_FALSE(std::get<bool>(f.v));
}

// A list holding a dict holding a list, with every kind of data in it: the receiver gets an equal
// value, and a copy: the sender changing its list afterwards changes nothing the receiver holds.
TEST_F(MsgSendValueTest, NestedListAndDictArriveEqualAndCopied) {
  const value_t inner = make_list({value_t(true), value_t(), value_t(symbol{"s"})});
  const value_t dict = make_dict({{"n", value_t(int64_t{-7})},
                                  {"x", value_t(1.5)},
                                  {"inner", inner},
                                  {"raw", make_bytes(std::string("\x00\xff", 2))}});
  const value_t sent = make_list({value_t(int64_t{1}), value_t(std::string("two")), dict});
  std::string ct;
  const value_t got = round_trip("msg.nested", sent, &ct);
  EXPECT_EQ(ct, "application/cbor");
  EXPECT_TRUE(values_equal(got, sent)) << got.type_name();

  const list_ptr &sent_list = std::get<list_ptr>(sent.v);
  const list_ptr *got_list = std::get_if<list_ptr>(&got.v);
  ASSERT_NE(got_list, nullptr);
  EXPECT_NE(got_list->get(), sent_list.get());
  const dict_ptr &got_dict = std::get<dict_ptr>((**got_list)[2].v);
  EXPECT_NE(got_dict.get(), std::get<dict_ptr>(dict.v).get());
  const value_t *raw = dict_field(got_dict, "raw");
  ASSERT_NE(raw, nullptr);
  ASSERT_TRUE(std::holds_alternative<bytes_value>(raw->v)); // bytes inside stay bytes
  EXPECT_EQ(std::get<bytes_value>(raw->v).data, std::string("\x00\xff", 2));

  sent_list->push_back(value_t(int64_t{4}));
  std::get<list_ptr>(inner.v)->clear();
  EXPECT_EQ((*got_list)->size(), 3u);
  const value_t *got_inner = dict_field(got_dict, "inner");
  ASSERT_NE(got_inner, nullptr);
  EXPECT_EQ(std::get<list_ptr>(got_inner->v)->size(), 3u);
}

// A closure is not data: msg-send raises a TypeError that names it, and sends nothing.
TEST_F(MsgSendValueTest, ClosureIsRefusedByName) {
  const value_t fn(std::make_shared<closure>());
  const auto [cls, msg] = refusal({std::string("msg.fn"), fn});
  EXPECT_EQ(cls, "TypeError");
  EXPECT_NE(msg.find("msg-send: a closure can't be sent"), std::string::npos) << msg;

  const auto [cls2, msg2] =
      refusal({std::string("msg.fn"), make_list({value_t(int64_t{1}), make_dict({{"f", fn}})})});
  EXPECT_EQ(cls2, "TypeError");
  EXPECT_NE(msg2.find("a closure (nested in a dict) can't be sent"), std::string::npos) << msg2;

  EXPECT_EQ(proc->message_count, 0u);
  const value_t pending = call("msg-pending", {std::string("msg.fn")});
  EXPECT_EQ(std::get<int64_t>(pending.v), 0);
}

// A list that holds itself is too deep to send: a ValueError, not a hang.
TEST_F(MsgSendValueTest, SelfHoldingListIsRefused) {
  const value_t loop = make_list({value_t(int64_t{1})});
  std::get<list_ptr>(loop.v)->push_back(loop);
  const auto [cls, msg] = refusal({std::string("msg.loop"), loop});
  std::get<list_ptr>(loop.v)->clear(); // break the cycle, so the list is freed
  EXPECT_EQ(cls, "ValueError");
  EXPECT_NE(msg.find("nested deeper than"), std::string::npos) << msg;
}

// A value sent as CBOR keeps a content type that says CBOR: application/cbor, or a +cbor type.
TEST_F(MsgSendValueTest, ContentTypeOfAValueSaysCbor) {
  const value_t d = make_dict({{"a", value_t(int64_t{1})}});
  std::string ct;
  call("msg-send", {std::string("msg.ct"), d, std::string("application/x-scores+cbor")});
  const value_t got = call("msg-recv", {std::string("msg.ct")});
  const value_t *ctv = dict_field(std::get<dict_ptr>(got.v), "content_type");
  ASSERT_NE(ctv, nullptr);
  EXPECT_EQ(std::get<std::string>(ctv->v), "application/x-scores+cbor");

  const auto [cls, msg] = refusal({std::string("msg.ct"), d, std::string("application/json")});
  EXPECT_EQ(cls, "ValueError");
  EXPECT_NE(msg.find("not 'application/json'"), std::string::npos) << msg;
}

// On the state bus a value goes as its CBOR, in the bytes field, labelled application/cbor; a host
// subscriber reads it back with decode_cbor (symbols on). A string still goes as text.
TEST_F(MsgSendValueTest, StateBusCarriesCbor) {
  cvc::state_cluster_shard shard(app_ctx, "alpha", "node_1");
  shard.attach();
  std::vector<cvc::state_message> seen;
  const auto sub = shard.message_bus().subscribe(
      "bus", [&seen](const cvc::state_message &m) { seen.push_back(m); });

  const value_t sent = make_dict({{"k", value_t(symbol{"v"})}, {"n", value_t(int64_t{3})}});
  const value_t r = call("msg-send", {std::string("bus.values"), sent});
  EXPECT_EQ(std::get<std::string>(dict_field(std::get<dict_ptr>(r.v), "status")->v), "delivered");
  call("msg-send", {std::string("bus.values"), std::string("plain")});
  shard.message_bus().unsubscribe(sub);
  shard.detach();

  ASSERT_EQ(seen.size(), 2u);
  EXPECT_EQ(seen[0].content_type, "application/cbor");
  EXPECT_TRUE(seen[0].string_value.empty());
  const std::string wire(seen[0].bytes.begin(), seen[0].bytes.end());
  EXPECT_TRUE(values_equal(decode_cbor(wire, cbor_options{nullptr, true}), sent));
  EXPECT_EQ(seen[1].content_type, "text/plain");
  EXPECT_EQ(seen[1].string_value, "plain");
  EXPECT_TRUE(seen[1].bytes.empty());
}

TEST_F(MsgSendIntrinsicsTest, WrongArgCount) {
  EXPECT_THROW(call("msg-send", {std::string("only-path")}), std::runtime_error);
}

// ===========================================================================
// MsgRecvIntrinsicsTest
// ===========================================================================

class MsgRecvIntrinsicsTest : public ::testing::Test {
protected:
  cvc::app app_ctx;
  scheduler sched;
  process_ptr proc = make_process();
  intrinsics_context ictx;
  environment_ptr env;

  void SetUp() override {
    proc->pid = 1;
    proc->status = process_status::running;
    proc->message_count = 0;

    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app_ctx);
    ictx.proc = proc;
    ictx.pid = 1;

    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
  }

  value_t call(const std::string &name, std::vector<value_t> args) {
    auto *fn_val = env->lookup(name);
    auto *fn = std::get_if<native_fn>(&fn_val->v);
    return (*fn)(std::span<const value_t>(args.data(), args.size()));
  }
};

TEST_F(MsgRecvIntrinsicsTest, RecvWithInboxReturnsImmediately) {
  // Push a message into the process inbox
  auto msg = make_dict({{"payload", value_t(std::string("hi"))}});
  proc->inbox.push(msg);
  auto result = call("msg-recv", {std::string("any.path")});
  auto *dp = std::get_if<dict_ptr>(&result.v);
  ASSERT_NE(dp, nullptr);
  EXPECT_TRUE(proc->inbox.empty());
}

TEST_F(MsgRecvIntrinsicsTest, RecvWithEmptyInboxSuspendsViaScheduler) {
  // Spawn a process in the scheduler so receive_message can find it
  auto pid_val = call("spawn", {std::string("(begin 1 2 3 4 5)")});
  auto pid = std::get<int64_t>(pid_val.v);
  sched.step(); // start the process
  ictx.pid = static_cast<int>(pid);
  auto result = call("msg-recv", {std::string("test.path")});
  EXPECT_TRUE(result.is_nil()); // placeholder before delivery
  auto info = sched.get_process_info(static_cast<int>(pid));
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->status, process_status::waiting);
}

TEST_F(MsgRecvIntrinsicsTest, WrongArgCount) {
  EXPECT_THROW(call("msg-recv", {}), std::runtime_error);
}

// ===========================================================================
// RegisterIntrinsicsTest — verify all expected names exist
// ===========================================================================

class RegisterIntrinsicsTest : public ::testing::Test {
protected:
  cvc::app app_ctx;
  scheduler sched;
  intrinsics_context ictx;
  environment_ptr env;

  void SetUp() override {
    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app_ctx);
    ictx.pid = 1;
    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
  }
};

TEST_F(RegisterIntrinsicsTest, AllStateIntrinsicsRegistered) {
  for (auto &name : {"state-get", "state-set", "state-children", "state-exists", "state-delete",
                     "state-data-get", "state-data-set", "state-set-tree"}) {
    EXPECT_NE(env->lookup(name), nullptr) << "Missing intrinsic: " << name;
  }
}

TEST_F(RegisterIntrinsicsTest, AllSchedulerIntrinsicsRegistered) {
  for (auto &name :
       {"spawn", "fork", "self-pid", "self-uid", "kill", "pause", "resume", "ps", "inspect"}) {
    EXPECT_NE(env->lookup(name), nullptr) << "Missing intrinsic: " << name;
  }
}

TEST_F(RegisterIntrinsicsTest, AllResourceIntrinsicsRegistered) {
  for (auto &name : {"memory-usage", "memory-limit", "time-elapsed", "time-limit", "message-count",
                     "message-limit", "step-count"}) {
    EXPECT_NE(env->lookup(name), nullptr) << "Missing intrinsic: " << name;
  }
}

TEST_F(RegisterIntrinsicsTest, AllSystemIntrinsicsRegistered) {
  for (auto &name : {"cluster-id", "node-id", "scheduler-stats", "time-now"}) {
    EXPECT_NE(env->lookup(name), nullptr) << "Missing intrinsic: " << name;
  }
}

TEST_F(RegisterIntrinsicsTest, AllExpiryIntrinsicsRegistered) {
  for (auto &name : {"state-expire", "state-expire-at", "state-has-expiry", "state-is-expired",
                     "state-clear-expiry", "state-sweep-expired"}) {
    EXPECT_NE(env->lookup(name), nullptr) << "Missing intrinsic: " << name;
  }
}

TEST_F(RegisterIntrinsicsTest, AllMsgIntrinsicsRegistered) {
  EXPECT_NE(env->lookup("msg-send"), nullptr);
  EXPECT_NE(env->lookup("msg-recv"), nullptr);
  EXPECT_NE(env->lookup("msg-pending"), nullptr);
}

// ===========================================================================
// ResourcePolicyTest — validate_limits()
// ===========================================================================

class ResourcePolicyTest : public ::testing::Test {};

TEST_F(ResourcePolicyTest, NoConstraints) {
  resource_policy policy;
  process_limits req{1000, 60.0, 1024, 50};
  auto result = validate_limits(policy, req);
  EXPECT_EQ(result.max_steps, 1000u);
  EXPECT_EQ(result.max_time, 60.0);
  EXPECT_EQ(result.max_memory, 1024u);
  EXPECT_EQ(result.max_messages, 50u);
}

TEST_F(ResourcePolicyTest, DefaultsApplied) {
  resource_policy policy;
  policy.max_steps_default = 500;
  policy.max_time_default = 30.0;
  policy.max_memory_default = 2048;
  policy.max_messages_default = 20;

  process_limits req{};
  auto result = validate_limits(policy, req);
  EXPECT_EQ(result.max_steps, 500u);
  EXPECT_EQ(result.max_time, 30.0);
  EXPECT_EQ(result.max_memory, 2048u);
  EXPECT_EQ(result.max_messages, 20u);
}

TEST_F(ResourcePolicyTest, DefaultsNotOverride) {
  resource_policy policy;
  policy.max_steps_default = 500;
  process_limits req{1000, 0, 0, 0};
  auto result = validate_limits(policy, req);
  EXPECT_EQ(result.max_steps, 1000u);
}

TEST_F(ResourcePolicyTest, ClampAboveMax) {
  resource_policy policy;
  policy.max_steps_max = 100;
  policy.enforce = resource_policy::mode::clamp;
  process_limits req{200, 0, 0, 0};
  auto result = validate_limits(policy, req);
  EXPECT_EQ(result.max_steps, 100u);
}

TEST_F(ResourcePolicyTest, ClampBelowMin) {
  resource_policy policy;
  policy.max_steps_min = 50;
  policy.enforce = resource_policy::mode::clamp;
  process_limits req{10, 0, 0, 0};
  auto result = validate_limits(policy, req);
  EXPECT_EQ(result.max_steps, 50u);
}

TEST_F(ResourcePolicyTest, StrictAboveMaxThrows) {
  resource_policy policy;
  policy.max_steps_max = 100;
  policy.enforce = resource_policy::mode::strict;
  process_limits req{200, 0, 0, 0};
  EXPECT_THROW(validate_limits(policy, req), std::runtime_error);
}

TEST_F(ResourcePolicyTest, StrictBelowMinThrows) {
  resource_policy policy;
  policy.max_steps_min = 50;
  policy.enforce = resource_policy::mode::strict;
  process_limits req{10, 0, 0, 0};
  EXPECT_THROW(validate_limits(policy, req), std::runtime_error);
}

TEST_F(ResourcePolicyTest, StrictWithinRange) {
  resource_policy policy;
  policy.max_steps_min = 50;
  policy.max_steps_max = 200;
  policy.enforce = resource_policy::mode::strict;
  process_limits req{100, 0, 0, 0};
  auto result = validate_limits(policy, req);
  EXPECT_EQ(result.max_steps, 100u);
}

TEST_F(ResourcePolicyTest, WarnModeClampsLikeClamp) {
  resource_policy policy;
  policy.max_time_max = 30.0;
  policy.enforce = resource_policy::mode::warn;
  process_limits req{0, 60.0, 0, 0};
  auto result = validate_limits(policy, req);
  EXPECT_EQ(result.max_time, 30.0);
}

TEST_F(ResourcePolicyTest, AllFieldsClamped) {
  resource_policy policy;
  policy.max_steps_max = 100;
  policy.max_time_max = 10.0;
  policy.max_memory_max = 500;
  policy.max_messages_max = 20;
  policy.enforce = resource_policy::mode::clamp;

  process_limits req{999, 99.0, 999, 999};
  auto result = validate_limits(policy, req);
  EXPECT_EQ(result.max_steps, 100u);
  EXPECT_EQ(result.max_time, 10.0);
  EXPECT_EQ(result.max_memory, 500u);
  EXPECT_EQ(result.max_messages, 20u);
}

TEST_F(ResourcePolicyTest, ZeroValueNotClamped) {
  // A value of 0 means "unlimited" and should not be clamped
  resource_policy policy;
  policy.max_steps_min = 50;
  policy.max_steps_max = 200;
  policy.enforce = resource_policy::mode::clamp;
  process_limits req{0, 0, 0, 0};
  auto result = validate_limits(policy, req);
  EXPECT_EQ(result.max_steps, 0u);
}

// ===========================================================================
// StdlibRegistryTest — module registration and lookup
// ===========================================================================

class StdlibRegistryTest : public ::testing::Test {
protected:
  stdlib_registry registry;
};

TEST_F(StdlibRegistryTest, BuiltinModulesExist) {
  auto mods = registry.list_modules();
  EXPECT_GE(mods.size(), 3u);
  auto has = [&](const std::string &m) {
    return std::find(mods.begin(), mods.end(), m) != mods.end();
  };
  EXPECT_TRUE(has("string"));
  EXPECT_TRUE(has("math"));
  EXPECT_TRUE(has("collections"));
}

TEST_F(StdlibRegistryTest, StringModuleFunctions) {
  auto fns = registry.list_functions("string");
  EXPECT_GE(fns.size(), 10u);
  auto has = [&](const std::string &f) {
    return std::find(fns.begin(), fns.end(), f) != fns.end();
  };
  EXPECT_TRUE(has("string.split"));
  EXPECT_TRUE(has("string.join"));
  EXPECT_TRUE(has("string.replace"));
  EXPECT_TRUE(has("string.trim"));
  EXPECT_TRUE(has("string.upper"));
  EXPECT_TRUE(has("string.lower"));
  EXPECT_TRUE(has("string.starts-with"));
  EXPECT_TRUE(has("string.ends-with"));
  EXPECT_TRUE(has("string.contains"));
  EXPECT_TRUE(has("string.substring"));
  EXPECT_TRUE(has("string.char-at"));
  EXPECT_TRUE(has("string.length"));
}

TEST_F(StdlibRegistryTest, MathModuleFunctions) {
  auto fns = registry.list_functions("math");
  EXPECT_GE(fns.size(), 14u);
}

TEST_F(StdlibRegistryTest, CollectionsModuleFunctions) {
  auto fns = registry.list_functions("collections");
  EXPECT_GE(fns.size(), 10u);
}

TEST_F(StdlibRegistryTest, ListEmpty) {
  auto fns = registry.list_functions("nonexistent");
  EXPECT_TRUE(fns.empty());
}

// A bare environment: a default one already reaches every stdlib function through the shared
// stdlib scope, so it can't show what import_module() adds.
TEST_F(StdlibRegistryTest, ImportAll) {
  auto env = std::make_shared<environment>();
  registry.import_module("string", env);
  EXPECT_NE(env->lookup("string.split"), nullptr);
  EXPECT_NE(env->lookup("string.join"), nullptr);
  EXPECT_NE(env->lookup("string.upper"), nullptr);
}

TEST_F(StdlibRegistryTest, ImportSpecific) {
  auto env = std::make_shared<environment>();
  registry.import_module("math", env, {"math.sqrt", "math.abs"});
  EXPECT_NE(env->lookup("math.sqrt"), nullptr);
  EXPECT_NE(env->lookup("math.abs"), nullptr);
  // Not imported
  EXPECT_EQ(env->lookup("math.sin"), nullptr);
}

TEST_F(StdlibRegistryTest, ImportUnknownModuleThrows) {
  auto env = builtins::make_default_environment();
  EXPECT_THROW(registry.import_module("bogus", env), std::runtime_error);
}

TEST_F(StdlibRegistryTest, ImportUnknownFunctionThrows) {
  auto env = builtins::make_default_environment();
  EXPECT_THROW(registry.import_module("string", env, {"no.such.fn"}), std::runtime_error);
}

TEST_F(StdlibRegistryTest, LookupQualified) {
  auto *fn = registry.lookup_qualified("string.split");
  EXPECT_NE(fn, nullptr);
}

TEST_F(StdlibRegistryTest, LookupQualifiedNotFound) {
  auto *fn = registry.lookup_qualified("nonexistent.fn");
  EXPECT_EQ(fn, nullptr);
}

TEST_F(StdlibRegistryTest, RegisterCustomFunction) {
  registry.register_function("custom", "custom.noop",
                             [](std::span<const value_t>) -> value_t { return nil_value(); });
  auto mods = registry.list_modules();
  auto has = std::find(mods.begin(), mods.end(), "custom") != mods.end();
  EXPECT_TRUE(has);
  auto fns = registry.list_functions("custom");
  EXPECT_EQ(fns.size(), 1u);
}

// ===========================================================================
// StdlibStringTest — individual string functions
// ===========================================================================

class StdlibStringTest : public ::testing::Test {
protected:
  stdlib_registry registry;
  environment_ptr env;

  void SetUp() override {
    env = builtins::make_default_environment();
    registry.import_module("string", env);
  }

  value_t call(const std::string &name, std::vector<value_t> args) {
    auto *fn_val = env->lookup(name);
    EXPECT_NE(fn_val, nullptr) << "Function not found: " << name;
    auto *fn = std::get_if<native_fn>(&fn_val->v);
    return (*fn)(std::span<const value_t>(args.data(), args.size()));
  }
};

TEST_F(StdlibStringTest, Split) {
  auto result = call("string.split", {std::string("a,b,c"), std::string(",")});
  auto *lst = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(lst, nullptr);
  ASSERT_EQ((*lst)->size(), 3u);
  EXPECT_EQ(std::get<std::string>((**lst)[0].v), "a");
  EXPECT_EQ(std::get<std::string>((**lst)[1].v), "b");
  EXPECT_EQ(std::get<std::string>((**lst)[2].v), "c");
}

TEST_F(StdlibStringTest, SplitDefault) {
  auto result = call("string.split", {std::string("a b c")});
  auto *lst = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(lst, nullptr);
  ASSERT_EQ((*lst)->size(), 3u);
}

TEST_F(StdlibStringTest, Join) {
  auto lst = make_list({std::string("x"), std::string("y"), std::string("z")});
  auto result = call("string.join", {lst, std::string("-")});
  EXPECT_EQ(std::get<std::string>(result.v), "x-y-z");
}

TEST_F(StdlibStringTest, Replace) {
  auto result = call("string.replace",
                     {std::string("hello world"), std::string("world"), std::string("there")});
  EXPECT_EQ(std::get<std::string>(result.v), "hello there");
}

TEST_F(StdlibStringTest, Trim) {
  auto result = call("string.trim", {std::string("  hello  ")});
  EXPECT_EQ(std::get<std::string>(result.v), "hello");
}

TEST_F(StdlibStringTest, TrimAllWhitespace) {
  auto result = call("string.trim", {std::string("   ")});
  EXPECT_EQ(std::get<std::string>(result.v), "");
}

TEST_F(StdlibStringTest, Upper) {
  auto result = call("string.upper", {std::string("hello")});
  EXPECT_EQ(std::get<std::string>(result.v), "HELLO");
}

TEST_F(StdlibStringTest, Lower) {
  auto result = call("string.lower", {std::string("HELLO")});
  EXPECT_EQ(std::get<std::string>(result.v), "hello");
}

TEST_F(StdlibStringTest, StartsWith) {
  auto yes = call("string.starts-with", {std::string("hello"), std::string("he")});
  auto no = call("string.starts-with", {std::string("hello"), std::string("lo")});
  EXPECT_TRUE(std::get<bool>(yes.v));
  EXPECT_FALSE(std::get<bool>(no.v));
}

TEST_F(StdlibStringTest, EndsWith) {
  auto yes = call("string.ends-with", {std::string("hello"), std::string("lo")});
  auto no = call("string.ends-with", {std::string("hello"), std::string("he")});
  EXPECT_TRUE(std::get<bool>(yes.v));
  EXPECT_FALSE(std::get<bool>(no.v));
}

TEST_F(StdlibStringTest, Contains) {
  auto yes = call("string.contains", {std::string("hello world"), std::string("lo w")});
  auto no = call("string.contains", {std::string("hello"), std::string("xyz")});
  EXPECT_TRUE(std::get<bool>(yes.v));
  EXPECT_FALSE(std::get<bool>(no.v));
}

TEST_F(StdlibStringTest, Substring) {
  auto result = call("string.substring", {std::string("hello"), int64_t(1), int64_t(3)});
  EXPECT_EQ(std::get<std::string>(result.v), "ell");
}

TEST_F(StdlibStringTest, SubstringNoLen) {
  auto result = call("string.substring", {std::string("hello"), int64_t(2)});
  EXPECT_EQ(std::get<std::string>(result.v), "llo");
}

TEST_F(StdlibStringTest, CharAt) {
  auto result = call("string.char-at", {std::string("hello"), int64_t(1)});
  EXPECT_EQ(std::get<std::string>(result.v), "e");
}

TEST_F(StdlibStringTest, CharAtOutOfRange) {
  EXPECT_THROW(call("string.char-at", {std::string("hi"), int64_t(5)}), std::runtime_error);
}

TEST_F(StdlibStringTest, Length) {
  auto result = call("string.length", {std::string("hello")});
  EXPECT_EQ(std::get<int64_t>(result.v), 5);
}

// ===========================================================================
// StdlibMathTest — individual math functions
// ===========================================================================

class StdlibMathTest : public ::testing::Test {
protected:
  stdlib_registry registry;
  environment_ptr env;

  void SetUp() override {
    env = builtins::make_default_environment();
    registry.import_module("math", env);
  }

  value_t call(const std::string &name, std::vector<value_t> args) {
    auto *fn_val = env->lookup(name);
    auto *fn = std::get_if<native_fn>(&fn_val->v);
    return (*fn)(std::span<const value_t>(args.data(), args.size()));
  }
};

TEST_F(StdlibMathTest, Sqrt) {
  auto result = call("math.sqrt", {16.0});
  EXPECT_DOUBLE_EQ(std::get<double>(result.v), 4.0);
}

TEST_F(StdlibMathTest, Abs) {
  auto d = call("math.abs", {-3.5});
  EXPECT_DOUBLE_EQ(std::get<double>(d.v), 3.5);
  auto i = call("math.abs", {int64_t(-7)});
  EXPECT_EQ(std::get<int64_t>(i.v), 7);
}

TEST_F(StdlibMathTest, Floor) {
  auto result = call("math.floor", {3.7});
  EXPECT_EQ(std::get<int64_t>(result.v), 3);
}

TEST_F(StdlibMathTest, Ceil) {
  auto result = call("math.ceil", {3.2});
  EXPECT_EQ(std::get<int64_t>(result.v), 4);
}

TEST_F(StdlibMathTest, Round) {
  auto result = call("math.round", {3.5});
  EXPECT_EQ(std::get<int64_t>(result.v), 4);
}

TEST_F(StdlibMathTest, Pow) {
  auto result = call("math.pow", {2.0, 10.0});
  EXPECT_DOUBLE_EQ(std::get<double>(result.v), 1024.0);
}

TEST_F(StdlibMathTest, Log) {
  auto result = call("math.log", {1.0});
  EXPECT_DOUBLE_EQ(std::get<double>(result.v), 0.0);
}

TEST_F(StdlibMathTest, Trig) {
  auto s = call("math.sin", {0.0});
  auto c = call("math.cos", {0.0});
  auto t = call("math.tan", {0.0});
  EXPECT_NEAR(std::get<double>(s.v), 0.0, 1e-10);
  EXPECT_NEAR(std::get<double>(c.v), 1.0, 1e-10);
  EXPECT_NEAR(std::get<double>(t.v), 0.0, 1e-10);
}

TEST_F(StdlibMathTest, MinMax) {
  auto mn = call("math.min", {3.0, 1.0, 2.0});
  auto mx = call("math.max", {3.0, 1.0, 2.0});
  EXPECT_DOUBLE_EQ(std::get<double>(mn.v), 1.0);
  EXPECT_DOUBLE_EQ(std::get<double>(mx.v), 3.0);
}

TEST_F(StdlibMathTest, Clamp) {
  auto below = call("math.clamp", {-1.0, 0.0, 10.0});
  auto above = call("math.clamp", {15.0, 0.0, 10.0});
  auto inside = call("math.clamp", {5.0, 0.0, 10.0});
  EXPECT_DOUBLE_EQ(std::get<double>(below.v), 0.0);
  EXPECT_DOUBLE_EQ(std::get<double>(above.v), 10.0);
  EXPECT_DOUBLE_EQ(std::get<double>(inside.v), 5.0);
}

TEST_F(StdlibMathTest, Pi) {
  auto result = call("math.pi", {});
  EXPECT_NEAR(std::get<double>(result.v), 3.14159265, 1e-6);
}

TEST_F(StdlibMathTest, E) {
  auto result = call("math.e", {});
  EXPECT_NEAR(std::get<double>(result.v), 2.71828182, 1e-6);
}

TEST_F(StdlibMathTest, Random) {
  auto result = call("math.random", {});
  double val = std::get<double>(result.v);
  EXPECT_GE(val, 0.0);
  EXPECT_LT(val, 1.0);
}

// ===========================================================================
// StdlibCollectionsTest — individual collections functions
// ===========================================================================

class StdlibCollectionsTest : public ::testing::Test {
protected:
  stdlib_registry registry;
  environment_ptr env;

  void SetUp() override {
    env = builtins::make_default_environment();
    registry.import_module("collections", env);
  }

  value_t call(const std::string &name, std::vector<value_t> args) {
    auto *fn_val = env->lookup(name);
    auto *fn = std::get_if<native_fn>(&fn_val->v);
    return (*fn)(std::span<const value_t>(args.data(), args.size()));
  }
};

TEST_F(StdlibCollectionsTest, MapWithNative) {
  native_fn double_it = [](std::span<const value_t> args) -> value_t {
    return value_t(std::get<int64_t>(args[0].v) * 2);
  };
  auto lst = make_list({int64_t(1), int64_t(2), int64_t(3)});
  auto result = call("collections.map", {lst, value_t(double_it)});
  auto *r = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(r, nullptr);
  ASSERT_EQ((*r)->size(), 3u);
  EXPECT_EQ(std::get<int64_t>((**r)[0].v), 2);
  EXPECT_EQ(std::get<int64_t>((**r)[1].v), 4);
  EXPECT_EQ(std::get<int64_t>((**r)[2].v), 6);
}

TEST_F(StdlibCollectionsTest, FilterWithNative) {
  native_fn is_positive = [](std::span<const value_t> args) -> value_t {
    return value_t(std::get<int64_t>(args[0].v) > 0);
  };
  auto lst = make_list({int64_t(-1), int64_t(2), int64_t(-3), int64_t(4)});
  auto result = call("collections.filter", {lst, value_t(is_positive)});
  auto *r = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(r, nullptr);
  ASSERT_EQ((*r)->size(), 2u);
  EXPECT_EQ(std::get<int64_t>((**r)[0].v), 2);
  EXPECT_EQ(std::get<int64_t>((**r)[1].v), 4);
}

TEST_F(StdlibCollectionsTest, ReduceSum) {
  native_fn add = [](std::span<const value_t> args) -> value_t {
    return value_t(std::get<int64_t>(args[0].v) + std::get<int64_t>(args[1].v));
  };
  auto lst = make_list({int64_t(1), int64_t(2), int64_t(3)});
  auto result = call("collections.reduce", {lst, value_t(add), int64_t(0)});
  EXPECT_EQ(std::get<int64_t>(result.v), 6);
}

TEST_F(StdlibCollectionsTest, Zip) {
  auto a = make_list({int64_t(1), int64_t(2)});
  auto b = make_list({std::string("a"), std::string("b")});
  auto result = call("collections.zip", {a, b});
  auto *r = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(r, nullptr);
  ASSERT_EQ((*r)->size(), 2u);
}

TEST_F(StdlibCollectionsTest, Flatten) {
  auto inner = make_list({int64_t(2), int64_t(3)});
  auto lst = make_list({int64_t(1), inner, int64_t(4)});
  auto result = call("collections.flatten", {lst});
  auto *r = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(r, nullptr);
  ASSERT_EQ((*r)->size(), 4u);
}

TEST_F(StdlibCollectionsTest, Sort) {
  auto lst = make_list({int64_t(3), int64_t(1), int64_t(2)});
  auto result = call("collections.sort", {lst});
  auto *r = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(r, nullptr);
  ASSERT_EQ((*r)->size(), 3u);
  EXPECT_EQ(std::get<int64_t>((**r)[0].v), 1);
  EXPECT_EQ(std::get<int64_t>((**r)[1].v), 2);
  EXPECT_EQ(std::get<int64_t>((**r)[2].v), 3);
}

TEST_F(StdlibCollectionsTest, SortStrings) {
  auto lst = make_list({std::string("c"), std::string("a"), std::string("b")});
  auto result = call("collections.sort", {lst});
  auto *r = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(r, nullptr);
  EXPECT_EQ(std::get<std::string>((**r)[0].v), "a");
}

TEST_F(StdlibCollectionsTest, Reverse) {
  auto lst = make_list({int64_t(1), int64_t(2), int64_t(3)});
  auto result = call("collections.reverse", {lst});
  auto *r = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(r, nullptr);
  EXPECT_EQ(std::get<int64_t>((**r)[0].v), 3);
  EXPECT_EQ(std::get<int64_t>((**r)[2].v), 1);
}

TEST_F(StdlibCollectionsTest, Range) {
  auto result = call("collections.range", {int64_t(5)});
  auto *r = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(r, nullptr);
  ASSERT_EQ((*r)->size(), 5u);
  EXPECT_EQ(std::get<int64_t>((**r)[0].v), 0);
  EXPECT_EQ(std::get<int64_t>((**r)[4].v), 4);
}

TEST_F(StdlibCollectionsTest, RangeStartStop) {
  auto result = call("collections.range", {int64_t(2), int64_t(5)});
  auto *r = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(r, nullptr);
  ASSERT_EQ((*r)->size(), 3u);
  EXPECT_EQ(std::get<int64_t>((**r)[0].v), 2);
}

TEST_F(StdlibCollectionsTest, RangeStep) {
  auto result = call("collections.range", {int64_t(0), int64_t(10), int64_t(3)});
  auto *r = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(r, nullptr);
  ASSERT_EQ((*r)->size(), 4u);
  EXPECT_EQ(std::get<int64_t>((**r)[3].v), 9);
}

TEST_F(StdlibCollectionsTest, RangeZeroStepThrows) {
  EXPECT_THROW(call("collections.range", {int64_t(0), int64_t(5), int64_t(0)}), std::runtime_error);
}

TEST_F(StdlibCollectionsTest, Unique) {
  auto lst = make_list({int64_t(1), int64_t(2), int64_t(1), int64_t(3), int64_t(2)});
  auto result = call("collections.unique", {lst});
  auto *r = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(r, nullptr);
  EXPECT_EQ((*r)->size(), 3u);
}

TEST_F(StdlibCollectionsTest, DictKeys) {
  auto d = make_dict({{"a", int64_t(1)}, {"b", int64_t(2)}});
  auto result = call("collections.dict-keys", {d});
  auto *r = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(r, nullptr);
  EXPECT_EQ((*r)->size(), 2u);
}

TEST_F(StdlibCollectionsTest, DictValues) {
  auto d = make_dict({{"a", int64_t(1)}, {"b", int64_t(2)}});
  auto result = call("collections.dict-values", {d});
  auto *r = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(r, nullptr);
  EXPECT_EQ((*r)->size(), 2u);
}

TEST_F(StdlibCollectionsTest, DictMerge) {
  auto d1 = make_dict({{"a", int64_t(1)}, {"b", int64_t(2)}});
  auto d2 = make_dict({{"b", int64_t(99)}, {"c", int64_t(3)}});
  auto result = call("collections.dict-merge", {d1, d2});
  auto *r = std::get_if<dict_ptr>(&result.v);
  ASSERT_NE(r, nullptr);
  // b should be updated to 99, c should be added
  EXPECT_EQ((*r)->size(), 3u);
  bool found_b = false, found_c = false;
  for (auto &[k, v] : **r) {
    if (k == "b") {
      EXPECT_EQ(std::get<int64_t>(v.v), 99);
      found_b = true;
    }
    if (k == "c") {
      EXPECT_EQ(std::get<int64_t>(v.v), 3);
      found_c = true;
    }
  }
  EXPECT_TRUE(found_b);
  EXPECT_TRUE(found_c);
}

TEST_F(StdlibCollectionsTest, DictKeysNotDict) {
  EXPECT_THROW(call("collections.dict-keys", {int64_t(42)}), std::runtime_error);
}

// ===========================================================================
// IntrinsicsViaEvaluatorTest — test intrinsics end-to-end through DSL eval
// ===========================================================================

class IntrinsicsViaEvaluatorTest : public ::testing::Test {
protected:
  cvc::app app_ctx;
  scheduler sched;
  memory_tracker tracker;
  process_ptr proc = make_process();
  intrinsics_context ictx;
  environment_ptr env;

  void SetUp() override {
    proc->pid = 42;
    proc->status = process_status::running;
    proc->max_memory = 1024;

    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app_ctx);
    ictx.tracker = &tracker;
    ictx.proc = proc;
    ictx.pid = 42;
    ictx.uid = "eval-user";
    ictx.cluster_id = "test-cluster";
    ictx.node_id = "test-node";

    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
  }

  value_t eval(const std::string &code) {
    evaluator e(env);
    return e.evaluate_script(code);
  }
};

TEST_F(IntrinsicsViaEvaluatorTest, SelfPidViaDSL) {
  auto result = eval("(self-pid)");
  EXPECT_EQ(std::get<int64_t>(result.v), 42);
}

TEST_F(IntrinsicsViaEvaluatorTest, SelfUidViaDSL) {
  auto result = eval("(self-uid)");
  EXPECT_EQ(std::get<std::string>(result.v), "eval-user");
}

TEST_F(IntrinsicsViaEvaluatorTest, ClusterIdViaDSL) {
  auto result = eval("(cluster-id)");
  EXPECT_EQ(std::get<std::string>(result.v), "test-cluster");
}

TEST_F(IntrinsicsViaEvaluatorTest, StateSetGetViaDSL) {
  eval("(state-set \"dsl.key\" \"dsl-value\")");
  auto result = eval("(state-get \"dsl.key\")");
  EXPECT_EQ(std::get<std::string>(result.v), "dsl-value");
}

TEST_F(IntrinsicsViaEvaluatorTest, StateExistsViaDSL) {
  eval("(state-set \"dsl.exists\" \"yes\")");
  auto result = eval("(state-exists \"dsl.exists\")");
  EXPECT_TRUE(std::get<bool>(result.v));
}

TEST_F(IntrinsicsViaEvaluatorTest, MemoryLimitViaDSL) {
  auto result = eval("(memory-limit)");
  EXPECT_EQ(std::get<int64_t>(result.v), 1024);
}

TEST_F(IntrinsicsViaEvaluatorTest, SpawnViaDSL) {
  auto result = eval("(spawn \"(+ 1 2)\")");
  EXPECT_GT(std::get<int64_t>(result.v), 0);
}

// ===========================================================================
// StdlibViaEvaluatorTest — test stdlib through DSL
// ===========================================================================

class StdlibViaEvaluatorTest : public ::testing::Test {
protected:
  stdlib_registry registry;
  environment_ptr env;

  void SetUp() override {
    env = builtins::make_default_environment();
    registry.import_module("string", env);
    registry.import_module("math", env);
    registry.import_module("collections", env);
  }

  value_t eval(const std::string &code) {
    evaluator e(env);
    return e.evaluate_script(code);
  }
};

TEST_F(StdlibViaEvaluatorTest, StringUpperViaDSL) {
  auto result = eval("(string.upper \"hello\")");
  EXPECT_EQ(std::get<std::string>(result.v), "HELLO");
}

TEST_F(StdlibViaEvaluatorTest, MathSqrtViaDSL) {
  auto result = eval("(math.sqrt 25)");
  EXPECT_DOUBLE_EQ(std::get<double>(result.v), 5.0);
}

TEST_F(StdlibViaEvaluatorTest, MathPiViaDSL) {
  auto result = eval("(math.pi)");
  EXPECT_NEAR(std::get<double>(result.v), 3.14159265, 1e-6);
}

TEST_F(StdlibViaEvaluatorTest, StringSplitAndLength) {
  auto result = eval("(string.length \"hello world\")");
  EXPECT_EQ(std::get<int64_t>(result.v), 11);
}

TEST_F(StdlibViaEvaluatorTest, CollectionsRangeViaDSL) {
  auto result = eval("(collections.range 3)");
  auto *lst = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(lst, nullptr);
  EXPECT_EQ((*lst)->size(), 3u);
}

// ===========================================================================
// §12 message-channel scoping — the pure-string key rule (resolve_channel_key).
// ===========================================================================
// resolve_channel_key mirrors state's chroot for message channels. The intrinsic-side resolver
// (resolve_channel, file-local) adds transparent-link grant-following on top of these rules; that
// path is covered end-to-end by ChannelScopeIntegrationTest in state_exec_integration_test.cpp.

TEST(ChannelScopeKey, RootPrefixIsIdentity) {
  // Empty chroot -> the channel is used verbatim. This is the backward-compat guarantee that keeps
  // every existing raw-key msg-* caller (all use prefix "") green.
  EXPECT_EQ(resolve_channel_key("", "nav.done"), "nav.done");
}

TEST(ChannelScopeKey, PrivateByPrefix) {
  // A chrooted document's channel lives under its own reserved channels. subtree.
  EXPECT_EQ(resolve_channel_key("ui.docs.a", "nav.done"), "ui.docs.a.channels.nav.done");
}

TEST(ChannelScopeKey, DistinctPrefixesDoNotCollide) {
  // Two documents using the SAME channel name resolve to distinct keys -> no cross-talk. Isolation
  // is the inability to name another scope's key, exactly as state chroot gets it.
  EXPECT_NE(resolve_channel_key("ui.docs.a", "sig"), resolve_channel_key("ui.docs.b", "sig"));
}

TEST(ChannelScopeKey, SlashIsAppRootGlobalEscape) {
  // A leading '/' is the explicit app-root-global escape (the '/' is stripped). Whether a chrooted
  // document MAY use it is a loader-enforcement concern (PR-B), not this mechanical resolver.
  EXPECT_EQ(resolve_channel_key("ui.docs.a", "/app.quit"), "app.quit");
}

TEST(ChannelScopeKey, HashChannelsAreRuntimeGlobalExempt) {
  // The runtime's own owner#tick / #key / #pointer channels contain '#' and are never scoped, so
  // the input/tick residents keep working unchanged under any prefix.
  EXPECT_EQ(resolve_channel_key("ui.docs.a", "ari#7:ui.docs.a#tick"), "ari#7:ui.docs.a#tick");
}

// ===========================================================================
// SpawnContext — what a spawned child sees (td 4.15; locks plan L1b.1)
// ===========================================================================

// A host context chrooted at "doc" on a synchronous scheduler. Each test sets the context's fields
// (its spawn_context among them), then run() registers the intrinsics and runs a parent and its
// children to the end.
class SpawnContext : public ::testing::Test {
protected:
  cvc::app app_ctx;
  cvc::state &tree = cvc::state::instance(app_ctx);
  scheduler sched;
  memory_tracker tracker;
  intrinsics_context ictx;
  environment_ptr env;

  void SetUp() override {
    sched.set_watch_root(&tree);
    ictx.sched = &sched;
    ictx.tracker = &tracker;
    ictx.proc = make_process();
    ictx.uid = "parent";
    apply_chroot(ictx, tree, "doc");
  }

  // The parent's pid; its result is its last child's pid.
  int run(const std::string &script, execute_options opts = {}) {
    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
    opts.env = env;
    const int pid = sched.execute(script, opts);
    sched.run(std::nullopt, 10.0);
    return pid;
  }

  int child_of(int parent) {
    const std::optional<value_t> r = sched.get_result(parent);
    EXPECT_TRUE(r.has_value()) << sched.get_exit_error(parent).value_or("no result");
    const auto *pid = r ? std::get_if<int64_t>(&r->v) : nullptr;
    EXPECT_NE(pid, nullptr);
    return pid ? static_cast<int>(*pid) : -1;
  }

  // `inner`, noting each child context it makes.
  std::function<spawn_setup(const intrinsics_context &)>
  watching(std::function<spawn_setup(const intrinsics_context &)> inner,
           std::vector<std::weak_ptr<void>> &made) {
    return [inner = std::move(inner), &made](const intrinsics_context &parent) {
      spawn_setup s = inner(parent);
      made.push_back(s.context);
      return s;
    };
  }
};

TEST_F(SpawnContext, NoCallbackKeepsTheBareEnv) {
  const int child = child_of(run(R"S((spawn "(state-get \"x\")"))S"));
  const std::string err = sched.get_exit_error(child).value_or("");
  EXPECT_NE(err.find("NameError"), std::string::npos) << err;
}

TEST_F(SpawnContext, DefaultGivesIntrinsicsAndChroot) {
  ictx.spawn_context = make_spawn_context();
  const int child =
      child_of(run(R"S((spawn "(begin (state-set \"x\" \"1\") (msg-send \"c\" \"hi\") 7)"))S"));
  ASSERT_TRUE(sched.get_result(child).has_value()) << sched.get_exit_error(child).value_or("");
  EXPECT_EQ(std::get<int64_t>(sched.get_result(child)->v), 7);
  EXPECT_EQ(tree("doc.x").value(), "1");
  EXPECT_EQ(tree.findDescendant("x"), nullptr);
  // The parent's channel key: chroot-scoped, as the parent's own msg-recv would wait on.
  EXPECT_EQ(sched.pending_message_count(resolve_channel_key("doc", "c")), 1u);
}

TEST_F(SpawnContext, ChildKeepsOwner) {
  // On the async scheduler, whose kill_owner a host reaps a document with. No callback: the owner
  // is the parent's either way.
  async_scheduler async;
  ictx.sched = &async;
  env = builtins::make_default_environment();
  register_intrinsics(env, &ictx);
  execute_options opts;
  opts.env = env;
  opts.owner = "doc-1";
  const int parent = async.execute(std::string(R"S((spawn "(while t (sleep 0))"))S"), opts);
  for (int i = 0; i < 1000 && !is_finished(async.get_process_info(parent)->status); ++i) {
    async.drain_ingress();
    async.sync_step();
  }
  const std::optional<value_t> r = async.get_result(parent);
  ASSERT_TRUE(r.has_value());
  const int child = static_cast<int>(std::get<int64_t>(r->v));
  ASSERT_FALSE(is_finished(async.get_process_info(child)->status));
  EXPECT_GE(async.kill_owner("doc-1"), 1);
  EXPECT_EQ(async.get_process_info(child)->status, process_status::killed);
}

TEST_F(SpawnContext, ContextLivesWithTheProcess) {
  std::vector<std::weak_ptr<void>> made;
  ictx.spawn_context = watching(make_spawn_context(), made);
  const int child = child_of(run(R"S((spawn "(+ 1 2)"))S"));
  ASSERT_EQ(made.size(), 1u);
  ASSERT_TRUE(is_finished(sched.get_process_info(child)->status));
  EXPECT_FALSE(made[0].expired()); // finished, not reaped: the process object keeps it
  ASSERT_TRUE(sched.reap(child));
  EXPECT_TRUE(made[0].expired());
}

TEST_F(SpawnContext, GrandchildrenGetOne) {
  ictx.spawn_context = make_spawn_context();
  run(R"S((spawn "(spawn \"(state-set \\\"g\\\" \\\"1\\\")\")"))S");
  EXPECT_EQ(tree("doc.g").value(), "1");
}

TEST_F(SpawnContext, CopiesLockFields) {
  ictx.lock_wait_allowed = false;
  ictx.lock_default_timeout = 0.0;
  ictx.cluster_id = "c1";
  std::vector<std::weak_ptr<void>> made;
  ictx.spawn_context = watching(make_spawn_context(), made);
  const int child = child_of(run(R"S((spawn "(+ 1 2)"))S"));
  ASSERT_EQ(made.size(), 1u);
  const auto c = std::static_pointer_cast<intrinsics_context>(made[0].lock());
  ASSERT_NE(c, nullptr);
  EXPECT_FALSE(c->lock_wait_allowed);
  ASSERT_TRUE(c->lock_default_timeout.has_value());
  EXPECT_EQ(*c->lock_default_timeout, 0.0);
  EXPECT_EQ(c->sched, &sched);
  EXPECT_EQ(c->root, ictx.root);
  EXPECT_EQ(c->root_path, "doc");
  EXPECT_EQ(c->uid, "parent");
  EXPECT_EQ(c->cluster_id, "c1");
  EXPECT_TRUE(static_cast<bool>(c->spawn_context));
  EXPECT_NE(c->proc, nullptr);
  EXPECT_NE(c->proc, ictx.proc);
  (void)child;
}

TEST_F(SpawnContext, AfterRegisterRuns) {
  ictx.spawn_context =
      make_spawn_context(nullptr, [](const environment_ptr &e, intrinsics_context &c) {
        EXPECT_EQ(c.root_path, "doc");
        builtins::register_fn(e, "host-thing",
                              [](std::span<const value_t>) { return value_t(int64_t{5}); });
        // After the intrinsics, so it overrides one.
        builtins::register_fn(
            e, "state-get", [](std::span<const value_t>) { return value_t(std::string("host")); });
      });
  const int child = child_of(run(R"S((spawn "(list (host-thing) (state-get \"x\"))"))S"));
  const std::optional<value_t> r = sched.get_result(child);
  ASSERT_TRUE(r.has_value()) << sched.get_exit_error(child).value_or("");
  const auto *l = std::get_if<list_ptr>(&r->v);
  ASSERT_NE(l, nullptr);
  ASSERT_EQ((*l)->size(), 2u);
  EXPECT_EQ(std::get<int64_t>((**l)[0].v), 5);
  EXPECT_EQ(std::get<std::string>((**l)[1].v), "host");
}

// S1.8 (td 4.15, 4.9): a child's context has its parent's async host, and so does a grandchild's,
// so a provider bound in after_register registers its async functions on the group's host.
TEST_F(SpawnContext, ChildrenGetTheParentsHost) {
  async_host host(&sched); // inline: kernels run in the calling step
  ictx.host = &host;
  std::vector<async_host *> seen;
  ictx.spawn_context =
      make_spawn_context(nullptr, [&seen](const environment_ptr &e, intrinsics_context &c) {
        seen.push_back(c.host);
        if (c.host)
          register_async_fn(e, *c.host, "triple", [](std::span<const value_t> a) -> async_kernel {
            const int64_t n = std::get<int64_t>(a[0].v);
            return [n](async_call &) { return value_t(n * 3); };
          });
      });
  const int child = child_of(run(R"S((spawn "(begin (spawn \"(triple 5)\") (triple 2))"))S"));
  ASSERT_EQ(seen.size(), 2u);
  EXPECT_EQ(seen[0], &host);
  EXPECT_EQ(seen[1], &host);
  const std::optional<value_t> r = sched.get_result(child);
  ASSERT_TRUE(r.has_value()) << sched.get_exit_error(child).value_or("");
  EXPECT_EQ(std::get<int64_t>(r->v), 6);
}

// --- Stage 0 hazards (td 8.1) ---

// HZ-5 (td 8.1, S0.4): state-delete unlinks its one node from its parent. It no longer expires the
// node and sweeps the context's root, which removed every other expired node there too: those stay
// until a sweep. The parent's childChanged fires once; `expiring` never does.
TEST_F(StateTreeIntrinsicsTest, HZ05_StateDeleteRemovesOnlyItsNode) {
  cvc::state &root = cvc::state::instance(app_ctx);
  call("state-set", {std::string("a.del.leaf"), std::string("x")});
  call("state-set", {std::string("a.sib"), std::string("s")});
  call("state-set", {std::string("b.other"), std::string("o")});
  call("state-expire", {std::string("a.sib"), -1.0});   // expired, not swept: a sibling
  call("state-expire", {std::string("b.other"), -1.0}); // and a node elsewhere
  ASSERT_TRUE(root("a.sib").isExpired());
  std::vector<std::string> changed;
  int expiring = 0;
  boost::signals2::scoped_connection on_parent =
      root("a").childChanged.connect([&](const std::string &p) { changed.push_back(p); });
  boost::signals2::scoped_connection on_node = root("a.del").expiring.connect([&] { ++expiring; });
  boost::signals2::scoped_connection on_leaf =
      root("a.del.leaf").expiring.connect([&] { ++expiring; });

  call("state-delete", {std::string("a.del")});
  EXPECT_EQ(root.findDescendant("a.del"), nullptr);
  EXPECT_NE(root.findDescendant("a.sib"), nullptr);
  EXPECT_NE(root.findDescendant("b.other"), nullptr);
  EXPECT_EQ(changed, std::vector<std::string>{"del"});
  EXPECT_EQ(expiring, 0);
  // The expired nodes go with the next sweep.
  EXPECT_EQ(std::get<int64_t>(call("state-sweep-expired", {}).v), 2);
  EXPECT_EQ(root.findDescendant("a.sib"), nullptr);
  EXPECT_EQ(root.findDescendant("b.other"), nullptr);
}

// HZ-5 in a chroot: the same, and state-delete "" (the chroot itself) does nothing. It used to
// leave the chroot expired, which its own sweep cannot remove, so a later sweep above it deleted
// the whole document.
TEST_F(StateTreeIntrinsicsTest, HZ05_StateDeleteRemovesOnlyItsNodeChrooted) {
  cvc::state &root = cvc::state::instance(app_ctx);
  apply_chroot(ictx, root, "doc");
  call("state-set", {std::string("a.del"), std::string("x")});
  call("state-set", {std::string("a.sib"), std::string("s")});
  call("state-expire", {std::string("a.sib"), -1.0});
  root("other.x").value(std::string("o")); // outside the chroot, expired
  root("other.x").expireAt(boost::posix_time::microsec_clock::universal_time() -
                           boost::posix_time::seconds(1));
  std::vector<std::string> changed;
  boost::signals2::scoped_connection on_parent =
      root("doc.a").childChanged.connect([&](const std::string &p) { changed.push_back(p); });

  call("state-delete", {std::string("a.del")});
  EXPECT_EQ(root.findDescendant("doc.a.del"), nullptr);
  EXPECT_NE(root.findDescendant("doc.a.sib"), nullptr);
  EXPECT_NE(root.findDescendant("other.x"), nullptr);
  EXPECT_EQ(changed, std::vector<std::string>{"del"});

  call("state-delete", {std::string("")});
  ASSERT_NE(root.findDescendant("doc"), nullptr);
  EXPECT_FALSE(root("doc").hasExpiry());
  EXPECT_NE(root.findDescendant("doc.a.sib"), nullptr);
  EXPECT_EQ(std::get<int64_t>(call("state-sweep-expired", {}).v), 1); // doc.a.sib
  EXPECT_EQ(root.sweepExpired(), 1u);                                 // other.x
  EXPECT_NE(root.findDescendant("doc.a"), nullptr);
}

// HZ-3 (td 8.1, S0.2): state-data-set stores a copy. A list changed after it was stored, at any
// depth, no longer changes what state-data-get returns.
TEST_F(StateTreeIntrinsicsTest, HZ03_StateDataSetStoresACopy) {
  const value_t l = make_list({value_t{int64_t{1}}, value_t{int64_t{2}}});
  call("state-data-set", {std::string("k"), l});
  (*std::get<list_ptr>(l.v))[0] = value_t{int64_t{9}};
  EXPECT_EQ(to_string(call("state-data-get", {std::string("k")})), "(1 2)");

  const value_t inner = make_list({value_t{int64_t{1}}});
  call("state-data-set", {std::string("k2"), make_dict({{"in", inner}})});
  std::get<list_ptr>(inner.v)->push_back(value_t{int64_t{2}});
  const value_t got = call("state-data-get", {std::string("k2")});
  const value_t *in = field(got, "in");
  ASSERT_NE(in, nullptr);
  EXPECT_EQ(to_string(*in), "(1)");
}

// HZ-4 (td 8.1, S0.2, S0-Q4): what state-data-set can't copy it refuses, at any depth: a closure,
// a native function, a generator, a future, a lock form and a lock wait, at the root, in a list
// and in a dict. The error names the kind and the container it was found in, and the node keeps
// what it had. An ordinary data_object and a built-in exception's class are shared, not copied,
// and an exception read back is stored again. A user-class instance is stored by its class's
// chain of names (DI-3); read with no calling frame and no process environment to find a class
// in, it is the plain dict (DI-1, DI-4).
TEST_F(StateTreeIntrinsicsTest, HZ04_StateDataSetRefusesNestedCallables) {
  stackless_evaluator ev(env);
  value_t lock_wait;
  {
    auto obj = std::make_shared<data_object>();
    obj->type_name = detail::kLockWaitType;
    lock_wait = value_t(std::move(obj));
  }
  const value_t future = make_async_future(std::make_shared<async_call>("hz04", 1));
  const std::pair<const char *, value_t> kinds[] = {
      {"a closure", ev.evaluate_script("(lambda (x) x)")},
      {"a native function", *env->lookup("state-get")},
      {"a generator", ev.evaluate_script("(generator (lambda () (yield 1)))")},
      {"a future", future},
      {"a future", (*std::get<dict_ptr>(future.v))[1].second}, // the async_call handle by itself
      {"a lock form", *env->lookup("with-lock")},
      {"a lock wait", lock_wait},
  };
  call("state-data-set", {std::string("k"), make_list({value_t{int64_t{7}}})});
  for (const auto &[kind, v] : kinds) {
    const std::pair<value_t, const char *> placed[] = {
        {v, ""},
        {make_list({value_t{int64_t{1}}, v}), " (nested in a list)"},
        {make_dict({{"a", value_t{int64_t{1}}}, {"f", v}}), " (nested in a dict)"},
        {make_list({make_dict({{"f", v}})}), " (nested in a dict)"}, // the container it is in
    };
    for (const auto &[stored, where] : placed) {
      const std::string expected = std::string("state-data-set: cannot store ") + kind + where;
      SCOPED_TRACE(expected);
      try {
        call("state-data-set", {std::string("k"), stored});
        ADD_FAILURE() << "stored";
      } catch (const std::runtime_error &e) {
        EXPECT_EQ(std::string(e.what()), expected);
      }
      EXPECT_EQ(to_string(call("state-data-get", {std::string("k")})), "(7)");
    }
  }

  // Shared, in both directions: the stored list is a copy, but the data_object in it and the
  // exception's class are the very ones the program has. Read back, the exception stores again.
  auto host = std::make_shared<data_object>();
  host->type_name = "hz04.host";
  call("state-data-set",
       {std::string("ok"),
        make_list({value_t(host), make_exception(exception_class("ValueError"), "v")})});
  const value_t got = call("state-data-get", {std::string("ok")});
  const auto &gl = *std::get<list_ptr>(got.v);
  ASSERT_EQ(gl.size(), 2u);
  EXPECT_EQ(std::get<data_object_ptr>(gl[0].v).get(), host.get());
  EXPECT_EQ(class_of_instance(gl[1]).get(), exception_class("ValueError").get());
  EXPECT_EQ(exception_message(gl[1]), "v");
  EXPECT_NO_THROW(call("state-data-set", {std::string("again"), gl[1]}));
  const value_t again = call("state-data-get", {std::string("again")});
  EXPECT_EQ(class_of_instance(again).get(), exception_class("ValueError").get());
  EXPECT_EQ(exception_message(again), "v");

  const value_t box =
      ev.evaluate_script(R"((begin (defclass Box) (set b (Box)) (set-attr b "n" 1) b))");
  EXPECT_NO_THROW(call("state-data-set", {std::string("box"), make_list({box})}));
  EXPECT_EQ(to_string(call("state-data-get", {std::string("box")})),
            R"(({"__class__": ("Box"), "n": 1}))");
}

// --- S3b (I) ---

// spawn-isolated's fallback, make_spawn_context's Stage 3 rules, make_movable and the forwarder,
// check_future_owner through it, and the per-call register_async_fn (threaded-impl/S3.md S3-Q4,
// S3-Q5; td 4.15).

// The SpawnContext world (a synchronous scheduler: no router, so spawn-isolated always falls
// back), counting the fallback's note on stderr.
class IsolatedSpawn : public SpawnContext {
protected:
  // The parent's pid, as run() gives it, with what the scheduler wrote to stderr meanwhile.
  int run_noting(const std::string &script, std::string &noted, execute_options opts = {}) {
    testing::internal::CaptureStderr();
    const int pid = run(script, std::move(opts));
    noted = testing::internal::GetCapturedStderr();
    return pid;
  }
  static std::size_t notes_in(const std::string &text) {
    std::size_t n = 0;
    for (std::size_t at = text.find("spawn-isolated: no spawn set"); at != std::string::npos;
         at = text.find("spawn-isolated: no spawn set", at + 1))
      ++n;
    return n;
  }
  std::string result_of(int pid) {
    const std::optional<value_t> r = sched.get_result(pid);
    return r ? to_string(*r) : "<" + sched.get_exit_error(pid).value_or("no result") + ">";
  }
};

// With no spawn set (no router at all), the child runs in the caller's scheduler, with `args` a
// copy bound in its env: the parent's change to its list after the spawn is unseen. The fallback
// is noted once per scheduler, not once per spawn.
TEST_F(IsolatedSpawn, FallbackRunsHereWithACopyOfArgs) {
  ictx.spawn_context = make_spawn_context();
  std::string noted;
  const int parent = run_noting("(begin (set l (list 1 (list 2 3))) "
                                "(set c (spawn-isolated \"args\" \"kid\" 0 l)) "
                                "(set-nth l 0 9) (set-nth (nth l 1) 0 8) c)",
                                noted);
  const int child = child_of(parent);
  ASSERT_GT(child, parent);
  EXPECT_EQ(result_of(child), "(1 (2 3))");
  const std::optional<process_info> info = sched.get_process_info(child);
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->name, "kid");
  EXPECT_EQ(info->parent_pid, parent);
  EXPECT_EQ(notes_in(noted), 1u) << noted;
  // A second parent spawning twice: the scheduler noted its fallback already.
  const int again =
      run_noting("(begin (spawn-isolated \"1\") (spawn-isolated \"args\" \"b\" 0 5))", noted);
  EXPECT_EQ(result_of(child_of(again)), "5");
  EXPECT_EQ(notes_in(noted), 0u) << noted;
  EXPECT_FALSE(sched.first_isolated_fallback());
}

// Without args the pid comes back at once and `args` is unbound. Without a spawn context the
// child still gets a fresh env with the intrinsics (make_spawn_context()'s default, as a set's
// child does), and the parent's chroot.
TEST_F(IsolatedSpawn, NoArgsAndNoSpawnContext) {
  const int unbound = child_of(run("(spawn-isolated \"args\")"));
  EXPECT_NE(result_of(unbound).find("NameError"), std::string::npos) << result_of(unbound);
  const int child = child_of(run("(spawn-isolated \"(begin (state-set \\\"y\\\" \\\"2\\\") 7)\")"));
  EXPECT_EQ(result_of(child), "7");
  EXPECT_EQ(tree("doc.y").value(), "2");
}

// IS-4 at unit level: a closure in args, at any depth, raises before anything is drawn or posted:
// no child, and no fallback (its note not consumed).
TEST_F(IsolatedSpawn, AClosureInArgsRaisesAndMakesNoChild) {
  ictx.spawn_context = make_spawn_context();
  const std::pair<const char *, const char *> cases[] = {
      {"(spawn-isolated \"1\" \"k\" 0 (list 1 (lambda (x) x)))",
       "spawn-isolated: cannot store a closure (nested in a list)"},
      {"(spawn-isolated \"1\" \"k\" 0 (dict \"f\" (lambda (x) x)))",
       "spawn-isolated: cannot store a closure (nested in a dict)"},
      {"(spawn-isolated \"1\" \"k\" 0 (lambda (x) x))", "spawn-isolated: cannot store a closure"},
  };
  for (const auto &[script, expected] : cases) {
    SCOPED_TRACE(script);
    const std::size_t before = sched.list_processes().size();
    const int parent = run(script);
    EXPECT_EQ(sched.list_processes().size(), before + 1) << "a child was made";
    const std::string err = sched.get_exit_error(parent).value_or("");
    EXPECT_NE(err.find(expected), std::string::npos) << err;
  }
  EXPECT_TRUE(sched.first_isolated_fallback()) << "the fallback ran";
}

// More than four arguments is an error; spawn's own checks apply to the name and priority.
TEST_F(IsolatedSpawn, ArgumentChecks) {
  const int five = run("(spawn-isolated \"1\" \"k\" 0 nil 5)");
  EXPECT_NE(sched.get_exit_error(five).value_or("").find("at most 4"), std::string::npos);
  const int name = run("(spawn-isolated \"1\" 5)");
  EXPECT_NE(sched.get_exit_error(name).value_or("").find("spawn-isolated: expected string"),
            std::string::npos);
}

// A spawn context may give no env (spawn_setup::env is optional: a plain spawn's child then runs
// over its scheduler's base). The fallback still binds `args`, in an env over the builtins (R3a F2,
// R3b F2: it crashed); with no args it leaves the env to the scheduler, as plain spawn does.
TEST_F(IsolatedSpawn, FallbackWithAContextThatGivesNoEnvBindsArgs) {
  ictx.spawn_context = [](const intrinsics_context &) { return spawn_setup{nullptr, nullptr}; };
  EXPECT_EQ(result_of(child_of(run("(spawn \"(+ 1 2)\")"))), "3");
  EXPECT_EQ(result_of(child_of(run("(spawn-isolated \"args\" \"kid\" 0 (list 1 2))"))), "(1 2)");
  EXPECT_EQ(result_of(child_of(run("(spawn-isolated \"(+ 2 3)\")"))), "5");
}

// Each isolated child has an account of its own (S3-Q4): a plain spawn's child shares its
// parent's frame account, a spawn-isolated child's has none. On the async scheduler, which keeps
// accounts.
TEST_F(IsolatedSpawn, AChildsAccountIsItsOwn) {
  async_scheduler async;
  ictx.sched = &async;
  ictx.spawn_context =
      make_spawn_context(nullptr, [](const environment_ptr &e, intrinsics_context &c) {
        intrinsics_context *const cp = &c; // the child's, which its process keeps alive
        builtins::register_fn(e, "has-account", [cp](std::span<const value_t>) {
          const process_ptr &p = cp->sched->current_process();
          return value_t(p && p->account != nullptr);
        });
      });
  env = builtins::make_default_environment();
  register_intrinsics(env, &ictx);
  execute_options opts;
  opts.env = env;
  opts.account = std::make_shared<frame_account>();
  const int parent = async.execute(
      std::string("(list (spawn \"(has-account)\") (spawn-isolated \"(has-account)\"))"), opts);
  async.sync_run(std::nullopt, 10.0);
  const std::optional<value_t> r = async.get_result(parent);
  ASSERT_TRUE(r.has_value()) << async.get_exit_error(parent).value_or("");
  const auto &kids = *std::get<list_ptr>(r->v);
  ASSERT_EQ(kids.size(), 2u);
  const auto result = [&](const value_t &pid) {
    const std::optional<value_t> v = async.get_result(static_cast<int>(std::get<int64_t>(pid.v)));
    return v ? to_string(*v) : std::string("<none>");
  };
  EXPECT_EQ(result(kids[0]), "#t");
  EXPECT_EQ(result(kids[1]), "#f");
}

// --- A spawned child's caps (child_options) ---
//
// A child has each of its parent's caps as its own, as a forked child does: its steps, run time,
// step time, memory and messages are counted from nothing, and its async calls are charged at the
// parent's rate. These cases run on both schedulers and through both spawns (spawn-isolated's
// fallback, with no spawn set; state_exec_groups_test's SC-1 carries the caps to a set's group).
// Before, a child had none of them: under `cvc exec --max-steps 5000` a child ran 320,015 steps.

namespace {

// The natives a parent and each child get: (my-caps), the running process's caps as a list
// (max_steps max_time max_step_time max_memory max_messages max_message_bytes rate), the rate nil
// when unset; and (spin-for SECONDS), which runs that long unless its step's deadline cuts it.
void bind_caps_natives(const environment_ptr &env, intrinsics_context *c) {
  builtins::register_fn(env, "my-caps", [c](std::span<const value_t>) -> value_t {
    const process_ptr &p = c->sched->current_process();
    if (!p)
      return nil_value();
    return make_list(
        {value_t(static_cast<int64_t>(p->max_steps)), value_t(p->max_time),
         value_t(p->max_step_time), value_t(static_cast<int64_t>(p->max_memory)),
         value_t(static_cast<int64_t>(p->max_messages)),
         value_t(static_cast<int64_t>(p->max_message_bytes)),
         p->async_steps_per_cpu_ms ? value_t(*p->async_steps_per_cpu_ms) : nil_value()});
  });
  builtins::register_fn(env, "spin-for", [](call_args a) -> value_t {
    double seconds = 0.0;
    if (const auto *d = a.size() == 1 ? std::get_if<double>(&a[0].v) : nullptr)
      seconds = *d;
    else if (const auto *i = a.size() == 1 ? std::get_if<int64_t>(&a[0].v) : nullptr)
      seconds = static_cast<double>(*i);
    const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < until)
      eval_deadline_check(a.context(), "spin-for");
    return value_t(true);
  });
}

// (my-caps)'s list as numbers, -1 for an unset rate; empty for anything else.
std::vector<double> caps_of(const std::optional<value_t> &v) {
  std::vector<double> out;
  const list_ptr *l = v ? std::get_if<list_ptr>(&v->v) : nullptr;
  if (!l || !*l)
    return out;
  for (const value_t &x : **l) {
    if (const auto *i = std::get_if<int64_t>(&x.v))
      out.push_back(static_cast<double>(*i));
    else if (const auto *d = std::get_if<double>(&x.v))
      out.push_back(*d);
    else
      out.push_back(-1.0);
  }
  return out;
}

// `s` as a DSL string literal.
std::string caps_lit(const std::string &s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '\\' || c == '"')
      out += '\\';
    out += c;
  }
  return out + "\"";
}

// Which scheduler runs the parent, and which spawn makes its child.
struct caps_param {
  bool async;
  const char *spawn;
};

std::string caps_param_name(const ::testing::TestParamInfo<caps_param> &i) {
  return std::string(i.param.async ? "Async" : "Sync") +
         (std::string(i.param.spawn) == "spawn" ? "Spawn" : "SpawnIsolated");
}

} // namespace

class SpawnCaps : public SpawnContext, public ::testing::WithParamInterface<caps_param> {
protected:
  async_scheduler async;

  void SetUp() override {
    SpawnContext::SetUp();
    if (GetParam().async)
      ictx.sched = &async;
    ictx.spawn_context = make_spawn_context(
        nullptr, [](const environment_ptr &e, intrinsics_context &c) { bind_caps_natives(e, &c); });
  }

  // A child once every process has ended: its row and its value.
  struct ran_child {
    process_info info{};
    std::optional<value_t> value;
  };

  // The child `script` that a parent run under `opts` spawns, named "kid".
  ran_child run_child(const std::string &script, execute_options opts) {
    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
    bind_caps_natives(env, &ictx);
    opts.env = env;
    const std::string program =
        std::string("(") + GetParam().spawn + " " + caps_lit(script) + " \"kid\")";
    std::optional<value_t> parent;
    if (GetParam().async) {
      const int pid = async.execute(program, opts);
      async.sync_run(std::nullopt, 60.0);
      parent = async.get_result(pid);
    } else {
      const int pid = sched.execute(program, opts);
      sched.run(std::nullopt, 60.0);
      parent = sched.get_result(pid);
    }
    ran_child out;
    const auto *pid = parent ? std::get_if<int64_t>(&parent->v) : nullptr;
    if (!pid) {
      ADD_FAILURE() << "the parent made no child";
      return out;
    }
    const int child = static_cast<int>(*pid);
    scheduler_base &on = GetParam().async ? static_cast<scheduler_base &>(async) : sched;
    if (const std::optional<process_info> info = on.get_process_info(child))
      out.info = *info;
    else
      ADD_FAILURE() << "no row for the child " << child;
    out.value = GetParam().async ? async.get_result(child) : sched.get_result(child);
    return out;
  }

  // What ended the child: its exit error, or its value.
  static std::string how(const ran_child &kid) {
    if (kid.info.exit_error)
      return *kid.info.exit_error;
    return kid.value ? to_string(*kid.value) : std::string("<no value>");
  }
};

INSTANTIATE_TEST_SUITE_P(BothSchedulersBothSpawns, SpawnCaps,
                         ::testing::Values(caps_param{false, "spawn"},
                                           caps_param{false, "spawn-isolated"},
                                           caps_param{true, "spawn"},
                                           caps_param{true, "spawn-isolated"}),
                         caps_param_name);

// The child has each cap its parent has, and a parent with none gives it none. The sync scheduler
// ignores max_step_time, so none of its processes has one.
TEST_P(SpawnCaps, TheChildHasItsParentsCaps) {
  execute_options opts;
  opts.max_steps = 50000;
  opts.max_time = 30.0;
  opts.max_step_time = 5.0;
  opts.max_memory = std::uint64_t{64} << 20;
  opts.max_messages = 50;
  opts.max_message_bytes = 65536;
  opts.async_steps_per_cpu_ms = 1000.0;
  const ran_child kid = run_child("(my-caps)", opts);
  EXPECT_EQ(caps_of(kid.value),
            (std::vector<double>{50000, 30.0, GetParam().async ? 5.0 : 0.0,
                                 double(std::uint64_t{64} << 20), 50, 65536, 1000.0}))
      << how(kid);
  const ran_child free = run_child("(my-caps)", {});
  EXPECT_EQ(caps_of(free.value), (std::vector<double>{0, 0, 0, 0, 0, 0, -1})) << how(free);
}

// cvc exec's case: a parent held to 5000 steps spawns a loop of 100,000 rounds. The child is
// killed at its own 5000th step, where it ran to its end before.
TEST_P(SpawnCaps, AChildCannotOutrunTheStepCap) {
  execute_options opts;
  opts.max_steps = 5000;
  const ran_child kid = run_child("(begin (set i 0) (while (< i 100000) (set i (+ i 1))) i)", opts);
  EXPECT_EQ(kid.info.status, process_status::killed) << how(kid);
  EXPECT_EQ(kid.info.exit_error.value_or(""), "max_steps_exceeded");
  EXPECT_LE(kid.info.step_count, 5000u + 16u) << "at most a slice over (Stage S)";
}

// A loop of 3,000,000 rounds takes far more than 50 ms of running time.
TEST_P(SpawnCaps, AChildCannotOutrunTheTimeCap) {
  execute_options opts;
  opts.max_time = 0.05;
  const ran_child kid =
      run_child("(begin (set i 0) (while (< i 3000000) (set i (+ i 1))) i)", opts);
  EXPECT_EQ(kid.info.status, process_status::killed) << how(kid);
  EXPECT_EQ(kid.info.exit_error.value_or(""), "time_limit_exceeded");
}

// One step of 5 s, under a step time cap of 0.25 s (the async scheduler's alone).
TEST_P(SpawnCaps, AChildCannotOutrunTheStepTimeCap) {
  if (!GetParam().async)
    GTEST_SKIP() << "the sync scheduler has no step time cap";
  execute_options opts;
  opts.max_step_time = 0.25;
  const auto t0 = std::chrono::steady_clock::now();
  const ran_child kid = run_child("(spin-for 5)", opts);
  EXPECT_EQ(kid.info.status, process_status::killed) << how(kid);
  EXPECT_EQ(kid.info.exit_error.value_or(""), "time_limit_exceeded");
  EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), 4.0);
}

// HeapBudgetTest's program, which keeps more than 256 KiB: killed over the budget, or failed by
// the allocation limit that the budget sets. Either way it was measured, which only a process
// with a memory cap is.
TEST_P(SpawnCaps, AChildCannotOutrunTheMemoryCap) {
  execute_options opts;
  opts.max_memory = 256 * 1024;
  const ran_child kid = run_child("(begin (set keep (list)) (set i 0) (while (< i 60) "
                                  "(begin (append keep (collections.range 200)) (set i (+ i 1)))) "
                                  "(length keep))",
                                  opts);
  const std::string error = kid.info.exit_error.value_or("");
  EXPECT_TRUE(error == "memory_limit_exceeded" ||
              error.find("allocation limit") != std::string::npos)
      << how(kid);
  EXPECT_GT(kid.info.heap_measurements, 0u);
}

// Ten sends under a cap of three, and one send of 500 bytes under a cap of 100.
TEST_P(SpawnCaps, AChildCannotOutrunTheMessageCaps) {
  execute_options count;
  count.max_messages = 3;
  const ran_child many =
      run_child("(begin (for i (range 10) (msg-send \"caps.out\" \"x\")) 10)", count);
  EXPECT_EQ(many.info.status, process_status::killed) << how(many);
  EXPECT_EQ(many.info.exit_error.value_or(""), "message_limit_exceeded");
  EXPECT_EQ(many.info.message_count, 3u);
  execute_options bytes;
  bytes.max_message_bytes = 100;
  const ran_child big = run_child("(begin (set s \"\") (for i (range 50) (set s (str-concat s "
                                  "\"0123456789\"))) (msg-send \"caps.out\" s) 1)",
                                  bytes);
  EXPECT_EQ(big.info.status, process_status::killed) << how(big);
  EXPECT_EQ(big.info.exit_error.value_or(""), "message_bytes_exceeded");
}

// A forked child copies its parent's caps, the charge rate of its async calls included.
TEST_F(SpawnContext, AForkedChildKeepsEveryCap) {
  async_scheduler async;
  const std::string program = "(begin (set k (fork)) (if (= k 0) (my-caps) k))";
  const auto start = [&](scheduler_base &s) {
    ictx.sched = &s;
    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
    bind_caps_natives(env, &ictx);
    execute_options opts;
    opts.env = env;
    opts.max_steps = 50000;
    opts.max_messages = 50;
    opts.async_steps_per_cpu_ms = 1000.0;
    return s.execute(program, opts);
  };
  const std::vector<double> want{50000, 0, 0, 0, 50, 0, 1000.0};
  {
    const int parent = start(sched);
    sched.run(std::nullopt, 10.0);
    const std::optional<value_t> child = sched.get_result(parent);
    ASSERT_TRUE(child && std::holds_alternative<int64_t>(child->v));
    EXPECT_EQ(caps_of(sched.get_result(static_cast<int>(std::get<int64_t>(child->v)))), want);
  }
  {
    const int parent = start(async);
    async.sync_run(std::nullopt, 10.0);
    const std::optional<value_t> child = async.get_result(parent);
    ASSERT_TRUE(child && std::holds_alternative<int64_t>(child->v));
    EXPECT_EQ(caps_of(async.get_result(static_cast<int>(std::get<int64_t>(child->v)))), want);
  }
}

// make_spawn_context's own default base is frozen and shared by its children, which are movable
// only with no after_register (MV-1); a host's base is left as it is and its children are not
// movable; spawn_flags{movable} is the host's promise, whatever the base and hook.
TEST_F(SpawnContext, S3b_DefaultBaseFrozenAndMovableOnlyWithoutAHook) {
  const auto hook = [](const environment_ptr &, intrinsics_context &) {};
  const spawn_setup a = make_spawn_context()(ictx);
  const auto sc = make_spawn_context();
  const spawn_setup b1 = sc(ictx), b2 = sc(ictx);
  ASSERT_TRUE(a.env && a.env->outer);
  EXPECT_TRUE(a.env->outer->frozen);
  EXPECT_FALSE(a.env->frozen);
  EXPECT_EQ(b1.env->outer, b2.env->outer) << "one base for the callback's children";
  EXPECT_TRUE(a.movable);
  EXPECT_TRUE(b1.movable);
  const spawn_setup hooked = make_spawn_context(nullptr, hook)(ictx);
  EXPECT_TRUE(hooked.env->outer->frozen);
  EXPECT_FALSE(hooked.movable);
  const environment_ptr base = builtins::make_default_environment();
  const spawn_setup given = make_spawn_context(base)(ictx);
  EXPECT_FALSE(base->frozen);
  EXPECT_EQ(given.env->outer, base);
  EXPECT_FALSE(given.movable);
  EXPECT_TRUE(make_spawn_context(nullptr, hook, spawn_flags{true})(ictx).movable);
  EXPECT_TRUE(make_spawn_context(base, nullptr, spawn_flags{true})(ictx).movable);
  EXPECT_FALSE(make_spawn_context(base, hook, spawn_flags{})(ictx).movable);
}

namespace {
// Two exec_groups with no app, for the forwarder's cases: built from a frozen default base each.
struct two_groups {
  exec_group a{opts("s3b-i-a")};
  exec_group b{opts("s3b-i-b")};
  static exec_group::options opts(const std::string &name) {
    exec_group::options o;
    o.name = name;
    return o;
  }
};
} // namespace

// A plain spawn from a context whose sched is a movable process's forwarder copies the concrete
// scheduler (resolved()), never the forwarder (SI-5).
TEST_F(SpawnContext, S3b_APlainChildOfAForwarderGetsTheGroupsScheduler) {
  two_groups w;
  group_scheduler_ref fwd(w.a);
  ictx.sched = &fwd;
  const spawn_setup s = make_spawn_context()(ictx);
  const auto child = std::static_pointer_cast<intrinsics_context>(s.context);
  EXPECT_EQ(child->sched, &w.a.sched());
  EXPECT_EQ(&fwd.resolved(), &w.a.sched());
}

// make_movable (S3-Q5): the setup's context goes into a holder the setup alone owns, whose
// forwarder the child's context uses as its sched, with the group's host and tracker; the rebind
// follows another group (sched, host, tracker) and holds nothing that owns the holder. A setup
// that is not movable is refused and left as it was.
TEST_F(SpawnContext, S3b_MakeMovableWrapsTheContextAndRebinds) {
  two_groups w;
  ictx.sched = &w.a.sched();
  spawn_setup s = make_spawn_context()(ictx);
  const std::weak_ptr<void> inner = s.context;
  auto *const child = static_cast<intrinsics_context *>(s.context.get());
  const std::function<void(exec_group &)> rebind = make_movable(s, w.a);
  ASSERT_TRUE(static_cast<bool>(rebind));
  EXPECT_NE(s.context.get(), static_cast<void *>(child)) << "not wrapped";
  EXPECT_EQ(s.context.use_count(), 1) << "the rebind or the forwarder owns the holder";
  EXPECT_EQ(inner.use_count(), 1) << "only the holder owns the child's context";
  scheduler_base *const fwd = child->sched;
  ASSERT_NE(fwd, &w.a.sched()) << "the child's sched is not a forwarder";
  EXPECT_EQ(static_cast<group_scheduler_ref *>(fwd)->group(), &w.a);
  EXPECT_EQ(&child->sched->resolved(), &w.a.sched());
  EXPECT_EQ(child->host, &w.a.host());
  EXPECT_EQ(child->tracker, &w.a.sched().mem_tracker());
  EXPECT_EQ(child->sched->app_router(), nullptr); // groups with no app route nothing
  rebind(w.b);
  EXPECT_EQ(child->sched, fwd);
  EXPECT_EQ(&child->sched->resolved(), &w.b.sched());
  EXPECT_EQ(child->host, &w.b.host());
  EXPECT_EQ(child->tracker, &w.b.sched().mem_tracker());
  EXPECT_EQ(s.context.use_count(), 1);
  s.context.reset();
  EXPECT_TRUE(inner.expired()) << "the holder kept the context alive";

  spawn_setup hooked =
      make_spawn_context(nullptr, [](const environment_ptr &, intrinsics_context &) {})(ictx);
  const void *const was = hooked.context.get();
  EXPECT_THROW(make_movable(hooked, w.a), std::logic_error);
  EXPECT_EQ(hooked.context.get(), was);
  group_scheduler_ref unbound; // resolves to itself, never to a group
  EXPECT_EQ(&unbound.resolved(), static_cast<scheduler_base *>(&unbound));
}

// check_future_owner through a forwarder (section 0 row 2): a future made by the bound group's
// scheduler is the process's own (here it times out at once, as an unfinished call does where
// nothing can park); another scheduler's raises ForeignFuture. After a rebind, the other way.
TEST_F(SpawnContext, S3b_CheckFutureOwnerSeesTheBoundScheduler) {
  two_groups w;
  group_scheduler_ref fwd(w.b);
  ictx.sched = &fwd; // the context's natives read it per call
  env = builtins::make_default_environment();
  register_intrinsics(env, &ictx);
  const auto call_a = std::make_shared<async_call>("fa", 1);
  const auto call_b = std::make_shared<async_call>("fb", 1);
  w.a.sched().track_async_call(call_a);
  w.b.sched().track_async_call(call_b);
  const auto awaited = [&](const std::shared_ptr<async_call> &call) -> std::string {
    const environment_ptr e = environment::extend(env);
    e->set("f", make_async_future(call));
    stackless_evaluator ev(e);
    try {
      ev.evaluate_script("(await f 0)");
      return "returned";
    } catch (const std::exception &x) {
      return x.what();
    }
  };
  EXPECT_NE(awaited(call_b).find("no result within"), std::string::npos) << awaited(call_b);
  EXPECT_NE(awaited(call_a).find(kForeignFutureError), std::string::npos) << awaited(call_a);
  fwd.bind(w.a); // as a rebind does in an adopt
  EXPECT_NE(awaited(call_a).find("no result within"), std::string::npos) << awaited(call_a);
  EXPECT_NE(awaited(call_b).find(kForeignFutureError), std::string::npos) << awaited(call_b);
  call_a->cancel();
  call_b->cancel();
}

// The per-call register_async_fn (S3-Q5): the context's host is read at each call, so a call
// follows a change of host (a shut host refuses; a null one raises RuntimeError naming the
// function), and its async_options are kept (no -async variant here).
TEST_F(SpawnContext, S3b_PerCallAsyncFnFollowsTheHost) {
  async_host open(&sched), shut(&sched);
  shut.shutdown();
  env = builtins::make_default_environment();
  register_intrinsics(env, &ictx);
  async_options opts;
  opts.where = executor::inline_call();
  opts.future_variant = false;
  register_async_fn(
      env, &ictx, "triple",
      [](std::span<const value_t> a) -> async_kernel {
        const int64_t n = std::get<int64_t>(a[0].v);
        return [n](async_call &) { return value_t(n * 3); };
      },
      opts);
  EXPECT_EQ(env->lookup("triple-async"), nullptr);
  const auto ran = [&]() -> std::string {
    execute_options o;
    o.env = environment::extend(env);
    const int pid = sched.execute(std::string("(triple 5)"), o);
    sched.run(std::nullopt, 10.0);
    const std::optional<value_t> r = sched.get_result(pid);
    return r ? to_string(*r) : sched.get_exit_error(pid).value_or("<none>");
  };
  ictx.host = &open;
  EXPECT_EQ(ran(), "15");
  ictx.host = &shut;
  EXPECT_NE(ran().find("triple: its host has shut down"), std::string::npos) << ran();
  ictx.host = nullptr;
  const std::string none = ran();
  EXPECT_NE(none.find("RuntimeError"), std::string::npos) << none;
  EXPECT_NE(none.find("triple: no async host"), std::string::npos) << none;
  ictx.host = &open;
  EXPECT_EQ(ran(), "15");
}

// ===========================================================================
// T1-1: <-, <<- and ref (assign_forms.h), and the state-ref and state-put they call. Each case
// runs under the stackless evaluator and the recursive one, which must agree; each test has a
// state tree of its own (the fixture's app).
// ===========================================================================

class AssignFormsTest : public StateTreeIntrinsicsTest, public ::testing::WithParamInterface<bool> {
protected:
  // `script`'s value, in a scope of its own over `env` (the builtins and intrinsics).
  value_t run(const std::string &script) {
    if (GetParam()) {
      stackless_evaluator ev(env);
      return ev.evaluate_script(script);
    }
    evaluator ev(env);
    return ev.evaluate_script(script);
  }
  std::string text_of(const std::string &script) { return to_string(run(script)); }
  // "Class: message" of what `script` throws, or "no error".
  std::string error_of(const std::string &script) {
    try {
      run(script);
    } catch (const dsl_exception &e) {
      return e.what();
    } catch (const dsl_error &e) {
      return e.class_name() + ": " + e.what();
    } catch (const std::exception &e) {
      return std::string("?: ") + e.what();
    }
    return "no error";
  }
  cvc::state &root() { return cvc::state::instance(app_ctx); }
};

INSTANTIATE_TEST_SUITE_P(BothEvaluators, AssignFormsTest, ::testing::Bool(),
                         [](const auto &info) { return info.param ? "stackless" : "recursive"; });

#define EXPECT_ERROR(script, cls, phrase)                                                          \
  do {                                                                                             \
    const std::string got = error_of(script);                                                      \
    EXPECT_NE(got.find(cls), std::string::npos) << (script) << " => " << got;                      \
    EXPECT_NE(got.find(phrase), std::string::npos) << (script) << " => " << got;                   \
  } while (0)

TEST_P(AssignFormsTest, ANameIsSet) {
  EXPECT_EQ(text_of("(begin (<- x 5) (<- x (+ x 1)) x)"), "6");
  EXPECT_EQ(text_of("(<- y 7)"), "7") << "<- returns the value";
  // In a function, <- binds there, as set does.
  EXPECT_EQ(text_of("(begin (<- n 0) (defun f () (<- n 5) n) (list (f) n))"), "(5 0)");
}

TEST_P(AssignFormsTest, AnOuterNameIsAssignedWhereItIsBound) {
  EXPECT_EQ(text_of("(begin (<- n 0) (defun bump () (<<- n (+ n 1))) (bump) (bump) n)"), "2");
  // The nearest enclosing scope that binds it: here the let's, not the global.
  EXPECT_EQ(text_of("(begin (<- n 0) (let ((n 10)) (defun f () (<<- n 11)) (f) (list n)))"),
            "(11)");
  EXPECT_EQ(text_of("(begin (<- n 0) (let ((n 10)) (defun f () (<<- n 11)) (f)) n)"), "0");
  EXPECT_EQ(text_of("(begin (<- k 1) (defun f () (<<- k 3)) (f))"), "3") << "<<- returns it";
}

TEST_P(AssignFormsTest, AnOuterNameMustBeBoundAndNotABuiltin) {
  EXPECT_ERROR("(begin (defun f () (<<- nowhere 1)) (f))", "NameError",
               "no enclosing scope binds 'nowhere'");
  // <<- starts above the scope it is in: at the top level, a global isn't enclosing.
  EXPECT_ERROR("(begin (<- g 1) (<<- g 2))", "NameError", "no enclosing scope binds 'g'");
  // The stdlib's names are bound in a frozen scope (a process's builtins are too).
  EXPECT_ERROR("(begin (defun f () (<<- math.sqrt 1)) (f))", "RuntimeError", "is a built-in");
  EXPECT_ERROR("(<<- (x) 1)", "TypeError", "must be a name");
  EXPECT_ERROR("(<<- x)", "TypeError", "expected a name and a value");
}

TEST_P(AssignFormsTest, AStatePathIsWrittenTypedAndReadTyped) {
  EXPECT_EQ(text_of("(<- @t.i 5)"), "5");
  EXPECT_EQ(root()("t.i").value(), "5");
  EXPECT_EQ(root()("t.i").valueTypeName(), "int");
  EXPECT_EQ(text_of("(begin (<- @t.d 2.5) (<- @t.b true) (<- @t.s \"hi\") "
                    "(list (ref \"t.i\") (ref \"t.d\") (ref \"t.b\") (ref \"t.s\")))"),
            "(5 2.5 #t \"hi\")");
  EXPECT_EQ(root()("t.d").valueTypeName(), "double");
  EXPECT_EQ(root()("t.b").valueTypeName(), "bool");
  EXPECT_EQ(root()("t.b").value(), "1");
  EXPECT_EQ(root()("t.s").valueTypeName(), "std::string");
  // A number comes back a number: arithmetic on a read needs no parse.
  EXPECT_EQ(text_of("(+ (ref \"t.i\") 1)"), "6");
  EXPECT_EQ(text_of("(ref \"t.nothing\")"), "nil");
}

TEST_P(AssignFormsTest, APathIsJoinedFromItsSegments) {
  EXPECT_EQ(text_of("(begin (<- i 3) (<- (ref \"t\" \"row\" i) 7) (ref \"t.row.3\"))"), "7");
  EXPECT_EQ(text_of("(ref \"t\" \"row\" (+ 1 2))"), "7");
  EXPECT_EQ(root()("t.row.3").valueTypeName(), "int");
  EXPECT_ERROR("(ref \"t\" 1.5)", "TypeError", "a path segment is a string or an integer");
  EXPECT_ERROR("(<- (ref \"t\" (list)) 1)", "TypeError", "a path segment is a string");
  EXPECT_ERROR("(ref)", "TypeError", "expected a path");
}

TEST_P(AssignFormsTest, AWriteKeepsTheNodesTypeWhenTheValueFitsIt) {
  root()("t.d").value(0.5);
  root()("t.b").value(true);
  root()("t.u").value(5u);
  call("state-set-typed", {std::string("t.c"), std::string("x"), std::string("char")});
  const value_t d = run("(begin (<- @t.d 2) (ref \"t.d\"))");
  ASSERT_TRUE(std::holds_alternative<double>(d.v)) << "an int fits a double: " << to_string(d);
  EXPECT_EQ(std::get<double>(d.v), 2.0);
  EXPECT_EQ(root()("t.d").valueTypeName(), "double");
  EXPECT_EQ(text_of("(begin (<- @t.b #f) (ref \"t.b\"))"), "#f") << "nil is false in a bool";
  EXPECT_EQ(root()("t.b").valueTypeName(), "bool");
  EXPECT_EQ(root()("t.b").value(), "0");
  EXPECT_EQ(text_of("(begin (<- @t.u 9) (ref \"t.u\"))"), "9");
  EXPECT_EQ(root()("t.u").valueTypeName(), "unsigned int");
  EXPECT_EQ(text_of("(begin (<- @t.c \"y\") (ref \"t.c\"))"), "\"y\"");
  EXPECT_EQ(root()("t.c").valueTypeName(), "char");
  // A value that doesn't fit takes its own type.
  EXPECT_EQ(text_of("(begin (<- @t.u -1) (ref \"t.u\"))"), "-1");
  EXPECT_EQ(root()("t.u").valueTypeName(), "int");
  EXPECT_EQ(text_of("(begin (<- @t.d \"text\") (ref \"t.d\"))"), "\"text\"");
  EXPECT_EQ(root()("t.d").valueTypeName(), "std::string");
}

TEST_P(AssignFormsTest, AListOrDictIsNotAStateValue) {
  EXPECT_ERROR("(<- @t.l (list 1 2))", "TypeError", "state-set-tree");
  EXPECT_ERROR("(<- @t.l (dict))", "TypeError", "state-data-set");
  EXPECT_FALSE(root().findThroughLinksShared("t.l")) << "nothing written";
  // A DSL try catches it.
  EXPECT_EQ(text_of("(try (<- @t.l (list 1)) (catch (TypeError e) \"caught\"))"), "\"caught\"");
}

TEST_P(AssignFormsTest, AReadOnlyNodeIsAPermissionError) {
  root()("t.ro").value(1);
  root()("t.ro").readOnly(true);
  EXPECT_ERROR("(<- @t.ro 2)", "PermissionError", "state-put");
  EXPECT_EQ(root()("t.ro").value(), "1");
}

TEST_P(AssignFormsTest, AListOrDictElementIsSet) {
  EXPECT_EQ(text_of("(begin (<- l (list 1 2 3)) (<- (nth l 1) 9) l)"), "(1 9 3)");
  EXPECT_EQ(text_of("(begin (<- d (dict)) (<- (get-attr d \"k\") 4) (get-attr d \"k\"))"), "4");
  EXPECT_EQ(text_of("(begin (<- m (list (list 1 2))) (<- (nth (nth m 0) 1) 5) m)"), "((1 5))");
  EXPECT_EQ(text_of("(begin (<- l (list 0)) (<- (nth l 0) 8))"), "8") << "<- returns the value";
}

TEST_P(AssignFormsTest, APlaceThatWouldChangeACopyOrTheProgramIsRefused) {
  EXPECT_ERROR("(<- (nth (ref \"t.l\") 0) 1)", "TypeError", "would change a copy");
  EXPECT_ERROR("(<- (get-attr (nth (state-get \"t\") 0) \"k\") 1)", "TypeError",
               "would change a copy");
  EXPECT_ERROR("(<- (nth (quote (1 2)) 0) 1)", "TypeError", "would change the program");
  EXPECT_ERROR("(<- (+ 1 2) 3)", "TypeError", "can't assign to (+ 1 2)");
  EXPECT_ERROR("(<- 5 3)", "TypeError", "can't assign to 5");
  EXPECT_ERROR("(<- (nth l) 1)", "TypeError", "takes a list and an index");
  EXPECT_ERROR("(<- x)", "TypeError", "expected a place and a value");
}

TEST_P(AssignFormsTest, AFormNeedsWhatItCallsBound) {
  // An environment without the intrinsics: <- to state and ref have no state-put or state-ref.
  env = builtins::make_default_environment();
  EXPECT_ERROR("(<- @t.a 1)", "NameError", "calls state-put, which isn't bound here");
  EXPECT_ERROR("(ref \"t.a\")", "NameError", "calls state-ref, which isn't bound here");
  EXPECT_EQ(text_of("(begin (<- x 1) x)"), "1") << "a name needs nothing";
}

// `@path` reads as (ref "path") (STATE_EXEC_GRAMMAR.md, "State references"), so it reads typed
// and is a place `<-` writes, in both evaluators.
TEST_P(AssignFormsTest, AnAtPathIsARef) {
  EXPECT_EQ(text_of("(begin (<- @t.i 5) (+ @t.i 1))"), "6");
  EXPECT_EQ(text_of("(begin (<- @t.i 7) @t.i)"), "7");
  EXPECT_EQ(root()("t.i").valueTypeName(), "int");
  EXPECT_EQ(text_of("@\"t.i\""), "7");
  EXPECT_EQ(text_of("(begin (<- @t.row.3 \"x\") (<- i 3) "
                    "(= @(string.join (list \"t.row.\" (str i)) \"\") \"x\"))"),
            "#t");
  EXPECT_EQ(text_of("(begin (<- @t.p \"t.i\") @@t.p)"), "7") << "t.p holds the path";
  EXPECT_EQ(text_of("@t.nothing"), "nil");
}

// @path in every state-path argument (Joe, 2026-12-27): written directly where a built-in takes a
// state path (path_native), @a.b is the path, as "a.b" is, and the node isn't read; anywhere else
// it reads the node. t.p holds a path, so a read and the path give different answers.
TEST_P(AssignFormsTest, AnAtPathWhereABuiltInTakesAPathIsThePath) {
  text_of(R"((begin (<- @t.p "t.i") (<- @t.i 7)))");
  EXPECT_EQ(text_of("(state-get @t.p)"), R"("t.i")") << "t.p itself, not the node it names";
  EXPECT_EQ(text_of("(state-exists @no.such)"), "#f") << "no node needed";
  EXPECT_EQ(text_of(R"((begin (state-set @t.new "x") (state-get "t.new")))"), R"("x")");
  EXPECT_EQ(text_of(R"((begin (<- i 3) (state-set @t.row.{i} "z") (state-get "t.row.3")))"),
            R"("z")")
      << "segments are evaluated";
  EXPECT_EQ(text_of(R"((begin (<- @t.k "row") (state-set (ref "t" @t.k 4) "w") )"
                    R"((state-get "t.row.4")))"),
            R"("w")")
      << "a segment's @t.k is a read";
  EXPECT_EQ(text_of(R"((state-get (string.join (list @t.p) "")))"), R"("7")")
      << "inside another call, a read";
  EXPECT_EQ(text_of(R"((state-get (or @t.p "t.none")))"), R"("7")")
      << "the grammar's example: inside another expression, a read";
  EXPECT_EQ(text_of("(begin (defun g (p) (state-get p)) (g @t.p))"), R"("7")")
      << "a function of the program's gets the value";
  EXPECT_EQ(text_of(R"((begin (<- @box "elsewhere") (msg-send @box "hi") )"
                    R"((list (msg-pending @box) (msg-pending "elsewhere"))))"),
            "(1 0)")
      << "a channel is a path argument too";
}

// @name parameters (Joe, 2026-12-31): a defun or lambda parameter written @name takes a state
// path, as a built-in's path argument does. Written directly there, @a.b, @a.{i} or (ref seg ...)
// is the path, and the node isn't read; any other expression is evaluated, and a string is the
// path. q.lines holds a value, so a read and the path give different answers.
TEST_P(AssignFormsTest, AnAtParameterTakesAPath) {
  text_of(R"((<- @q.lines "a value"))");
  EXPECT_EQ(text_of("(begin (defun show (ch) (list (type-of ch) ch)) (show @q.lines))"),
            R"(("string" "a value"))")
      << "an unmarked parameter still gets the node's value";
  EXPECT_EQ(text_of("(begin (defun show (@ch) (list (type-of ch) ch)) (show @q.lines))"),
            R"(("string" "q.lines"))");
  EXPECT_EQ(text_of("(begin (defun show (@ch) ch) (show @no.such.node))"), R"("no.such.node")")
      << "no node needed";
  EXPECT_EQ(text_of(R"((begin (defun show (@ch) ch) (show (ref "a" 3))))"), R"("a.3")");
  EXPECT_EQ(text_of("(begin (defun show (@ch) ch) (<- i 4) (show @a.{i}))"), R"("a.4")")
      << "a segment in braces is evaluated";
  EXPECT_EQ(text_of(R"((begin (defun show (@ch) ch) (<- v "q.lines") (show v)))"), R"("q.lines")")
      << "a variable holding a string is the path";
  EXPECT_EQ(text_of(R"((begin (defun show (@ch) ch) (show (string.join (list "q" "lines") "."))))"),
            R"("q.lines")")
      << "a computed path";
  EXPECT_EQ(text_of(R"((begin (defun show (@ch) ch) (show (or @q.lines "x"))))"), R"("a value")")
      << "inside another expression, @q.lines reads the node";
  EXPECT_EQ(text_of(R"((begin (<- show (lambda (x @ch) (list x ch))) (show @q.lines @q.lines)))"),
            R"(("a value" "q.lines"))")
      << "a lambda's, bound to a name, and only the marked parameter";
  // The paper's relay: a stage between two channels, called with @path channels.
  EXPECT_EQ(text_of(R"((begin (defun relay (@in @out f) )"
                    R"((msg-send out (f (get-attr (msg-recv in) "payload")))) )"
                    R"((msg-send @p.in "hi") (relay @p.in @p.up string.upper) )"
                    R"((list (msg-pending @p.in) (get-attr (msg-recv @p.up) "payload"))))"),
            R"((0 "HI"))");
  EXPECT_ERROR("(begin (defun show (@ch) ch) (show 5))", "TypeError",
               "@ch: expected a state path (a string), got int");
  EXPECT_ERROR("(begin (defun show (@ch) ch) (show nil))", "TypeError",
               "@ch: expected a state path");
  // A string the tree would read as another path is refused: "" is the scope root, and the walk
  // drops empty and space-padded segments, so an empty key would widen @cache.{k} to all of cache.
  EXPECT_ERROR(R"((begin (defun show (@ch) ch) (show "")))", "ValueError",
               R"(@ch: "" is the scope root, not a node's path)");
  EXPECT_ERROR(
      R"((begin (defun show (@ch) ch) (<- k "") (show @cache.{k})))", "ValueError",
      R"(@ch: "cache." is not a well-formed state path (an empty or space-padded segment): )"
      R"(the tree would read it as "cache")");
  EXPECT_ERROR(R"((begin (defun show (@ch) ch) (show "a..b")))", "ValueError",
               R"(the tree would read it as "a.b")");
  EXPECT_ERROR(R"((begin (defun show (@ch) ch) (show " q.lines")))", "ValueError",
               R"(the tree would read it as "q.lines")");
  EXPECT_ERROR(R"((begin (defun show (@ch) ch) (show ".")))", "ValueError",
               "the tree would read it as the scope root");
  EXPECT_EQ(text_of(R"((begin (defun show (@ch) ch) (show "/g")))"), R"("/g")")
      << "an app-root channel is one segment";
  EXPECT_ERROR("(defun f (@a.b) 1)", "TypeError", "a path parameter is @ and a name");
  EXPECT_ERROR("(defun f (@42) 1)", "TypeError", "a path parameter is @ and a name");
  EXPECT_ERROR("(defun f (&rest @xs) 1)", "TypeError", "&rest and @name parameters don't mix");
  EXPECT_ERROR("(lambda (\"x\") 1)", "TypeError", "param must be a symbol or @name");
}

// The two evaluators agree on @ parameter lists and on the function a call applies: a method takes
// no @ parameter, a defun's errors name defun, and an argument that binds the call's name anew
// changes the function for the arguments after it (which take paths) and for the call.
TEST_P(AssignFormsTest, BothEvaluatorsReadAtParametersAndCalleesAlike) {
  EXPECT_ERROR("(defclass C (m (self @p) p))", "TypeError", "defclass: param must be symbol");
  EXPECT_ERROR("(defun f (\"x\") 1)", "TypeError", "defun: param must be a symbol or @name");
  EXPECT_ERROR("(defun f (@a.b) 1)", "TypeError", "defun: @a.b: a path parameter is @ and a name");
  text_of(R"((<- @q.lines "a value"))");
  EXPECT_EQ(text_of("(begin (defun show (x @ch) ch) (defun plain (x ch) ch) (<- f plain) "
                    "(defun call-it () (f (<- f show) @q.lines)) (call-it))"),
            R"("q.lines")");
}

// A function with @name parameters keeps them when it is written to the state tree and read back
// (state_value_codec: a snapshot, a restore, a spawned function's copy).
TEST_P(AssignFormsTest, AnAtParameterSurvivesASnapshot) {
  // Bodies that call no native: the decoded closure's scope is the snapshot's, without builtins.
  const auto copy_of = [&](const std::string &lambda, const char *at) {
    const value_t f = run(lambda);
    cvc::state &node = root()(at);
    encode_value(node, f);
    return decode_value(node);
  };
  const value_t first = copy_of("(lambda (x @in @out) x)", "snap.first");
  const value_t last = copy_of("(lambda (x @in @out) out)", "snap.last");
  ASSERT_TRUE(std::holds_alternative<closure_ptr>(last.v));
  EXPECT_EQ(std::get<closure_ptr>(last.v)->path_params, 6u);
  env->set("first", first);
  env->set("last", last);
  text_of(R"((<- @a.b "the value"))");
  EXPECT_EQ(text_of("(first @a.b @a.b @c.d)"), R"("the value")") << "x still gets the value";
  EXPECT_EQ(text_of("(last @a.b @a.b @c.d)"), R"("c.d")") << "@out still takes the path";
  EXPECT_ERROR("(last 1 2 3)", "TypeError", "@in: expected a state path");
  copy_of("(lambda (x) x)", "snap.plain");
  EXPECT_EQ(root()("snap.plain").findDescendant("__path_params__"), nullptr)
      << "written only when there are some";
  root()("snap.last.__path_params__").value(std::string("8")); // a 4th parameter: it has 3
  EXPECT_THROW(decode_value(root()("snap.last")), std::runtime_error);
}

// An @name parameter's path is the caller's: under a chroot it names the node there, as the same
// path written in the caller does, for a state write and for a channel.
TEST_F(SpawnContext, AnAtParameterIsAPathInTheCallersRoot) {
  const int pid = run(R"S((begin (defun put (@at v) (<- @{at} v)) (put @x.y 5)
    (defun send (@ch m) (msg-send ch m)) (send @box "hi")
    (list (msg-pending @box) (state-get "x.y"))))S");
  ASSERT_TRUE(sched.get_result(pid).has_value()) << sched.get_exit_error(pid).value_or("");
  EXPECT_EQ(to_string(*sched.get_result(pid)), R"((1 "5"))");
  EXPECT_EQ(tree("doc.x.y").value(), "5");
  EXPECT_EQ(tree.findDescendant("x.y"), nullptr) << "nothing outside the chroot";
}

TEST(PathNative, AMarkIsKeptReplacedAndRead) {
  const native_fn plain = [](call_args) -> value_t { return value_t(); };
  EXPECT_EQ(path_args_of(plain), 0u);
  const native_fn marked = with_path_args(plain, 1);
  EXPECT_EQ(path_args_of(marked), 1u);
  EXPECT_EQ(path_args_of(with_path_args(marked, 4)), 4u) << "replaced, not nested";
  EXPECT_EQ(path_args_of(with_path_args(marked, 0)), 0u) << "0 unmarks";
  EXPECT_TRUE(is_path_arg(1, 0, 3));
  EXPECT_FALSE(is_path_arg(1, 1, 3));
  EXPECT_TRUE(is_path_arg(kLastPathArg, 2, 3)) << "the last, whatever the count";
  EXPECT_FALSE(is_path_arg(kLastPathArg, 1, 3));
  environment_ptr env = builtins::make_default_environment();
  builtins::register_fn(env, "f", plain);
  builtins::mark_path_args(env, "f", 2);
  EXPECT_EQ(path_args_of(std::get<native_fn>(env->lookup("f")->v)), 2u);
  builtins::mark_path_args(env, "unbound", 1);
  EXPECT_EQ(env->lookup("unbound"), nullptr) << "nothing to mark, nothing bound";
  // The intrinsics declare theirs.
  scheduler sched;
  intrinsics_context ictx;
  ictx.sched = &sched;
  register_intrinsics(env, &ictx);
  for (const char *name : {"state-get", "state-set", "state-data-get", "msg-send", "msg-recv",
                           "state-expire", "lock-query"})
    EXPECT_EQ(path_args_of(std::get<native_fn>(env->lookup(name)->v)), 1u) << name;
  EXPECT_EQ(path_args_of(std::get<native_fn>(env->lookup("state-unwatch")->v)), 0u)
      << "a watch id, not a path";
}

// A lint reads the path a program names in its text: a string, or @a.b / (ref seg ...) whose
// segments are all written out.
TEST(PathNative, ALiteralPathIsReadFromAProgramsText) {
  const auto lit = [](const std::string &src) {
    return literal_state_path(parse(src)).value_or("<none>");
  };
  EXPECT_EQ(lit(R"("a.b")"), "a.b");
  EXPECT_EQ(lit("@a.b"), "a.b");
  EXPECT_EQ(lit(R"((ref "t" "row" 3))"), "t.row.3");
  EXPECT_EQ(lit("@t.row.{i}"), "<none>") << "a computed segment";
  EXPECT_EQ(lit("@{p}"), "<none>");
  EXPECT_EQ(lit("(f)"), "<none>");
  EXPECT_EQ(lit("x"), "<none>");
}

// A channel lint reads a channel passed to a defun's @name parameter that the defun uses as a
// channel, through any chain of such defuns, as if it were written in the msg-* call.
TEST(PathNative, AChannelPassedToAnAtParameterIsReadFromAProgramsText) {
  const std::vector<value_t> programs = {
      parse("(defun relay (@in @out f) (msg-send out (f (msg-recv in))))"),
      parse("(defun pipe (@a @b) (relay a b string.upper))"),
      parse("(defun note (@at x) (state-set at x))"),
      parse(R"((begin (pipe @x.in @x.up) (relay "s.in" @s.{i} f) (note @n.p 1) (msg-close @c)))")};
  const std::vector<std::vector<std::string>> refs = static_channel_refs(programs);
  ASSERT_EQ(refs.size(), 4u);
  EXPECT_TRUE(refs[0].empty() && refs[1].empty() && refs[2].empty()) << "names, not paths";
  EXPECT_EQ(refs[3], (std::vector<std::string>{"x.in", "x.up", "s.in", "c"}))
      << "pipe's through relay; a computed segment and note's state path are not channels";
}

// A body that passes its channel parameter as @{out}, the node its path names, uses the path in a
// msg-* verb's path place, so the lint counts the argument as it does for `out`.
TEST(PathNative, AChannelParameterWrittenInBracesIsCounted) {
  const std::vector<value_t> programs = {parse("(defun put (@out v) (msg-send @{out} v))"),
                                         parse(R"((begin (put @x.up 1) (put "q" 2)))")};
  const std::vector<std::vector<std::string>> refs = static_channel_refs(programs);
  ASSERT_EQ(refs.size(), 2u);
  EXPECT_EQ(refs[1], (std::vector<std::string>{"x.up", "q"}));
  EXPECT_TRUE(path_param_warnings(programs).empty()) << "@{out} is the parameter's node";
}

// A body that writes one of its own @ parameters as @name names a node of that name, not the path
// the caller passed: a warning says what to write instead, once per function and spelling.
TEST(PathNative, AnAtParameterWrittenInItsBodyIsWarnedAbout) {
  const std::vector<value_t> programs = {
      parse("(defun send (@ch v) (msg-send @ch v) (msg-send @ch v) (state-set @ch.count 1))"),
      parse("(defun fine (@ch v) (msg-send ch v) (state-set @{ch}.count 1) (<- @chx 1) @v)"),
      parse("(defun outer (@in) (lambda (@in) in))"), parse("(<- f (lambda (@p) @p))")};
  const std::vector<std::string> w = path_param_warnings(programs);
  ASSERT_EQ(w.size(), 3u);
  EXPECT_EQ(w[0], "send: @ch in the body is the state node \"ch\", not the parameter @ch: write ch "
                  "for its path, or @{ch} for its node");
  EXPECT_EQ(w[1], "send: @ch.count in the body is the state node \"ch.count\", not one under the "
                  "parameter @ch: write @{ch}.count");
  EXPECT_EQ(w[2], "a lambda: @p in the body is the state node \"p\", not the parameter @p: write p "
                  "for its path, or @{p} for its node");
}

// The clew sugar (Joe, 2026-12-20; docs/STATE_EXEC_GRAMMAR.md, "Indexing and groups"): x[i] is
// (at x i), a place as nth and get-attr are; @a.{i} joins its segments; a string is no longer a
// place, and its error says what to write instead.
TEST_P(AssignFormsTest, AnIndexIsAPlace) {
  EXPECT_EQ(text_of("(begin (<- l (list 1 2 3)) (<- l[1] 9) l)"), "(1 9 3)");
  EXPECT_EQ(text_of("(begin (<- d (dict)) (<- d[\"k\"] 4) d[\"k\"])"), "4");
  EXPECT_EQ(text_of("(begin (<- m (list (list 1 2) (list 3 4))) (<- m[1, 0] 0xFF) m)"),
            "((1 2) (255 4))");
  EXPECT_EQ(text_of("(begin (<- m (list (dict))) (<- m[0][\"w\"] 640) m[0, \"w\"])"), "640");
  EXPECT_EQ(text_of("(begin (<- l (list 0)) (<- l[0] 8))"), "8") << "<- returns the value";
  EXPECT_EQ(text_of("(begin (<- l (list 5 6)) (<- i 0) l[+ i 1])"), "6");
  EXPECT_EQ(text_of("(begin (<- l (list 1 2)) (<- (at l 0) 7) (at l 0))"), "7");
  EXPECT_ERROR("(<- @t.l[0] 1)", "TypeError", "would change a copy");
  EXPECT_ERROR("(<- '(1 2)[0] 1)", "TypeError", "would change the program");
  EXPECT_ERROR("(begin (<- l (list 1)) l[1])", "IndexError", "index 1 is out of range");
  EXPECT_ERROR("(begin (<- l (list 1)) l[-1])", "IndexError", "index -1 is out of range");
  EXPECT_ERROR("(begin (<- d (dict)) d[\"k\"])", "KeyError", "key 'k' not found");
  EXPECT_ERROR("(begin (<- l (list 1)) l[\"k\"])", "TypeError", "at");
  EXPECT_ERROR("(begin (<- n 5) n[0])", "TypeError", "can't index int");
  EXPECT_ERROR("(begin (<- n 5) (<- n[0] 1))", "TypeError", "can't index int");
  EXPECT_ERROR("(<- (at l) 1)", "TypeError", "at takes what it indexes and an index");
}

TEST_P(AssignFormsTest, APathSegmentInBracesIsAValue) {
  EXPECT_EQ(text_of("(begin (<- i 3) (<- @t.row.{i} 7) (ref \"t.row.3\"))"), "7");
  EXPECT_EQ(text_of("(begin (<- i 2) @t.row.{+ i 1})"), "7");
  EXPECT_EQ(root()("t.row.3").valueTypeName(), "int");
  EXPECT_EQ(text_of("(begin (<- @cur.k \"row\") @t.{@cur.k}.3)"), "7");
  EXPECT_EQ(text_of("(begin (<- p \"t.row.3\") @{p})"), "7");
}

// ++x, --x, x++ and x-- (Joe, 2026-12-25): C's values, ++x the new and x++ the old, on a name, a
// state node and an element.
TEST_P(AssignFormsTest, StepsGiveCsValues) {
  EXPECT_EQ(text_of("(begin (<- i 5) (list (post++ i) i (++ i) i (post-- i) (-- i) i))"),
            "(5 6 7 7 7 5 5)");
  // Joined; arguments run left to right, so i++ + i++ is defined.
  EXPECT_EQ(text_of("(begin (<- i 1) (list (+ i++ i++) i))"), "(3 3)");
  EXPECT_EQ(text_of("(begin (<- f 1.5) (list f++ f))"), "(1.5 2.5)");
  // In a function, n++ changes n where it is bound.
  EXPECT_EQ(text_of("(begin (<- n 0) (defun bump () n++) (bump) (bump) n)"), "2");
  EXPECT_ERROR("(begin (<- m 9223372036854775807) m++)", "ArithmeticError", "integer overflow");
  EXPECT_ERROR("(begin (<- s \"a\") s++)", "TypeError", "not a number");
  EXPECT_ERROR("nobody++", "NameError", "'nobody' isn't bound");
  EXPECT_ERROR("(post++ 5)", "TypeError", "post++: can't assign to 5");
  EXPECT_ERROR("(++ x y)", "TypeError", "++: expected one place, got 2");
  EXPECT_ERROR("(-- \"t.n\")", "TypeError", "--: a string isn't a place");
}

TEST_P(AssignFormsTest, StepsOnAStateNodeAreOneAtomicUpdate) {
  EXPECT_EQ(text_of("(list @t.n++ ++@t.n)"), "(0 2)") << "a node never written counts as 0";
  EXPECT_EQ(root()("t.n").value(), "2");
  EXPECT_EQ(text_of("(list @t.n-- --@t.n)"), "(2 0)");
  EXPECT_EQ(text_of("(begin (<- k \"n\") (list @t.{k}++ @t.{k}++))"), "(0 1)");
  EXPECT_EQ(root()("t.n").value(), "2");
  root()("t.c").value(5);
  EXPECT_EQ(text_of("(list @t.c++ @t.c)"), "(5 6)");
  EXPECT_EQ(root()("t.c").valueTypeName(), "int") << "an int counter stays an int";
  // A segment's @path is read, as in any (ref seg ...), and the call form takes @path as the path.
  EXPECT_EQ(text_of("(begin (<- @t.key \"r\") (list @t.{@t.key}++ ++(ref \"t\" @t.key)))"),
            "(0 2)");
  EXPECT_EQ(root()("t.r").value(), "2");
  EXPECT_EQ(text_of("(list (state-fetch-incr @t.r) (state-incr @t.r 5) @t.r)"), "(2 8 \"8\")")
      << "both give numbers; the node has no type, so it reads as text";
  EXPECT_EQ(text_of("(state-fetch-incr @t.made)"), "0") << "the path, not the node's value";
  EXPECT_EQ(root()("t.made").value(), "1");
}

TEST_P(AssignFormsTest, StepsOnAnElement) {
  EXPECT_EQ(text_of("(begin (<- xs (list 1 2)) (list xs[0]++ ++xs[1] xs))"), "(1 3 (2 3))");
  EXPECT_EQ(text_of("(begin (<- d (dict \"w\" 640)) "
                    "(list d[\"w\"]-- (-- (get-attr d \"w\")) (get-attr d \"w\")))"),
            "(640 638 638)");
  EXPECT_EQ(text_of("(begin (<- r (list (list 0 0) (list 0 0))) (<- x 1) (<- y 0) r[x, y]++ "
                    "++r[x, y] (++ (nth (nth r 0) 1)) r)"),
            "((0 1) (2 0))");
  EXPECT_ERROR("(post++ (at '(1 2) 0))", "TypeError", "would change the program");
  EXPECT_ERROR("(begin (<- xs (list \"a\")) xs[0]++)", "TypeError", "not a number");
}

TEST_P(AssignFormsTest, AStringIsNotAPlace) {
  EXPECT_ERROR("(<- \"ui.page\" 2)", "TypeError", "write @ui.page <- value");
  EXPECT_ERROR("(<- \"ui.page\" 2)", "TypeError", "(<- (ref \"ui.page\") value)");
  EXPECT_ERROR("(<- \"a b\" 2)", "TypeError", "write @\"a b\" <- value");
  EXPECT_FALSE(root().findThroughLinksShared("ui.page")) << "nothing written";
}

TEST_P(AssignFormsTest, TheCSpellingsAreTheSameFunctionsAndForms) {
  EXPECT_EQ(text_of("(list (<< 1 4) (>> 256 4) (& 12 10) (| 12 10) (^ 12 10) (~ 0))"),
            "(16 16 8 14 6 -1)");
  EXPECT_EQ(text_of("(list (== 1 1) (== 1 2) ~0 ~(| 1 2))"), "(#t #f -1 -4)");
  // && and || are and and or: they stop at the first value that decides them.
  EXPECT_EQ(text_of("(&& nil (car nil))"), "#f");
  EXPECT_EQ(text_of("(|| 1 (car nil))"), "1");
  EXPECT_EQ(text_of("(&& 1 2)"), "2");
  EXPECT_EQ(text_of("(|| nil 0)"), "0");
}

TEST_P(AssignFormsTest, TheIntrinsicsAreCallableByName) {
  EXPECT_EQ(text_of("(state-put \"t.n\" 12)"), "12");
  EXPECT_EQ(text_of("(state-ref \"t.n\")"), "12");
  EXPECT_EQ(root()("t.n").valueTypeName(), "int");
  // Their arity errors are expect_exact's, as every intrinsic's are.
  EXPECT_ERROR("(state-ref \"a\" \"b\")", "state-ref", "expected 1 argument");
  EXPECT_ERROR("(state-put \"a\")", "state-put", "expected 2 argument");
}

TEST(AssignFormsSteps, EachFormTakesTheStepsOfTheCallItStandsFor) {
  cvc::app app;
  scheduler sched;
  memory_tracker tracker;
  intrinsics_context ictx;
  ictx.sched = &sched;
  ictx.root = &cvc::state::instance(app);
  ictx.tracker = &tracker;
  const auto steps = [&](const std::string &script) {
    environment_ptr env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
    stackless_evaluator ev(env);
    evaluator_state st = ev.create_state(script);
    while (!ev.step(st)) {
    }
    EXPECT_TRUE(st.done) << script;
    return st.stats.get_step_count();
  };
  EXPECT_EQ(steps("(<- x (+ 1 2))"), steps("(set x (+ 1 2))"));
  EXPECT_EQ(steps("(begin (<- x 0) (defun f () (<<- x 1)) (f))"),
            steps("(begin (<- x 0) (defun f () (set x 1)) (f))"));
  EXPECT_EQ(steps("(<- @t.a (+ 1 2))"), steps("(state-put \"t.a\" (+ 1 2))"));
  EXPECT_EQ(steps("(ref \"t.a\")"), steps("(state-ref \"t.a\")"));
  // More segments, more arguments: (ref "t" "a") steps as a two-argument call does.
  EXPECT_EQ(steps("(ref \"t\" \"a\")"), steps("(list \"t\" \"a\")"));
  EXPECT_EQ(steps("(<- (ref \"t\" \"a\") 1)"), steps("(list \"t\" \"a\" 1)"));
  EXPECT_EQ(steps("(begin (<- l (list 1)) (<- (nth l 0) 2))"),
            steps("(begin (<- l (list 1)) (set-nth l 0 2))"));
  EXPECT_EQ(steps("(begin (<- d (dict)) (<- (get-attr d \"k\") 2))"),
            steps("(begin (<- d (dict)) (set-attr d \"k\" 2))"));
  // ++x and x++ step as the calls they stand for, the delta (1 or -1) their last argument.
  EXPECT_EQ(steps("(++ @t.a)"), steps("(state-incr \"t.a\" 1)"));
  EXPECT_EQ(steps("@t.a++"), steps("(state-fetch-incr \"t.a\" 1)"));
  EXPECT_EQ(steps("(begin (<- l (list 1)) l[0]++)"),
            steps("(begin (<- l (list 1)) (fetch-incr-at l 0 1))"));
}

TEST(StateRefAndPut, AValueIsReadAsItsTypeSays) {
  const auto of = [](const char *type, const char *text) {
    return to_string(typed_value_of(type, text));
  };
  EXPECT_EQ(of("int", "-12"), "-12");
  EXPECT_EQ(of("unsigned long long", "18446744073709551615"), "\"18446744073709551615\"")
      << "beyond an int64 stays text";
  EXPECT_EQ(of("int", "12x"), "\"12x\"") << "text not of its type stays text";
  EXPECT_TRUE(std::holds_alternative<double>(typed_value_of("double", "3").v)) << "a float type";
  EXPECT_EQ(of("float", "0.25"), "0.25");
  EXPECT_EQ(of("bool", "TRUE"), "#t");
  EXPECT_EQ(of("bool", "0"), "#f");
  EXPECT_EQ(of("char", "a"), "\"a\"");
  EXPECT_EQ(of("std::string", "5"), "\"5\"");
  EXPECT_EQ(of("", "5"), "\"5\"") << "a node never typed is text";
}

TEST(StateRefAndPut, AValueIsWrittenAsTheNodesTypeOrItsOwn) {
  const auto put = [](const char *node_type, value_t v) {
    const auto [text, type] = state_put_text(node_type, v);
    return text + " " + type;
  };
  EXPECT_EQ(put("", value_t(int64_t{5})), "5 int");
  EXPECT_EQ(put("", value_t(int64_t{1} << 40)), "1099511627776 int64");
  EXPECT_EQ(put("int", value_t(int64_t{1} << 40)), "1099511627776 int64") << "doesn't fit";
  EXPECT_EQ(put("long long", value_t(int64_t{1} << 40)), "1099511627776 long long");
  EXPECT_EQ(put("double", value_t(int64_t{3})), "3 double");
  EXPECT_EQ(put("int", value_t(2.5)), "2.5 double");
  EXPECT_EQ(put("", value_t(0.1)), "0.1 double");
  EXPECT_EQ(put("", value_t(true)), "1 bool");
  EXPECT_EQ(put("bool", value_t(false)), "0 bool");
  EXPECT_EQ(put("bool", nil_value()), "0 bool");
  EXPECT_EQ(put("", nil_value()), " std::string");
  EXPECT_EQ(put("char", value_t(std::string("a"))), "a char");
  EXPECT_EQ(put("char", value_t(std::string("ab"))), "ab std::string");
  EXPECT_EQ(put("int", value_t(std::string("5"))), "5 std::string") << "a string is text";
  EXPECT_THROW(put("", value_t(std::make_shared<std::vector<value_t>>())), dsl_error);
}
