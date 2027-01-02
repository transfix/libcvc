/// @file state_exec_stdlib_test.cpp
/// @brief The stdlib modules (string, bytes, math, collections) reached from DSL programs, the
/// shared frozen scope they live in, the per-call allocation limit, and the materializers' work
/// as sliced data steps.

#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/heap.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stdlib.h>
#include <cvc/state/state_exec/types.h>
#include <gtest/gtest.h>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace cvc::state_exec;

namespace {

// A result as text: a string bare, anything else as to_string() prints it.
std::string show(const std::optional<value_t> &r) {
  if (!r)
    return "<no result>";
  if (auto *s = std::get_if<std::string>(&r->v))
    return *s;
  return to_string(*r);
}

// Run a script to completion on the sync scheduler with its default environment. A program's
// error comes back as the dsl_exception its process failed with (raise_exit_exception).
std::string run_sync(const std::string &script, execute_options opts = {},
                     cvc::state *root = nullptr, const std::string &id = {}) {
  scheduler sched;
  if (root) {
    sched.set_watch_root(root);
    sched.set_id(id);
    sched.load_settings();
  }
  const int pid = sched.execute(script, opts);
  sched.run();
  sched.raise_exit_exception(pid);
  return show(sched.get_result(pid));
}

// Same on the async scheduler (the app's exec scheduler type). A program's error fails the
// process; it comes back through `error`, as "Class: message".
std::string run_async(const std::string &script, std::string *error, execute_options opts = {},
                      cvc::state *root = nullptr) {
  async_scheduler sched;
  if (root)
    sched.set_watch_root(root);
  const int pid = sched.execute(script, opts);
  sched.sync_run();
  *error = sched.get_exit_error(pid).value_or("");
  return show(sched.get_result(pid));
}

// The message of the runtime_error `f` throws, or "" when it doesn't throw.
template <class F> std::string thrown(F &&f) {
  try {
    f();
  } catch (const std::runtime_error &e) {
    return e.what();
  }
  return "";
}

// A list just over the 16 MiB default, as a collections.range length.
std::string over_default_elements() {
  return std::to_string(kDefaultMaxAllocBytes / sizeof(value_t) + 1);
}

// Call the stdlib function `fn` with `args`, in `ctx` (null: no context).
value_t call(const char *fn, std::vector<value_t> args, exec_context *ctx = nullptr) {
  const stdlib_registry reg;
  const native_fn *f = reg.lookup_qualified(fn);
  if (!f)
    throw std::logic_error(std::string("no stdlib function ") + fn);
  return (*f)(call_args(std::span<const value_t>(args.data(), args.size()), ctx));
}

} // namespace

// --- reachable from programs ---------------------------------------------------------------

TEST(StdlibReachTest, SyncSchedulerCallsStringLength) {
  EXPECT_EQ(run_sync("(string.length \"x\")"), "1");
  EXPECT_EQ(run_sync("(string.length \"caf\xC3\xA9\")"), "4"); // codepoints, not bytes
}

TEST(StdlibReachTest, AsyncSchedulerCallsStringLength) {
  std::string err;
  EXPECT_EQ(run_async("(string.length \"caf\xC3\xA9\")", &err), "4");
  EXPECT_EQ(err, "");
}

TEST(StdlibReachTest, EveryModuleIsReachable) {
  EXPECT_EQ(run_sync("(string.upper \"go\")"), "GO");
  EXPECT_EQ(run_sync("(bytes.length (string.encode \"caf\xC3\xA9\"))"), "5");
  EXPECT_EQ(run_sync("(bytes.decode (string.encode \"ok\"))"), "ok");
  EXPECT_EQ(run_sync("(math.floor 3.7)"), "3");
  EXPECT_EQ(run_sync("(collections.reverse (list 1 2 3))"), "(3 2 1)");
  // map/filter/reduce take a native function (a builtin or a stdlib function).
  EXPECT_EQ(run_sync("(collections.reduce (list 1 2 3) + 0)"), "6");
  EXPECT_EQ(run_sync("(collections.map (list -1 2 -3) math.abs)"), "(1 2 3)");
}

TEST(StdlibReachTest, BuiltinsKeepTheirUnqualifiedNames) {
  // The stdlib names are all module-qualified, so the builtins of the same short name stay.
  EXPECT_EQ(run_sync("(length (list 1 2 3))"), "3");
  EXPECT_EQ(run_sync("(collect (range 3))"), "(0 1 2)");
}

TEST(StdlibReachTest, ExplicitEnvironmentFromMakeDefaultEnvironment) {
  // Hosts that build their own environment (Ariadne, pycvc) start from
  // make_default_environment(), so they reach the stdlib the same way.
  scheduler sched;
  execute_options opts;
  opts.env = builtins::make_default_environment();
  const int pid = sched.execute(std::string("(string.substring \"caf\xC3\xA9s\" 3 1)"), opts);
  sched.run();
  EXPECT_EQ(show(sched.get_result(pid)), "\xC3\xA9");
}

// --- a frozen scope of each environment's own -----------------------------------------------

TEST(StdlibSharedScopeTest, EachDefaultEnvironmentLinksItsOwnScope) {
  const environment_ptr scope = stdlib_registry::make_scope();
  ASSERT_TRUE(scope);
  EXPECT_TRUE(scope->frozen);
  EXPECT_NE(stdlib_registry::make_scope(), scope); // a new one each call: none is shared

  auto a = builtins::make_default_environment();
  auto b = builtins::make_default_environment();
  ASSERT_TRUE(a->outer);
  ASSERT_TRUE(b->outer);
  EXPECT_TRUE(a->outer->frozen);
  EXPECT_NE(a->outer, b->outer) << "two environments share a stdlib scope";
  // Not copied into the environment: it doesn't bind the name itself, its stdlib scope does.
  EXPECT_EQ(a->bindings.count("string.length"), 0u);
  ASSERT_NE(a->lookup("string.length"), nullptr);
  EXPECT_EQ(a->lookup("string.length"), a->outer->lookup("string.length"));

  // Every function of every module is in it.
  const stdlib_registry reg;
  for (const std::string &module : {"string", "bytes", "math", "collections", "volume", "mesh"})
    for (const std::string &fn : reg.list_functions(module))
      EXPECT_NE(scope->lookup(fn), nullptr) << fn;
}

