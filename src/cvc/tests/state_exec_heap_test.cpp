/// @file state_exec_heap_test.cpp
/// @brief A process's heap: freeing leaked reference cycles, and its measured share for
/// max_memory (heap.h).

#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_evaluator.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/evaluator.h>
#include <cvc/state/state_exec/heap.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/state_value_codec.h>
#include <cvc/state/state_exec/stdlib.h>
#include <gtest/gtest.h>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// clang-format off
#include "state_exec_alloc_fault.h" // last: on Windows it brings in windows.h
// clang-format on

using namespace cvc::state_exec;

namespace {

// Run `script` to completion with a fresh default environment, keep weak handles to the
// environment and to the list bound to `big` (if any), and drop everything else. The scheduler
// tracks into `registry` when given one, else into its own (which goes with it).
struct leak_probe {
  std::weak_ptr<environment> env;
  std::weak_ptr<std::vector<value_t>> big;
};

leak_probe run_and_drop(const std::string &script, cycle_registry *registry = nullptr) {
  leak_probe probe;
  scheduler sched;
  if (registry)
    sched.set_cycle_registry(registry);
  execute_options opts;
  opts.env = builtins::make_default_environment();
  probe.env = opts.env;
  sched.execute(script, opts);
  sched.run();
  if (const value_t *v = opts.env->lookup("big"))
    if (const auto *l = std::get_if<list_ptr>(&v->v))
      probe.big = *l;
  return probe; // the scheduler, its processes and `opts` go here
}

list_ptr int_list(std::size_t n) {
  std::vector<value_t> v;
  v.reserve(n);
  for (std::size_t i = 0; i < n; ++i)
    v.emplace_back(static_cast<int64_t>(i));
  return std::get<list_ptr>(make_list(std::move(v)).v);
}

// A process whose global environment (a default one, which only the process holds) has
// `bindings`: enough for measuring.
process proc_holding(std::vector<std::pair<std::string, value_t>> bindings) {
  auto env = builtins::make_default_environment();
  for (auto &[name, v] : bindings)
    env->set(name, std::move(v));
  process p;
  p.state.global_env = std::move(env);
  return p;
}

double ratio(std::size_t a, std::size_t b) {
  return static_cast<double>(a) / static_cast<double>(b);
}

} // namespace

// --- reference cycles --------------------------------------------------------------------------

TEST(CycleCollectorTest, NoCycleNeedsNoCollector) {
  const leak_probe p = run_and_drop("(set big (collections.range 1000))");
  EXPECT_TRUE(p.env.expired());
  EXPECT_TRUE(p.big.expired());
}

TEST(CycleCollectorTest, EveryLeakPatternIsFreed) {
  // Each of these used to keep its whole environment (and the 1000-element list in it) alive
  // forever once the program ended: a closure bound in the scope it captured, a container that
  // holds itself, a class whose methods capture the scope it is bound in, a generator stored where
  // its closure can reach it.
  const char *const scripts[] = {
      "(begin (set big (collections.range 1000)) (defun f (x) x))",
      "(begin (set big (collections.range 1000)) (set g (lambda (x) x)))",
      "(begin (set big (collections.range 1000)) (let ((h nil)) (set h (lambda () h)) 1))",
      "(begin (set big (collections.range 1000)) (append big big))",
      "(begin (set big (collections.range 1000)) (set d (dict)) (set-attr d \"self\" d) "
      "(set-attr d \"big\" big))",
      "(begin (set big (collections.range 1000)) (defclass Point (init (self x) (set-attr self "
      "\"x\" x) self) (getx (self) (get-attr self \"x\"))) (set p (Point 3)))",
      "(begin (set big (collections.range 1000)) (set gen (generator (lambda () (yield big)))))",
  };
  // The scheduler's own registry is collected as the scheduler goes.
  for (const char *script : scripts) {
    const leak_probe p = run_and_drop(script);
    EXPECT_TRUE(p.env.expired()) << script;
    EXPECT_TRUE(p.big.expired()) << script;
  }
}

TEST(CycleCollectorTest, ClassesStillWork) {
  // defclass's natives became named types (so the collector can see their captures); classes,
  // inheritance and the default init/finalize behave as before.
  scheduler sched;
  const int pid =
      sched.execute(std::string("(begin (defclass A (init (self v) (set-attr self \"v\" v) self) "
                                "(get (self) (get-attr self \"v\"))) "
                                "(defclass B A (twice (self) (* 2 (send self \"get\")))) "
                                "(defclass C) (set c (C)) "
                                "(list (send (A 5) \"get\") (send (B 7) \"twice\") (is-null "
                                "(get-attr c \"__class__\"))))"),
                    {});
  sched.run();
  ASSERT_TRUE(sched.get_result(pid));
  EXPECT_EQ(to_string(*sched.get_result(pid)), "(5 14 #f)");
}

namespace {
// A class with methods, and one inheriting it with no init or finalize of its own: each binds,
// in the scope its methods capture, a cycle through its class dict.
const char *const kClassScript =
    "(begin (defclass A (init (self v) (set-attr self \"v\" v) self) (get (self) (get-attr self "
    "\"v\"))) (defclass B A (twice (self) (* 2 (send self \"get\")))) "
    "(list (send (A 21) \"get\") (send (B 21) \"twice\")))";
} // namespace

TEST(CycleCollectorTest, TheRecursiveEvaluatorsClassesAreFreed) {
  // The recursive evaluator's defclass stores its methods, default init and finalize as named
  // natives (closure_natives.h), so the collector sees the methods' closures and the cycle, in
  // the evaluator's own registry.
  std::weak_ptr<environment> seen;
  {
    auto env = builtins::make_default_environment();
    seen = env;
    evaluator ev(env);
    EXPECT_EQ(to_string(ev.evaluate_script(kClassScript)), "(21 42)");
    EXPECT_GT(collect_cycles(*ev.context().registry).freed, 0u);
  }
  EXPECT_TRUE(seen.expired());
}

TEST(CycleCollectorTest, TheCoroutineEvaluatorsClassesAreFreed) {
  // The coroutine evaluator's too, and its constructor is the stackless evaluator's.
  std::weak_ptr<environment> seen;
  {
    auto env = builtins::make_default_environment();
    seen = env;
    async_evaluator ev(env);
    EXPECT_EQ(to_string(ev.sync_evaluate_script(kClassScript)), "(21 42)");
    EXPECT_GT(collect_cycles(*ev.context().registry).freed, 0u);
  }
  EXPECT_TRUE(seen.expired());
}

TEST(CycleCollectorTest, ARestoredProcessIsFreed) {
  // A restored process's closures capture scopes the codec made. They are tracked as the
  // evaluators track theirs, in the restoring scheduler's registry, so a defun and a class's
  // methods bound back into them are freed once the process is gone.
  std::weak_ptr<environment> seen;
  bool remembered = false;
  {
    cvc::app app;
    cvc::state &snap = cvc::state::instance(app)("snap");
    async_scheduler a, b;
    execute_options opts;
    opts.env = builtins::make_default_environment();
    const int pid = a.execute(
        std::string("(begin (defun twice (x) (* 2 x)) (defclass Box (init (self v) (set-attr "
                    "self \"v\" v) self) (get (self) (get-attr self \"v\"))) (set box (Box 21)) "
                    "(set i 0) (while (< i 200) (set i (+ i 1))) (remember twice) "
                    "(list (twice 21) (send box \"get\")))"),
        opts);
    for (int s = 0; s < 100; ++s)
      a.sync_step();
    ASSERT_FALSE(a.get_result(pid).has_value());
    ASSERT_TRUE(a.snapshot(pid, snap));
    a.kill(pid);
    auto natives = builtins::make_default_environment();
    builtins::register_fn(natives, "remember", [&](std::span<const value_t> args) -> value_t {
      if (const auto *c = std::get_if<closure_ptr>(&args[0].v)) {
        seen = (*c)->env_snapshot;
        remembered = true;
      }
      return nil_value();
    });
    const int moved = b.restore(snap, natives);
    b.sync_run();
    ASSERT_TRUE(b.get_result(moved)) << b.get_exit_error(moved).value_or("");
    EXPECT_EQ(to_string(*b.get_result(moved)), "(42 21)");
  }
  ASSERT_TRUE(remembered);
  EXPECT_TRUE(seen.expired()); // b's registry collected it, at the latest as b went
}

TEST(CycleCollectorTest, LiveDataIsNeverFreed) {
  // A host-held environment (pycvc's Exec, an Ariadne action context) with a function in it. As
  // such a host does, it gives its schedulers a registry that outlives the environment, so the
  // registry's last collection, once the host has let go, frees the cycle the defun made.
  cycle_registry_ptr host_registry = make_cycle_registry();
  auto env = builtins::make_default_environment();
  {
    scheduler sched;
    sched.set_cycle_registry(host_registry.get());
    execute_options opts;
    opts.env = env;
    sched.execute(std::string("(begin (set base 40) (defun add2 (x) (+ x base)))"), opts);
    sched.run();
    const cycle_stats s = collect_cycles(*sched.evaluation_context().registry);
    EXPECT_GE(s.candidates, 1u);
    EXPECT_EQ(s.freed, 0u);
  } // and its registry's last collection, as the scheduler goes, frees none of it either
  scheduler sched;
  sched.set_cycle_registry(host_registry.get());
  execute_options opts;
  opts.env = env;
  const int pid = sched.execute(std::string("(add2 2)"), opts);
  sched.run();
  ASSERT_TRUE(sched.get_result(pid));
  EXPECT_EQ(std::get<int64_t>(sched.get_result(pid)->v), 42);
}