// Two apps' frozen builtins (what their groups extend) are their own, each over a stdlib scope of
// its own; one app asking again gets its one scope. A later app, made after the first is gone,
// gets a new scope too.
TEST(StdlibSharedScopeTest, EachAppHasItsOwnFrozenBuiltins) {
  environment_ptr first_scope;
  {
    cvc::app a;
    cvc::app b;
    const environment_ptr fa = frozen_builtins(a);
    const environment_ptr fb = frozen_builtins(b);
    ASSERT_TRUE(fa && fb);
    EXPECT_TRUE(fa->frozen);
    EXPECT_EQ(frozen_builtins(a), fa) << "one per app";
    EXPECT_NE(fa, fb) << "two apps share frozen builtins";
    ASSERT_TRUE(fa->outer && fb->outer);
    EXPECT_NE(fa->outer, fb->outer) << "two apps share a stdlib scope";
    first_scope = fa;
  }
  cvc::app later;
  EXPECT_NE(frozen_builtins(later), first_scope);
  EXPECT_EQ(first_scope.use_count(), 1) << "the app that made it kept no other reference";
}

TEST(StdlibSharedScopeTest, SetShadowsInsteadOfWritingTheSharedScope) {
  EXPECT_EQ(run_sync("(begin (set string.length 42) string.length)"), "42");
  // Another program (another scheduler) still sees the real function.
  EXPECT_EQ(run_sync("(string.length \"ab\")"), "2");
  auto env = builtins::make_default_environment();
  ASSERT_NE(env->lookup("string.length"), nullptr);
  EXPECT_TRUE(std::holds_alternative<native_fn>(env->lookup("string.length")->v));
}

TEST(StdlibSharedScopeTest, DefunShadowsAStdlibName) {
  EXPECT_EQ(run_sync("(begin (defun string.upper (s) \"mine\") (string.upper \"x\"))"), "mine");
  EXPECT_EQ(run_sync("(string.upper \"x\")"), "X");
}

TEST(StdlibSharedScopeTest, SetExistingShadowsInOutermostUnfrozenScope) {
  auto env = builtins::make_default_environment();
  auto inner = environment::extend(env);
  inner->set_existing("math.pi", value_t{int64_t{3}});
  EXPECT_EQ(inner->bindings.count("math.pi"), 0u); // not in the scope it was called on
  ASSERT_EQ(env->bindings.count("math.pi"), 1u);   // shadowed one level below the stdlib scope
  EXPECT_EQ(std::get<int64_t>(env->bindings["math.pi"].v), 3);
  EXPECT_TRUE(std::holds_alternative<native_fn>(env->outer->lookup("math.pi")->v));
  // A name bound in an unfrozen scope is still updated where it is.
  inner->set("x", value_t{int64_t{1}});
  inner->set_existing("x", value_t{int64_t{2}});
  EXPECT_EQ(std::get<int64_t>(inner->bindings["x"].v), 2);
}

TEST(StdlibSharedScopeTest, WritingAFrozenScopeThrows) {
  const environment_ptr scope = stdlib_registry::make_scope();
  EXPECT_THROW(scope->set_existing("math.pi", value_t{}), std::logic_error);
  EXPECT_THROW(scope->set("math.pi", value_t{}), std::logic_error);
  EXPECT_THROW(stdlib_registry().import_module("math", scope), std::logic_error);
}

// --- per-call allocation limit --------------------------------------------------------------

TEST(StdlibAllocLimitTest, DefaultLimitStopsAHugeRange) {
  const std::string err = thrown([] { run_sync("(collections.range 1000000000)"); });
  EXPECT_NE(err.find("collections.range"), std::string::npos) << err;
  EXPECT_NE(err.find("allocation limit"), std::string::npos) << err;

  std::string async_err;
  run_async("(collections.range 1000000000)", &async_err);
  EXPECT_NE(async_err.find("collections.range"), std::string::npos) << async_err;

  // Just over the default fails, a normal size works.
  EXPECT_NE(thrown([] { run_sync("(collections.range " + over_default_elements() + ")"); }), "");
  EXPECT_EQ(run_sync("(collections.range 5)"), "(0 1 2 3 4)");
}

TEST(StdlibAllocLimitTest, CheckedAgainstWhatIsLeftOfMaxMemory) {
  execute_options opts;
  opts.max_memory = 64 * 1024; // the whole budget is under the size of 10000 elements
  const std::string err = thrown([&] { run_sync("(collections.range 10000)", opts); });
  EXPECT_NE(err.find("allocation limit"), std::string::npos) << err;
  std::string async_err;
  run_async("(collections.range 10000)", &async_err, opts);
  EXPECT_NE(async_err.find("allocation limit"), std::string::npos) << async_err;
  EXPECT_EQ(run_sync("(collections.range 3)", opts), "(0 1 2)");
}

TEST(StdlibAllocLimitTest, TreeSettingResolvesPerSchedulerThenDefaults) {
  cvc::app app;
  auto &root = cvc::state::instance(app);
  root("state_exec.defaults.limits.max_alloc_bytes").value("4096");
  EXPECT_EQ(max_alloc_bytes_from_state(root, "s1"), 4096u);
  root("state_exec.schedulers.s1.limits.max_alloc_bytes").value("8192");
  EXPECT_EQ(max_alloc_bytes_from_state(root, "s1"), 8192u);
  EXPECT_EQ(max_alloc_bytes_from_state(root, "s2"), 4096u);
  root("state_exec.schedulers.s2.limits.max_alloc_bytes").value("lots"); // skipped
  EXPECT_EQ(max_alloc_bytes_from_state(root, "s2"), 4096u);

  // The sync scheduler reads it in load_settings() and publishes the effective value.
  scheduler sched;
  sched.set_watch_root(&root);
  sched.set_id("s1");
  sched.load_settings();
  EXPECT_EQ(sched.max_alloc_bytes(), 8192u);
  EXPECT_EQ(root("state_exec.schedulers.s1.limits.max_alloc_bytes").value(), "8192");
  EXPECT_NE(thrown([&] { run_sync("(collections.range 1000)", {}, &root, "s1"); }), "");

  // The async scheduler reads the defaults key on every submission.
  std::string err;
  run_async("(collections.range 1000)", &err, {}, &root);
  EXPECT_NE(err.find("allocation limit"), std::string::npos) << err;
  root("state_exec.defaults.limits.max_alloc_bytes").value(std::to_string(1 << 20));
  EXPECT_EQ(run_async("(length (collections.range 1000))", &err, {}, &root), "1000");
  EXPECT_EQ(err, "");
}

TEST(StdlibAllocLimitTest, ZeroMeansNoLimitOfItsOwn) {
  cvc::app app;
  auto &root = cvc::state::instance(app);
  root("state_exec.defaults.limits.max_alloc_bytes").value("0");
  const std::string n = over_default_elements();
  EXPECT_EQ(run_sync("(length (collections.range " + n + "))", {}, &root), n);
  std::string err;
  EXPECT_EQ(run_async("(length (collections.range " + n + "))", &err, {}, &root), n);
  EXPECT_EQ(err, "");
  // max_memory still bounds it.
  execute_options opts;
  opts.max_memory = 1 << 20;
  EXPECT_NE(thrown([&] { run_sync("(collections.range " + n + ")", opts, &root); }), "");
}

TEST(StdlibAllocLimitTest, GuardsNestAndOnlyTighten) {
  exec_context ctx;
  EXPECT_EQ(eval_alloc_limit(&ctx), std::optional<std::size_t>(kDefaultMaxAllocBytes));
  EXPECT_EQ(eval_alloc_limit(nullptr), std::optional<std::size_t>(kDefaultMaxAllocBytes));
  {
    eval_alloc_guard unlimited(ctx, std::nullopt);
    EXPECT_EQ(eval_alloc_limit(&ctx), std::nullopt);
    {
      eval_alloc_guard outer(ctx, 100);
      EXPECT_EQ(eval_alloc_limit(&ctx), std::optional<std::size_t>(100));
      eval_alloc_guard looser(ctx, 1000);
      EXPECT_EQ(eval_alloc_limit(&ctx), std::optional<std::size_t>(100));
      eval_alloc_guard none(ctx, std::nullopt);
      EXPECT_EQ(eval_alloc_limit(&ctx), std::optional<std::size_t>(100));
      // Another context's limit is its own.
      exec_context other;
      EXPECT_EQ(eval_alloc_limit(&other), std::optional<std::size_t>(kDefaultMaxAllocBytes));
    }
    EXPECT_EQ(eval_alloc_limit(&ctx), std::nullopt);
  }
  EXPECT_EQ(eval_alloc_limit(&ctx), std::optional<std::size_t>(kDefaultMaxAllocBytes));
}

TEST(StdlibAllocLimitTest, EveryGrowingResultIsChecked) {
  // Each of these builds a result bigger than any one argument; under a 64-byte limit each
  // throws naming itself, before allocating.
  const value_t s(std::string(40, 'a'));
  const value_t big(std::string(100, 'a'));
  const value_t three = make_list({int64_t(1), int64_t(2), int64_t(3)});
  const value_t nested = make_list({three, three, three});
  auto d1 = std::make_shared<std::vector<std::pair<std::string, value_t>>>();
  d1->emplace_back("a", value_t(int64_t(1)));
  auto d2 = std::make_shared<std::vector<std::pair<std::string, value_t>>>();
  d2->emplace_back("b", value_t(int64_t(2)));
  exec_context ctx;
  const auto concat = [&ctx](std::vector<value_t> args) {
    return builtin_str_concat(call_args(std::span<const value_t>(args.data(), args.size()), &ctx));
  };
  const auto call_in = [&ctx](const char *fn, std::vector<value_t> args) {
    return call(fn, std::move(args), &ctx);
  };

  eval_alloc_guard tight(ctx, 64);
  EXPECT_NE(thrown([&] {
              call_in("string.split", {big, value_t(std::string(""))});
            }).find("string.split"),
            std::string::npos);
  EXPECT_NE(thrown([&] {
              call_in("string.join", {make_list({s, s}), value_t(std::string(""))});
            }).find("string.join"),
            std::string::npos);
  EXPECT_NE(thrown([&] {
              call_in("string.replace", {s, value_t(std::string("a")), s});
            }).find("string.replace"),
            std::string::npos);
  EXPECT_NE(thrown([&] {
              call_in("bytes.concat",
                      {make_bytes(std::string(40, 'x')), make_bytes(std::string(40, 'x'))});
            }).find("bytes.concat"),
            std::string::npos);
  EXPECT_NE(thrown([&] {
              call_in("collections.range", {value_t(int64_t(100))});
            }).find("collections.range"),
            std::string::npos);
  EXPECT_NE(thrown([&] { call_in("collections.zip", {three, three}); }).find("collections.zip"),
            std::string::npos);
  EXPECT_NE(thrown([&] { call_in("collections.flatten", {nested}); }).find("collections.flatten"),
            std::string::npos);
  EXPECT_NE(thrown([&] {
              call_in("collections.dict-merge", {value_t(d1), value_t(d2)});
            }).find("collections.dict-merge"),
            std::string::npos);
  EXPECT_NE(thrown([&] { concat({s, s}); }).find("str-concat"), std::string::npos);
  const auto env = builtins::make_default_environment();
  const value_t hundred(int64_t(100));
  const value_t gen = std::get<native_fn>(env->lookup("range")->v)(std::span(&hundred, 1));
  const native_fn &collect = std::get<native_fn>(env->lookup("collect")->v);
  EXPECT_NE(thrown([&] { collect(call_args(std::span(&gen, 1), &ctx)); }).find("collect"),
            std::string::npos);

  // Results that fit still work under the same limit.
  EXPECT_EQ(show(call_in("string.replace", {value_t(std::string("hello")),
                                            value_t(std::string("l")), value_t(std::string("r"))})),
            "herro");
  EXPECT_EQ(show(concat({value_t(std::string("ab")), value_t(std::string("cd"))})), "abcd");
}

// --- behaviour kept or fixed by the rewrites -------------------------------------------------

TEST(StdlibBehaviourTest, ReplaceIsNonOverlappingLeftToRight) {
  EXPECT_EQ(run_sync("(string.replace \"hello\" \"l\" \"r\")"), "herro");
  EXPECT_EQ(run_sync("(string.replace \"aaa\" \"a\" \"bb\")"), "bbbbbb");
  EXPECT_EQ(run_sync("(string.replace \"aaaa\" \"aa\" \"b\")"), "bb");
  EXPECT_EQ(run_sync("(string.replace \"abc\" \"x\" \"y\")"), "abc");
  EXPECT_EQ(run_sync("(string.replace \"abc\" \"\" \"y\")"), "abc");
}