TEST(CycleCollectorTest, ParkedProcessKeepsItsFunctions) {
  async_scheduler sched;
  intrinsics_context ictx;
  ictx.sched = &sched;
  ictx.proc = make_process();
  execute_options opts;
  opts.env = builtins::make_default_environment();
  register_intrinsics(opts.env, &ictx);
  const int pid = sched.execute(std::string("(begin (defun twice (x) (* 2 x)) "
                                            "(twice (get-attr (msg-recv \"in\") \"n\")))"),
                                opts);
  sched.sync_run();
  // The process is parked: everything it holds is live.
  const cycle_stats s = collect_cycles(*sched.evaluation_context().registry);
  EXPECT_EQ(s.freed, 0u);
  sched.post_message("in", make_dict({{"n", value_t(int64_t(21))}}));
  sched.drain_ingress();
  sched.sync_run();
  ASSERT_TRUE(sched.get_result(pid)) << sched.get_exit_error(pid).value_or("");
  EXPECT_EQ(std::get<int64_t>(sched.get_result(pid)->v), 42);
}

TEST(CycleCollectorTest, DoesNothingInsideAStep) {
  // The host keeps the environment past the scheduler: its registry outlives both (above).
  cycle_registry_ptr host_registry = make_cycle_registry();
  auto env = builtins::make_default_environment();
  cycle_stats inside{1, 1, 1};
  builtins::register_fn(env, "collect-now", [&inside](call_args a) -> value_t {
    inside = collect_cycles(*a.context()); // in the step's context
    return nil_value();
  });
  scheduler sched;
  sched.set_cycle_registry(host_registry.get());
  execute_options opts;
  opts.env = env;
  sched.execute(std::string("(begin (defun f () 1) (collect-now))"), opts);
  sched.run();
  EXPECT_EQ(inside.candidates, 0u);
  EXPECT_EQ(inside.freed, 0u);
}

TEST(CycleCollectorTest, SchedulersCollectOnTheirOwn) {
  // Each of these programs leaks a let scope per iteration; the scheduler collects between steps
  // once enough piled up, so the first iterations' scopes are gone by the end without any
  // explicit collect_cycles().
  std::weak_ptr<environment> first;
  bool remembered = false;
  scheduler sched;
  auto env = builtins::make_default_environment();
  builtins::register_fn(env, "remember",
                        [&first, &remembered](std::span<const value_t> a) -> value_t {
                          if (!remembered)
                            if (const auto *c = std::get_if<closure_ptr>(&a[0].v)) {
                              first = (*c)->env_snapshot; // the first iteration's let scope
                              remembered = true;
                            }
                          return nil_value();
                        });
  execute_options opts;
  opts.env = env;
  const int pid = sched.execute(
      std::string("(begin (set i 0) (while (< i 2000) (begin (let ((h nil)) (set h (lambda () h)) "
                  "(remember h)) (set i (+ i 1)))) i)"),
      opts);
  sched.run();
  ASSERT_TRUE(sched.get_result(pid));
  EXPECT_TRUE(first.expired());
  EXPECT_LT(tracked_objects(*sched.evaluation_context().registry), 2000u);
}

// --- a group's registry, stream and base (S1.1-S1.3) ---------------------------------------------

namespace {
const char *const kCycleScript = "(begin (set big (collections.range 1000)) (defun f (x) x))";
} // namespace

TEST(CycleRegistryTest, AGivenRegistryTakesWhatIsTracked) {
  // A scheduler given its group's registry runs its steps in a context with it (td 4.7): what
  // they track goes there, and only its collection frees it.
  cycle_registry_ptr r = make_cycle_registry();
  cycle_registry_ptr other = make_cycle_registry();
  const leak_probe p = run_and_drop(kCycleScript, r.get());
  EXPECT_GT(tracked_objects(*r), 0u);
  EXPECT_EQ(tracked_objects(*other), 0u);
  note_process_exit(*r);
  EXPECT_TRUE(exit_pending_for_test(*r));
  collect_cycles(*other); // another registry's collection does not see the cycle
  EXPECT_FALSE(p.env.expired());
  EXPECT_GT(collect_cycles(*r).freed, 0u);
  EXPECT_TRUE(p.env.expired());
  EXPECT_TRUE(p.big.expired());
  EXPECT_FALSE(exit_pending_for_test(*r));
}

TEST(CycleRegistryTest, TheDeleterFreesWhatADeadSchedulerLeft) {
  // A group's owner frees its registry after its scheduler and envs: the deleter's collection
  // frees the cycle the dead scheduler's env still makes.
  cycle_registry_ptr r = make_cycle_registry();
  const leak_probe p = run_and_drop(kCycleScript, r.get()); // the scheduler and its env are gone
  EXPECT_FALSE(p.env.expired());
  r.reset();
  EXPECT_TRUE(p.env.expired());
  EXPECT_TRUE(p.big.expired());
}

TEST(CycleRegistryTest, WhatOutlivesARegistryIsNoLongerTracked) {
  // A host keeping a group's function past the group: the function and the scope it is bound in
  // survive the registry's final collection and still work. No registry takes them over (none
  // is kept per thread): a host that keeps a function past its group breaks the cycle itself.
  std::weak_ptr<environment> seen;
  value_t held;
  cycle_registry_ptr r = make_cycle_registry();
  {
    scheduler sched;
    sched.set_cycle_registry(r.get());
    execute_options opts;
    opts.env = builtins::make_default_environment();
    seen = opts.env;
    const int pid = sched.execute(std::string("(begin (defun f (x) x) f)"), opts);
    sched.run();
    ASSERT_TRUE(sched.get_result(pid));
    held = *sched.get_result(pid);
  }
  r.reset();
  EXPECT_FALSE(seen.expired());
  {
    auto env = builtins::make_default_environment();
    env->set("kept", held);
    stackless_evaluator ev(env);
    EXPECT_EQ(to_string(ev.evaluate_script("(kept 5)", env)), "5");
  }
  if (environment_ptr env = seen.lock())
    env->bindings.clear(); // the host's own break of the cycle
  held = nil_value();
  EXPECT_TRUE(seen.expired());
}

TEST(CycleRegistryTest, EveryRegistryHasAnIdOfItsOwn) {
  // Ids are never reused, though a registry made after one is freed often takes its address. A
  // context's id is its registry's (0: none).
  exec_context ctx;
  EXPECT_EQ(cycle_registry_id(&ctx), 0u);
  EXPECT_EQ(cycle_registry_id(nullptr), 0u);
  std::set<std::uint64_t> ids;
  for (int i = 0; i < 100; ++i) {
    cycle_registry_ptr r = make_cycle_registry();
    ctx.registry = r.get();
    EXPECT_NE(cycle_registry_id(&ctx), 0u);
    EXPECT_EQ(cycle_registry_id(&ctx), cycle_registry_id(*r));
    EXPECT_TRUE(ids.insert(cycle_registry_id(*r)).second);
  }
  ctx.registry = nullptr;
}

TEST(CycleRegistryTest, ABareEvaluatorsCyclesGoWithIt) {
  // An evaluator's own registry goes after the evaluator has let go of its global environment:
  // a defun bound there (the environment and the closure hold each other) is freed by its last
  // collection, once the host has let go too. Collected before the evaluator let go, the
  // environment would be live then, and nothing would collect it afterwards.
  const std::string defun = "(defun f (x) x)";
  std::weak_ptr<environment> seen;
  const auto host_env = [&seen] {
    environment_ptr env = builtins::make_default_environment();
    seen = env;
    return env;
  };
  {
    environment_ptr env = host_env();
    stackless_evaluator ev(env);
    ev.evaluate_script(defun, env);
    env.reset(); // the host lets go: the evaluator and f hold it
    EXPECT_FALSE(seen.expired());
  }
  EXPECT_TRUE(seen.expired()) << "stackless: the global environment's cycle outlived it";
  {
    environment_ptr env = host_env();
    evaluator ev(env);
    ev.evaluate_script(defun, env);
    env.reset();
    EXPECT_FALSE(seen.expired());
  }
  EXPECT_TRUE(seen.expired()) << "recursive: the global environment's cycle outlived it";
  {
    environment_ptr env = host_env();
    async_evaluator ev(env);
    ev.sync_evaluate_script(defun, env);
    env.reset();
    EXPECT_FALSE(seen.expired());
  }
  EXPECT_TRUE(seen.expired()) << "coroutine: the global environment's cycle outlived it";
}

TEST(CycleRegistryTest, ABareSchedulersCyclesGoWithItOnAnyThread) {
  // A bare scheduler's registry is its own, collected as it goes, whichever thread ran it.
  leak_probe p;
  std::thread t([&] { p = run_and_drop(kCycleScript); });
  t.join();
  EXPECT_TRUE(p.env.expired());
  EXPECT_TRUE(p.big.expired());
}

TEST(CycleRegistryTest, ClosureBodiesAreSharedWithinARegistryOnly) {
  // The closures one lambda form makes share their (begin ...) body list, but only under one
  // registry: two groups taking turns on a worker never share one (td 4.7).
  const value_t form = parse("(lambda () 1 2)");
  auto env = builtins::make_default_environment();
  stackless_evaluator ev(env);
  const auto make = [&] { return std::get<closure_ptr>(ev.evaluate(form, env).v); };
  cycle_registry_ptr a = make_cycle_registry();
  cycle_registry_ptr b = make_cycle_registry();
  closure_ptr a1, a2, b1;
  ev.set_cycle_registry(a.get());
  a1 = make();
  a2 = make();
  ev.set_cycle_registry(b.get());
  b1 = make();
  ev.set_cycle_registry(nullptr);
  ASSERT_TRUE(a1->body_expr && a2->body_expr && b1->body_expr);
  EXPECT_EQ(a1->body_expr, a2->body_expr);
  EXPECT_NE(a1->body_expr, b1->body_expr);
}