TEST(StdlibBehaviourTest, SplitAndJoinRoundTrip) {
  EXPECT_EQ(run_sync("(string.split \"a,b,,c\" \",\")"), "(\"a\" \"b\" \"\" \"c\")");
  EXPECT_EQ(run_sync("(string.join (string.split \"a,b,,c\" \",\") \"-\")"), "a-b--c");
  EXPECT_EQ(run_sync("(length (string.split \"caf\xC3\xA9\" \"\"))"), "4");
}

TEST(StdlibBehaviourTest, RangeCountsWithoutOverflow) {
  EXPECT_EQ(run_sync("(collections.range 2 5)"), "(2 3 4)");
  EXPECT_EQ(run_sync("(collections.range 5 0 -2)"), "(5 3 1)");
  EXPECT_EQ(run_sync("(collections.range 0 10 3)"), "(0 3 6 9)");
  EXPECT_EQ(run_sync("(collections.range 5 5)"), "()");
  EXPECT_EQ(run_sync("(collections.range 5 0)"), "()");
  // The old loop overflowed past INT64_MAX here; the count-based one stops.
  EXPECT_EQ(run_sync("(collections.range 9223372036854775806 9223372036854775807 10)"),
            "(9223372036854775806)");
  EXPECT_EQ(run_sync("(collections.range -9223372036854775807 -9223372036854775808 -5)"),
            "(-9223372036854775807)");
}

TEST(StdlibBehaviourTest, FlattenAndZip) {
  EXPECT_EQ(run_sync("(collections.flatten (list (list 1 2) 3 (list 4)))"), "(1 2 3 4)");
  EXPECT_EQ(run_sync("(collections.zip (list 1 2 3) (list \"a\" \"b\"))"), "((1 \"a\") (2 \"b\"))");
}

// --- sliced work on the executor -------------------------------------------------------------
// The materializers (string.split/join/replace/encode, bytes.slice/concat/decode, collections.*)
// do their work as data jobs: a slice per scheduler step (data.step_nodes), counted against
// max_steps/max_time as data steps, and the functions collections.map/filter/reduce call run as
// the process's own frames.

namespace {

// A sync scheduler slicing deep-data work `slice` nodes a step (0 = not at all).
struct sliced_scheduler {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  scheduler sched;

  explicit sliced_scheduler(std::size_t slice) {
    root("state_exec.defaults.data.step_nodes").value(std::to_string(slice));
    sched.set_watch_root(&root);
    sched.load_settings();
  }

  // Run `script` to completion: its result shown, and its process's info.
  std::pair<std::string, process_info> run(const std::string &script, execute_options opts = {}) {
    const int pid = sched.execute(script, opts);
    sched.run();
    sched.raise_exit_exception(pid); // a program's error, as run_sync reports it
    return {show(sched.get_result(pid)), *sched.get_process_info(pid)};
  }
};

// Each sliced function, and the ways a job calls a function, on inputs that need many slices
// of a few nodes.
const char *const kSlicedScripts[] = {
    "(string.split \"a,b,,c,\" \",\")",
    "(string.split \"one two  three\")",
    "(string.split \"\" \",\")",
    "(string.split \"caf\xC3\xA9 \xE2\x82\xAC\" \"\")",
    "(string.split (string.join (collections.map (collections.range 500) str) \"::\") \"::\")",
    "(string.join (collections.map (collections.range 400) str) \", \")",
    "(string.replace (string.join (collections.map (collections.range 300) str) \"-\") \"1\" "
    "\"<one>\")",
    "(string.replace \"aaaa\" \"aa\" \"b\")",
    "(string.replace \"abc\" \"x\" \"y\")",
    "(bytes.length (string.encode (string.join (collections.map (collections.range 3000) str) "
    "\"\")))",
    "(bytes.decode (bytes.slice (string.encode \"hello, w\xC3\xB6rld\") 7))",
    "(bytes.decode (bytes.concat (string.encode \"ab\") (string.encode \"\") (string.encode "
    "\"cd\")))",
    "(collections.map (collections.range 60) (lambda (x) (* x x)))",
    "(collections.map (list (list 1 2) (list 3)) (lambda (xs) (collections.map xs (lambda (x) (* "
    "10 x)))))",
    "(collections.map (list (collections.range 300) (list 1)) str)",
    "(collections.map (list 1 -2 3) (lambda (x) (if (< x 0) (return 0) x)))",
    "(collections.map (list 2 3) (lambda (n) (begin (set i 0) (while t (begin (set i (+ i 1)) "
    "(if (= i n) (break (* i 10)) nil))))))",
    "(collect (generator (lambda () (yield (collections.map (list 1 2) (lambda (x) (+ x 1)))))))",
    "(collections.filter (collections.range 200) (lambda (x) (= (% x 7) 0)))",
    "(collections.filter (list (list 1 2) (list 3) (list 1 2)) (lambda (x) (= x (list 1 2))))",
    "(collections.reduce (collections.range 1000) + 0)",
    "(collections.reduce (collections.range 10) (lambda (acc x) (cons x acc)) (list))",
    "(collections.zip (collections.range 300) (collections.range 5 400))",
    "(collections.flatten (list (collections.range 300) 1 (list) (collections.range 3)))",
    "(collections.sort (collections.map (collections.range 300) (lambda (x) (% (* x 37) 101))))",
    "(collections.sort (list \"pear\" \"apple\" \"fig\" 3 1.5 2))",
    "(collections.sort-by (collections.map (collections.range 300) (lambda (x) (list (% (* x 37) "
    "101) x))) 0)",
    "(collections.sort-by (collections.map (collections.range 300) (lambda (x) (dict \"v\" "
    "(string.join (list \"b\" (str (% x 17))) \"\")))) \"v\" t)",
    "(collections.reverse (collections.range 300))",
    "(collections.unique (collections.map (collections.range 300) (lambda (x) (% x 17))))",
    "(collections.unique (list (list 1 2) (list 1 2) (list 1 (list 2)) (list 1 (list 2))))",
    "(collections.dict-keys (dict \"a\" 1 \"b\" 2))",
    "(collections.dict-values (dict \"a\" 1 \"b\" 2))",
    "(collections.dict-merge (dict \"a\" 1 \"b\" 2 \"a\" 9) (dict \"b\" 3 \"c\" 4 \"c\" 5))",
    // The builtins that call a function take a DSL function too.
    "(apply (lambda (a b) (+ a b)) (list 1 2))",
    "(apply (lambda (x) (return (* x 2))) (list 21))",
    "(apply collections.map (list (list 1 2) (lambda (x) (* x 3))))",
    "(collections.map (list (list 1 2) (list 3 4 5)) (lambda (xs) (apply + xs)))",
    "(begin (set o (dict \"__class__\" (dict \"inc\" (lambda (self x) (+ x 1))))) (send o \"inc\" "
    "41))",
};

} // namespace

TEST(StdlibSlicedTest, SameResultsHoweverTheWorkIsSliced) {
  sliced_scheduler whole(0), one(1), three(3), some(64), host(1024);
  for (const char *script : kSlicedScripts) {
    SCOPED_TRACE(script);
    const std::string expected = whole.run(script).first;
    EXPECT_EQ(one.run(script).first, expected);
    EXPECT_EQ(three.run(script).first, expected);
    EXPECT_EQ(some.run(script).first, expected);
    EXPECT_EQ(host.run(script).first, expected);
  }
  const auto r = [&](const char *script) { return three.run(script).first; };
  EXPECT_EQ(r("(string.split \"a,b,,c,\" \",\")"), "(\"a\" \"b\" \"\" \"c\" \"\")");
  EXPECT_EQ(r("(string.split \"one two  three\")"), "(\"one\" \"two\" \"\" \"three\")");
  EXPECT_EQ(r("(string.split \"\" \",\")"), "(\"\")");
  EXPECT_EQ(r("(string.split \"caf\xC3\xA9 \xE2\x82\xAC\" \"\")"),
            "(\"c\" \"a\" \"f\" \"\xC3\xA9\" \" \" \"\xE2\x82\xAC\")");
  EXPECT_EQ(r("(length (string.split (string.join (collections.map (collections.range 500) str) "
              "\"::\") \"::\"))"),
            "500");
  EXPECT_EQ(r("(string.replace \"aaaa\" \"aa\" \"b\")"), "bb");
  EXPECT_EQ(r("(bytes.decode (bytes.slice (string.encode \"hello, w\xC3\xB6rld\") 7))"),
            "w\xC3\xB6rld");
  EXPECT_EQ(r("(collections.map (list (list 1 2) (list 3)) (lambda (xs) (collections.map xs "
              "(lambda (x) (* 10 x)))))"),
            "((10 20) (30))");
  EXPECT_EQ(r("(collections.map (list 1 -2 3) (lambda (x) (if (< x 0) (return 0) x)))"), "(1 0 3)");
  EXPECT_EQ(r("(collections.map (list 2 3) (lambda (n) (begin (set i 0) (while t (begin (set i "
              "(+ i 1)) (if (= i n) (break (* i 10)) nil))))))"),
            "(20 30)");
  EXPECT_EQ(r("(collect (generator (lambda () (yield (collections.map (list 1 2) (lambda (x) (+ "
              "x 1)))))))"),
            "((2 3))");
  EXPECT_EQ(r("(collections.filter (list (list 1 2) (list 3) (list 1 2)) (lambda (x) (= x (list "
              "1 2))))"),
            "((1 2) (1 2))");
  EXPECT_EQ(r("(collections.reduce (collections.range 1000) + 0)"), "499500");
  EXPECT_EQ(r("(collections.reduce (collections.range 10) (lambda (acc x) (cons x acc)) (list))"),
            "(9 8 7 6 5 4 3 2 1 0)");
  EXPECT_EQ(r("(collections.sort (list 5 3.5 -1 2 10))"), "(-1 2 3.5 5 10)");
  EXPECT_EQ(r("(collections.sort (list \"pear\" \"apple\" \"fig\"))"),
            "(\"apple\" \"fig\" \"pear\")");
  EXPECT_EQ(r("(collections.unique (list (list 1 2) (list 1 2) (list 1 (list 2)) (list 1 (list "
              "2))))"),
            "((1 2) (1 (2)))");
  EXPECT_EQ(r("(apply (lambda (a b) (+ a b)) (list 1 2))"), "3");
  EXPECT_EQ(r("(apply (lambda (x) (return (* x 2))) (list 21))"), "42");
  EXPECT_EQ(r("(apply collections.map (list (list 1 2) (lambda (x) (* x 3))))"), "(3 6)");
  EXPECT_EQ(r("(collections.map (list (list 1 2) (list 3 4 5)) (lambda (xs) (apply + xs)))"),
            "(3 12)");
  EXPECT_EQ(r("(begin (set o (dict \"__class__\" (dict \"inc\" (lambda (self x) (+ x 1))))) "
              "(send o \"inc\" 41))"),
            "42");
  EXPECT_EQ(r("(collections.dict-merge (dict \"a\" 1 \"b\" 2 \"a\" 9) (dict \"b\" 3 \"c\" 4 "
              "\"c\" 5))"),
            "{\"a\": 1, \"b\": 3, \"a\": 9, \"c\": 5}");
}

TEST(StdlibSlicedTest, ACallSpreadsOverDataSteps) {
  const std::string script =
      "(begin (set s (string.join (collections.map (collections.range 5000) str) \",\"))"
      " (length (string.split s \",\")))";
  sliced_scheduler whole(0), sliced(16);
  const auto [r0, i0] = whole.run(script);
  const auto [r1, i1] = sliced.run(script);
  EXPECT_EQ(r0, "5000");
  EXPECT_EQ(r1, "5000");
  EXPECT_EQ(i1.eval_steps, i0.eval_steps);                 // the same evaluation...
  EXPECT_GT(i1.data_steps, i0.data_steps + 3 * 5000 / 16); // ...its data work a slice a step
  EXPECT_GE(i1.data_nodes, 3u * 5000);                     // map, join and split visit each
  EXPECT_EQ(i1.eval_steps + i1.data_steps + i1.read_steps, i1.step_count);
}

TEST(StdlibSlicedTest, MaxStepsStopsAHugeCallMidway) {
  const std::string script =
      "(length (collections.sort (collections.reverse (collections.range 20000))))";
  execute_options opts;
  opts.max_steps = 200;
  sliced_scheduler whole(0), sliced(16);
  const auto [r0, i0] = whole.run(script, opts); // unsliced it fits in a few steps
  EXPECT_EQ(r0, "20000");
  EXPECT_EQ(i0.status, process_status::terminated);
  EXPECT_LT(i0.step_count, 20u);
  const auto [r1, i1] = sliced.run(script, opts);
  EXPECT_EQ(i1.status, process_status::killed);
  EXPECT_LE(i1.step_count, 201u);
  EXPECT_GT(i1.data_steps, 150u);
}