TEST(RandomStreamTest, ASeededStreamRepeatsOnAnyThread) {
  // S1.2: math.random draws from the stream of the context it runs in, seeded on first use, so a
  // group's sequence does not depend on which thread pumps it (td 4.10).
  const auto draw = [](random_stream &s) {
    auto env = builtins::make_default_environment();
    stackless_evaluator ev(env);
    ev.context().random = &s;
    return to_string(ev.evaluate_script("(list (math.random) (math.random) (math.random))", env));
  };
  random_stream a, b, c;
  a.seed = 42;
  b.seed = 42;
  c.seed = 43;
  const std::string first = draw(a);
  EXPECT_TRUE(a.seeded);
  EXPECT_EQ(draw(b), first);
  EXPECT_NE(draw(c), first);
  // Three draws here and three on another thread equal six in a row.
  const std::string more = draw(a);
  random_stream moved;
  moved.seed = 42;
  draw(moved);
  std::string elsewhere;
  std::thread([&] { elsewhere = draw(moved); }).join();
  EXPECT_EQ(elsewhere, more);
  // Unseeded, a stream seeds itself from the OS.
  random_stream d;
  draw(d);
  EXPECT_TRUE(d.seeded);
}

TEST(FrozenBuiltinsTest, OneFrozenScopeForTheApp) {
  // S1.3: one default environment per app, frozen, so the app's groups on any thread share it.
  cvc::app app;
  const environment_ptr base = frozen_builtins(app);
  ASSERT_TRUE(base);
  EXPECT_TRUE(base->frozen);
  EXPECT_EQ(frozen_builtins(app), base);
  environment_ptr elsewhere;
  std::thread([&] { elsewhere = frozen_builtins(app); }).join();
  EXPECT_EQ(elsewhere, base);
  // Another app's is its own, made on another thread at once or here.
  cvc::app other;
  environment_ptr others;
  std::thread([&] { others = frozen_builtins(other); }).join();
  EXPECT_NE(others, base);
  EXPECT_EQ(frozen_builtins(other), others);
  ASSERT_NE(base->lookup("str-concat"), nullptr);
  EXPECT_NE(base->lookup("math.random"), nullptr); // through the stdlib scope, its outer
  EXPECT_THROW(base->set("x", value_t(int64_t{1})), std::logic_error);
  EXPECT_THROW(base->set_existing("x", value_t(int64_t{1})), std::logic_error);
  // A scope over it runs programs; a set of a builtin's name lands there, not in the base.
  auto env = environment::extend(base);
  stackless_evaluator ev(env);
  EXPECT_EQ(
      to_string(ev.evaluate_script("(begin (set str-concat 5) (list str-concat (str 1)))", env)),
      "(5 \"1\")");
  EXPECT_TRUE(std::holds_alternative<native_fn>(base->lookup("str-concat")->v));
}

// --- measuring a share -------------------------------------------------------------------------

TEST(HeapShareTest, CountsWhatTheProcessHolds) {
  // Each process is built in a statement of its own: a braced list's elements live to the end of
  // the full-expression, and would be a second owner while measuring.
  const process empty = proc_holding({});
  const process holder = proc_holding({{"big", value_t{int_list(10000)}}});
  const std::size_t base = measure_heap_share(empty);
  const std::size_t list = measure_heap_share(holder) - base;
  EXPECT_GE(list, 10000 * sizeof(value_t));
  EXPECT_LT(list, 10000 * sizeof(value_t) + 4096);
}

TEST(HeapShareTest, SharedValuesAreSplitBetweenHolders) {
  const process empty = proc_holding({});
  const process alone_holder = proc_holding({{"v", value_t{int_list(10000)}}});
  const std::size_t base = measure_heap_share(empty);
  const std::size_t alone = measure_heap_share(alone_holder) - base;
  list_ptr shared = int_list(10000);
  std::vector<process> holders;
  for (int i = 0; i < 4; ++i) {
    process p = proc_holding({{"v", value_t{shared}}});
    holders.push_back(std::move(p));
  }
  shared.reset(); // the four processes are its only owners
  std::size_t total = 0;
  for (const process &p : holders) {
    const std::size_t share = measure_heap_share(p) - base;
    EXPECT_NEAR(ratio(share, alone), 0.25, 0.02) << share << " of " << alone;
    total += share;
  }
  EXPECT_NEAR(ratio(total, alone), 1.0, 0.05); // the shares add up to the value, once
}

TEST(HeapShareTest, ASharedNodePassesItsShareDown) {
  // Two holders of an outer list whose inner list only the outer one holds: each pays half of
  // both, not half of the outer and all of the inner.
  const auto nested = [] {
    return std::get<list_ptr>(make_list({value_t{int_list(5000)}, value_t(int64_t(1))}).v);
  };
  const process empty = proc_holding({});
  const process whole_holder = proc_holding({{"o", value_t{nested()}}});
  list_ptr outer = nested();
  const process p1 = proc_holding({{"o", value_t{outer}}});
  const process p2 = proc_holding({{"o", value_t{outer}}});
  outer.reset(); // only the two processes hold it
  const std::size_t base = measure_heap_share(empty);
  const std::size_t whole = measure_heap_share(whole_holder) - base;
  const std::size_t s1 = measure_heap_share(p1) - base;
  const std::size_t s2 = measure_heap_share(p2) - base;
  EXPECT_NEAR(ratio(s1, whole), 0.5, 0.02) << s1 << " of " << whole;
  EXPECT_NEAR(ratio(s2, whole), 0.5, 0.02) << s2 << " of " << whole;
}

TEST(HeapShareTest, OptionsComeFromTheTree) {
  cvc::app app;
  auto &root = cvc::state::instance(app);
  EXPECT_EQ(heap_options_from_state(root, "s").check_steps, 4096u);
  root("state_exec.defaults.limits.heap_check_steps").value(std::string("100"));
  EXPECT_EQ(heap_options_from_state(root, "s").check_steps, 100u);
  root("state_exec.schedulers.s.limits.heap_check_steps").value(std::string("0"));
  EXPECT_EQ(heap_options_from_state(root, "s").check_steps, 0u);
  root("state_exec.schedulers.t.limits.heap_check_steps").value(std::string("x"));
  EXPECT_EQ(heap_options_from_state(root, "t").check_steps, 100u);
}

// --- max_memory covers the heap ----------------------------------------------------------------

TEST(HeapBudgetTest, KeptValuesCountAgainstMaxMemory) {
  // No state-tree writes at all: before heap accounting this ran to the end whatever its budget.
  scheduler sched;
  execute_options opts;
  opts.max_memory = 256 * 1024;
  const int pid = sched.execute(
      std::string("(begin (set keep (list)) (set i 0) (while (< i 60) "
                  "(begin (append keep (collections.range 200)) (set i (+ i 1)))) (length keep))"),
      opts);
  // Over the budget the process is killed (memory_limit_exceeded); or, when a measurement left
  // less room than the next call needs, that call fails its allocation limit: a MemoryError the
  // program doesn't catch, so the process fails. Without heap accounting neither happens:
  // nothing is written to the tree.
  sched.run();
  const auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info);
  const std::string error = info->exit_error.value_or("");
  EXPECT_TRUE(info->status == process_status::killed ||
              (info->status == process_status::failed &&
               error.find("allocation limit") != std::string::npos))
      << error;
  EXPECT_FALSE(sched.get_result(pid));
  EXPECT_GT(info->heap_measurements, 0u);
}

TEST(HeapBudgetTest, TemporariesDoNotCount) {
  scheduler sched;
  execute_options opts;
  opts.max_memory = 256 * 1024;
  const int pid = sched.execute(
      std::string("(begin (set i 0) (while (< i 60) (begin (set tmp (collections.range 200)) "
                  "(set i (+ i 1)))) i)"),
      opts);
  sched.run();
  ASSERT_TRUE(sched.get_result(pid));
  EXPECT_EQ(std::get<int64_t>(sched.get_result(pid)->v), 60);
  const auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info);
  EXPECT_GT(info->heap_measurements, 0u);
  EXPECT_LT(info->heap_memory, opts.max_memory);
}

TEST(HeapBudgetTest, NoBudgetMeansNoMeasuring) {
  scheduler sched;
  const int pid = sched.execute(
      std::string("(begin (set keep (list)) (set i 0) (while (< i 60) "
                  "(begin (append keep (collections.range 200)) (set i (+ i 1)))) (length keep))"),
      {});
  sched.run();
  ASSERT_TRUE(sched.get_result(pid));
  EXPECT_EQ(sched.get_process_info(pid)->heap_measurements, 0u);
}

TEST(HeapBudgetTest, MeasuringRunsAsSlicedDataSteps) {
  cvc::app app;
  auto &root = cvc::state::instance(app);
  root("state_exec.defaults.data.step_nodes").value(std::string("8"));
  root("state_exec.defaults.limits.heap_check_steps").value(std::string("50"));
  scheduler sched;
  sched.set_watch_root(&root);
  sched.load_settings();
  execute_options opts;
  opts.max_memory = std::size_t{64} << 20;
  const int pid =
      sched.execute(std::string("(begin (set keep (list)) (set i 0) (while (< i 100) "
                                "(begin (append keep (list i i)) (set i (+ i 1)))) (length keep))"),
                    opts);
  sched.run();
  ASSERT_TRUE(sched.get_result(pid));
  EXPECT_EQ(std::get<int64_t>(sched.get_result(pid)->v), 100);
  const auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info);
  EXPECT_GT(info->heap_measurements, 0u);
  EXPECT_GT(info->data_steps, info->heap_measurements); // a measurement took several slices
}