TEST(StdlibSlicedTest, MaxTimeStopsAHugeCall) {
  async_scheduler sched;
  sched.set_data_defaults(async_scheduler::host_data_defaults());
  execute_options opts;
  opts.max_time = 0.02;
  const int pid =
      sched.execute(std::string("(collections.unique (collections.range 20000))"), opts);
  sched.sync_run();
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::killed);
}

TEST(StdlibSlicedTest, OtherProcessesRunBetweenSlices) {
  sliced_scheduler s(16);
  const int slow = s.sched.execute(
      std::string("(length (collections.sort (collections.reverse (collections.range 5000))))"));
  while (s.sched.get_process_info(slow)->data_steps == 0)
    s.sched.step();
  const int quick = s.sched.execute(std::string("(string.join (list \"a\" \"b\") \"-\")"));
  while (s.sched.get_process_info(quick)->status != process_status::terminated)
    s.sched.step();
  EXPECT_EQ(show(s.sched.get_result(quick)), "a-b");
  EXPECT_NE(s.sched.get_process_info(slow)->status, process_status::terminated);
  s.sched.run();
  EXPECT_EQ(show(s.sched.get_result(slow)), "5000");
}

TEST(StdlibSlicedTest, TheAllocationCheckStillComesFirst) {
  // A 1000-character string fits under 4 KiB; its 1000 one-character parts do not. Counting
  // them takes a few one-node slices; the check then stops the call before it builds anything.
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("state_exec.defaults.data.step_nodes").value("1");
  root("state_exec.defaults.limits.max_alloc_bytes").value("4096");
  const std::string split = "(string.split \"" + std::string(1000, 'a') + "\" \"\")";
  const std::string err = thrown([&] { run_sync(split, {}, &root, "lim"); });
  EXPECT_NE(err.find("string.split"), std::string::npos) << err;
  EXPECT_NE(err.find("allocation limit"), std::string::npos) << err;
  // (a scheduler publishes what it resolved under its id, so a new id reads the new default)
  root("state_exec.defaults.limits.max_alloc_bytes").value("1048576");
  EXPECT_EQ(run_sync("(length " + split + ")", {}, &root, "lim2"), "1000");
}

TEST(StdlibSlicedTest, MapFilterReduceCallDslFunctions) {
  sliced_scheduler s(0);
  // Each call is the process's own frames: the job resumes in a data step after each one.
  const auto [r, info] = s.run("(collections.map (collections.range 100) (lambda (x) (+ x 1)))");
  EXPECT_EQ(r.substr(0, 9), "(1 2 3 4 ");
  EXPECT_GE(info.data_steps, 100u);
  EXPECT_GE(info.eval_steps, 300u);
  EXPECT_EQ(
      s.run("(begin (set k 3) (defun scale (x) (* k x)) (collections.map (list 1 2) scale))").first,
      "(3 6)");
  EXPECT_EQ(s.run("(collections.map (list 1 2) (lambda (&rest xs) xs))").first, "((1) (2))");
  EXPECT_EQ(s.run("(collections.reduce (list \"a\" \"b\") (lambda (acc x) (str-concat acc x)) "
                  "\"\")")
                .first,
            "ab");
  EXPECT_NE(thrown([&] { s.run("(collections.map (list 1) (lambda (x y) x))"); }).find("closure"),
            std::string::npos);
  EXPECT_NE(thrown([&] {
              s.run("(collections.map (list 1) 5)");
            }).find("collections.map: second argument must be a function"),
            std::string::npos);
  // The async scheduler (the app's exec scheduler type) the same.
  std::string err;
  EXPECT_EQ(run_async("(collections.filter (list 1 2 3 4) (lambda (x) (= (% x 2) 0)))", &err),
            "(2 4)");
  EXPECT_EQ(err, "");
}

TEST(StdlibSlicedTest, ADslFunctionNeedsARunningProgram) {
  // Called directly (no evaluator to run its frames), a job can call a native function only.
  auto cls = std::make_shared<closure>();
  cls->params = {symbol{"x"}};
  cls->body = {value_t{symbol{"x"}}};
  cls->env_snapshot = builtins::make_default_environment();
  const value_t one_item = make_list({value_t(int64_t(-1))});
  EXPECT_NE(thrown([&] {
              call("collections.map", {one_item, value_t{cls}});
            }).find("needs a running program"),
            std::string::npos);
  const stdlib_registry reg;
  const native_fn *abs = reg.lookup_qualified("math.abs");
  ASSERT_NE(abs, nullptr);
  EXPECT_EQ(show(call("collections.map", {one_item, value_t{*abs}})), "(1)");

  // The same for apply, and for call_function() from any native function.
  const std::vector<value_t> apply_args = {value_t{cls}, one_item};
  EXPECT_NE(thrown([&] {
              builtin_apply(std::span<const value_t>(apply_args.data(), apply_args.size()));
            }).find("apply: calling a DSL function needs a running program"),
            std::string::npos);
  const value_t arg(int64_t(7));
  EXPECT_EQ(show(call_function(nullptr, value_t{*abs}, std::span(&arg, 1), "test")), "7");
  EXPECT_NE(thrown([&] {
              call_function(nullptr, value_t{int64_t(1)}, std::span(&arg, 1), "test");
            }).find("test: not a function"),
            std::string::npos);
}

// --- collections.sort ----------------------------------------------------------------------

// One order whatever a list mixes: nil first, then numbers by value (ints and floats together,
// NaN after every other number), then strings by bytes, then every other value in the order it
// came. The same however the work is sliced.
TEST(StdlibSortTest, MixedValuesSortInOneOrder) {
  const std::string mixed = "(list \"b\" (list 2) nan 3 #t nil (dict \"k\" 1) 2.5 \"a\" -inf "
                            "(not #t) -1 (list 1) 10 \"B\" nil inf nan 1 (dict \"k\" 0))";
  for (const std::size_t slice : {0u, 1u, 3u, 64u}) {
    SCOPED_TRACE(slice);
    sliced_scheduler s(slice);
    EXPECT_EQ(s.run("(collections.sort " + mixed + ")").first,
              "(nil nil -inf -1 1 2.5 3 10 inf nan nan \"B\" \"a\" \"b\" (2) #t {\"k\": 1} #f (1) "
              "{\"k\": 0})");
    EXPECT_EQ(s.run("(collections.sort (list 2 \"x\" \"y\" 1))").first, "(1 2 \"x\" \"y\")");
  }
}

// Two ints compare exactly, past where a double tells them apart; an int and a float equal by
// value keep the order they came in.
TEST(StdlibSortTest, NumbersByValue) {
  sliced_scheduler s(3);
  EXPECT_EQ(s.run("(collections.sort (list 9007199254740993 9007199254740992))").first,
            "(9007199254740992 9007199254740993)");
  EXPECT_EQ(s.run("(collections.sort (list 1 -0.0 0 0.5 -0.0 nan -1))").first,
            "(-1 -0 0 -0 0.5 1 nan)");
}

// An int and a float compare exactly, past 2^53 where a double rounds the int: 2^53 + 1 is
// above 2^53.0, and the largest int is below 2^63.0. A rounding compare made 2^53 + 1 equal to
// 2^53.0, which equals 2^53, and left such lists out of order.
TEST(StdlibSortTest, AnIntAndAFloatCompareExactly) {
  for (const std::size_t slice : {0u, 1u, 3u, 64u}) {
    SCOPED_TRACE(slice);
    sliced_scheduler s(slice);
    EXPECT_EQ(
        s.run("(collections.sort (list 9007199254740993 9007199254740992.0 9007199254740992))")
            .first,
        s.run("(list 9007199254740992.0 9007199254740992 9007199254740993)").first);
    EXPECT_EQ(s.run("(collections.sort (list inf 9223372036854775808.0 9223372036854775807 "
                    "9223372036854775806 -inf))")
                  .first,
              s.run("(list -inf 9223372036854775806 9223372036854775807 9223372036854775808.0 "
                    "inf)")
                  .first);
    EXPECT_EQ(s.run("(collections.sort (list 3 2.5 -2 -2.5 2 -3))").first, "(-3 -2.5 -2 2 2.5 3)");
  }
}

// --- collections.sort-by -------------------------------------------------------------------

namespace {
// (collections.sort-by ...) run on a scheduler that slices a few nodes at a time, as text.
std::string sort_by(const std::string &script) {
  sliced_scheduler three(3);
  return three.run(script).first;
}
} // namespace

// A dict element by its field, a list element by its index; the elements come back whole.
TEST(StdlibSortByTest, ByADictFieldOrAListIndex) {
  EXPECT_EQ(sort_by("(collections.sort-by (list (dict \"n\" \"b\" \"v\" 1) (dict \"n\" \"a\" \"v\" "
                    "2)) \"n\")"),
            "({\"n\": \"a\", \"v\": 2} {\"n\": \"b\", \"v\": 1})");
  EXPECT_EQ(sort_by("(collections.sort-by (list (list 3 \"c\") (list 1 \"a\") (list 2 \"b\")) 0)"),
            "((1 \"a\") (2 \"b\") (3 \"c\"))");
  EXPECT_EQ(sort_by("(collections.sort-by (list (list 3 \"c\") (list 1 \"a\") (list 2 \"b\")) 1 "
                    "t)"),
            "((3 \"c\") (2 \"b\") (1 \"a\"))");
  EXPECT_EQ(sort_by("(collections.sort-by (list) \"n\")"), "()");
  EXPECT_EQ(sort_by("(collections.sort-by (list (dict \"n\" 1)) \"n\" t)"), "({\"n\": 1})");
}

// Digit runs compare as numbers ("1.9" < "1.10", "build2" < "build10"); the rest by bytes.
TEST(StdlibSortByTest, StringsSortNaturally) {
  const std::string names =
      "(collections.map (collections.sort-by (list (dict \"v\" \"1.10\") "
      "(dict \"v\" \"1.9\") (dict \"v\" \"1.2\") (dict \"v\" \"0.10.1\") "
      "(dict \"v\" \"build10\") (dict \"v\" \"build2\") (dict \"v\" "
      "\"Build3\") (dict \"v\" \"build02\")) \"v\"%s) (lambda (d) (get-attr d "
      "\"v\")))";
  const auto with = [&](const char *desc) {
    std::string s = names;
    s.replace(s.find("%s"), 2, desc);
    return sort_by(s);
  };
  EXPECT_EQ(with(""), "(\"0.10.1\" \"1.2\" \"1.9\" \"1.10\" \"Build3\" \"build02\" \"build2\" "
                      "\"build10\")")
      << "upper case before lower (bytes); build02 and build2 the same number, then by bytes";
  EXPECT_EQ(with(" t"), "(\"build10\" \"build2\" \"build02\" \"Build3\" \"1.10\" \"1.9\" \"1.2\" "
                        "\"0.10.1\")");
}

// Equal keys keep the order they came in, ascending and descending.
TEST(StdlibSortByTest, IsStableBothWays) {
  const std::string rows = "(list (list 1 \"a\") (list 0 \"b\") (list 1 \"c\") (list 0 \"d\") "
                           "(list 1 \"e\") (list 0 \"f\"))";
  EXPECT_EQ(
      sort_by("(collections.map (collections.sort-by " + rows + " 0) (lambda (r) (nth r 1)))"),
      "(\"b\" \"d\" \"f\" \"a\" \"c\" \"e\")");
  EXPECT_EQ(
      sort_by("(collections.map (collections.sort-by " + rows + " 0 t) (lambda (r) (nth r 1)))"),
      "(\"a\" \"c\" \"e\" \"b\" \"d\" \"f\")");
  // A long run of equal keys across many slices.
  EXPECT_EQ(sort_by("(collections.map (collections.sort-by (collections.map (collections.range 200)"
                    " (lambda (i) (list (% i 2) i))) 0 t) (lambda (r) (nth r 1)))"),
            sort_by("(collections.flatten (list (collections.filter (collections.range 200) "
                    "(lambda (i) (= (% i 2) 1))) (collections.filter (collections.range 200) "
                    "(lambda (i) (= (% i 2) 0)))))"));
}