TEST(HeapBudgetTest, AsyncSchedulerCountsTheHeapToo) {
  async_scheduler sched;
  execute_options opts;
  opts.max_memory = 256 * 1024;
  const int pid = sched.execute(
      std::string("(begin (set keep (list)) (set i 0) (while (< i 60) "
                  "(begin (append keep (collections.range 200)) (set i (+ i 1)))) (length keep))"),
      opts);
  sched.sync_run();
  const std::string error = sched.get_exit_error(pid).value_or("");
  EXPECT_TRUE(error == "memory_limit_exceeded" ||
              error.find("allocation limit") != std::string::npos)
      << error;
}

// --- a measurement next to the evaluator's other deep-data work ------------------------------

// A measurement starts between two steps and waits on no frame: it records the whole stack as
// its base, so a snapshot taken while it runs keeps every frame, and evaluation resumes where it
// was. (The other deep-data work, a native call's job, waits on its call's frame instead.)
TEST(HeapBudgetTest, AMeasurementWaitsOnNoFrame) {
  cvc::app app;
  auto env = builtins::make_default_environment();
  env->set("keep", value_t{int_list(2000)});
  stackless_evaluator ev(env);
  process p;
  p.max_memory = std::size_t{64} << 20;
  p.state = ev.create_state(parse("(+ 1 (length keep) (length keep))"));
  p.state.global_env = env;
  p.state.data_step_nodes = 8;
  p.state.stats.start();
  for (int i = 0; i < 4; ++i)
    ASSERT_FALSE(ev.step(p.state));
  const std::size_t frames = p.state.stack.size();
  ASSERT_GT(frames, 1u);
  for (int i = 0; i < 64 && !p.state.data_work; ++i)
    heap_after_step(p, std::size_t{1} << 20, 0); // allocations call for a measurement
  ASSERT_TRUE(p.state.data_work);
  ASSERT_EQ(p.state.data_work->what, pending_data_work::kind::heap_measure);
  EXPECT_EQ(p.state.data_work->base, frames);
  EXPECT_EQ(p.state.data_work->frame_args, p.state.stack.back().results.size());

  auto &node = cvc::state::instance(app)("snapshot");
  encode_evaluator_state(node, p.state);
  EXPECT_EQ(decode_evaluator_state(node).stack.size(), frames);
  // Even a measurement made without a base (0) never shortens a snapshot's stack.
  p.state.data_work->base = 0;
  auto &again = cvc::state::instance(app)("snapshot2");
  encode_evaluator_state(again, p.state);
  EXPECT_EQ(decode_evaluator_state(again).stack.size(), frames);
  p.state.data_work->base = frames;

  const int steps = [&] {
    int n = 0;
    while (!ev.step(p.state))
      ++n;
    return n;
  }();
  EXPECT_GT(steps, 0);
  ASSERT_TRUE(p.state.heap_measured);
  EXPECT_EQ(std::get<int64_t>(p.state.result.v), 4001);
}

// fork refuses while deep-data work a call waits on is in flight, but a measurement holds no
// frame, so a process can fork in the middle of one.
TEST(HeapBudgetTest, AProcessForksDuringAMeasurement) {
  cvc::app app;
  auto &root = cvc::state::instance(app);
  // Small slices, so a measurement spans many steps; a measurement every 100 steps.
  root("state_exec.defaults.data.step_nodes").value(std::string("4"));
  root("state_exec.defaults.limits.heap_check_steps").value(std::string("100"));
  scheduler sched;
  sched.set_watch_root(&root);
  sched.load_settings();
  execute_options opts;
  opts.max_memory = std::size_t{64} << 20;
  const int pid =
      sched.execute(std::string("(begin (set keep (list)) (set i 0) (while (< i 400) "
                                "(begin (append keep (list i i)) (set i (+ i 1)))) (length keep))"),
                    opts);
  // The program has no other deep-data work, so a data step that does not finish a measurement
  // is one in progress (or, rarely, freeing). Fork there, three times.
  process_info before = *sched.get_process_info(pid);
  int forks = 0;
  while (forks < 3 && before.status != process_status::terminated) {
    sched.step();
    const process_info now = *sched.get_process_info(pid);
    if (now.data_steps > before.data_steps && now.heap_measurements == before.heap_measurements &&
        now.status != process_status::terminated) {
      const int child = sched.fork(pid);
      EXPECT_GE(child, 0);
      ++forks;
      if (child >= 0)
        sched.kill(child);
    }
    before = now;
  }
  EXPECT_EQ(forks, 3);
  sched.run();
  EXPECT_GT(sched.get_process_info(pid)->heap_measurements, 0u);
  EXPECT_EQ(std::get<int64_t>(sched.get_result(pid)->v), 400);
}

// A measurement due in the middle of a call in flight (here collections.map calling a DSL
// function) runs on top of it, waiting on no frame, and the call goes on after it. The process
// cannot fork meanwhile: a frame still waits on the call.
TEST(HeapBudgetTest, AMeasurementRunsOnTopOfACallInFlight) {
  cvc::app app;
  auto env = builtins::make_default_environment();
  env->set("keep", value_t{int_list(200)});
  stackless_evaluator ev(env);
  process p;
  p.max_memory = std::size_t{64} << 20;
  p.state = ev.create_state(parse("(length (collections.map keep (lambda (x) (+ x 1))))"));
  p.state.global_env = env;
  p.state.data_step_nodes = 8;
  p.state.stats.start();
  while (!(p.state.data_work && p.state.data_work->calling))
    ASSERT_FALSE(ev.step(p.state));
  const std::shared_ptr<pending_data_work> call = p.state.data_work;
  const std::size_t frames = p.state.stack.size();
  heap_after_step(p, std::size_t{1} << 20, 0); // allocations call for a measurement
  ASSERT_TRUE(p.state.data_work);
  ASSERT_EQ(p.state.data_work->what, pending_data_work::kind::heap_measure);
  EXPECT_EQ(p.state.data_work->outer, call);
  EXPECT_EQ(p.state.data_work->base, frames);
  EXPECT_TRUE(waits_on_data_work(p.state));
  while (!p.state.heap_measured) {
    ASSERT_FALSE(ev.step(p.state));
    ASSERT_EQ(p.state.stack.size(), frames); // nothing else runs meanwhile
  }
  EXPECT_EQ(p.state.data_work, call);
  heap_after_step(p, 0, 0);
  EXPECT_GT(p.heap_bytes, 0u);
  EXPECT_FALSE(p.heap_measuring);
  while (!ev.step(p.state)) {
  }
  EXPECT_EQ(std::get<int64_t>(p.state.result.v), 200);
}

// --- work that never finishes is still held to max_memory ------------------------------------
//
// A call the evaluator makes can wait on another like it for as long as the budget lasts: a class
// whose init is its own constructor, or a closure init that constructs again. A measurement counts
// that work, with what its jobs hold (each waiting call's function and arguments), so max_memory
// stops the process; max_steps is only a backstop here.

const char *const kSelfInit = "(begin (defclass P) (set-attr P.__cls_dict__ \"init\" P) (P))";
const char *const kInitConstructs = "(begin (defclass P (init (self) (P))) (P))";

TEST(HeapBudgetTest, TheWorkAProcessWaitsOnCounts) {
  // After a hundred steps of kSelfInit, ~180 constructions wait, the k-th on a call with k
  // arguments: some 16000 values held by jobs alone.
  stackless_evaluator ev(builtins::make_default_environment());
  process p;
  p.state = ev.create_state(parse(kSelfInit));
  for (int i = 0; i < 100; ++i)
    ASSERT_FALSE(ev.step(p.state));
  EXPECT_GT(measure_heap_share(p), 10000 * sizeof(value_t));
}

TEST(HeapBudgetTest, ACallChainThatNeverEndsRunsOutOfMemory) {
  // kSelfInit's arguments grow quadratically: 2 MiB within a few hundred steps.
  for (const char *script : {kSelfInit, kInitConstructs}) {
    SCOPED_TRACE(script);
    const uint64_t backstop = script == kSelfInit ? 1000 : 1000000;
    {
      async_scheduler sched;
      execute_options opts;
      opts.max_memory = std::size_t{2} << 20;
      opts.max_steps = backstop;
      const int pid = sched.execute(std::string(script), opts);
      sched.sync_run();
      EXPECT_EQ(sched.get_exit_error(pid).value_or(""), "memory_limit_exceeded");
      EXPECT_GT(sched.get_process_info(pid)->heap_measurements, 0u);
    }
    {
      scheduler sched;
      execute_options opts;
      opts.max_memory = std::size_t{2} << 20;
      opts.max_steps = backstop;
      const int pid = sched.execute(std::string(script), opts);
      sched.run();
      const auto info = sched.get_process_info(pid);
      ASSERT_TRUE(info);
      EXPECT_EQ(info->status, process_status::killed);
      EXPECT_LT(info->step_count, backstop); // memory, not the step budget
      EXPECT_GE(info->heap_memory, opts.max_memory);
    }
  }
}

// --- S3a (H): the isolation walk ---------------------------------------------------------------
// The walk's mechanics (S3-Q2), on processes built by hand and one a scheduler parked: each
// verdict and kind, the path text, reach mode's outsider, the census and take/retrack, the cap.
// The plan's WK-1..WK-10 are in state_exec_moves_test.cpp.

#include "../state/state_exec/closure_natives.h"

#include <cvc/state/state_exec/detail/lock_home.h>
#include <cvc/state/state_exec/generator.h>
#include <functional>

namespace {

using verdict = isolation_report::verdict;

// A frozen base, as a group's: the default environment, frozen.
environment_ptr frozen_base() {
  auto base = builtins::make_default_environment();
  base->frozen = true;
  return base;
}

// A process `pid` whose global env, over `base`, has `bindings`, and only it holds that env.
process_ptr walk_proc(int pid, const environment_ptr &base,
                      std::vector<std::pair<std::string, value_t>> bindings = {}) {
  auto p = make_process();
  p->pid = pid;
  auto env = environment::extend(base);
  for (auto &[name, v] : bindings)
    env->set(name, std::move(v));
  p->state.global_env = std::move(env);
  return p;
}

isolation_report walk_one(const process &p, const isolation_options &opts = {},
                          isolation_census *out = nullptr) {
  const process *members[] = {&p};
  return check_isolated(members, opts, out);
}

isolation_options reach_mode(std::span<const process *const> outsiders = {},
                             std::span<const value_t> outsider_values = {}) {
  isolation_options o;
  o.how = isolation_options::mode::reach;
  o.outsiders = outsiders;
  o.outsider_values = outsider_values;
  return o;
}

// A settled call whose owner is `owner` (a threaded call's), or none (an inline one's). As an
// async_call does, it keeps its outcome and gives every await that same value.
class owned_awaitable final : public detail::awaitable {
public:
  explicit owned_awaitable(const async_scheduler *owner, value_t outcome = {})
      : owner_(owner), outcome_(std::move(outcome)) {}
  const std::string &function_name() const override { return name_; }
  const async_scheduler *owner() const noexcept override { return owner_; }
  bool finished() const override { return true; }
  bool wait(std::optional<double>) override { return true; }
  value_t outcome() override { return outcome_; }

private:
  const async_scheduler *owner_;
  value_t outcome_;
  std::string name_ = "call";
};

// A future (as make_async_future makes one) of the call `handle` holds.
value_t future_dict(value_t handle) {
  return make_dict({{"__future__", value_t(std::string("c"))}, {"__call__", std::move(handle)}});
}

value_t future_of(const async_scheduler *owner) {
  return future_dict(detail::make_awaitable_handle(std::make_shared<owned_awaitable>(owner)));
}

} // namespace

TEST(IsolationWalkTest, APrivateHeapIsIsolated) {
  // A program's own heap over a frozen base: lists, a dict, a closure bound in the scope it
  // captured (a cycle), a generator, an exception instance (its built-in class skipped). Nothing
  // outside the process holds any of it, in either mode, and the census keeps what was walked.
  const environment_ptr base = frozen_base();
  auto env = environment::extend(base);
  // What the script captures is tracked in a registry that outlives the evaluator (gone before
  // the walk, so it holds nothing the walk would count), and that collects the script's cycles
  // once the process is gone, so nothing outlives the case (LeakSanitizer).
  cycle_registry_ptr registry = make_cycle_registry();
  {
    stackless_evaluator ev(env);
    ev.set_cycle_registry(registry.get());
    ev.evaluate_script("(begin (set acc (list 1 2 (list 3))) (defun f (x) (+ x 1)) (set d (dict)) "
                       "(set-attr d \"k\" acc) (set g (generator (lambda () (yield acc)))) "
                       "(set e (ValueError \"no\")) (defclass P (init (self) self)) (set o (P)))",
                       env);
  }
  auto p = make_process();
  p->pid = 12;
  p->state.global_env = std::move(env);
  isolation_census census;
  const isolation_report r = walk_one(*p, {}, &census);
  EXPECT_TRUE(r) << r.message();
  EXPECT_EQ(r.message(), "");
  EXPECT_GT(r.nodes, 8u);
  EXPECT_EQ(census.size(), r.nodes);
  const isolation_report reach = walk_one(*p, reach_mode());
  EXPECT_TRUE(reach) << reach.message();
  const std::weak_ptr<environment> scope = p->state.global_env;
  p.reset(); // the scope's only holder: what is left is the script's cycles
  EXPECT_GT(collect_cycles(*registry).freed, 0u);
  EXPECT_TRUE(scope.expired()) << "the script's scope outlived its cycles' collection";
}

TEST(IsolationWalkTest, ASharedListIsNamedByItsPath) {
  // Another process holds a list this one keeps at acc[3]: counts refuses it as shared, naming
  // where the member holds it; reach names the outsider too. No census is kept from a refusal.
  const environment_ptr base = frozen_base();
  list_ptr shared = int_list(4);
  auto p = walk_proc(12, base, {{"acc", make_list({1, 2, 3, value_t{shared}})}});
  auto q = walk_proc(7, base, {{"mine", value_t{shared}}});
  shared.reset();
  isolation_census census;
  const isolation_report r = walk_one(*p, {}, &census);
  EXPECT_EQ(r.what, verdict::shared);
  EXPECT_STREQ(r.kind, "list");
  EXPECT_EQ(r.pid, 12);
  EXPECT_EQ(r.outsider, -1);
  EXPECT_EQ(r.path, "global_env.acc[3]");
  EXPECT_EQ(r.message(), "move: pid 12 shares a list (global_env.acc[3])");
  EXPECT_EQ(census.size(), 0u);
  const process *outsiders[] = {q.get()};
  const isolation_report reach = walk_one(*p, reach_mode(outsiders));
  EXPECT_EQ(reach.what, verdict::shared);
  EXPECT_STREQ(reach.kind, "list");
  EXPECT_EQ(reach.pid, 12);
  EXPECT_EQ(reach.outsider, 7);
  EXPECT_EQ(reach.path, "global_env.acc[3]");
  EXPECT_EQ(reach.message(), "move: pid 12 shares a list with pid 7 (global_env.acc[3])");
}

TEST(IsolationWalkTest, EachRootIsWalkedAndNamed) {
  // A list the test holds too, put in one root at a time: shared, and the path names that root,
  // the ones process_edges leaves out (exit_exception, uncaught, converted, a script's forms)
  // included. Given as an extra root (the test's hold counted as the member's), it is isolated.
  const environment_ptr base = frozen_base();
  const value_t v{int_list(2)};
  struct root_case {
    std::string path;
    std::function<void(process &)> put;
  };
  const auto frame_with = [&](const char *field) {
    eval_frame fr;
    if (std::string(field) == "env") {
      fr.env = environment::extend(base);
      fr.env->set("x", v);
    } else if (std::string(field) == "results") {
      fr.results = {value_t(1), v};
    } else {
      fr.extra_lists = {{value_t(1)}, {value_t(2), v}};
    }
    return fr;
  };
  const std::vector<root_case> cases = {
      {"global_env.d.k", [&](process &p) { p.state.global_env->set("d", make_dict({{"k", v}})); }},
      {"frame 0 env.x", [&](process &p) { p.state.stack.push_back(frame_with("env")); }},
      {"frame 1 results[1]",
       [&](process &p) {
         p.state.stack.emplace_back();
         p.state.stack.push_back(frame_with("results"));
       }},
      {"frame 0 extra_lists[1][1]",
       [&](process &p) { p.state.stack.push_back(frame_with("extra_lists")); }},
      {"result", [&](process &p) { p.state.result = v; }},
      {"root_expr[1]", [&](process &p) { p.state.root_expr = make_list({value_t(1), v}); }},
      {"macro 'm'", [&](process &p) { p.state.user_macros["m"] = {{}, v}; }},
      {"inbox[1].payload",
       [&](process &p) {
         p.inbox.push(make_dict({{"payload", value_t(1)}}));
         p.inbox.push(make_dict({{"payload", v}}));
       }},
      {"exit_code", [&](process &p) { p.exit_code = v; }},
      {"signal handler 'usr1'", [&](process &p) { p.signal_handlers["usr1"] = v; }},
      {"saved frame 0 env.x", [&](process &p) { p.saved_stack.push_back(frame_with("env")); }},
      {"saved_result", [&](process &p) { p.saved_result = v; }},
      {"watch handler 3", [&](process &p) { p.watch_handlers[3].handler = v; }},
      {"exit_exception", [&](process &p) { p.exit_exception = v; }},
      {"uncaught", [&](process &p) { p.state.uncaught = v; }},
      {"converted", [&](process &p) { p.state.converted = v; }},
      {"reading[0]",
       [&](process &p) {
         p.state.reading = std::make_shared<script_reader>("(1 2)", parse_options{});
         p.state.reading->forms().push_back(v);
       }},
      {"global_env.f.(env).x",
       [&](process &p) {
         auto scope = environment::extend(p.state.global_env);
         scope->set("x", v);
         auto c = std::make_shared<closure>();
         c->env_snapshot = std::move(scope);
         p.state.global_env->set("f", value_t{c});
       }},
      {"global_env.f.(body)[0][1]",
       [&](process &p) {
         auto c = std::make_shared<closure>();
         c->body = {make_list({value_t(symbol{"car"}), v})};
         p.state.global_env->set("f", value_t{c});
       }},
      {"global_env.g.(state) converted",
       [&](process &p) {
         auto g = std::make_shared<generator>(p.state.global_env);
         g->state.converted = v;
         p.state.global_env->set("g", value_t{g});
       }},
      {"global_env.g.(state) frame 0 env.x",
       [&](process &p) {
         auto g = std::make_shared<generator>(p.state.global_env);
         g->state.stack.push_back(frame_with("env"));
         p.state.global_env->set("g", value_t{g});
       }},
  };
  for (const root_case &c : cases) {
    SCOPED_TRACE(c.path);
    auto p = walk_proc(5, base);
    c.put(*p);
    const isolation_report r = walk_one(*p);
    EXPECT_EQ(r.what, verdict::shared) << r.message();
    EXPECT_STREQ(r.kind, "list");
    EXPECT_EQ(r.pid, 5);
    EXPECT_EQ(r.path, c.path);
    isolation_options counted;
    counted.extra_roots = std::span<const value_t>(&v, 1);
    const isolation_report as_root = walk_one(*p, counted);
    EXPECT_TRUE(as_root) << as_root.message();
    // The closure and generator cases close a cycle through the global env, which would outlive
    // the process and hold `v` for the next case (a leaked cycle: the walk refuses, rightly).
    p->state.global_env->bindings.clear();
  }
}