// Numbers (ints and floats together) before strings; a missing or nil key first ascending and
// last descending; an index past the end, or a key of the wrong kind for the element, is missing.
TEST(StdlibSortByTest, NumbersBeforeStringsAndMissingKeysAtTheEnds) {
  const std::string mixed =
      "(list (dict \"k\" \"b\" \"id\" 1) (dict \"k\" 10 \"id\" 2) (dict \"id\" "
      "3) (dict \"k\" 2.5 \"id\" 4) (dict \"k\" \"a\" \"id\" 5) (dict \"k\" "
      "nil \"id\" 6) (dict \"k\" -1 \"id\" 7))";
  const auto ids = [&](const char *desc) {
    return sort_by("(collections.map (collections.sort-by " + mixed + " \"k\"" + desc +
                   ") (lambda (d) (get-attr d \"id\")))");
  };
  EXPECT_EQ(ids(""), "(3 6 7 4 2 5 1)");
  EXPECT_EQ(ids(" t"), "(1 5 2 4 7 3 6)");
  EXPECT_EQ(sort_by("(collections.sort-by (list (dict \"k\" 1) (list 5) (dict \"k\" 0)) \"k\")"),
            "((5) {\"k\": 0} {\"k\": 1})")
      << "a list has no field: its key is missing";
  EXPECT_EQ(sort_by("(collections.sort-by (list (list 2) (list 1 0) (list)) 1)"), "((2) () (1 0))")
      << "no element 1: missing, so first, in the order they came";
}

// A NaN key sorts after every other number, as in collections.sort: last of the numbers
// ascending, first of them descending (the whole order reversed, as a nil key goes last). Two NaN
// keys, or an int and a float of the same value, keep the order they came in. The same however
// the work is sliced.
TEST(StdlibSortByTest, NanKeysAfterEveryOtherNumber) {
  const std::string rows = "(list (list nan \"a\") (list 3 \"b\") (list \"s\" \"c\") (list -inf "
                           "\"d\") (list 1.5 \"e\") (list nil \"f\") (list nan \"g\") (list inf "
                           "\"h\") (list -2 \"i\") (list 0 \"j\") (list 2.0 \"k\") (list 2 \"l\"))";
  const auto tags = [&](sliced_scheduler &s, const char *desc) {
    const std::string script =
        "(collections.map (collections.sort-by " + rows + " 0" + desc + ") (lambda (r) (nth r 1)))";
    return s.run(script).first;
  };
  // Keys 0 2 NaN 1: with NaN equal to every number, the last merge never took 1 before 2.
  const std::string zero_two_nan_one = "(list (list 0) (list 2) (list nan) (list 1))";
  // Many merge passes: sort-by's keys come out as collections.sort orders them (ints, floats
  // none of which equals an int, and NaNs, so reversing equal keys shows no difference).
  const std::string keys = "(collections.map (collections.range 200) (lambda (x) (if (= (% x 7) "
                           "3) nan (if (= (% x 11) 5) (+ x 0.25) (% (* x 37) 101)))))";
  const std::string keys_sorted_by = "(collections.map (collections.sort-by (collections.map " +
                                     keys + " (lambda (k) (list k))) 0%s) (lambda (r) (nth r 0)))";
  const auto by = [&](const char *desc) {
    std::string s = keys_sorted_by;
    s.replace(s.find("%s"), 2, desc);
    return s;
  };
  for (const std::size_t slice : {0u, 1u, 3u, 64u}) {
    SCOPED_TRACE(slice);
    sliced_scheduler s(slice);
    EXPECT_EQ(tags(s, ""),
              "(\"f\" \"d\" \"i\" \"j\" \"e\" \"k\" \"l\" \"b\" \"h\" \"a\" \"g\" \"c\")");
    EXPECT_EQ(tags(s, " t"),
              "(\"c\" \"a\" \"g\" \"h\" \"b\" \"k\" \"l\" \"e\" \"j\" \"i\" \"d\" \"f\")");
    EXPECT_EQ(s.run("(collections.sort-by " + zero_two_nan_one + " 0)").first,
              "((0) (1) (2) (nan))");
    EXPECT_EQ(s.run("(collections.sort-by " + zero_two_nan_one + " 0 t)").first,
              "((nan) (2) (1) (0))");
    const std::string sorted = s.run("(collections.sort " + keys + ")").first;
    EXPECT_NE(sorted.find("nan"), std::string::npos);
    EXPECT_EQ(s.run(by("")).first, sorted);
    EXPECT_EQ(s.run(by(" t")).first,
              s.run("(collections.reverse (collections.sort " + keys + "))").first);
  }
}

// sort-by's number keys compare exactly too: 2^53 + 1 after 2^53.0 (equal to 2^53, so those two
// keep their order), and the largest int before 2^63.0, both ways.
TEST(StdlibSortByTest, AnIntAndAFloatKeyCompareExactly) {
  const std::string rows = "(list (list 9007199254740993 \"a\") (list 9007199254740992.0 \"b\") "
                           "(list 9007199254740992 \"c\") (list 9223372036854775808.0 \"d\") "
                           "(list 9223372036854775807 \"e\"))";
  const auto tags = [&](sliced_scheduler &s, const char *desc) {
    return s
        .run("(collections.map (collections.sort-by " + rows + " 0" + desc +
             ") (lambda (r) (nth r 1)))")
        .first;
  };
  for (const std::size_t slice : {0u, 1u, 3u, 64u}) {
    SCOPED_TRACE(slice);
    sliced_scheduler s(slice);
    EXPECT_EQ(tags(s, ""), "(\"b\" \"c\" \"a\" \"e\" \"d\")");
    EXPECT_EQ(tags(s, " t"), "(\"d\" \"e\" \"a\" \"b\" \"c\")");
  }
}

TEST(StdlibSortByTest, TheKeyIsAStringOrAnInteger) {
  const value_t lst = make_list({make_dict({{"a", value_t(int64_t(1))}})});
  EXPECT_NE(thrown([&] {
              call("collections.sort-by", {lst, value_t(1.5)});
            }).find("collections.sort-by: the key must be a string"),
            std::string::npos);
  EXPECT_NE(thrown([&] { call("collections.sort-by", {lst}); }).find("collections.sort-by"),
            std::string::npos);
  EXPECT_NE(thrown([&] {
              call("collections.sort-by",
                   {lst, value_t(std::string("a")), value_t(true), value_t(true)});
            }).find("expected 2 or 3"),
            std::string::npos);
  EXPECT_NE(thrown([&] {
              call("collections.sort-by", {value_t(int64_t(1)), value_t(int64_t(0))});
            }).find("expected list"),
            std::string::npos);
}