TEST(IsolationWalkTest, AScopeAboveTheGlobalOne) {
  // Two processes over one unfrozen scope (an unfrozen spawn base): the scope is shared, named as
  // the global env's outer. Frozen, the walk never enters it. A value only an extra root reaches
  // is named by it, with no member's pid.
  auto mid = environment::extend(frozen_base());
  mid->set("lib", make_list({1}));
  auto p = walk_proc(3, mid);
  auto q = walk_proc(4, mid);
  const isolation_report r = walk_one(*p);
  EXPECT_EQ(r.what, verdict::shared);
  EXPECT_STREQ(r.kind, "env");
  EXPECT_EQ(r.pid, 3);
  EXPECT_EQ(r.path, "global_env.(outer)");
  EXPECT_EQ(r.message(), "move: pid 3 shares an env (global_env.(outer))");
  mid->frozen = true;
  EXPECT_TRUE(walk_one(*p));

  const list_ptr keep = int_list(2);
  const value_t extra[] = {value_t(1), make_dict({{"payload", value_t{keep}}})};
  isolation_options o;
  o.extra_roots = extra;
  const isolation_report by_extra = walk_one(*q, o);
  EXPECT_EQ(by_extra.what, verdict::shared);
  EXPECT_EQ(by_extra.pid, -1);
  EXPECT_EQ(by_extra.path, "extra_roots[1].payload");
  EXPECT_EQ(by_extra.message(), "move: the members share a list (extra_roots[1].payload)");
}

TEST(IsolationWalkTest, ReachNamesTheOutsiderAndNotOtherHolders) {
  // reach asks whether another process reaches what the members reach: a host's hold doesn't
  // refuse (counts does), an outsider process does and is named, a value held for another key
  // (outsider_values) does with no pid, and a member listed among the outsiders is not one.
  const environment_ptr base = frozen_base();
  list_ptr shared = int_list(3);
  auto p = walk_proc(12, base, {{"a", value_t{shared}}});
  auto q = walk_proc(7, base, {{"b", make_list({value_t{shared}})}});
  auto other = walk_proc(8, base, {{"c", make_list({1})}});
  const process *bystander[] = {other.get()};
  EXPECT_EQ(walk_one(*p).what, verdict::shared); // the test holds it: counts refuses
  EXPECT_TRUE(walk_one(*p, reach_mode(bystander)));
  const process *both[] = {other.get(), q.get()};
  const isolation_report r = walk_one(*p, reach_mode(both));
  EXPECT_EQ(r.what, verdict::shared);
  EXPECT_STREQ(r.kind, "list");
  EXPECT_EQ(r.pid, 12);
  EXPECT_EQ(r.outsider, 7);
  EXPECT_EQ(r.path, "global_env.a");
  const value_t pending[] = {make_dict({{"payload", value_t{shared}}})};
  const isolation_report by_value = walk_one(*p, reach_mode(bystander, pending));
  EXPECT_EQ(by_value.what, verdict::shared);
  EXPECT_EQ(by_value.outsider, -1);
  EXPECT_EQ(by_value.pid, 12);
  const process *self[] = {p.get()};
  EXPECT_TRUE(walk_one(*p, reach_mode(self)));
}

TEST(IsolationWalkTest, MembersAreTakenTogether) {
  // Two processes sharing a list nothing else holds: isolated as a set, in both modes; either one
  // alone shares it. A member given twice is counted once.
  const environment_ptr base = frozen_base();
  list_ptr shared = int_list(3);
  auto p = walk_proc(1, base, {{"a", value_t{shared}}});
  auto q = walk_proc(2, base, {{"b", value_t{shared}}});
  shared.reset();
  const process *family[] = {p.get(), q.get()};
  EXPECT_TRUE(check_isolated(family));
  EXPECT_TRUE(check_isolated(family, reach_mode(family)));
  const process *twice[] = {p.get(), p.get(), q.get()};
  EXPECT_TRUE(check_isolated(twice));
  EXPECT_EQ(walk_one(*p).what, verdict::shared);
  const isolation_report r = walk_one(*q);
  EXPECT_EQ(r.pid, 2);
  EXPECT_EQ(r.path, "global_env.b");
  const process *one[] = {q.get()};
  EXPECT_EQ(walk_one(*p, reach_mode(one)).outsider, 2);
}

TEST(IsolationWalkTest, RefusedKindsAreNamed) {
  // What never changes group, in either mode: a future whose call has an owner, a lock wait, an
  // evaluator_method native, a lock form held outside the members. A lock form only the members
  // hold, and an ordinary data_object others hold too, are walked by. (An inline call's future:
  // AnInlineFuturesOutcomeIsOpaque.)
  const environment_ptr base = frozen_base();
  async_scheduler owner; // a threaded call's scheduler
  const auto refused = [](const process &p, const char *kind, const std::string &path) {
    for (const isolation_options &o : {isolation_options{}, reach_mode()}) {
      const isolation_report r = walk_one(p, o);
      EXPECT_EQ(r.what, verdict::refused_kind) << r.message();
      EXPECT_STREQ(r.kind, kind);
      EXPECT_EQ(r.pid, p.pid);
      EXPECT_EQ(r.path, path);
    }
  };
  {
    // Each process in a statement of its own: a braced list's elements are owners until the end
    // of the full-expression.
    auto p = walk_proc(1, base, {{"f", future_of(&owner)}});
    refused(*p, "future", "global_env.f.__call__");
    EXPECT_EQ(walk_one(*p).message(), "move: pid 1 holds a future (global_env.f.__call__)");
  }
  {
    auto w = std::make_shared<data_object>();
    w->type_name = detail::kLockWaitType;
    auto p = walk_proc(2, base, {{"w", make_list({value_t{w}})}});
    refused(*p, "lock wait", "global_env.w[0]");
  }
  {
    auto method = std::make_shared<closure>();
    native_fn fn = detail::evaluator_method{
        +[](void *, const closure_ptr &, std::span<const value_t>) { return nil_value(); }, nullptr,
        method};
    method.reset();
    auto p = walk_proc(3, base, {{"cls", make_dict({{"m", value_t{std::move(fn)}}})}});
    refused(*p, "evaluator method", "global_env.cls.m");
    EXPECT_EQ(walk_one(*p).message(), "move: pid 3 holds an evaluator method (global_env.cls.m)");
  }
  {
    value_t form = detail::make_lock_ops(nullptr);
    auto p = walk_proc(4, base, {{"with-lock", form}});
    refused(*p, "lock form", "global_env.with-lock"); // the test holds it too
    form = nil_value();
    EXPECT_TRUE(walk_one(*p));
    EXPECT_TRUE(walk_one(*p, reach_mode()));
  }
  {
    auto image = std::make_shared<data_object>();
    image->type_name = "image";
    auto p = walk_proc(5, base, {{"img", value_t{image}}});
    EXPECT_TRUE(walk_one(*p)); // read-only by contract: its count is never compared
  }
}

TEST(IsolationWalkTest, OpaqueStateRefusesBeforeTheWalk) {
  // State the walk can't see into refuses at once, by name, in either mode: data work (a heap
  // measurement too), last owners a release backlog keeps, an on_complete; and a generator's own
  // data work, named by where the member holds the generator. An empty backlog is nothing.
  const environment_ptr base = frozen_base();
  struct opaque_case {
    const char *kind;
    std::function<void(process &)> put;
  };
  const std::vector<opaque_case> cases = {
      {"data work", [](process &p) { p.state.data_work = std::make_shared<pending_data_work>(); }},
      {"release backlog",
       [](process &p) {
         auto backlog = std::make_shared<detail::release_backlog>();
         backlog->add(value_t{int_list(3)});
         p.state.backlog = std::move(backlog);
       }},
      {"on_complete", [](process &p) { p.on_complete = [](value_t) {}; }},
  };
  for (const opaque_case &c : cases) {
    SCOPED_TRACE(c.kind);
    auto p = walk_proc(9, base);
    c.put(*p);
    for (const isolation_options &o : {isolation_options{}, reach_mode()}) {
      const isolation_report r = walk_one(*p, o);
      EXPECT_EQ(r.what, verdict::opaque);
      EXPECT_STREQ(r.kind, c.kind);
      EXPECT_EQ(r.pid, 9);
      EXPECT_EQ(r.nodes, 0u);
      EXPECT_EQ(r.message(), std::string("move: pid 9 has opaque state: ") + c.kind);
    }
  }
  auto empty = walk_proc(9, base);
  empty->state.backlog = std::make_shared<detail::release_backlog>();
  EXPECT_TRUE(walk_one(*empty));

  auto p = walk_proc(10, base);
  auto g = std::make_shared<generator>(p->state.global_env);
  g->state.data_work = std::make_shared<pending_data_work>();
  p->state.global_env->set("g", value_t{g});
  g.reset();
  const isolation_report r = walk_one(*p);
  EXPECT_EQ(r.what, verdict::opaque);
  EXPECT_STREQ(r.kind, "data work");
  EXPECT_EQ(r.path, "global_env.g");
  EXPECT_EQ(r.message(), "move: pid 10 has opaque state: data work (global_env.g)");
  p->state.global_env->set("g", value_t{}); // the scope -> generator -> scope cycle (LeakSanitizer)
}

TEST(IsolationWalkTest, KeepAliveIsCountedAgainstItsMembers) {
  // counts with check_keep_alive: a keep_alive (a child's context, opaque to the walk) held by
  // anything but the members holding it refuses. Not checked without the option, nor in reach.
  const environment_ptr base = frozen_base();
  auto context = std::make_shared<int>(1);
  auto p = walk_proc(1, base);
  p->keep_alive = context;
  const isolation_report r = walk_one(*p);
  EXPECT_EQ(r.what, verdict::opaque);
  EXPECT_STREQ(r.kind, "keep_alive");
  EXPECT_EQ(r.pid, 1);
  isolation_options unchecked;
  unchecked.check_keep_alive = false;
  EXPECT_TRUE(walk_one(*p, unchecked));
  EXPECT_TRUE(walk_one(*p, reach_mode()));
  auto q = walk_proc(2, base);
  q->keep_alive = context;
  context.reset();
  const process *family[] = {p.get(), q.get()};
  EXPECT_TRUE(check_isolated(family));
  EXPECT_EQ(walk_one(*q).what, verdict::opaque); // alone: the other member holds it
  p->keep_alive.reset();
  EXPECT_TRUE(walk_one(*q));
}

TEST(IsolationWalkTest, TheCapRefusesAndKeepsNothing) {
  // Past max_nodes the walk stops: too_large, with no census, so nothing is taken. A cap of the
  // heap's exact size passes, and 0 is no cap.
  const environment_ptr base = frozen_base();
  std::vector<value_t> lists;
  for (int i = 0; i < 100; ++i)
    lists.push_back(make_list({i}));
  auto p = walk_proc(1, base, {{"many", make_list(std::move(lists))}});
  const std::size_t whole = walk_one(*p).nodes;
  EXPECT_GE(whole, 102u);
  isolation_options cap;
  cap.max_nodes = 10;
  isolation_census census;
  const isolation_report r = walk_one(*p, cap, &census);
  EXPECT_EQ(r.what, verdict::too_large);
  EXPECT_EQ(r.pid, 1);
  EXPECT_EQ(r.nodes, 11u);
  EXPECT_EQ(r.path, "");
  EXPECT_EQ(r.message(), "move: pid 1 reaches more than 10 nodes");
  EXPECT_EQ(census.size(), 0u);
  cycle_registry_ptr reg = make_cycle_registry();
  exec_context ctx;
  ctx.registry = reg.get();
  track_mutated(&ctx, std::get<list_ptr>(p->state.global_env->lookup("many")->v)); // no owner kept
  EXPECT_EQ(take_tracking(*reg, census).size(), 0u);
  EXPECT_EQ(tracked_objects(*reg), 1u);
  ctx.registry = nullptr;
  cap.max_nodes = whole;
  EXPECT_TRUE(walk_one(*p, cap));
  cap.max_nodes = 0;
  EXPECT_TRUE(walk_one(*p, cap));
}

TEST(IsolationWalkDeathTest, FewerOwnersThanReferencesIsAChangedHeap) {
  // A non-owning alias (no owner: use_count 0) stands in for a heap that changed under the walk:
  // fewer owners than references. Refused as shared; an enforcing build (debug, or
  // CVC_EXEC_VERIFY) stops there.
  const environment_ptr base = frozen_base();
  const list_ptr real = int_list(2);
  const list_ptr alias(list_ptr(), real.get());
  auto p = walk_proc(1, base, {{"a", value_t{alias}}});
  if (detail::pump_owner_verification()) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    EXPECT_DEATH(walk_one(*p), "the heap changed under the walk");
  } else {
    const isolation_report r = walk_one(*p);
    EXPECT_EQ(r.what, verdict::shared);
    EXPECT_STREQ(r.kind, "list");
    EXPECT_EQ(r.path, "global_env.a");
  }
}

TEST(IsolationWalkTest, TakeAndRetrackMoveTheEntries) {
  // A program left two cycles tracked in `from` (a defun in its scope, a list appended to itself),
  // beside a cycle of another holder's. take_tracking takes exactly the process's entries, and
  // `from` stays consistent: it tracks and collects on, and its collection no longer reaches the
  // moved cycle once the process drops it. retrack hands the entries to `to`, which frees it.
  const environment_ptr base = frozen_base();
  cycle_registry_ptr from = make_cycle_registry();
  cycle_registry_ptr to = make_cycle_registry();
  auto env = environment::extend(base);
  auto other = environment::extend(base);
  {
    stackless_evaluator ev(env);
    ev.set_cycle_registry(from.get());
    ev.evaluate_script("(begin (set big (collections.range 100)) (defun f (x) x) (set l (list 1)) "
                       "(append l l))",
                       env);
    ev.evaluate_script("(defun h (x) x)", other);
  }
  const std::size_t before = tracked_objects(*from);
  ASSERT_GE(before, 3u);
  const std::weak_ptr<environment> moved_env = env;
  const std::weak_ptr<environment> other_env = other;
  auto p = make_process();
  p->pid = 4;
  p->state.global_env = std::move(env);
  isolation_census census;
  ASSERT_TRUE(walk_one(*p, {}, &census));
  EXPECT_GT(census.size(), 0u);
  moved_tracking moved = take_tracking(*from, census);
  EXPECT_GE(moved.size(), 2u); // its scope and its list
  EXPECT_EQ(tracked_objects(*from), before - moved.size());
  // `from`'s index after the take: tracking an object twice still makes one entry.
  exec_context ctx;
  ctx.registry = from.get();
  auto fresh = environment::extend(base);
  track_captured_env(&ctx, fresh);
  track_captured_env(&ctx, fresh);
  EXPECT_EQ(tracked_objects(*from), before - moved.size() + 1);
  ctx.registry = nullptr;
  // The process drops its heap, and the other holder its cycle: `from` frees the other's only.
  p->release_state();
  other.reset();
  EXPECT_GT(collect_cycles(*from).freed, 0u);
  EXPECT_TRUE(other_env.expired());
  EXPECT_FALSE(moved_env.expired()) << "collected by the registry it left";
  retrack(*to, std::move(moved));
  EXPECT_EQ(moved.size(), 0u);
  EXPECT_GE(tracked_objects(*to), 2u);
  EXPECT_GT(collect_cycles(*to).freed, 0u);
  EXPECT_TRUE(moved_env.expired());
}

TEST(IsolationWalkTest, RetrackDropsTheDeadAndTracksOnce) {
  // retrack into the registry the entries came from, as a refused move does: they are tracked
  // there once again, deduplicated with what is tracked there already, and an entry whose object
  // went meanwhile is dropped.
  const environment_ptr base = frozen_base();
  cycle_registry_ptr reg = make_cycle_registry();
  exec_context ctx;
  ctx.registry = reg.get();
  list_ptr kept = int_list(2);
  list_ptr dies = int_list(2);
  track_mutated(&ctx, kept);
  track_mutated(&ctx, dies);
  auto p = walk_proc(2, base, {{"kept", value_t{kept}}, {"dies", value_t{dies}}});
  kept.reset();
  dies.reset();
  isolation_census census;
  ASSERT_TRUE(walk_one(*p, {}, &census));
  moved_tracking moved = take_tracking(*reg, census);
  EXPECT_EQ(moved.size(), 2u);
  EXPECT_EQ(tracked_objects(*reg), 0u);
  const list_ptr kept_again = std::get<list_ptr>(p->state.global_env->lookup("kept")->v);
  track_mutated(&ctx, kept_again); // tracked again before the retrack
  p->state.global_env->bindings.erase("dies");
  retrack(*reg, std::move(moved));
  EXPECT_EQ(tracked_objects(*reg), 1u);
  ctx.registry = nullptr;
}

TEST(IsolationWalkTest, TakeClearsTheBodySlotsOfMovedLists) {
  // The closures one lambda form makes share their (begin ...) list through their registry's
  // slot (closure_body.h). Once one moves, the source must not hand its list to the next closure
  // it makes, or two groups would share it.
  const value_t form = parse("(lambda () 1 2)");
  const environment_ptr base = frozen_base();
  cycle_registry_ptr from = make_cycle_registry();
  auto env = environment::extend(base);
  stackless_evaluator ev(env);
  ev.set_cycle_registry(from.get());
  const auto make = [&] {
    auto scope = environment::extend(base);
    return std::get<closure_ptr>(ev.evaluate(form, scope).v);
  };
  closure_ptr mover = make();
  closure_ptr probe = make();
  ASSERT_TRUE(mover->body_expr);
  ASSERT_EQ(mover->body_expr, probe->body_expr);
  probe.reset();
  const void *moved_body = mover->body_expr.get();
  auto p = walk_proc(6, base, {{"f", value_t{mover}}});
  mover.reset();
  isolation_census census;
  ASSERT_TRUE(walk_one(*p, {}, &census)) << walk_one(*p).message();
  const moved_tracking moved = take_tracking(*from, census);
  const closure_ptr after = make();
  ASSERT_TRUE(after->body_expr);
  EXPECT_NE(after->body_expr.get(), moved_body);
  ev.set_cycle_registry(nullptr);
}

TEST(IsolationWalkTest, AParkedProcessOfAScheduler) {
  // A scheduler's process, parked on a receive between steps, over a frozen base: its own scope
  // holds a list, a dict, a closure, a class and an instance, a generator. The walk finds it
  // isolated; its census takes its entries out of the scheduler's registry, and retracking them
  // there (a refused move) puts back as many.
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  async_scheduler sched;
  sched.set_watch_root(&tree);
  intrinsics_context ictx;
  ictx.sched = &sched;
  ictx.root = &tree;
  ictx.proc = make_process();
  environment_ptr base = builtins::make_default_environment();
  register_intrinsics(base, &ictx);
  process_ptr grabbed;
  builtins::register_fn(base, "grab", [&](std::span<const value_t>) -> value_t {
    grabbed = sched.current_process();
    return nil_value();
  });
  base->frozen = true;
  execute_options opts;
  opts.env = environment::extend(base);
  const int pid = sched.execute(
      std::string("(begin (set acc (list 1 2 (list 3))) (defun f (x) (+ x 1)) (set d (dict)) "
                  "(set-attr d \"k\" acc) (defclass P (init (self) self)) (set o (P)) "
                  "(set g (generator (lambda () (yield acc)))) (grab) (msg-recv \"walk.in\") 1)"),
      opts);
  opts.env.reset();
  for (int i = 0; i < 1000 && !(grabbed && grabbed->status == process_status::waiting); ++i)
    sched.sync_run_steps(100);
  ASSERT_TRUE(grabbed);
  ASSERT_EQ(grabbed->status, process_status::waiting);
  ASSERT_EQ(grabbed->pid, pid);
  isolation_census census;
  const isolation_report r = walk_one(*grabbed, {}, &census);
  ASSERT_TRUE(r) << r.message();
  cycle_registry &reg = *sched.evaluation_context().registry;
  const std::size_t before = tracked_objects(reg);
  moved_tracking moved = take_tracking(reg, census);
  EXPECT_GT(moved.size(), 0u);
  EXPECT_EQ(tracked_objects(reg), before - moved.size());
  retrack(reg, std::move(moved));
  EXPECT_EQ(tracked_objects(reg), before);
  grabbed.reset();
}

TEST(IsolationWalkTest, MessagesNameEachVerdict) {
  isolation_report r;
  EXPECT_EQ(r.message(), "");
  r.what = verdict::shared;
  r.kind = "env";
  r.pid = 3;
  r.path = "global_env.(outer)";
  EXPECT_EQ(r.message(), "move: pid 3 shares an env (global_env.(outer))");
  r.outsider = 7;
  EXPECT_EQ(r.message(), "move: pid 3 shares an env with pid 7 (global_env.(outer))");
  r = isolation_report{};
  r.what = verdict::refused_kind;
  r.kind = "lock wait";
  r.pid = 2;
  r.path = "frame 0 results[0]";
  EXPECT_EQ(r.message(), "move: pid 2 holds a lock wait (frame 0 results[0])");
  r = isolation_report{};
  r.what = verdict::opaque;
  r.kind = "on_complete";
  r.pid = 9;
  EXPECT_EQ(r.message(), "move: pid 9 has opaque state: on_complete");
  r = isolation_report{};
  r.what = verdict::too_large;
  r.kind = "heap";
  r.nodes = 1001;
  EXPECT_EQ(r.message(), "move: the members reach more than 1000 nodes");
}

TEST(IsolationWalkTest, TiesGoToTheRootsInTheirOrder) {
  // A node reached by routes of one length is named through the root that comes first in the
  // path pass's order. A scheduler's process runs frame 0 in its global env, so an unfrozen base
  // is named "global_env.(outer)", not through the frame; a list that is both the result and a
  // frame's value is named "result".
  auto mid = environment::extend(frozen_base());
  auto p = walk_proc(3, mid);
  auto q = walk_proc(4, mid);
  eval_frame fr;
  fr.env = p->state.global_env;
  p->state.stack.push_back(std::move(fr));
  isolation_report r = walk_one(*p);
  EXPECT_EQ(r.what, verdict::shared);
  EXPECT_STREQ(r.kind, "env");
  EXPECT_EQ(r.path, "global_env.(outer)");
  mid->frozen = true;
  const value_t v{int_list(2)};
  p->state.result = v;
  p->state.stack[0].results = {v};
  r = walk_one(*p);
  EXPECT_EQ(r.what, verdict::shared);
  EXPECT_EQ(r.path, "result");
}

TEST(IsolationWalkTest, AnInlineFuturesOutcomeIsOpaque) {
  // An inline call's future (no owner: settled before it returned) keeps its outcome, and every
  // await of a handle to the call is given that same value, which the walk can't see. Two
  // processes holding one such future whose kernel returned a list would both reach the list from
  // two threads after a move: the walk refuses a member holding one, as opaque, in either mode.
  // The other way round, a member that kept the outcome while the call is held elsewhere, is
  // shared: the call is an owner the member's references don't account for.
  const environment_ptr base = frozen_base();
  value_t handle =
      detail::make_awaitable_handle(std::make_shared<owned_awaitable>(nullptr, make_list({1, 2})));
  auto p1 = walk_proc(1, base, {{"f", future_dict(handle)}});
  auto p2 = walk_proc(2, base, {{"g", future_dict(handle)}});
  const std::shared_ptr<detail::awaitable> call = detail::awaitable_of(handle);
  handle = nil_value();
  ASSERT_EQ(call->owner(), nullptr);
  ASSERT_EQ(std::get<list_ptr>(call->outcome().v), std::get<list_ptr>(call->outcome().v));
  for (const isolation_options &o : {isolation_options{}, reach_mode()}) {
    const isolation_report r = walk_one(*p1, o);
    EXPECT_EQ(r.what, verdict::opaque) << r.message();
    EXPECT_STREQ(r.kind, "inline future");
    EXPECT_EQ(r.pid, 1);
    EXPECT_EQ(r.path, "global_env.f.__call__");
  }
  EXPECT_EQ(walk_one(*p1).message(),
            "move: pid 1 has opaque state: inline future (global_env.f.__call__)");
  // p2 awaits the call and keeps its outcome, then lets its future go; p1 still holds the call.
  p2->state.global_env->set("g", call->outcome());
  const isolation_report kept = walk_one(*p2);
  EXPECT_EQ(kept.what, verdict::shared) << kept.message();
  EXPECT_STREQ(kept.kind, "list");
  EXPECT_EQ(kept.path, "global_env.g");
}

// --- No memory: a registry's entries and its index commit together -------------------------------
// A track or a collection that runs out of memory at any of its allocations (bad_alloc, from the
// test-only fault hook) leaves the registry as it was: the same entries, each found by its
// object's address. A stale index (an entry one past the end, or positions from before a
// compaction) would point a later track at another object's entry, which that track then takes
// over: the other object is no longer tracked, and a cycle it is in would never be freed.

namespace {

list_ptr oom_list(int64_t i) { return std::get<list_ptr>(make_list({value_t(i)}).v); }

// A registry, a context tracking into it, and what it tracks (held here).
struct oom_registry {
  cycle_registry_ptr r;
  exec_context ctx;
  std::vector<list_ptr> held;
  ~oom_registry() { ctx.registry = nullptr; }
  void reset() {
    ctx.registry = nullptr;
    held.clear();
    r = make_cycle_registry();
    ctx.registry = r.get();
  }
  void track(const list_ptr &l) { track_mutated(&ctx, l); }
};

} // namespace

TEST(CycleRegistryOom, ATrackThatRunsOutLeavesTheRegistryAsItWas) {
  // Across the entries' growth points, so that the append's reallocation is among the faults.
  std::size_t failures = 0;
  for (std::size_t n = 0; n < 48; ++n) {
    SCOPED_TRACE("tracked before: " + std::to_string(n));
    oom_registry f;
    const auto fill = [&f, n] {
      f.reset();
      for (std::size_t i = 0; i < n; ++i) {
        f.held.push_back(oom_list(static_cast<int64_t>(i)));
        f.track(f.held.back());
      }
    };
    fill();
    const list_ptr a = oom_list(-1), b = oom_list(-2);
    failures += cvc_test::sweep_alloc_faults([&] { f.track(a); },
                                             [&](std::size_t) {
                                               EXPECT_EQ(tracked_objects(*f.r), n);
                                               // An entry left for `a` would be b's place next.
                                               f.track(b);
                                               f.track(a);
                                               EXPECT_EQ(tracked_objects(*f.r), n + 2);
                                               fill(); // as it was, for the next fault
                                             });
    EXPECT_EQ(tracked_objects(*f.r), n + 1);
    f.track(a);
    EXPECT_EQ(tracked_objects(*f.r), n + 1); // tracked once
    if (HasFailure())
      return;
  }
  if (failures == 0)
    GTEST_SKIP() << "no allocation failed: the fault hook does not reach this build";
}

TEST(CycleRegistryOom, ACollectionThatRunsOutLeavesTheRegistryAsItWas) {
  // A dead entry ahead of two live ones (the compaction moves them), the first holding an
  // untracked list, so the walk allocates for nodes past the candidates.
  oom_registry f;
  std::weak_ptr<std::vector<value_t>> second;
  const auto fill = [&f, &second] {
    f.reset();
    list_ptr dead = oom_list(0);
    f.track(dead);
    f.held.push_back(std::get<list_ptr>(make_list({make_list({value_t(1), value_t(2)})}).v));
    f.held.push_back(oom_list(2));
    f.track(f.held[0]);
    f.track(f.held[1]);
    second = f.held[1];
    dead.reset(); // dies after the others are made, so neither takes its address
    ASSERT_EQ(tracked_objects(*f.r), 3u);
  };
  fill();
  const std::size_t failures = cvc_test::sweep_alloc_faults(
      [&] { collect_cycles(*f.r); },
      [&](std::size_t) {
        if (tracked_objects(*f.r) != 3u) {
          ADD_FAILURE() << "the entries changed: " << tracked_objects(*f.r);
          return; // (tracking again through a stale index reads past the entries)
        }
        f.track(f.held[0]);
        f.track(f.held[1]);
        EXPECT_EQ(tracked_objects(*f.r), 3u) << "each live object is found at its entry";
        // Still tracked: a cycle it makes is freed.
        f.held[1]->push_back(value_t(f.held[1]));
        f.held.pop_back();
        EXPECT_GT(collect_cycles(*f.r).freed, 0u);
        EXPECT_TRUE(second.expired());
        fill(); // as it was, for the next fault
      });
  EXPECT_EQ(tracked_objects(*f.r), 2u); // the dead entry dropped
  if (failures == 0)
    GTEST_SKIP() << "no allocation failed: the fault hook does not reach this build";
}
