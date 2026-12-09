// Stage 3's move core (docs/STATE_EXEC_THREADED.md 4.3, 4.7, 4.15; S3.md S3a, section 4:
// WK-1..WK-10, PT-1, AD-1..AD-9, GT-1): the isolation walk, the process table's ordered insert,
// posted processes, moves between groups and the owner gate.
#include <cvc/core/app.h>
#include <cvc/core/exec_pool.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/detail/spawn_targets.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/exec_router.h>
#include <gtest/gtest.h>
#include <memory>
#include <stdexcept>
#include <string>

namespace se = cvc::state_exec;

namespace {

// S3a.0: what the interface commit builds (the gate, the registry, the directory's move, the
// refusals' names); the rest are its stubs.
TEST(MovesInterfaces, TheOwnerGateCountsWhatIsInFlight) {
  se::detail::owner_gate g;
  EXPECT_FALSE(g.closing());
  EXPECT_TRUE(g.enter());
  EXPECT_TRUE(g.enter());
  EXPECT_EQ(g.in_flight(), 2u);
  g.close();
  EXPECT_TRUE(g.closing());
  EXPECT_FALSE(g.enter()); // refused while closing, and not counted
  EXPECT_EQ(g.in_flight(), 2u);
  g.close(); // two closers nest
  g.reopen();
  EXPECT_TRUE(g.closing());
  g.leave();
  g.leave();
  EXPECT_EQ(g.in_flight(), 0u);
  g.reopen();
  EXPECT_FALSE(g.closing());
  EXPECT_TRUE(g.enter());
}

TEST(MovesInterfaces, TheRouterHandsOutOneGatePerOwner) {
  cvc::app app;
  se::exec_router &router = app.exec_router();
  std::shared_ptr<se::detail::owner_gate> a = router.owner_gate("doc.a");
  ASSERT_TRUE(a);
  EXPECT_EQ(router.owner_gate("doc.a"), a);
  EXPECT_NE(router.owner_gate("doc.b"), a);
  a->close();
  EXPECT_TRUE(router.owner_gate("doc.a")->closing()); // the same gate while one holds it
  a->reopen();
}

struct test_targets final : se::detail::spawn_targets {
  explicit test_targets(std::string o) : owner_(std::move(o)) {}
  const std::string &owner() const noexcept override { return owner_; }
  // S3b.0's entry points: the registry never calls them.
  int place(se::detail::spawn_request &&) override { return -1; }
  std::optional<se::published_process> ended(int) const override { return std::nullopt; }
  std::string owner_;
};

TEST(MovesInterfaces, TheSpawnTargetRegistryIsByOwner) {
  cvc::app app;
  se::exec_router &router = app.exec_router();
  EXPECT_EQ(router.spawn_targets_of("doc.a"), nullptr);
  auto t = std::make_shared<test_targets>("doc.a");
  router.register_spawn_targets("doc.a", t);
  EXPECT_EQ(router.spawn_targets_of("doc.a"), t);
  EXPECT_EQ(router.spawn_targets_of(""), nullptr);
  EXPECT_THROW(router.register_spawn_targets("doc.a", std::make_shared<test_targets>("doc.a")),
               std::logic_error);
  EXPECT_THROW(router.register_spawn_targets("", std::make_shared<test_targets>("")),
               std::invalid_argument);
  EXPECT_THROW(router.register_spawn_targets("doc.b", nullptr), std::invalid_argument);
  std::shared_ptr<se::detail::spawn_targets> held = router.spawn_targets_of("doc.a");
  router.unregister_spawn_targets("doc.a");
  EXPECT_EQ(router.spawn_targets_of("doc.a"), nullptr);
  EXPECT_EQ(held->owner(), "doc.a"); // a holder keeps it alive
  router.unregister_spawn_targets("doc.a");
}

TEST(MovesInterfaces, TheDirectoryMoveKeepsTheOwner) {
  cvc::app app;
  se::exec_group::options a;
  a.name = "a";
  a.app = &app;
  se::exec_group ga(a);
  se::exec_group::options b;
  b.name = "b";
  b.app = &app;
  se::exec_group gb(b);
  se::exec_directory &dir = app.exec_router().directory();
  dir.add(100000, ga.route(), "doc.a");
  dir.move(100000, gb.route());
  const std::optional<se::directory_entry> e = dir.find(100000);
  ASSERT_TRUE(e);
  EXPECT_EQ(e->group, gb.route());
  EXPECT_EQ(e->owner, "doc.a");
  dir.remove(100000);
}

TEST(MovesInterfaces, EachRefusalHasAName) {
  EXPECT_EQ(se::to_string(se::move_refusal::none), "none");
  EXPECT_EQ(se::to_string(se::move_refusal::not_ready), "not ready");
  EXPECT_EQ(se::to_string(se::move_refusal::shared), "shared");
  EXPECT_EQ(se::to_string(se::move_refusal::target_closed), "target closed");
}

TEST(MovesInterfaces, TheSyncSchedulerRefusesAMove) {
  se::scheduler sched;
  bool result = true;
  se::control_cmd cmd;
  cmd.what = se::control_cmd::kind::move;
  cmd.move = std::make_shared<se::move_order>();
  cmd.done = [&](bool r) { result = r; };
  EXPECT_TRUE(sched.post_control(-1, std::move(cmd)));
  sched.step(); // applies what is posted at its top
  EXPECT_FALSE(result);
}

} // namespace

// --- S3a: the walk, the table and moves (S3.md 4) ---

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_call.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/detail/lock_home.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/heap.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/process_table.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <queue>
#include <random>
#include <set>
#include <span>
#include <sstream>
#include <thread>
#include <utility>
#include <vector>

namespace {

using se::value_t;
using wk_verdict = se::isolation_report::verdict;
using mv_clock = std::chrono::steady_clock;

constexpr double kMvInf = std::numeric_limits<double>::infinity();
// A pump's steps where a case only needs its processes to get on with their programs.
constexpr std::uint64_t kMvSteps = 200;
// A process's own backstop, and the ceiling on any loop that waits for an event (rule 7: a hang
// guard only, far above what the event takes).
constexpr double kMvProcessCeiling = 300.0;
constexpr double kMvCeiling = 60.0;

double mv_since(mv_clock::time_point t) {
  return std::chrono::duration<double>(mv_clock::now() - t).count();
}

value_t mv_envelope(const std::string &payload) {
  return se::make_dict({{"payload", value_t(payload)}});
}

// --- The walk (WK): processes of a bare scheduler, or made by hand ---

const char *wk_name(wk_verdict v) {
  switch (v) {
  case wk_verdict::isolated:
    return "isolated";
  case wk_verdict::shared:
    return "shared";
  case wk_verdict::refused_kind:
    return "refused_kind";
  case wk_verdict::opaque:
    return "opaque";
  case wk_verdict::too_large:
    return "too_large";
  }
  return "?";
}

std::string wk_kind(const se::isolation_report &r) { return r.kind ? r.kind : ""; }

// What a report says, for a failure's message.
std::string wk_says(const se::isolation_report &r) {
  return std::string(wk_name(r.what)) + " kind=" + (r.kind ? r.kind : "(none)") +
         " pid=" + std::to_string(r.pid) + " outsider=" + std::to_string(r.outsider) +
         " path=" + r.path + " nodes=" + std::to_string(r.nodes) + " message=" + r.message();
}

// A frozen scope over the stdlib, as a host builds a movable child's base: a default environment
// frozen before any process extends it.
se::environment_ptr wk_frozen_base() {
  se::environment_ptr base = se::builtins::make_default_environment();
  base->frozen = true;
  return base;
}

se::isolation_report wk_walk(std::vector<const se::process *> members,
                             const se::isolation_options &opts = {},
                             se::isolation_census *census = nullptr) {
  return se::check_isolated(std::span<const se::process *const>(members.data(), members.size()),
                            opts, census);
}

// A bare async scheduler tracking into a registry of the case's, pumped on the test thread. Each
// process runs in a scope of its own over the base the case gives, with `grab` bound in that
// scope: (grab) keeps the process that calls it, so the case can walk it between steps.
struct wk_world {
  se::cycle_registry_ptr reg = se::make_cycle_registry(); // outlives the scheduler
  se::async_scheduler sched;
  std::map<int, se::process_ptr> grabbed;
  std::vector<int> expected; // the processes run() waits to see grabbed

  wk_world() { sched.set_cycle_registry(reg.get()); }
  wk_world(const wk_world &) = delete;
  wk_world &operator=(const wk_world &) = delete;

  // The process's options die with this call, so only the process holds its env.
  int submit(const std::string &script, const se::environment_ptr &base,
             std::vector<std::pair<std::string, value_t>> bindings = {},
             const std::function<void(se::execute_options &)> &tweak = {}) {
    se::execute_options o;
    o.env = se::environment::extend(base);
    for (auto &[name, v] : bindings)
      o.env->set(name, std::move(v));
    se::builtins::register_fn(o.env, "grab", [this](se::call_args) -> value_t {
      grabbed[sched.current_pid()] = sched.current_process();
      return se::nil_value();
    });
    o.max_time = kMvProcessCeiling;
    if (tweak)
      tweak(o);
    const int pid = sched.execute(script, o);
    expected.push_back(pid);
    return pid;
  }
  // Run `steps` steps, then on until every expected process has called (grab): at slice steps
  // above 1 (CVC_EXEC_SLICE_STEPS) one pick may take a whole budget for one process.
  void run(std::uint64_t steps) {
    sched.sync_run_steps(steps);
    for (int n = 0; n < 1000 && std::any_of(expected.begin(), expected.end(),
                                            [this](int pid) { return !grabbed.count(pid); });
         ++n)
      sched.sync_run_steps(steps);
  }
  const se::process *proc(int pid) const {
    const auto it = grabbed.find(pid);
    return it == grabbed.end() ? nullptr : it->second.get();
  }
  // The walk, on this thread as the scheduler's pump owner, between steps.
  se::isolation_report walk(std::vector<const se::process *> members,
                            const se::isolation_options &opts = {},
                            se::isolation_census *census = nullptr) {
    se::async_scheduler::pump_owner_scope token(sched);
    return wk_walk(std::move(members), opts, census);
  }
};

// A process made by hand, for the kinds no program makes between steps: a scope of its own over a
// frozen base, and nothing else.
se::process_ptr wk_hand_process(int pid) {
  se::process_ptr p = se::make_process();
  p->pid = pid;
  p->state.global_env = se::environment::extend(wk_frozen_base());
  return p;
}

// A threaded async call's handle as a future holds it: its call has an owner (a scheduler).
struct wk_owned_call final : se::detail::awaitable {
  explicit wk_owned_call(const se::async_scheduler *owner) : owner_(owner) {}
  const std::string &function_name() const override { return name_; }
  const se::async_scheduler *owner() const noexcept override { return owner_; }
  std::uint64_t owner_serial() const noexcept override { return owner_->serial(); }
  bool finished() const override { return false; }
  bool wait(std::optional<double>) override { return false; }
  value_t outcome() override { return se::nil_value(); }
  std::string name_ = "wk-call";
  const se::async_scheduler *owner_;
};

// The bindings of `env` and the scopes above it that hold a list or a dict (a built-in class dict
// is read-only and shared by design: not counted).
std::vector<std::string> wk_mutables(const se::environment_ptr &env) {
  std::vector<std::string> found;
  int depth = 0;
  for (const se::environment *e = env.get(); e; e = e->outer.get(), ++depth)
    for (const auto &[name, v] : e->bindings) {
      if (std::holds_alternative<se::list_ptr>(v.v))
        found.push_back(std::to_string(depth) + ":" + name + " (list)");
      else if (const auto *d = std::get_if<se::dict_ptr>(&v.v);
               d && *d && !se::is_builtin_class_dict(d->get()))
        found.push_back(std::to_string(depth) + ":" + name + " (dict)");
    }
  return found;
}

// WK-1: a child over a frozen base, the stdlib and the built-in class dicts is isolated.
TEST(Walk, WK01_FrozenScopesAreSkipped) {
  cvc::app app;
  wk_world w;
  const int pid =
      w.submit("(begin (set xs (list 1 2 (list 3 4))) (set d (dict \"a\" (list 5 6))) "
               "(defun sq (x) (* x x)) (set ys (list (sq 2) (sq 3))) (set r (collections.range 4)) "
               "(set e (try (raise (ValueError \"bad\")) (catch (ValueError err) err))) "
               "(set cls (get-attr e \"__class__\")) (set f (math.floor 2.5)) (grab) "
               "(set i 0) (while #t (set i (+ i 1))))",
               se::frozen_builtins(app));
  w.run(kMvSteps);
  const se::process *p = w.proc(pid);
  ASSERT_NE(p, nullptr) << w.sched.get_exit_error(pid).value_or("(not grabbed)");
  ASSERT_EQ(p->status, se::process_status::ready);
  // What it reaches holds the frozen base and a built-in class dict, which the walk skips.
  ASSERT_TRUE(p->state.global_env->outer);
  EXPECT_TRUE(p->state.global_env->outer->frozen);
  const value_t *cls = p->state.global_env->lookup("cls");
  ASSERT_TRUE(cls && std::holds_alternative<se::dict_ptr>(cls->v));
  EXPECT_TRUE(se::is_builtin_class_dict(std::get<se::dict_ptr>(cls->v).get()));

  se::isolation_census census;
  const se::isolation_report r = w.walk({p}, {}, &census);
  EXPECT_STREQ(wk_name(r.what), "isolated") << wk_says(r);
  EXPECT_TRUE(r);
  EXPECT_GT(r.nodes, 0u);
  EXPECT_GT(census.size(), 0u);
  EXPECT_EQ(r.message(), "");
  se::isolation_options reach;
  reach.how = se::isolation_options::mode::reach;
  EXPECT_STREQ(wk_name(w.walk({p}, reach).what), "isolated");

  // A second child over the same frozen base: each alone and both together are isolated (a
  // frozen scope is never compared, however many hold it).
  const int other =
      w.submit("(begin (set zs (list 7)) (grab) (while #t 0))", se::frozen_builtins(app));
  w.run(kMvSteps);
  const se::process *q = w.proc(other);
  ASSERT_NE(q, nullptr);
  EXPECT_STREQ(wk_name(w.walk({q}).what), "isolated");
  EXPECT_STREQ(wk_name(w.walk({p, q}).what), "isolated");
  se::isolation_options against = reach;
  const se::process *const outsiders[] = {q};
  against.outsiders = outsiders;
  EXPECT_STREQ(wk_name(w.walk({p}, against).what), "isolated");
}

// WK-2: two children over one unfrozen base: shared, the base named as an env.
TEST(Walk, WK02_AnUnfrozenSharedBaseIsShared) {
  wk_world w;
  se::environment_ptr base = se::builtins::make_default_environment(); // not frozen
  const char *script = "(begin (set xs (list 1 2)) (grab) (while #t 0))";
  const int p1 = w.submit(script, base);
  const int p2 = w.submit(script, base);
  base.reset(); // the two children hold it now
  w.run(kMvSteps);
  ASSERT_NE(w.proc(p1), nullptr);
  ASSERT_NE(w.proc(p2), nullptr);
  const se::isolation_report r = w.walk({w.proc(p1)});
  EXPECT_STREQ(wk_name(r.what), "shared") << wk_says(r);
  EXPECT_EQ(wk_kind(r), "env") << wk_says(r);
  EXPECT_EQ(r.pid, p1);
  // The path names the base: held through the member's global env, past that env itself.
  EXPECT_EQ(r.path.rfind("global_env", 0), 0u) << r.path;
  EXPECT_GT(r.path.size(), std::string("global_env").size()) << r.path;
  EXPECT_NE(r.message().find("env"), std::string::npos) << r.message();
  EXPECT_NE(r.message().find(std::to_string(p1)), std::string::npos) << r.message();
  // Its only holders taken together: isolated.
  EXPECT_STREQ(wk_name(w.walk({w.proc(p1), w.proc(p2)}).what), "isolated");
}

// WK-3 (IS-9): a list another process holds: shared, named where the member holds it; in reach
// mode, the outsider named.
TEST(Walk, WK03_AListAnotherProcessHolds) {
  wk_world w;
  value_t acc = se::make_list({value_t(int64_t(1)), se::make_list({value_t(int64_t(2))})});
  const char *script = "(begin (grab) (while #t 0))";
  const int p1 = w.submit(script, wk_frozen_base(), {{"acc", acc}});
  const int p2 = w.submit(script, wk_frozen_base(), {{"acc", acc}});
  acc = se::nil_value(); // the two processes hold it now
  w.run(kMvSteps);
  const se::process *m = w.proc(p1);
  const se::process *o = w.proc(p2);
  ASSERT_NE(m, nullptr);
  ASSERT_NE(o, nullptr);

  const se::isolation_report r = w.walk({m});
  EXPECT_STREQ(wk_name(r.what), "shared") << wk_says(r);
  EXPECT_EQ(wk_kind(r), "list") << wk_says(r);
  EXPECT_EQ(r.pid, p1);
  EXPECT_NE(r.path.find("acc"), std::string::npos) << r.path;
  EXPECT_NE(r.message().find("list"), std::string::npos) << r.message();

  se::isolation_options reach;
  reach.how = se::isolation_options::mode::reach;
  const se::process *const outsiders[] = {o};
  reach.outsiders = outsiders;
  const se::isolation_report rr = w.walk({m}, reach);
  EXPECT_STREQ(wk_name(rr.what), "shared") << wk_says(rr);
  EXPECT_EQ(wk_kind(rr), "list") << wk_says(rr);
  EXPECT_EQ(rr.pid, p1);
  EXPECT_EQ(rr.outsider, p2) << wk_says(rr);
  EXPECT_NE(rr.path.find("acc"), std::string::npos) << rr.path;
  // Reach tests only against the outsiders it is given; both holders together are isolated.
  se::isolation_options alone;
  alone.how = se::isolation_options::mode::reach;
  EXPECT_STREQ(wk_name(w.walk({m}, alone).what), "isolated");
  EXPECT_STREQ(wk_name(w.walk({m, o}).what), "isolated");
}

// WK-4: MC.6's shape: a fork family passed whole is isolated in both modes; one member alone is
// shared.
TEST(Walk, WK04_AFamilyAsASet) {
  wk_world w;
  const int parent = w.submit("(begin (set xs (list 1 (list 2 3))) (set d (dict \"k\" xs)) "
                              "(set i 0) (while #t (begin (grab) (set i (+ i 1)))))",
                              wk_frozen_base());
  w.run(50);
  const int child = w.sched.fork(parent);
  ASSERT_GT(child, 0);
  w.expected.push_back(child);
  w.run(50);
  const se::process *pp = w.proc(parent);
  const se::process *cp = w.proc(child);
  ASSERT_NE(pp, nullptr);
  ASSERT_NE(cp, nullptr) << "the child never stepped";

  se::isolation_options reach;
  reach.how = se::isolation_options::mode::reach;
  const se::isolation_report whole = w.walk({pp, cp});
  EXPECT_STREQ(wk_name(whole.what), "isolated") << wk_says(whole);
  const se::isolation_report whole_reach = w.walk({pp, cp}, reach);
  EXPECT_STREQ(wk_name(whole_reach.what), "isolated") << wk_says(whole_reach);

  const se::isolation_report one = w.walk({pp});
  EXPECT_STREQ(wk_name(one.what), "shared") << wk_says(one);
  EXPECT_EQ(one.pid, parent);
  const se::isolation_report other = w.walk({cp});
  EXPECT_STREQ(wk_name(other.what), "shared") << wk_says(other);
  EXPECT_EQ(other.pid, child);
  se::isolation_options against = reach;
  const se::process *const outsiders[] = {cp};
  against.outsiders = outsiders;
  const se::isolation_report one_reach = w.walk({pp}, against);
  EXPECT_STREQ(wk_name(one_reach.what), "shared") << wk_says(one_reach);
  EXPECT_EQ(one_reach.outsider, child) << wk_says(one_reach);
}

// WK-5: data work, a non-empty release backlog, on_complete, a future with an owner and a lock
// wait are each refused, by name.
TEST(Walk, WK05_OpaqueAndRefusedKinds) {
  {
    const se::process_ptr p = wk_hand_process(21);
    const se::isolation_report r = wk_walk({p.get()});
    EXPECT_STREQ(wk_name(r.what), "isolated") << "the baseline: " << wk_says(r);
  }
  {
    SCOPED_TRACE("data work");
    const se::process_ptr p = wk_hand_process(22);
    auto work = std::make_shared<se::pending_data_work>();
    work->job = se::make_copy_job(se::make_list({value_t(int64_t(1)), value_t(int64_t(2))}));
    p->state.data_work = std::move(work);
    const se::isolation_report r = wk_walk({p.get()});
    EXPECT_STREQ(wk_name(r.what), "opaque") << wk_says(r);
    EXPECT_EQ(wk_kind(r), "data work") << wk_says(r);
    EXPECT_EQ(r.pid, 22);
    EXPECT_NE(r.message(), "");
  }
  {
    SCOPED_TRACE("a release backlog");
    const se::process_ptr p = wk_hand_process(23);
    p->state.backlog = std::make_shared<se::detail::release_backlog>();
    p->state.backlog->add(se::make_list({value_t(int64_t(1)), value_t(int64_t(2))}));
    ASSERT_FALSE(p->state.backlog->empty());
    const se::isolation_report r = wk_walk({p.get()});
    EXPECT_STREQ(wk_name(r.what), "opaque") << wk_says(r);
    EXPECT_NE(wk_kind(r).find("backlog"), std::string::npos) << wk_says(r);
    EXPECT_EQ(r.pid, 23);
  }
  {
    SCOPED_TRACE("on_complete");
    const se::process_ptr p = wk_hand_process(24);
    p->on_complete = [](value_t) {};
    const se::isolation_report r = wk_walk({p.get()});
    EXPECT_STREQ(wk_name(r.what), "opaque") << wk_says(r);
    EXPECT_NE(wk_kind(r).find("complete"), std::string::npos) << wk_says(r);
    EXPECT_EQ(r.pid, 24);
  }
  {
    SCOPED_TRACE("a future with an owner");
    se::async_scheduler owner;
    const se::process_ptr p = wk_hand_process(25);
    p->state.global_env->set(
        "f", se::make_dict({{"__future__", value_t(std::string("wk5.f"))},
                            {"__async_call__", se::detail::make_awaitable_handle(
                                                   std::make_shared<wk_owned_call>(&owner))}}));
    ASSERT_TRUE(se::is_async_future(*p->state.global_env->lookup("f")));
    const se::isolation_report r = wk_walk({p.get()});
    EXPECT_STREQ(wk_name(r.what), "refused_kind") << wk_says(r);
    EXPECT_EQ(wk_kind(r), "future") << wk_says(r);
    EXPECT_EQ(r.pid, 25);
    EXPECT_NE(r.path.find('f'), std::string::npos) << r.path;
  }
  {
    SCOPED_TRACE("a lock wait");
    const se::process_ptr p = wk_hand_process(26);
    auto wait = std::make_shared<se::data_object>();
    wait->type_name = se::detail::kLockWaitType;
    p->state.global_env->set("w", value_t(std::move(wait)));
    const se::isolation_report r = wk_walk({p.get()});
    EXPECT_STREQ(wk_name(r.what), "refused_kind") << wk_says(r);
    EXPECT_EQ(wk_kind(r), "lock wait") << wk_says(r);
    EXPECT_EQ(r.pid, 26);
  }
}

// WK-6: a keep_alive held outside is opaque with check_keep_alive and isolated without; a host-held
// env is shared in counts, isolated given as an extra root, and isolated in reach.
TEST(Walk, WK06_KeepAliveAndExtraRoots) {
  wk_world w;
  auto held = std::make_shared<int>(7);
  const char *script = "(begin (set xs (list 1 2)) (grab) (while #t 0))";
  const int kept = w.submit(script, wk_frozen_base(), {},
                            [&held](se::execute_options &o) { o.keep_alive = held; });
  const int own = w.submit(script, wk_frozen_base(), {}, [](se::execute_options &o) {
    o.keep_alive = std::make_shared<int>(8); // the process's alone
  });
  const int hosted = w.submit(script, wk_frozen_base());
  w.run(kMvSteps);
  ASSERT_NE(w.proc(kept), nullptr);
  ASSERT_NE(w.proc(own), nullptr);
  ASSERT_NE(w.proc(hosted), nullptr);

  const se::isolation_report r = w.walk({w.proc(kept)});
  EXPECT_STREQ(wk_name(r.what), "opaque") << wk_says(r);
  EXPECT_EQ(r.pid, kept);
  se::isolation_options unchecked;
  unchecked.check_keep_alive = false;
  EXPECT_STREQ(wk_name(w.walk({w.proc(kept)}, unchecked).what), "isolated");
  EXPECT_STREQ(wk_name(w.walk({w.proc(own)}).what), "isolated");
  held.reset(); // now the process's alone too
  EXPECT_STREQ(wk_name(w.walk({w.proc(kept)}).what), "isolated");

  // The host keeps the process's global env (through a value of its own, as a holder a restore
  // rebuilds would).
  auto c = std::make_shared<se::closure>();
  c->env_snapshot = w.proc(hosted)->state.global_env;
  const value_t host_value(std::move(c));
  const se::isolation_report counts = w.walk({w.proc(hosted)});
  EXPECT_STREQ(wk_name(counts.what), "shared") << wk_says(counts);
  EXPECT_EQ(wk_kind(counts), "env") << wk_says(counts);
  se::isolation_options extra;
  extra.extra_roots = std::span<const value_t>(&host_value, 1);
  const se::isolation_report rooted = w.walk({w.proc(hosted)}, extra);
  EXPECT_STREQ(wk_name(rooted.what), "isolated") << wk_says(rooted);
  se::isolation_options reach;
  reach.how = se::isolation_options::mode::reach;
  const se::isolation_report reached = w.walk({w.proc(hosted)}, reach);
  EXPECT_STREQ(wk_name(reached.what), "isolated") << wk_says(reached);
}

// WK-7: a dropped closure cycle whose outer is the global env refuses until one collection of the
// process's registry.
TEST(Walk, WK07_RetryAfterCollection) {
  wk_world w;
  const int pid = w.submit("(begin (set xs (list 1 2)) (let ((h nil)) (set h (lambda () h)) 1) "
                           "(grab) (set i 0) (while #t (set i (+ i 1))))",
                           wk_frozen_base());
  w.run(kMvSteps);
  const se::process *p = w.proc(pid);
  ASSERT_NE(p, nullptr);
  ASSERT_GT(se::tracked_since_collection(*w.reg), 0u);
  const se::isolation_report r = w.walk({p});
  EXPECT_STREQ(wk_name(r.what), "shared") << wk_says(r);
  EXPECT_EQ(wk_kind(r), "env") << wk_says(r);
  const se::cycle_stats s = se::collect_cycles(*w.reg);
  EXPECT_GT(s.freed, 0u);
  EXPECT_EQ(se::tracked_since_collection(*w.reg), 0u);
  const se::isolation_report again = w.walk({p});
  EXPECT_STREQ(wk_name(again.what), "isolated") << wk_says(again);
}

// WK-8: max_nodes 1000 over a 5000-node heap: too_large, and nothing taken.
TEST(Walk, WK08_TooLarge) {
  wk_world w;
  std::vector<value_t> rows;
  rows.reserve(5000);
  for (int i = 0; i < 5000; ++i)
    rows.push_back(se::make_list({value_t(int64_t(i))}));
  const int pid = w.submit("(begin (defun f (x) x) (grab) (while #t 0))", wk_frozen_base(),
                           {{"big", se::make_list(std::move(rows))}});
  w.run(kMvSteps);
  const se::process *p = w.proc(pid);
  ASSERT_NE(p, nullptr);
  const std::size_t tracked = se::tracked_objects(*w.reg);
  ASSERT_GT(tracked, 0u); // the defun's scope

  se::isolation_options capped;
  capped.max_nodes = 1000;
  se::isolation_census census;
  const se::isolation_report r = w.walk({p}, capped, &census);
  EXPECT_STREQ(wk_name(r.what), "too_large") << wk_says(r);
  EXPECT_GE(r.nodes, 1000u);
  EXPECT_EQ(census.size(), 0u);
  {
    se::async_scheduler::pump_owner_scope token(w.sched);
    const se::moved_tracking taken = se::take_tracking(*w.reg, census);
    EXPECT_EQ(taken.size(), 0u);
  }
  EXPECT_EQ(se::tracked_objects(*w.reg), tracked);

  se::isolation_options uncapped;
  uncapped.max_nodes = 0;
  const se::isolation_report all = w.walk({p}, uncapped);
  EXPECT_STREQ(wk_name(all.what), "isolated") << wk_says(all);
  EXPECT_GE(all.nodes, 5001u);
  EXPECT_STREQ(wk_name(w.walk({p}).what), "isolated"); // the default cap, 1 << 20
}

// WK-9: after take_tracking the source's collection never reaches the moved nodes; after retrack
// the target's collects a moved cycle the process dropped.
TEST(Walk, WK09_TakeAndRetrack) {
  // The target's registry outlives the world: it ends up tracking the process's scopes, which its
  // deleter collects once the scheduler has let go of them.
  se::cycle_registry_ptr target = se::make_cycle_registry();
  wk_world w;
  // keep holds the cycle alone: the top-level begin keeps each of its forms' values in its frame,
  // so the set is wrapped in a begin of its own, whose value is nil.
  const int pid = w.submit("(begin (defun mk () (begin (defun inner () inner) inner)) "
                           "(begin (set keep (mk)) nil) (grab) (set i 0) "
                           "(while #t (set i (+ i 1))))",
                           wk_frozen_base());
  w.run(kMvSteps);
  const se::process *p = w.proc(pid);
  ASSERT_NE(p, nullptr);
  // The cycle it keeps: inner and the call scope inner is bound in.
  std::weak_ptr<se::environment> scope;
  {
    const value_t *k = p->state.global_env->lookup("keep");
    ASSERT_TRUE(k && std::holds_alternative<se::closure_ptr>(k->v));
    scope = std::get<se::closure_ptr>(k->v)->env_snapshot;
  }
  ASSERT_FALSE(scope.expired());
  ASSERT_GT(se::tracked_objects(*w.reg), 0u);

  se::isolation_census census;
  const se::isolation_report r = w.walk({p}, {}, &census);
  ASSERT_STREQ(wk_name(r.what), "isolated") << wk_says(r);
  se::moved_tracking moved;
  {
    se::async_scheduler::pump_owner_scope token(w.sched);
    moved = se::take_tracking(*w.reg, census);
  }
  EXPECT_GT(moved.size(), 0u);

  // The process drops the cycle (the host does it for it, between steps).
  p->state.global_env->set("keep", se::nil_value());
  // The source's collection doesn't reach the moved nodes: the dropped cycle is not freed there.
  const se::cycle_stats at_source = se::collect_cycles(*w.reg);
  EXPECT_EQ(at_source.freed, 0u);
  EXPECT_FALSE(scope.expired());
  // Retracked into the target, it is the target's collection that frees it.
  se::retrack(*target, std::move(moved));
  EXPECT_GT(se::tracked_objects(*target), 0u);
  const se::cycle_stats at_target = se::collect_cycles(*target);
  EXPECT_GT(at_target.freed, 0u);
  EXPECT_TRUE(scope.expired());
}

// WK-10: the frozen-scope contract: make_default_environment()'s and frozen_builtins(app)'s
// bindings hold no list or dict (the walk never enters frozen scopes).
TEST(Walk, WK10_FrozenScopesHoldNoMutables) {
  cvc::app app;
  const se::environment_ptr fb = se::frozen_builtins(app);
  for (const se::environment *e = fb.get(); e; e = e->outer.get())
    EXPECT_TRUE(e->frozen);
  EXPECT_EQ(wk_mutables(fb), std::vector<std::string>{});
  const se::environment_ptr def = se::builtins::make_default_environment();
  for (const se::environment *e = def->outer.get(); e; e = e->outer.get())
    EXPECT_TRUE(e->frozen);
  EXPECT_EQ(wk_mutables(def), std::vector<std::string>{});
}

// --- The table (PT-1) ---

// The runnable pids of `t`, in pid order (the order a round-robin cycle picks them).
std::vector<int> pt_runnable(const se::detail::process_table &t, std::optional<int> level = {}) {
  std::vector<int> out;
  for (const auto &[pid, p] : t.all())
    if ((p->status == se::process_status::ready || p->status == se::process_status::running) &&
        (!level || p->effective_priority() == *level))
      out.push_back(pid);
  std::sort(out.begin(), out.end());
  return out;
}

// The round-robin pick at `rr` (rr moves on).
int pt_pick(se::detail::process_table &t, int &rr) {
  const se::process_ptr *p = t.pick_round_robin(rr);
  return p ? (*p)->pid : -1;
}

// The next round-robin pick at `rr`, not taken.
int pt_peek(se::detail::process_table &t, int rr) { return pt_pick(t, rr); }

// One whole round-robin cycle from 0 visits each runnable process of the best level once, in pid
// order, and the next cycle starts again at the first; a priority pick is the lowest pid of the
// best priority.
void pt_cycle(se::detail::process_table &t, bool by_priority, int op) {
  std::optional<int> best;
  if (by_priority)
    for (const auto &[pid, p] : t.all())
      if (p->status == se::process_status::ready || p->status == se::process_status::running)
        best = best ? std::min(*best, p->effective_priority()) : p->effective_priority();
  const std::vector<int> run = pt_runnable(t, best);
  if (run.empty())
    return;
  int rr = 0;
  std::vector<int> seen;
  for (std::size_t k = 0; k < run.size(); ++k)
    seen.push_back(pt_pick(t, rr));
  EXPECT_EQ(seen, run) << "op " << op;
  EXPECT_EQ(pt_pick(t, rr), run.front()) << "op " << op;
  if (by_priority) {
    const se::process_ptr *first = t.pick_first();
    ASSERT_NE(first, nullptr);
    EXPECT_EQ((*first)->pid, run.front()) << "op " << op;
  }
}

// PT-1: 10^4 random inserts at drawn pids among live ones (insert_ordered, mixed with detach):
// the indexes hold, picks are in pid order, and round robin visits each once a cycle. On the one
// level table, an insert given the round-robin index leaves the next pick what it would have been.
// Every operation checks the whole table, so a Debug build (no NDEBUG) runs 2000 inserts, with
// the thresholds scaled, to stay inside CTest's 300 s.
TEST(Moves, PT01_InsertOrderedKeepsPidOrder) {
#ifdef NDEBUG
  constexpr int kInserts = 10000;
#else
  constexpr int kInserts = 2000;
#endif
  const auto now = mv_clock::now();
  for (const bool by_priority : {false, true}) {
    SCOPED_TRACE(by_priority ? "a level per priority" : "one level");
    se::detail::process_table table(by_priority);
    std::mt19937 rng(by_priority ? 2026u : 1130u);
    std::set<int> taken;               // pids live here, or detached and kept
    std::vector<int> live;             // the live pids here
    std::vector<se::process_ptr> kept; // detached, to insert again
    const auto drop_live = [&live](int pid) {
      const auto it = std::find(live.begin(), live.end(), pid);
      *it = live.back();
      live.pop_back();
    };
    int rr = 0, inserts = 0, below = 0, detaches = 0, reinserts = 0;
    for (int op = 0; inserts < kInserts; ++op) {
      const unsigned kind = rng() % 100;
      if (kind < 55 || live.empty()) {
        se::process_ptr p;
        if (!kept.empty() && kind % 4 == 0) {
          p = std::move(kept.back());
          kept.pop_back();
          ++reinserts;
        } else {
          p = se::make_process();
          int pid = 0;
          do
            pid = 1 + static_cast<int>(rng() % 60000);
          while (taken.count(pid));
          p->pid = pid;
          taken.insert(pid);
          p->priority = static_cast<int>(rng() % 5) - 2;
          const unsigned s = rng() % 20;
          if (s < 14) {
            p->status = se::process_status::ready;
          } else if (s < 17) {
            p->status = se::process_status::paused;
          } else {
            p->status = se::process_status::waiting;
            p->wake_time = now + std::chrono::milliseconds(1 + rng() % 1000);
          }
        }
        const int pid = p->pid;
        if (!live.empty() && pid < *std::max_element(live.begin(), live.end()))
          ++below;
        const bool runnable = p->status == se::process_status::ready;
        int expect = -1;
        if (!by_priority) {
          const std::vector<int> run = pt_runnable(table);
          if (!run.empty()) {
            expect = run[static_cast<std::size_t>(rr) % run.size()];
            ASSERT_EQ(pt_peek(table, rr), expect) << "op " << op;
          }
        }
        const se::process_ptr &in = by_priority ? table.insert_ordered(std::move(p))
                                                : table.insert_ordered(std::move(p), &rr);
        ASSERT_TRUE(in) << "op " << op;
        ASSERT_EQ(in->pid, pid) << "op " << op;
        ASSERT_EQ(table.find(pid), in.get()) << "op " << op;
        live.push_back(pid);
        ++inserts;
        if (!by_priority) {
          if (expect != -1)
            ASSERT_EQ(pt_peek(table, rr), expect)
                << "op " << op << ": inserting pid " << pid << " changed the next pick";
          else if (runnable)
            ASSERT_EQ(pt_peek(table, rr), pid) << "op " << op;
        }
      } else if (kind < 85) {
        // A detach takes a process in no wait: ready or paused.
        int pid = -1;
        for (int tries = 0; tries < 8 && pid < 0; ++tries) {
          const int c = live[rng() % live.size()];
          const se::process_status s = table.find(c)->status;
          if (s == se::process_status::ready || s == se::process_status::paused)
            pid = c;
        }
        if (pid < 0)
          continue;
        const std::uint64_t gen = table.generation();
        se::process_ptr d = table.detach(pid);
        ASSERT_TRUE(d) << "op " << op;
        ASSERT_EQ(d->pid, pid) << "op " << op;
        ASSERT_EQ(table.find(pid), nullptr) << "op " << op;
        EXPECT_NE(table.generation(), gen) << "op " << op;
        drop_live(pid);
        ++detaches;
        if (kept.size() < 256)
          kept.push_back(std::move(d));
        else
          taken.erase(pid);
      } else if (kind < 93) {
        se::process &q = *table.find(live[rng() % live.size()]);
        if (q.status == se::process_status::ready)
          table.set_status(q, se::process_status::paused);
        else if (q.status == se::process_status::paused)
          table.set_status(q, se::process_status::ready);
      } else if (kind < 97) {
        const int pid = live[rng() % live.size()];
        table.set_status(*table.find(pid), se::process_status::killed);
        ASSERT_TRUE(table.erase(pid)) << "op " << op;
        drop_live(pid);
        taken.erase(pid);
      } else if (!by_priority) {
        pt_pick(table, rr); // a pick moves the index on
      }
      ASSERT_TRUE(table.check()) << "op " << op;
      if (op % 1000 == 999)
        pt_cycle(table, by_priority, op);
    }
    EXPECT_GT(below, kInserts / 10);
    EXPECT_GT(detaches, kInserts / 10);
    EXPECT_GT(reinserts, kInserts / 100);
    pt_cycle(table, by_priority, -1);
    // Nothing is detached for an unknown pid or an ended one.
    EXPECT_EQ(table.detach(1000000), nullptr);
    const int last = live.back();
    table.set_status(*table.find(last), se::process_status::terminated);
    EXPECT_EQ(table.detach(last), nullptr);
    EXPECT_NE(table.find(last), nullptr);
    EXPECT_TRUE(table.erase(last));
    EXPECT_TRUE(table.check());
  }
}

// --- Moves (AD, GT): two groups of one app ---

// An app's two groups, which share its router, directory and pid source, pumped by hand on the
// test thread with steps-only budgets; async calls charge no CPU time (S2's oracles). Groups a
// case makes (group()) go before the world.
struct mv_world {
  cvc::app app;
  std::unique_ptr<se::exec_group> a, b;

  mv_world() {
    app.root()("state_exec.defaults.limits.async_steps_per_cpu_ms").value(std::string("0"));
    app.root()("state_exec.locks.threading").value(std::string("shared"));
    a = group("a");
    b = group("b");
  }
  mv_world(const mv_world &) = delete;
  mv_world &operator=(const mv_world &) = delete;

  std::unique_ptr<se::exec_group> group(const std::string &name) {
    se::exec_group::options o;
    o.name = name;
    o.app = &app;
    o.watch_root = &app.root();
    return std::make_unique<se::exec_group>(std::move(o));
  }
  se::exec_directory &dir() { return app.exec_router().directory(); }
};

// A movable process's own context, which the process keeps alive (keep_alive): the intrinsics,
// bound to the scheduler of the group the process is in (its rebind follows it, as S3b's
// group_scheduler_ref will), in a frozen scope of its own over the stdlib.
struct mv_ctx {
  se::intrinsics_context ictx;
  std::weak_ptr<se::process> self;  // (grab)'s
  std::vector<std::string> rebound; // the groups rebind was called with, in order
};

// What a process's on_end saw.
struct mv_end {
  int calls = 0;
  se::process_status status = se::process_status::ready;
  std::string error;
};

struct mv_proc {
  int pid = -1;
  std::weak_ptr<mv_ctx> ctx;
  std::shared_ptr<mv_end> end;

  std::shared_ptr<se::process> self() const {
    const std::shared_ptr<mv_ctx> c = ctx.lock();
    return c ? c->self.lock() : nullptr;
  }
};

using mv_tweak =
    std::function<void(se::execute_options &, const se::environment_ptr &base, mv_ctx &)>;

// Submit `script` to `g` as a movable process (rebind set by hand) whose global env is its own
// scope over its frozen base. `tweak` may change the options (o.rebind = nullptr: not movable;
// o.env: another env) and bind more natives in the base before it is frozen.
mv_proc mv_submit(mv_world &w, se::exec_group &g, const std::string &script,
                  const mv_tweak &tweak = {}) {
  auto ctx = std::make_shared<mv_ctx>();
  mv_ctx *raw = ctx.get();
  raw->ictx.sched = &g.sched();
  raw->ictx.proc = se::make_process();
  raw->ictx.proc->pid = 0;
  se::apply_chroot(raw->ictx, w.app.root(), "");
  se::environment_ptr base = se::builtins::make_default_environment();
  se::register_intrinsics(base, &raw->ictx);
  se::builtins::register_fn(base, "grab", [raw](se::call_args) -> value_t {
    raw->self = raw->ictx.sched->current_process();
    return se::nil_value();
  });
  mv_proc out;
  out.ctx = ctx;
  out.end = std::make_shared<mv_end>();
  se::execute_options o;
  o.max_time = kMvProcessCeiling;
  o.rebind = [raw](se::exec_group &to) {
    raw->ictx.sched = &to.sched();
    raw->rebound.push_back(to.opts().name);
  };
  o.on_end = [end = out.end](const se::process &p) {
    ++end->calls;
    end->status = p.status;
    end->error = p.exit_error.value_or("");
  };
  if (tweak)
    tweak(o, base, *raw);
  base->frozen = true;
  if (!o.env)
    o.env = se::environment::extend(base);
  base.reset();
  o.keep_alive = std::move(ctx);
  out.pid = g.execute(script, o);
  return out; // `o` goes here: the process alone holds its env
}

std::uint64_t mv_pump(se::exec_group &g, std::uint64_t steps = kMvSteps) {
  return g.pump({steps, kMvInf}).steps;
}

// Pump `g` until `ready()` holds, `steps` a pump, at most 1000 pumps (a hang guard): at slice
// steps above 1 (CVC_EXEC_SLICE_STEPS) one pick may take a whole pump for one process, so a case
// waits for what it needs (each process past its (grab)) rather than counting steps.
void mv_pump_until(se::exec_group &g, const std::function<bool()> &ready,
                   std::uint64_t steps = 20) {
  for (int n = 0; n < 1000 && !ready(); ++n)
    mv_pump(g, steps);
}

// What a move control came to: its done, and its on_adopt's calls.
struct mv_move_log {
  std::optional<bool> done;
  std::vector<std::pair<int, bool>> adopted;
};

using mv_adopts = std::vector<std::pair<int, bool>>;

// Post a move of `pid` (-1: each movable ready process) from `from` to `to`; `also` runs in its
// done, after the log has it.
std::shared_ptr<mv_move_log> mv_move(se::exec_group &from, int pid, se::exec_group &to,
                                     std::function<void(bool)> also = {}) {
  auto log = std::make_shared<mv_move_log>();
  se::control_cmd cmd;
  cmd.what = se::control_cmd::kind::move;
  cmd.move = std::make_shared<se::move_order>();
  cmd.move->to = &to;
  cmd.move->to_handle = to.route();
  cmd.move->on_adopt = [log](int p, bool adopted) { log->adopted.emplace_back(p, adopted); };
  cmd.done = [log, also = std::move(also)](bool ok) {
    log->done = ok;
    if (also)
      also(ok);
  };
  EXPECT_TRUE(from.sched().post_control(pid, std::move(cmd)));
  return log;
}

se::control_cmd mv_kill(std::optional<bool> &result) {
  se::control_cmd k;
  k.what = se::control_cmd::kind::kill;
  k.done = [&result](bool r) { result = r; };
  return k;
}

bool mv_finished(se::exec_group &g, int pid) {
  const std::optional<se::process_info> i = g.sched().get_process_info(pid);
  return i && se::is_finished(i->status);
}

std::string mv_result(se::exec_group &g, int pid) {
  const std::optional<value_t> r = g.sched().get_result(pid);
  return r ? se::to_string(*r) : "<" + g.sched().get_exit_error(pid).value_or("no result") + ">";
}

const char *const kMvLoop = "(begin (grab) (set i 0) (while #t (set i (+ i 1))))";

// AD-1's program: it computes, waits for messages, sends some, and counts the signals its handler
// takes (in a dict it mutates, which its registry tracks).
const char *const kAd1Script =
    "(begin (set box (dict \"hits\" 0)) (set acc 0) (set got (list)) (grab) (set i 0) "
    "(while (< i 150) (begin (set acc (+ acc (* i i))) "
    "(if (= (% i 12) 11) (append got (get-attr (msg-recv \"ad1.in\") \"payload\")) nil) "
    "(if (= (% i 30) 0) (msg-send \"ad1.out\" \"tick\") nil) "
    "(set i (+ i 1)))) (list acc (get-attr box \"hits\") got))";
const char *const kAd1Handler = "(set-attr box \"hits\" (+ (get-attr box \"hits\") 1))";
constexpr std::uint64_t kAd1Steps = 7; // a round's steps: a pump of the group that has it

// The process as a round leaves it: everything AD-1 compares with the unmoved run's.
std::string ad1_text(const se::process &p, se::exec_group &holder, se::exec_group &other,
                     se::exec_directory &dir) {
  std::ostringstream os;
  os << "pid " << p.pid << " " << se::to_string(p.status) << " steps " << p.step_count()
     << " inbox [";
  for (std::queue<value_t> q = p.inbox; !q.empty(); q.pop())
    os << se::to_string(q.front()) << ";";
  std::vector<std::string> handlers;
  for (const auto &[name, h] : p.signal_handlers)
    handlers.push_back(name + "=" + se::to_string(h));
  std::sort(handlers.begin(), handlers.end());
  os << "] handlers [";
  for (const std::string &h : handlers)
    os << h << ";";
  os << "] pending [";
  for (const std::string &s : p.pending_signals)
    os << s << ";";
  os << "] priority " << p.priority << " max_steps " << p.max_steps << " max_time " << p.max_time
     << " max_messages " << p.max_messages << " max_message_bytes " << p.max_message_bytes
     << " messages " << p.message_count << " message_bytes " << p.message_bytes << " max_memory "
     << p.max_memory << " floor "
     << (p.priority_floor ? std::to_string(*p.priority_floor) : std::string("none"))
     << " inherited " << p.inherited_priority << " owner " << p.owner << " name " << p.name
     << " parent " << p.parent_pid;
  if (p.account)
    os << " frames " << p.account->frames.load() << " frame_steps " << p.account->steps.load();
  os << " here " << (holder.sched().get_process_info(p.pid) ? "yes" : "no") << " there "
     << (other.sched().get_process_info(p.pid) ? "yes" : "no");
  const std::optional<se::directory_entry> e = dir.find(p.pid);
  os << " dir "
     << (!e                           ? "none"
         : e->group == holder.route() ? "here"
         : e->group == other.route()  ? "there"
                                      : "elsewhere");
  return os.str();
}

struct ad1_run {
  int pid = -1;
  std::vector<std::string> rounds; // the process at each round's end
  std::string result;
  int moves = 0, refused = 0, carried_message = 0, carried_signal = 0;
  std::vector<std::string> rebound;
};

// AD-1's run: the same rounds, posts and signals with and without moves. A round pumps the group
// that has the process first, then the other, each for kAd1Steps steps; so the process runs
// kAd1Steps steps a round either way (a move applies at the first pump's drain, and its adopt at
// the second's). At round 10, 20, ... a SIGUSR1 is posted; a message is posted whenever the
// process waits for one; a moved run also posts a move after them, to the other group, then.
ad1_run run_ad1(bool moved) {
  ad1_run out;
  mv_world w;
  const mv_proc p = mv_submit(w, *w.a, kAd1Script,
                              [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) {
                                o.priority = 3;
                                o.max_steps = 1000000;
                                o.max_messages = 100;
                                o.max_message_bytes = 1 << 20;
                                o.account = std::make_shared<se::frame_account>();
                                o.signal_handlers["SIGUSR1"] = se::parse(kAd1Handler);
                              });
  out.pid = p.pid;
  se::exec_group *holder = w.a.get();
  se::exec_group *other = w.b.get();
  int sent = 0;
  for (int round = 1; round <= 5000; ++round) {
    std::shared_ptr<se::process> sp = p.self();
    const bool waiting = sp && sp->status == se::process_status::waiting && sp->recv_path &&
                         *sp->recv_path == "ad1.in";
    if (waiting)
      EXPECT_TRUE(
          holder->sched().post_message("ad1.in", mv_envelope("m" + std::to_string(++sent))));
    if (round % 10 == 0) {
      se::control_cmd sig;
      sig.what = se::control_cmd::kind::signal;
      sig.signal = "SIGUSR1";
      EXPECT_TRUE(holder->sched().post_control(out.pid, std::move(sig)));
    }
    std::shared_ptr<mv_move_log> log;
    if (moved && (round % 10 == 0 || waiting))
      log = mv_move(*holder, out.pid, *other);
    mv_pump(*holder, kAd1Steps);
    if (log && log->done == true && sp) {
      // In flight: in neither table, with what its source gave it and it has not taken yet. The
      // async scheduler never fills process::inbox: the drain that applied the move first
      // delivered the message posted for the waiting process into its frame (a message posted
      // before a receive waits in its key's home's pending queue, which does not move).
      if (waiting)
        ++out.carried_message;
      if (!sp->pending_signals.empty())
        ++out.carried_signal;
    }
    mv_pump(*other, kAd1Steps);
    if (log) {
      if (log->done == true) {
        EXPECT_EQ(log->adopted, (mv_adopts{{out.pid, true}})) << "round " << round;
        std::swap(holder, other);
        ++out.moves;
      } else {
        ++out.refused;
      }
    }
    sp = p.self();
    out.rounds.push_back(sp ? ad1_text(*sp, *holder, *other, w.dir()) : "(not grabbed yet)");
    if (sp && se::is_finished(sp->status)) {
      out.result = mv_result(*holder, out.pid);
      break;
    }
  }
  if (const std::shared_ptr<mv_ctx> c = p.ctx.lock())
    out.rebound = c->rebound;
  return out;
}

// AD-1: a ready process moved between two schedulers every 10 pumps (and whenever a message
// reaches it) ends as an unmoved run does, round by round: its result, step count, pid, inbox,
// signal handlers, pending signals and budgets (limits, message counts, its frame account).
TEST(Moves, AD01_DetachAndAdopt) {
  const ad1_run still = run_ad1(false);
  const ad1_run moved = run_ad1(true);
  ASSERT_NE(still.result, "") << "the unmoved run did not finish";
  EXPECT_EQ(still.moves, 0);
  EXPECT_GE(moved.moves, 10) << moved.refused << " refused";
  EXPECT_EQ(moved.refused, 0);
  EXPECT_GE(moved.carried_message, 1); // a move took a message delivered but not yet run
  EXPECT_GE(moved.carried_signal, 1);  // and a signal it had not handled yet
  ASSERT_EQ(moved.rebound.size(), static_cast<std::size_t>(moved.moves));
  for (std::size_t k = 0; k < moved.rebound.size(); ++k)
    EXPECT_EQ(moved.rebound[k], k % 2 == 0 ? "b" : "a") << "move " << k;
  EXPECT_EQ(moved.pid, still.pid);
  EXPECT_EQ(moved.result, still.result);
  ASSERT_EQ(moved.rounds.size(), still.rounds.size());
  for (std::size_t k = 0; k < still.rounds.size(); ++k)
    ASSERT_EQ(moved.rounds[k], still.rounds[k]) << "round " << k + 1;
}

const char *const kAd2Script = "(begin (defun f (x) x) (grab) (set i 0) "
                               "(while (< i 30) (set i (+ i 1))) (list 7 i))";

// AD-2's two targets: routed out (its teardown's leave_router ran), or destroyed before the source
// applies the move.
void ad2_case(bool destroy_target) {
  mv_world w;
  const mv_proc p = mv_submit(w, *w.a, kAd2Script);
  mv_pump(*w.a, 8);
  const std::shared_ptr<se::process> sp = p.self();
  ASSERT_TRUE(sp);
  ASSERT_EQ(sp->status, se::process_status::ready);
  const std::weak_ptr<se::environment> genv = sp->state.global_env;
  const std::uint64_t steps = sp->step_count();
  const std::size_t inbox = sp->inbox.size();
  const std::optional<se::directory_entry> entry = w.dir().find(p.pid);
  ASSERT_TRUE(entry);
  if (!destroy_target)
    w.b->sched().leave_router();
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b);
  if (destroy_target)
    w.b.reset();
  mv_pump(*w.a, 0); // its drain applies the move
  EXPECT_EQ(log->done, false);
  EXPECT_TRUE(log->adopted.empty());
  // Back in the source, unchanged.
  const std::optional<se::process_info> info = w.a->sched().get_process_info(p.pid);
  ASSERT_TRUE(info);
  EXPECT_EQ(info->status, se::process_status::ready);
  EXPECT_EQ(sp->step_count(), steps);
  EXPECT_EQ(sp->inbox.size(), inbox);
  EXPECT_TRUE(w.a->sched().check_tables());
  EXPECT_EQ(se::to_string(w.a->sched().can_move(p.pid)), "none");
  // Its directory entry unchanged.
  const std::optional<se::directory_entry> now = w.dir().find(p.pid);
  ASSERT_TRUE(now);
  EXPECT_EQ(now->group, entry->group);
  EXPECT_EQ(now->group, w.a->route());
  EXPECT_EQ(now->owner, entry->owner);
  EXPECT_EQ(w.a->sched().move_counters().moves, 0u);
  EXPECT_EQ(w.a->sched().move_counters().moves_refused, 1u);
  // Its tracking is back in the source's registry: it runs to its end there, and the source's
  // collection frees the cycle its scope and f make.
  for (int n = 0; n < 100 && !mv_finished(*w.a, p.pid); ++n)
    mv_pump(*w.a);
  EXPECT_EQ(mv_result(*w.a, p.pid), "(7 30)");
  se::collect_cycles(*w.a->registry());
  EXPECT_TRUE(genv.expired());
}

// AD-2: a target routed out or destroying refuses: done(false), the process back in the source,
// unchanged, its tracking back in the source's registry, its directory entry unchanged.
TEST(Moves, AD02_AClosingTargetRefuses) {
  {
    SCOPED_TRACE("routed out");
    ad2_case(false);
  }
  {
    SCOPED_TRACE("destroyed");
    ad2_case(true);
  }
}

// AD-3: a target destroyed with an adopt queued kills the process with its own processes: its end
// hook ran, its directory entry is gone, nothing leaks. (The target's adopt_killed goes with it:
// what it counted is seen through on_adopt(pid, false), on_end and the directory.)
TEST(Moves, AD03_ATargetDestroyedWithAnAdoptQueued) {
  mv_world w;
  se::exec_directory &dir = w.dir();
  const mv_proc p =
      mv_submit(w, *w.a, "(begin (defun f (x) x) (grab) (set i 0) (while #t (set i (+ i 1))))");
  const mv_proc q = mv_submit(w, *w.b, kMvLoop);
  mv_pump(*w.a, 8);
  mv_pump(*w.b, 8);
  std::weak_ptr<se::process> wp;
  std::weak_ptr<se::environment> genv;
  {
    const std::shared_ptr<se::process> sp = p.self();
    ASSERT_TRUE(sp);
    wp = sp;
    genv = sp->state.global_env;
  }
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b);
  mv_pump(*w.a, 0);
  ASSERT_EQ(log->done, true);
  EXPECT_FALSE(w.a->sched().get_process_info(p.pid));
  ASSERT_TRUE(dir.find(p.pid));
  EXPECT_EQ(dir.find(p.pid)->group, w.b->route()); // moved at the post
  EXPECT_EQ(w.a->sched().move_counters().moves, 1u);

  w.b.reset(); // destroyed with the adopt queued

  EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, false}}));
  EXPECT_EQ(p.end->calls, 1);
  EXPECT_EQ(p.end->status, se::process_status::killed);
  EXPECT_EQ(q.end->calls, 1); // killed with the target's own
  EXPECT_EQ(q.end->status, se::process_status::killed);
  EXPECT_FALSE(dir.find(p.pid));
  EXPECT_FALSE(dir.find(q.pid));
  EXPECT_TRUE(wp.expired()); // nothing holds the process
  // Its scope's cycle with f was retracked into the target's registry, whose deleter collected it.
  EXPECT_TRUE(genv.expired());
}

// AD-4: a kill looked up before the directory moved and posted after the detach is forwarded and
// lands at the target; one looked up after it queues behind the adopt.
TEST(Moves, AD04_AControlInTheMoveWindow) {
  mv_world w;
  se::exec_directory &dir = w.dir();
  const mv_proc p1 = mv_submit(w, *w.a, kMvLoop);
  const mv_proc p2 = mv_submit(w, *w.a, kMvLoop);
  mv_pump_until(*w.a, [&] { return p1.self() && p2.self(); });
  ASSERT_TRUE(p1.self() && p2.self());

  const std::optional<se::directory_entry> before = dir.find(p1.pid);
  ASSERT_TRUE(before);
  ASSERT_EQ(before->group, w.a->route());
  const std::shared_ptr<mv_move_log> log1 = mv_move(*w.a, p1.pid, *w.b);
  mv_pump(*w.a, 0); // the detach: its adopt is posted, the directory names b
  ASSERT_EQ(log1->done, true);
  std::optional<bool> killed1;
  EXPECT_TRUE(before->group.post_control(p1.pid, mv_kill(killed1)));
  mv_pump(*w.a, 0); // the source forwards it, its done travelling with it
  EXPECT_FALSE(killed1.has_value());
  EXPECT_EQ(w.a->sched().move_counters().forwarded, 1u);
  mv_pump(*w.b, 0); // the adopt, then the kill
  EXPECT_EQ(log1->adopted, (mv_adopts{{p1.pid, true}}));
  EXPECT_EQ(killed1, true);
  ASSERT_TRUE(w.b->sched().get_process_info(p1.pid));
  EXPECT_EQ(w.b->sched().get_process_info(p1.pid)->status, se::process_status::killed);
  EXPECT_EQ(p1.end->calls, 1);

  const std::shared_ptr<mv_move_log> log2 = mv_move(*w.a, p2.pid, *w.b);
  mv_pump(*w.a, 0);
  ASSERT_EQ(log2->done, true);
  const std::optional<se::directory_entry> after = dir.find(p2.pid);
  ASSERT_TRUE(after);
  EXPECT_EQ(after->group, w.b->route());
  std::optional<bool> killed2;
  EXPECT_TRUE(w.app.exec_router().post_control(p2.pid, mv_kill(killed2)));
  mv_pump(*w.b, 0); // the adopt was pushed first
  EXPECT_EQ(log2->adopted, (mv_adopts{{p2.pid, true}}));
  EXPECT_EQ(killed2, true);
  ASSERT_TRUE(w.b->sched().get_process_info(p2.pid));
  EXPECT_EQ(w.b->sched().get_process_info(p2.pid)->status, se::process_status::killed);
  EXPECT_EQ(w.b->sched().move_counters().adopted, 2u);
  EXPECT_EQ(w.a->sched().move_counters().forwarded, 1u);
}

// AD-5: an adopt that throws (its rebind, called on the target) kills the process with "internal
// error": never dropped, counted.
TEST(Moves, AD05_AnAdoptThatThrows) {
  mv_world w;
  se::exec_directory &dir = w.dir();
  const mv_proc p = mv_submit(
      w, *w.a, kMvLoop, [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) {
        o.rebind = [](se::exec_group &) { throw std::runtime_error("rebind failed"); };
      });
  mv_pump(*w.a, 20);
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b);
  mv_pump(*w.a, 0);
  ASSERT_EQ(log->done, true);
  mv_pump(*w.b, 0);
  EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, false}}));
  const std::optional<se::process_info> info = w.b->sched().get_process_info(p.pid);
  ASSERT_TRUE(info) << "dropped";
  EXPECT_EQ(info->status, se::process_status::killed);
  EXPECT_EQ(w.b->sched().get_exit_error(p.pid).value_or(""), "internal error");
  EXPECT_EQ(p.end->calls, 1);
  EXPECT_EQ(p.end->status, se::process_status::killed);
  EXPECT_EQ(w.b->sched().move_counters().adopt_killed, 1u);
  EXPECT_TRUE(w.b->sched().check_tables());
  ASSERT_TRUE(dir.find(p.pid));
  EXPECT_EQ(dir.find(p.pid)->group, w.b->route());
  EXPECT_TRUE(w.b->sched().reap(p.pid));
  EXPECT_FALSE(dir.find(p.pid));
}

// Post a move of `pid` from a to b and drain a: refused, the process still in a with its status
// and steps as they were, counted.
void ad6_refused(mv_world &w, int pid) {
  const std::optional<se::process_info> before = w.a->sched().get_process_info(pid);
  ASSERT_TRUE(before);
  const std::uint64_t refused = w.a->sched().move_counters().moves_refused;
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, pid, *w.b);
  mv_pump(*w.a, 0);
  EXPECT_EQ(log->done, false);
  EXPECT_TRUE(log->adopted.empty());
  const std::optional<se::process_info> after = w.a->sched().get_process_info(pid);
  ASSERT_TRUE(after);
  EXPECT_EQ(after->status, before->status);
  EXPECT_EQ(after->step_count, before->step_count);
  EXPECT_EQ(w.a->sched().move_counters().moves_refused, refused + 1);
  EXPECT_FALSE(w.b->sched().get_process_info(pid));
  ASSERT_TRUE(w.dir().find(pid));
  EXPECT_EQ(w.dir().find(pid)->group, w.a->route());
  EXPECT_TRUE(w.a->sched().check_tables());
}

// AD-6 (IS-7 at the scheduler level): each refusal is named, and the process is unaffected.
TEST(Moves, AD06_EachRefusalIsNamed) {
  // Each case runs in a lambda of its own, so an ASSERT ends only that case.
  const auto refusal = [](mv_world &w, int pid) {
    return se::to_string(w.a->sched().can_move(pid));
  };
  [&] {
    SCOPED_TRACE("parked");
    mv_world w;
    const mv_proc p = mv_submit(w, *w.a, "(begin (grab) (msg-recv \"ad6.never\"))");
    mv_pump(*w.a);
    const std::shared_ptr<se::process> sp = p.self();
    ASSERT_TRUE(sp);
    ASSERT_EQ(sp->status, se::process_status::waiting);
    EXPECT_EQ(refusal(w, p.pid), "not ready");
    EXPECT_EQ(se::to_string(w.a->sched().check_status(*sp)), "not ready");
    ad6_refused(w, p.pid);
  }();
  [&] {
    SCOPED_TRACE("a call in flight");
    std::shared_ptr<se::async_call> call; // started, never settled: the teardown cancels it
    mv_world w;
    const mv_proc p = mv_submit(
        w, *w.a, "(begin (set f (hold-async)) (grab) (set i 0) (while #t (set i (+ i 1))))",
        [&](se::execute_options &, const se::environment_ptr &base, mv_ctx &) {
          se::register_async_fn(
              base, w.a->host(), "hold", se::async_work_marshal([&call](std::span<const value_t>) {
                se::async_work work;
                work.start = [&call](const std::shared_ptr<se::async_call> &c) { call = c; };
                return work;
              }));
        });
    mv_pump(*w.a);
    const std::shared_ptr<se::process> sp = p.self();
    ASSERT_TRUE(sp) << mv_result(*w.a, p.pid);
    ASSERT_TRUE(call);
    EXPECT_FALSE(call->finished());
    EXPECT_EQ(sp->status, se::process_status::ready);
    EXPECT_EQ(w.a->sched().async_calls_in_flight(), 1u);
    EXPECT_EQ(refusal(w, p.pid), "async call");
    EXPECT_EQ(se::to_string(w.a->sched().check_async_calls(*sp)), "async call");
    ad6_refused(w, p.pid);
  }();
  [&] {
    SCOPED_TRACE("a watch");
    mv_world w;
    const mv_proc p = mv_submit(w, *w.a,
                                "(begin (state-watch \"ad6.w\" (lambda (path value) 0)) (grab) "
                                "(set i 0) (while #t (set i (+ i 1))))");
    mv_pump(*w.a);
    const std::shared_ptr<se::process> sp = p.self();
    ASSERT_TRUE(sp) << mv_result(*w.a, p.pid);
    ASSERT_FALSE(sp->watch_handlers.empty());
    EXPECT_EQ(refusal(w, p.pid), "watches");
    EXPECT_EQ(se::to_string(w.a->sched().check_watches(*sp)), "watches");
    ad6_refused(w, p.pid);
  }();
  [&] {
    SCOPED_TRACE("a shared env");
    mv_world w;
    // Two movable processes over one unfrozen base: no single check refuses them, the walk does.
    se::environment_ptr shared = se::builtins::make_default_environment();
    std::map<int, se::process_ptr> held; // goes before the world, which kills them
    std::map<int, se::process_ptr> *grabbed = &held;
    se::async_scheduler *as = &w.a->sched();
    se::builtins::register_fn(shared, "grab", [as, grabbed](se::call_args) -> value_t {
      (*grabbed)[as->current_pid()] = as->current_process();
      return se::nil_value();
    });
    const mv_tweak over_shared = [&shared](se::execute_options &o, const se::environment_ptr &,
                                           mv_ctx &) { o.env = se::environment::extend(shared); };
    const mv_proc p1 = mv_submit(w, *w.a, kMvLoop, over_shared);
    const mv_proc p2 = mv_submit(w, *w.a, kMvLoop, over_shared);
    shared.reset();
    mv_pump_until(*w.a, [&] { return grabbed->count(p1.pid) && grabbed->count(p2.pid); });
    ASSERT_TRUE(grabbed->count(p1.pid));
    ASSERT_TRUE(grabbed->count(p2.pid));
    EXPECT_EQ(refusal(w, p1.pid), "none");
    se::isolation_report r;
    {
      se::async_scheduler::pump_owner_scope token(*as);
      r = wk_walk({grabbed->at(p1.pid).get()});
    }
    EXPECT_STREQ(wk_name(r.what), "shared") << wk_says(r);
    EXPECT_EQ(wk_kind(r), "env") << wk_says(r);
    ad6_refused(w, p1.pid);
  }();
  [&] {
    SCOPED_TRACE("data work");
    mv_world w;
    const mv_proc p = mv_submit(w, *w.a,
                                "(begin (set big1 (collections.range 100000)) "
                                "(set big2 (collections.range 100000)) (grab) "
                                "(set same (= big1 big2)) (set i 0) (while #t (set i (+ i 1))))");
    // A step at a time, until it is between two slices of its comparison.
    std::shared_ptr<se::process> sp;
    for (int n = 0; n < 5000; ++n) {
      mv_pump(*w.a, 1);
      sp = p.self();
      if (sp && sp->state.data_work && sp->status == se::process_status::ready)
        break;
    }
    ASSERT_TRUE(sp && sp->state.data_work) << mv_result(*w.a, p.pid);
    EXPECT_EQ(refusal(w, p.pid), "data work");
    EXPECT_EQ(se::to_string(w.a->sched().check_data_work(*sp)), "data work");
    ad6_refused(w, p.pid);
  }();
  [&] {
    SCOPED_TRACE("current");
    mv_world w;
    std::string seen, single;
    const mv_proc p = mv_submit(
        w, *w.a, "(begin (check-self) (set i 0) (while #t (set i (+ i 1))))",
        [&](se::execute_options &, const se::environment_ptr &base, mv_ctx &) {
          se::async_scheduler *s = &w.a->sched();
          se::builtins::register_fn(base, "check-self", [s, &seen, &single](se::call_args) {
            seen = se::to_string(s->can_move(s->current_pid()));
            single = se::to_string(s->check_not_current(*s->current_process()));
            return se::nil_value();
          });
        });
    mv_pump(*w.a);
    EXPECT_EQ(seen, "current");
    EXPECT_EQ(single, "current");
    EXPECT_EQ(refusal(w, p.pid), "none"); // between steps, nothing refuses it
  }();
  [&] {
    SCOPED_TRACE("a fork family");
    mv_world w;
    const mv_proc p = mv_submit(w, *w.a, kMvLoop);
    mv_pump(*w.a, 20);
    const int child = w.a->sched().fork(p.pid);
    ASSERT_GT(child, 0);
    mv_pump(*w.a, 20);
    const std::shared_ptr<se::process> sp = p.self();
    ASSERT_TRUE(sp);
    EXPECT_EQ(refusal(w, p.pid), "fork family");
    EXPECT_EQ(refusal(w, child), "fork family");
    EXPECT_EQ(se::to_string(w.a->sched().check_fork_family(*sp)), "fork family");
    ad6_refused(w, p.pid);
    ad6_refused(w, child);
  }();
  [&] {
    SCOPED_TRACE("a holder");
    mv_world w;
    const mv_proc p = mv_submit(w, *w.a,
                                "(begin (grab) (with-lock \"ad6.k\" (begin (set i 0) "
                                "(while #t (set i (+ i 1))))))");
    mv_pump(*w.a, 50); // inside the lock's body, between steps
    const std::shared_ptr<se::process> sp = p.self();
    ASSERT_TRUE(sp) << mv_result(*w.a, p.pid);
    ASSERT_EQ(sp->status, se::process_status::ready);
    ASSERT_EQ(w.a->sched().get_process_info(p.pid)->locks_held, 1u);
    // S3c.3: holders move (lock_home::moves_holders(); protocol 4.16 and 9), their records
    // rekeyed in the post; only a lock waiter is refused
    EXPECT_EQ(refusal(w, p.pid), "none");
    EXPECT_EQ(se::to_string(w.a->sched().check_locks(*sp)), "none");
  }();
  [&] {
    SCOPED_TRACE("not movable");
    mv_world w;
    const mv_proc p = mv_submit(
        w, *w.a, kMvLoop,
        [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) { o.rebind = nullptr; });
    mv_pump(*w.a, 20);
    const std::shared_ptr<se::process> sp = p.self();
    ASSERT_TRUE(sp);
    EXPECT_EQ(refusal(w, p.pid), "not movable");
    EXPECT_EQ(se::to_string(w.a->sched().check_movable(*sp)), "not movable");
    ad6_refused(w, p.pid);
  }();
  [&] {
    SCOPED_TRACE("a shared account");
    mv_world w;
    auto account = std::make_shared<se::frame_account>();
    const mv_tweak shares = [&account](se::execute_options &o, const se::environment_ptr &,
                                       mv_ctx &) { o.account = account; };
    const mv_proc p1 = mv_submit(w, *w.a, kMvLoop, shares);
    const mv_proc p2 = mv_submit(w, *w.a, kMvLoop, shares);
    mv_pump_until(*w.a, [&] { return p1.self() && p2.self(); });
    ASSERT_TRUE(p2.self());
    const std::shared_ptr<se::process> sp = p1.self();
    ASSERT_TRUE(sp);
    EXPECT_EQ(refusal(w, p1.pid), "shared account");
    EXPECT_EQ(refusal(w, p2.pid), "shared account");
    EXPECT_EQ(se::to_string(w.a->sched().check_account(*sp)), "shared account");
    ad6_refused(w, p1.pid);
  }();
}

// AD-7: a spawn posted from another thread with a pid below the target's newest is created at
// that pid, in order; a spawn refused at a dying target leaves no directory entry and calls
// placed(pid, false); a target routed out takes none.
TEST(Moves, AD07_ASpawnEntryWithADrawnPid) {
  mv_world w;
  se::exec_directory &dir = w.dir();
  const std::shared_ptr<std::atomic<int>> pids = w.app.exec_pid_source();
  const se::environment_ptr fb = se::frozen_builtins(w.app);
  const int low = pids->fetch_add(1); // drawn as a poster draws it, before the target's newest
  const std::string loop = "(begin (set i 0) (while (< i 3000) (set i (+ i 1))) i)";
  const int n1 = w.b->execute(loop);
  const int n2 = w.b->execute(loop);
  ASSERT_GT(n1, low);
  ASSERT_GT(n2, low);
  mv_pump(*w.b, 20);

  const auto spawn_entry = [&fb](int pid, std::shared_ptr<mv_adopts> placed) {
    auto pp = std::make_unique<se::posted_process>();
    pp->what = se::posted_process::kind::spawn;
    pp->pid = pid;
    pp->script = "(begin (set i 0) (while (< i 40) (set i (+ i 1))) (+ i 2))";
    pp->opts.env = se::environment::extend(fb);
    pp->opts.owner = "doc.s";
    pp->opts.max_time = kMvProcessCeiling;
    pp->placed = [placed = std::move(placed)](int p, bool created) {
      placed->emplace_back(p, created);
    };
    return pp;
  };

  // b runs on, on this thread, while another thread posts the spawn (placed runs here, in b's
  // drain).
  auto placed = std::make_shared<mv_adopts>();
  std::atomic<bool> posted{false};
  bool accepted = false;
  std::thread poster([&] {
    dir.add(low, w.b->route(), "doc.s");
    accepted = w.b->sched().post_process(spawn_entry(low, placed));
    posted.store(true, std::memory_order_release);
  });
  const mv_clock::time_point start = mv_clock::now();
  while (!posted.load(std::memory_order_acquire) && mv_since(start) < kMvCeiling)
    mv_pump(*w.b, 10);
  poster.join();
  ASSERT_TRUE(accepted);
  for (int n = 0; n < 1000 && !mv_finished(*w.b, low); ++n)
    mv_pump(*w.b, 20);
  EXPECT_EQ(*placed, (mv_adopts{{low, true}}));
  const std::optional<se::process_info> info = w.b->sched().get_process_info(low);
  ASSERT_TRUE(info);
  EXPECT_EQ(info->pid, low);
  EXPECT_EQ(info->owner, "doc.s");
  EXPECT_EQ(mv_result(*w.b, low), "42");
  EXPECT_TRUE(w.b->sched().check_tables());
  EXPECT_EQ(w.b->sched().move_counters().spawned, 1u);
  ASSERT_TRUE(dir.find(low));
  EXPECT_EQ(dir.find(low)->group, w.b->route());
  std::vector<int> listed;
  for (const se::process_info &i : w.b->sched().list_processes())
    listed.push_back(i.pid);
  std::sort(listed.begin(), listed.end());
  EXPECT_EQ(listed, (std::vector<int>{low, n1, n2}));

  {
    SCOPED_TRACE("a dying target");
    std::unique_ptr<se::exec_group> c = w.group("c");
    const int pid = pids->fetch_add(1);
    auto refused = std::make_shared<mv_adopts>();
    bool taken = false;
    std::thread t([&] {
      dir.add(pid, c->route(), "doc.s");
      taken = c->sched().post_process(spawn_entry(pid, refused));
    });
    t.join();
    ASSERT_TRUE(taken);
    EXPECT_TRUE(refused->empty());
    c.reset(); // destroyed with the spawn entry queued
    EXPECT_EQ(*refused, (mv_adopts{{pid, false}}));
    EXPECT_FALSE(dir.find(pid));
  }
  {
    SCOPED_TRACE("a target routed out");
    std::unique_ptr<se::exec_group> d = w.group("d");
    d->sched().leave_router();
    auto never = std::make_shared<mv_adopts>();
    bool taken = true;
    std::thread t([&] { taken = d->sched().post_process(spawn_entry(pids->fetch_add(1), never)); });
    t.join();
    EXPECT_FALSE(taken);
    d.reset();
    EXPECT_TRUE(never->empty()); // placed is never called for a refused post
  }
}

// AD-8: the target runs the adopted process to its end and reaps it, or moves it on, before the
// source's done runs (here, inside it): the directory never names a dead pid or the wrong group.
TEST(Moves, AD08_TheTargetReapsOrMovesItAtOnce) {
  {
    SCOPED_TRACE("reaped");
    mv_world w;
    se::exec_directory &dir = w.dir();
    const mv_proc p =
        mv_submit(w, *w.a, "(begin (grab) (set i 0) (while (< i 20) (set i (+ i 1))) i)");
    mv_pump(*w.a, 5);
    ASSERT_TRUE(p.self());
    bool reaped = false;
    std::string at_done = "(done not run)";
    const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b, [&](bool ok) {
      if (!ok)
        return;
      for (int n = 0; n < 100 && !mv_finished(*w.b, p.pid); ++n)
        mv_pump(*w.b);
      reaped = w.b->sched().reap(p.pid);
      at_done = dir.find(p.pid) ? "an entry" : "none";
    });
    mv_pump(*w.a, 0);
    ASSERT_EQ(log->done, true);
    EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, true}}));
    EXPECT_TRUE(reaped);
    EXPECT_EQ(at_done, "none");
    EXPECT_FALSE(dir.find(p.pid)); // and nothing named it again after the done
    EXPECT_EQ(p.end->calls, 1);
    EXPECT_FALSE(w.a->sched().get_process_info(p.pid));
    EXPECT_FALSE(w.b->sched().get_process_info(p.pid));
  }
  {
    SCOPED_TRACE("moved on");
    mv_world w;
    std::unique_ptr<se::exec_group> c = w.group("c");
    se::exec_directory &dir = w.dir();
    const mv_proc p = mv_submit(w, *w.a, kMvLoop);
    mv_pump(*w.a, 20);
    std::shared_ptr<mv_move_log> onward;
    std::string at_done = "(done not run)";
    const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b, [&](bool ok) {
      if (!ok)
        return;
      onward = mv_move(*w.b, p.pid, *c); // queued behind the adopt
      mv_pump(*w.b, 0);                  // the adopt, then the move on
      mv_pump(*c, 0);                    // c adopts it
      const std::optional<se::directory_entry> e = dir.find(p.pid);
      at_done = !e ? "none" : e->group == c->route() ? "c" : "another group";
    });
    mv_pump(*w.a, 0);
    ASSERT_EQ(log->done, true);
    ASSERT_TRUE(onward);
    EXPECT_EQ(onward->done, true);
    EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, true}}));
    EXPECT_EQ(onward->adopted, (mv_adopts{{p.pid, true}}));
    EXPECT_EQ(at_done, "c");
    ASSERT_TRUE(dir.find(p.pid));
    EXPECT_EQ(dir.find(p.pid)->group, c->route());
    EXPECT_TRUE(c->sched().get_process_info(p.pid));
    EXPECT_FALSE(w.b->sched().get_process_info(p.pid));
    EXPECT_FALSE(w.a->sched().get_process_info(p.pid));
    if (const std::shared_ptr<mv_ctx> ctx = p.ctx.lock())
      EXPECT_EQ(ctx->rebound, (std::vector<std::string>{"b", "c"}));
  }
}

// AD-9: after a move, the source's frame reset no longer touches the moved process's account.
TEST(Moves, AD09_TheMovedAccountLeavesTheSource) {
  mv_world w;
  auto account = std::make_shared<se::frame_account>();
  const mv_proc p = mv_submit(w, *w.a, kMvLoop,
                              [&account](se::execute_options &o, const se::environment_ptr &,
                                         mv_ctx &) { o.account = account; });
  // Another account stays in a.
  const mv_proc stays = mv_submit(
      w, *w.a, kMvLoop, [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) {
        o.account = std::make_shared<se::frame_account>();
      });
  mv_pump_until(*w.a, [&] { return p.self() && stays.self(); });
  ASSERT_TRUE(p.self() && stays.self());
  EXPECT_EQ(w.a->sched().accounts_seen(), 2u);
  EXPECT_EQ(w.b->sched().accounts_seen(), 0u);
  const std::uint64_t f0 = account->frames.load();
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b);
  mv_pump(*w.a, 20); // the detach in its drain, then its frame reset, then its steps
  ASSERT_EQ(log->done, true);
  EXPECT_EQ(w.a->sched().accounts_seen(), 1u);
  EXPECT_EQ(account->frames.load(), f0);
  mv_pump(*w.b, 20);
  EXPECT_EQ(w.b->sched().accounts_seen(), 1u);
  EXPECT_EQ(account->frames.load(), f0 + 1);
  for (int n = 0; n < 3; ++n) {
    mv_pump(*w.a, 20);
    w.a->sched().wake_awaiting();
  }
  EXPECT_EQ(account->frames.load(), f0 + 1);
  mv_pump(*w.b, 20);
  EXPECT_EQ(account->frames.load(), f0 + 2);
  EXPECT_TRUE(w.a->sched().get_process_info(stays.pid));
}

// GT-1: a spawn entry and an adopt posted, then the owner's gate closed before they apply: the
// spawn is refused and the adopt killed; the in-flight count returns to 0.
TEST(Moves, GT01_TheOwnerGate) {
  mv_world w;
  se::exec_directory &dir = w.dir();
  const std::shared_ptr<se::detail::owner_gate> gate = w.app.exec_router().owner_gate("doc.g");
  const mv_proc p = mv_submit(
      w, *w.a, kMvLoop,
      [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) { o.owner = "doc.g"; });
  mv_pump(*w.a, 20);

  // A spawn entry for the owner: its pid drawn, its directory entry written, the gate entered.
  const int spawned = w.app.exec_pid_source()->fetch_add(1);
  dir.add(spawned, w.b->route(), "doc.g");
  ASSERT_TRUE(gate->enter());
  auto placed = std::make_shared<mv_adopts>();
  auto pp = std::make_unique<se::posted_process>();
  pp->what = se::posted_process::kind::spawn;
  pp->pid = spawned;
  pp->script = "(+ 1 2)";
  pp->opts.env = se::environment::extend(se::frozen_builtins(w.app));
  pp->opts.owner = "doc.g";
  pp->gate = gate;
  pp->placed = [placed](int pid, bool created) { placed->emplace_back(pid, created); };
  ASSERT_TRUE(w.b->sched().post_process(std::move(pp)));
  EXPECT_EQ(w.b->sched().live_processes(), 1u); // the spawn entry counts until it is applied

  // An adopt for the owner: detached from a (which entered the gate), queued in b.
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b);
  mv_pump(*w.a, 0);
  ASSERT_EQ(log->done, true);
  EXPECT_EQ(gate->in_flight(), 2u);

  gate->close(); // pool.kill_owner, before either applies
  mv_pump(*w.b);
  EXPECT_EQ(*placed, (mv_adopts{{spawned, false}}));
  EXPECT_FALSE(dir.find(spawned));
  EXPECT_FALSE(w.b->sched().get_process_info(spawned));
  EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, false}}));
  const std::optional<se::process_info> info = w.b->sched().get_process_info(p.pid);
  ASSERT_TRUE(info);
  EXPECT_EQ(info->status, se::process_status::killed);
  EXPECT_EQ(p.end->calls, 1);
  EXPECT_EQ(gate->in_flight(), 0u);
  const se::async_scheduler::move_stats m = w.b->sched().move_counters();
  EXPECT_EQ(m.spawn_refused, 1u);
  EXPECT_EQ(m.spawned, 0u);
  EXPECT_EQ(m.adopt_killed, 1u);
  gate->reopen();
}

} // namespace

// --- S3a fix1 (T) ---
//
// R3-mid's fix round (R3mid-C-notes.md, R3mid-S-notes.md, brief-fix1.md): each case failed before
// its fix. The reviewers' probes, made tests: C's P1, P2, P2b, P3, P4 and S's S1, S3, S4, S5. D-1's
// test is the lead's (MovesT.ABadSpawnEntryLeavesAPoolPumpedGroupRunning).

#include <cstdlib>

namespace {

// CVC_EXEC_VERIFY for the schedulers made while one lives (each reads it as it is made); the old
// value back after.
struct fx_verify_scope {
  std::optional<std::string> old;
  fx_verify_scope() {
    if (const char *v = std::getenv("CVC_EXEC_VERIFY"))
      old = v;
    set("1");
  }
  ~fx_verify_scope() { set(old ? old->c_str() : ""); }
  static void set(const char *v) {
#ifdef _WIN32
    _putenv_s("CVC_EXEC_VERIFY", v);
#else
    if (*v)
      setenv("CVC_EXEC_VERIFY", v, 1);
    else
      unsetenv("CVC_EXEC_VERIFY");
#endif
  }
};

// A spawn entry for a movable child as S3b's spawn-isolated will post one (S3-Q4, S3-Q5): its own
// context, which the child keeps alive, its env a scope of its own over a frozen base holding that
// context's intrinsics (and `grab`), a rebind; the poster draws the pid and writes the directory.
std::unique_ptr<se::posted_process> fx_movable_spawn(mv_world &w, se::exec_group &to,
                                                     const std::string &script,
                                                     std::weak_ptr<mv_ctx> *ctx_out = nullptr) {
  auto ctx = std::make_shared<mv_ctx>();
  mv_ctx *raw = ctx.get();
  raw->ictx.sched = &to.sched();
  raw->ictx.proc = se::make_process();
  raw->ictx.proc->pid = 0;
  se::apply_chroot(raw->ictx, w.app.root(), "");
  se::environment_ptr base = se::builtins::make_default_environment();
  se::register_intrinsics(base, &raw->ictx);
  se::builtins::register_fn(base, "grab", [raw](se::call_args) -> value_t {
    raw->self = raw->ictx.sched->current_process();
    return se::nil_value();
  });
  base->frozen = true;
  auto pp = std::make_unique<se::posted_process>();
  pp->what = se::posted_process::kind::spawn;
  pp->pid = w.app.exec_pid_source()->fetch_add(1);
  pp->script = script;
  pp->opts.env = se::environment::extend(base);
  pp->opts.max_time = kMvProcessCeiling;
  pp->opts.rebind = [raw](se::exec_group &g) {
    raw->ictx.sched = &g.sched();
    raw->rebound.push_back(g.opts().name);
  };
  if (ctx_out)
    *ctx_out = ctx;
  pp->opts.keep_alive = std::move(ctx);
  w.dir().add(pp->pid, to.route(), "");
  return pp;
}

se::control_cmd fx_set_priority(std::vector<int> &applied, int value) {
  se::control_cmd c;
  c.what = se::control_cmd::kind::set_priority;
  c.value = value;
  c.done = [&applied, value](bool ok) {
    if (ok)
      applied.push_back(value);
  };
  return c;
}

} // namespace

// C-1 (C's P2): once its child is made, a spawn entry keeps nothing the child holds, so a move of
// the child applied later in the same drain is not refused (the entry's copy of the env was a
// second owner until the drain ended).
TEST(Moves, FX02_AChildMovedInTheDrainThatSpawnedItIsNotRefused) {
  for (const bool same_drain : {false, true}) {
    SCOPED_TRACE(same_drain ? "the spawn entry and the move in one drain" : "in two drains");
    mv_world w;
    w.a->sched().set_parser_defaults(se::parse_options{}); // read as it is made: movable at once
    const int pid = w.app.exec_pid_source()->fetch_add(1);
    w.dir().add(pid, w.a->route(), "");
    se::environment_ptr base = se::builtins::make_default_environment();
    base->frozen = true;
    auto pp = std::make_unique<se::posted_process>();
    pp->what = se::posted_process::kind::spawn;
    pp->pid = pid;
    pp->script = "(begin (set i 0) (while #t (set i (+ i 1))))";
    pp->opts.env = se::environment::extend(base);
    pp->opts.max_time = kMvProcessCeiling;
    pp->opts.rebind = [](se::exec_group &) {};
    base.reset();
    ASSERT_TRUE(w.a->sched().post_process(std::move(pp)));
    if (!same_drain)
      mv_pump(*w.a, 0);
    const std::shared_ptr<mv_move_log> log = mv_move(*w.a, pid, *w.b);
    mv_pump(*w.a, 0);
    ASSERT_TRUE(log->done.has_value());
    EXPECT_TRUE(*log->done) << "moves_refused " << w.a->sched().move_counters().moves_refused;
    mv_pump(*w.b, 20);
    EXPECT_EQ(log->adopted, (mv_adopts{{pid, true}}));
  }
}

// C-1 (C's P2b, once a death test): a verifying scheduler (CVC_EXEC_VERIFY; a debug build always)
// takes a movable spawn as isolated as a spawn can make one, its own scope over a frozen base and
// its own keep_alive. It aborted: S3-Q15's walk counted the entry's copies as outside owners.
TEST(Moves, FX03_AVerifyingSchedulerTakesAMovableSpawn) {
  std::unique_ptr<mv_world> w;
  {
    fx_verify_scope verify;
    w = std::make_unique<mv_world>(); // its schedulers verify
  }
  ASSERT_TRUE(w->a->sched().verifies_pump_owner());
  w->a->sched().set_parser_defaults(se::parse_options{});
  const int pid = w->app.exec_pid_source()->fetch_add(1);
  w->dir().add(pid, w->a->route(), "");
  se::environment_ptr base = se::builtins::make_default_environment();
  base->frozen = true;
  auto pp = std::make_unique<se::posted_process>();
  pp->what = se::posted_process::kind::spawn;
  pp->pid = pid;
  pp->script = "(+ 1 2)";
  pp->opts.env = se::environment::extend(base);
  pp->opts.keep_alive = std::make_shared<int>(0);
  pp->opts.rebind = [](se::exec_group &) {};
  base.reset();
  ASSERT_TRUE(w->a->sched().post_process(std::move(pp)));
  mv_pump(*w->a, 20);
  EXPECT_EQ(mv_result(*w->a, pid), "3");
}

// C-1 (S's S1): a spawn child with its own context in keep_alive (S3b's shape) has that context
// as its only owner once made (2 while the entry held its copy), and a verifying scheduler runs
// it to its end.
TEST(Moves, FX04_AMovableSpawnChildIsTheOnlyOwnerOfItsContext) {
  {
    std::unique_ptr<mv_world> w;
    {
      fx_verify_scope verify;
      w = std::make_unique<mv_world>();
    }
    auto pp = fx_movable_spawn(*w, *w->b, "(+ 1 2)");
    const int pid = pp->pid;
    ASSERT_TRUE(w->b->sched().post_process(std::move(pp)));
    for (int n = 0; n < 100 && !mv_finished(*w->b, pid); ++n)
      mv_pump(*w->b);
    EXPECT_EQ(mv_result(*w->b, pid), "3");
  }
  mv_world w;
  std::weak_ptr<mv_ctx> ctx;
  auto pp = fx_movable_spawn(w, *w.b, kMvLoop, &ctx);
  long owners_at_placed = -1;
  pp->placed = [&](int, bool created) {
    if (created) // the entry alive, as at the verify walk just before
      owners_at_placed = ctx.use_count();
  };
  ASSERT_TRUE(w.b->sched().post_process(std::move(pp)));
  mv_pump_until(*w.b, [&] {
    const std::shared_ptr<mv_ctx> c = ctx.lock();
    return c && c->self.lock();
  });
  EXPECT_EQ(owners_at_placed, 1) << "the entry still held the child's context";
  std::shared_ptr<se::process> self;
  if (const std::shared_ptr<mv_ctx> c = ctx.lock())
    self = c->self.lock();
  ASSERT_TRUE(self);
  se::isolation_report r;
  {
    se::async_scheduler::pump_owner_scope token(w.b->sched());
    r = wk_walk({self.get()});
  }
  EXPECT_TRUE(r) << wk_says(r);
}

// C-2 (C's P1): one host's two commands for one pid are applied in the order it posted them,
// across a move. The first, posted through the router while the directory named the source,
// queues there behind the move and goes with the adopt; the second, posted once the directory
// names the target (from the move's done), queues behind it. They were applied {9, 3}.
TEST(Moves, FX05_AHostsTwoCommandsForOnePidKeepTheirOrderAcrossAMove) {
  mv_world w;
  const mv_proc p = mv_submit(w, *w.a, kMvLoop);
  mv_pump_until(*w.a, [&] { return p.self() != nullptr; });
  se::exec_router &router = w.app.exec_router();
  std::vector<int> applied;
  bool second_posted = false;
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b, [&](bool ok) {
    if (ok)
      second_posted = router.post_control(p.pid, fx_set_priority(applied, 9));
  });
  ASSERT_TRUE(router.post_control(p.pid, fx_set_priority(applied, 3)));
  mv_pump(*w.a, 0);
  ASSERT_EQ(log->done, std::optional<bool>(true));
  ASSERT_TRUE(second_posted);
  EXPECT_FALSE(w.a->sched().has_pending_control()); // the first went with the adopt
  EXPECT_TRUE(w.b->sched().has_pending_control());
  mv_pump(*w.b, 20);
  ASSERT_EQ(log->adopted, (mv_adopts{{p.pid, true}}));
  EXPECT_EQ(applied, (std::vector<int>{3, 9})) << "the host set 3, then 9";
  ASSERT_TRUE(w.b->sched().get_process_info(p.pid));
  EXPECT_EQ(w.b->sched().get_process_info(p.pid)->priority, 9);
}

// C-2: a poster on another thread that looked the pid up before the move posts to the source
// after it (its lookup stale): the source posts it on to the target, behind the adopt and the
// command it posted first, which went with the adopt. In order: 3, then 9; a's forwarded count
// has the redirect.
TEST(Moves, FX06_ACommandPostedToTheSourceAfterTheMoveKeepsItsOrder) {
  mv_world w;
  const mv_proc p = mv_submit(w, *w.a, kMvLoop);
  mv_pump_until(*w.a, [&] { return p.self() != nullptr; });
  std::vector<int> applied;
  std::atomic<int> stage{0};
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b);
  std::thread poster([&] {
    EXPECT_TRUE(w.a->sched().post_control(p.pid, fx_set_priority(applied, 3)));
    stage = 1;
    const mv_clock::time_point t0 = mv_clock::now();
    while (stage.load() != 2 && mv_since(t0) < kMvCeiling) // the move applied; a hang guard only
      std::this_thread::yield();
    EXPECT_TRUE(w.a->sched().post_control(p.pid, fx_set_priority(applied, 9)));
    stage = 3;
  });
  const mv_clock::time_point t0 = mv_clock::now();
  while (stage.load() != 1 && mv_since(t0) < kMvCeiling) // a hang guard only
    std::this_thread::yield();
  mv_pump(*w.a, 0); // the move, and the command queued behind it goes along
  const std::optional<bool> done = log->done;
  stage = 2;
  poster.join(); // on every path (skeptic1 N-5)
  ASSERT_EQ(done, std::optional<bool>(true));
  EXPECT_EQ(w.a->sched().move_counters().forwarded, 1u); // the stale post, redirected
  EXPECT_FALSE(w.a->sched().has_pending_control());
  mv_pump(*w.b, 20);
  EXPECT_EQ(applied, (std::vector<int>{3, 9}));
  ASSERT_TRUE(w.b->sched().get_process_info(p.pid));
  EXPECT_EQ(w.b->sched().get_process_info(p.pid)->priority, 9);
}

// C-3 (C's P4): a process of the target that kills a process of its owner on its way in (the
// directory names the target, the adopt is queued there) is heard: the kill queues behind the
// adopt. control_as answered false and posted nothing, so the process ran on.
TEST(Moves, FX07_AKillFromTheTargetOfAMoveInFlightIsNotLost) {
  mv_world w;
  const mv_proc p = mv_submit(
      w, *w.a, kMvLoop,
      [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) { o.owner = "doc.o"; });
  mv_pump_until(*w.a, [&] { return p.self() != nullptr; });
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b);
  mv_pump(*w.a, 0);
  ASSERT_EQ(log->done, std::optional<bool>(true));
  ASSERT_EQ(w.dir().find(p.pid)->group, w.b->route());
  EXPECT_TRUE(w.b->sched().control_as("doc.o", p.pid, se::control_cmd::kind::kill));
  EXPECT_FALSE(w.b->sched().control_as("doc.other", p.pid, se::control_cmd::kind::kill));
  mv_pump(*w.b, 20);
  ASSERT_EQ(log->adopted, (mv_adopts{{p.pid, true}}));
  ASSERT_TRUE(w.b->sched().get_process_info(p.pid));
  EXPECT_EQ(w.b->sched().get_process_info(p.pid)->status, se::process_status::killed);
}

// S-3 (S's S4): exec_router::info finds a live process across its move: from the post (the
// directory names the target) until the target publishes it, the target answers with the row the
// detach handed it.
TEST(Moves, FX08_InfoFindsAProcessAcrossItsMove) {
  mv_world w;
  const mv_proc p = mv_submit(
      w, *w.a, kMvLoop,
      [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) { o.owner = "doc.i"; });
  mv_pump_until(*w.a, [&] { return bool(p.self()); });
  ASSERT_TRUE(w.app.exec_router().info(p.pid));
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b);
  mv_pump(*w.a, 20); // the detach in a's drain; a publishes without it
  ASSERT_EQ(log->done, true);
  EXPECT_FALSE(w.a->sched().published_info(p.pid));
  const std::optional<se::published_process> moving = w.app.exec_router().info(p.pid);
  ASSERT_TRUE(moving) << "alive, in flight to b";
  EXPECT_EQ(moving->pid, p.pid);
  EXPECT_EQ(moving->owner, "doc.i");
  mv_pump(*w.b, 20); // b adopts and publishes it
  EXPECT_TRUE(w.app.exec_router().info(p.pid));
  EXPECT_TRUE(w.b->sched().published_info(p.pid));
}

// S-4 (S's S3): move_refusal::reap_marked is named: a process its own on_complete reaped is marked
// to be reaped after its step (it answered `current`, which hid the mark).
TEST(Moves, FX09_AReapMarkedProcessIsNamed) {
  se::async_scheduler sched;
  int pid = -1;
  std::optional<se::move_refusal> seen;
  bool reaped = false;
  se::execute_options o;
  o.on_complete = [&](value_t) {
    reaped = sched.reap(pid); // erased once its step is over: marked meanwhile
    seen = sched.can_move(pid);
  };
  pid = sched.execute(std::string("(+ 1 2)"), o);
  sched.sync_run();
  ASSERT_TRUE(reaped);
  ASSERT_TRUE(seen);
  EXPECT_EQ(*seen, se::move_refusal::reap_marked) << se::to_string(*seen);
}

namespace {

// S-2's gate closer: a native's capture that closes the owner's gate when the native is freed.
struct fx_closer {
  std::shared_ptr<se::detail::owner_gate> gate;
  ~fx_closer() {
    if (gate)
      gate->close();
  }
};

// Three movable processes of one owner in a; with `refused_move`, a move of the lowest is posted
// and refused after its detach (the owner's gate closes between can_move and the gate's enter: a
// garbage cycle holding the gate's closer inflates a count the first walk sees, and the detach's
// collection frees it). Returns which of the three takes a's next step.
int fx_next_pick(bool refused_move) {
  mv_world w;
  const std::shared_ptr<se::detail::owner_gate> gate = w.app.exec_router().owner_gate("doc.r");
  const char *const script =
      "(begin (set xs (list 1 2)) (grab) (set i 0) (while #t (set i (+ i 1))))";
  const auto owned = [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) {
    o.owner = "doc.r";
  };
  const mv_proc ps[3] = {mv_submit(w, *w.a, script, owned), mv_submit(w, *w.a, script, owned),
                         mv_submit(w, *w.a, script, owned)};
  mv_pump_until(*w.a, [&] { return ps[0].self() && ps[1].self() && ps[2].self(); });
  mv_pump(*w.a, 4);
  {
    const std::shared_ptr<se::process> low = ps[0].self();
    EXPECT_TRUE(low);
    if (!low)
      return -3;
    const value_t xs = *low->state.global_env->lookup("xs");
    auto closer = std::make_shared<fx_closer>();
    closer->gate = gate;
    value_t gv = se::make_list({xs, value_t(se::native_fn([closer](se::call_args) -> value_t {
                                  return se::nil_value();
                                }))});
    closer.reset();
    const se::list_ptr g = std::get<se::list_ptr>(gv.v);
    g->push_back(gv);
    se::exec_context ctx;
    ctx.registry = w.a->sched().registry();
    se::track_mutated(&ctx, g);
    ctx.registry = nullptr;
  } // the host's references go: only a collection frees the cycle
  std::uint64_t before[3];
  for (int k = 0; k < 3; ++k)
    before[k] = ps[k].self()->step_count();
  std::shared_ptr<mv_move_log> log;
  if (refused_move)
    log = mv_move(*w.a, ps[0].pid, *w.b);
  mv_pump(*w.a, 1); // the move in its drain, then one step
  if (refused_move) {
    EXPECT_EQ(log->done, false);
    EXPECT_TRUE(gate->closing()) << "the detach's collection freed the closer";
    EXPECT_EQ(gate->in_flight(), 0u);
    EXPECT_TRUE(w.a->sched().get_process_info(ps[0].pid)); // put back in a
    EXPECT_TRUE(w.a->sched().check_tables());
    EXPECT_EQ(w.a->sched().move_counters().moves_refused, 1u);
    EXPECT_EQ(w.a->sched().move_counters().moves, 0u);
    if (gate->closing())
      gate->reopen();
  }
  int moved = -1;
  for (int k = 0; k < 3; ++k)
    if (ps[k].self()->step_count() != before[k])
      moved = moved == -1 ? k : -2;
  return moved;
}

// C-5's probe: the target's wake notifier runs inside the source's post (under the target's
// ingress mutex); it reads the source's counts there.
struct fx_notified {
  se::async_scheduler *source = nullptr;
  int calls = 0;
  std::uint64_t moves_seen = 0;
  std::size_t live_seen = 0;
};

void fx_notify(void *ctx) noexcept {
  auto *n = static_cast<fx_notified *>(ctx);
  if (n->calls++ == 0) {
    n->moves_seen = n->source->move_counters().moves;
    n->live_seen = n->source->live_processes();
  }
}

} // namespace

// S-2 (S's S5): a move refused after its detach (the owner's gate closed before its enter) leaves
// the source's next pick as it was: the put-back re-inserts the process at its place without
// moving the round-robin index, which the detach left alone.
TEST(Moves, FX10_AMoveRefusedAfterItsDetachLeavesThePickOrder) {
  const int still = fx_next_pick(false);
  const int refused = fx_next_pick(true);
  ASSERT_GE(still, 0);
  EXPECT_EQ(refused, still);
}

// C-5: the source's counts move with the post, so no moment counts the process in two groups:
// when the target hears of the adopt (its wake notifier, inside the post), the source already
// counts the move and no longer counts the process live.
TEST(Moves, FX11_AMovesCountsComeWithItsPost) {
  mv_world w;
  const mv_proc p = mv_submit(w, *w.a, kMvLoop);
  mv_pump_until(*w.a, [&] { return p.self() != nullptr; });
  ASSERT_EQ(w.a->sched().live_processes(), 1u);
  fx_notified seen;
  seen.source = &w.a->sched();
  w.b->sched().set_wake_notifier(&fx_notify, &seen);
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b);
  mv_pump(*w.a, 0);
  w.b->sched().set_wake_notifier(nullptr, nullptr);
  ASSERT_EQ(log->done, std::optional<bool>(true));
  ASSERT_GE(seen.calls, 1);
  EXPECT_EQ(seen.moves_seen, 1u);
  EXPECT_EQ(seen.live_seen, 0u);
  mv_pump(*w.b, 20);
  EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, true}}));
}

// C's P3, a check that held at R3-mid, kept for C-2's locking (redirects, the post under both
// ingress mutexes, a target torn down mid-move).
// a, b and c each pumped on a thread of its own; the test thread is the host: it
// moves processes of one owner between the groups (each move posted where the directory names the
// process, to another group; at most one in flight a process), sets their priorities through the
// router meanwhile (some forwarded), and tears c down with moves to and from it in flight.
// Afterwards every move's done and every adopt's placed came once, every process ended once, the
// owner's gate has nothing in flight, the directory names the group each live process is in, and
// no process is in two tables.
TEST(Moves, FX12_MovesBothWaysOnThreadsLoseNothing) {
  mv_world w;
  std::unique_ptr<se::exec_group> c = w.group("c");
  constexpr int kProcs = 12;
  constexpr int kMoves = 400;   // moves done(true) wanted
  constexpr int kCGoesAt = 150; // c torn down once this many moves were done(true)
  const mv_tweak owned = [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) {
    o.owner = "doc.r3c";
  };
  std::vector<mv_proc> procs;
  for (int i = 0; i < kProcs; ++i)
    procs.push_back(mv_submit(w, i % 3 == 0 ? *w.a : i % 3 == 1 ? *w.b : *c, kMvLoop, owned));
  for (se::exec_group *g : {w.a.get(), w.b.get(), c.get()})
    mv_pump(*g, 20);

  struct counts {
    std::atomic<int> move_dones{0}, moves_true{0}, placed_true{0}, placed_false{0};
    std::atomic<int> prio_dones{0}, kill_dones{0};
    std::atomic<bool> busy[kProcs] = {}; // a move of procs[i] posted and its done not yet heard
  };
  auto n = std::make_shared<counts>(); // callbacks may outlive a failed case's locals
  std::atomic<bool> stop{false}, stop_c{false};
  const auto pumper = [](se::exec_group &g, std::atomic<bool> &halt) {
    while (!halt.load())
      g.pump({50, kMvInf});
  };
  std::thread ta(pumper, std::ref(*w.a), std::ref(stop));
  std::thread tb(pumper, std::ref(*w.b), std::ref(stop));
  std::thread tc(pumper, std::ref(*c), std::ref(stop_c));

  std::mt19937 rng(20261201u);
  std::vector<se::exec_group *> groups = {w.a.get(), w.b.get(), c.get()};
  int moves_posted = 0, prios_posted = 0, round = 0;
  const mv_clock::time_point t0 = mv_clock::now();
  while (n->moves_true.load() < kMoves && mv_since(t0) < kMvCeiling) { // a hang guard only
    ++round;
    if (c && n->moves_true.load() >= kCGoesAt) { // c goes, with what is in flight to and from it
      stop_c = true;
      tc.join();
      c.reset();
      groups.pop_back();
    }
    const int i = static_cast<int>(rng() % kProcs);
    const mv_proc &p = procs[i];
    const std::optional<se::directory_entry> e = w.dir().find(p.pid);
    if (!e)
      continue; // it ended with c
    se::control_cmd sp;
    sp.what = se::control_cmd::kind::set_priority;
    sp.value = round % 5;
    sp.done = [n](bool) { ++n->prio_dones; };
    if (w.app.exec_router().post_control(p.pid, std::move(sp)))
      ++prios_posted;
    if (n->busy[i].exchange(true)) {
      std::this_thread::yield();
      continue;
    }
    std::size_t k = rng() % groups.size();
    if (groups[k]->route() == e->group)
      k = (k + 1) % groups.size();
    se::control_cmd mv;
    mv.what = se::control_cmd::kind::move;
    mv.move = std::make_shared<se::move_order>();
    mv.move->to = groups[k];
    mv.move->to_handle = groups[k]->route();
    mv.move->on_adopt = [n](int, bool ok) { ++(ok ? n->placed_true : n->placed_false); };
    mv.done = [n, i](bool ok) {
      ++n->move_dones;
      if (ok)
        ++n->moves_true;
      n->busy[i] = false;
    };
    if (e->group.post_control(p.pid, std::move(mv)))
      ++moves_posted;
    else
      n->busy[i] = false;
  }
  EXPECT_GE(n->moves_true.load(), kMoves) << "moves done(true) before the hang guard";
  if (c) { // the guard ran out first
    stop_c = true;
    tc.join();
    c.reset();
  }
  const auto wait_for = [](const std::function<bool()> &done) {
    const mv_clock::time_point t0 = mv_clock::now();
    while (!done() && mv_since(t0) < kMvCeiling) // a hang guard only
      std::this_thread::yield();
    return done();
  };
  EXPECT_TRUE(wait_for([&] {
    return n->move_dones.load() >= moves_posted && n->prio_dones.load() >= prios_posted &&
           n->placed_true.load() + n->placed_false.load() >= n->moves_true.load();
  })) << "dones "
      << n->move_dones << "/" << moves_posted << ", priorities " << n->prio_dones << "/"
      << prios_posted << ", placed " << n->placed_true + n->placed_false << "/" << n->moves_true;
  // Every process still in the directory killed through the router.
  int kills_posted = 0;
  for (const mv_proc &p : procs) {
    se::control_cmd k;
    k.what = se::control_cmd::kind::kill;
    k.done = [n](bool) { ++n->kill_dones; };
    if (w.app.exec_router().post_control(p.pid, std::move(k)))
      ++kills_posted;
  }
  EXPECT_TRUE(wait_for([&] { return n->kill_dones.load() >= kills_posted; }));
  stop = true;
  ta.join();
  tb.join();

  EXPECT_EQ(n->move_dones.load(), moves_posted);
  EXPECT_EQ(n->prio_dones.load(), prios_posted);
  EXPECT_EQ(n->placed_true.load() + n->placed_false.load(), n->moves_true.load());
  EXPECT_EQ(n->kill_dones.load(), kills_posted);
  EXPECT_EQ(w.app.exec_router().owner_gate("doc.r3c")->in_flight(), 0u);
  EXPECT_EQ(w.a->sched().live_processes() + w.b->sched().live_processes(), 0u);
  EXPECT_TRUE(w.a->sched().check_tables());
  EXPECT_TRUE(w.b->sched().check_tables());
  for (const mv_proc &p : procs) {
    EXPECT_EQ(p.end->calls, 1) << "pid " << p.pid << " ended " << p.end->calls << " times";
    const bool in_a = w.a->sched().get_process_info(p.pid).has_value();
    const bool in_b = w.b->sched().get_process_info(p.pid).has_value();
    EXPECT_FALSE(in_a && in_b) << "pid " << p.pid << " is in both tables";
    const std::optional<se::directory_entry> e = w.dir().find(p.pid);
    if (e)
      EXPECT_TRUE(e->group == w.a->route() ? in_a : e->group == w.b->route() && in_b)
          << "pid " << p.pid << ": the directory names a group whose table lacks it";
    else
      EXPECT_FALSE(in_a || in_b) << "pid " << p.pid << " is in a table, not in the directory";
  }
  std::printf("FX12: %d moves posted, %d done true; %d placed true, %d false; %d priorities\n",
              moves_posted, n->moves_true.load(), n->placed_true.load(), n->placed_false.load(),
              prios_posted);
}

// --- S3a fix2 (lead): skeptic1's cases (skeptic1-notes.md) ---
//
// FX13 is the lead's lock fix's test (it fails on T's redirect, which held the source handle's
// lock); FX14 is N-1's (it fails without the drain's bounded retake); FX15..FX18 are checks.

namespace {

// FX13: b's wake notifier runs inside a post at b, under b's ingress mutex. The first time, it
// closes a's handle from another thread (close() takes the handle's lock exclusively) and waits
// for that close: it ends at once unless the posting thread still holds a's handle lock.
struct fx13_probe {
  se::group_ref a;
  int calls = 0;
  std::atomic<bool> closed{false};
  bool closed_inside = false;
  std::thread closer;
};

void fx13_notify(void *ctx) noexcept {
  auto *pr = static_cast<fx13_probe *>(ctx);
  if (pr->calls++ != 0)
    return;
  pr->closer = std::thread([pr] {
    pr->a.close();
    pr->closed.store(true);
  });
  const mv_clock::time_point t0 = mv_clock::now();
  while (!pr->closed.load() && mv_since(t0) < kMvCeiling) // a hang guard only
    std::this_thread::yield();
  pr->closed_inside = pr->closed.load();
}

se::control_cmd fx_query() {
  se::control_cmd q;
  q.what = se::control_cmd::kind::query;
  q.query = [](se::scheduler_base &) {};
  return q;
}

} // namespace

// FX13 (skeptic1's SK1; the lead's lock fix): a command posted through the source's handle for a
// pid that moved on is posted on to the target with the source's handle lock released
// (exec_router.h: one group_ref lock at a time). On T's redirect the poster still held a's handle
// lock inside b's post, so a closer of a waited for it: with a closer of b waiting the other way, a
// deadlock.
TEST(Moves, FX13_ARedirectedCommandHoldsNoHandleLockAtItsTarget) {
  mv_world w;
  const mv_proc p = mv_submit(w, *w.a, kMvLoop);
  mv_pump_until(*w.a, [&] { return p.self() != nullptr; });
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b);
  mv_pump(*w.a, 0); // the detach: a's moved-to map names b
  ASSERT_EQ(log->done, std::optional<bool>(true));
  const se::group_ref stale = w.a->route(); // as a stale directory answer gives it
  fx13_probe pr;
  pr.a = w.a->route();
  w.b->sched().set_wake_notifier(&fx13_notify, &pr);
  std::vector<int> applied;
  EXPECT_TRUE(stale.post_control(p.pid, fx_set_priority(applied, 7)));
  w.b->sched().set_wake_notifier(nullptr, nullptr);
  if (pr.closer.joinable())
    pr.closer.join();
  EXPECT_EQ(pr.calls, 1);
  EXPECT_TRUE(pr.closed_inside) << "a's handle lock was held while the redirect posted at b";
  EXPECT_EQ(w.a->sched().move_counters().forwarded, 1u);
  mv_pump(*w.b, 20);
  EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, true}}));
  EXPECT_EQ(applied, (std::vector<int>{7}));
}

// FX14 (skeptic1's SK2, N-1; C-2's split of the drain): after a move control with entries behind
// it, the drain took the queue again, and so applied what was posted while it ran. Fixed: it takes
// back only what the split put back. A move's done that posts another
// move and anything after it (a host trying a refused move again) keeps one drain going: here it
// stops itself after kMax, and without that the drain would never return. Before the fix round a
// drain applied one batch, what was queued when it began.
TEST(Moves, FX14_ADrainEndsWhenAMovesDonePostsAgain) {
  mv_world w;
  constexpr int kMax = 50;
  se::async_scheduler &a = w.a->sched();
  se::exec_group &b = *w.b;
  int dones = 0;
  bool stop = false;
  std::function<void()> post_pair;
  post_pair = [&] {
    se::control_cmd mv;
    mv.what = se::control_cmd::kind::move;
    mv.move = std::make_shared<se::move_order>();
    mv.move->to = &b;
    mv.move->to_handle = b.route();
    mv.done = [&](bool) {
      if (++dones < kMax && !stop)
        post_pair(); // tried again (a pid no group has: refused at once)
    };
    EXPECT_TRUE(a.post_control(987654, std::move(mv)));
    EXPECT_TRUE(a.post_control(-1, fx_query())); // anything behind it
  };
  post_pair();
  a.drain_ingress(); // one drain
  EXPECT_EQ(dones, 1) << "one drain applied " << dones << " moves posted while it ran";
  stop = true;
  for (int n = 0; n < 2 * kMax && a.has_pending_control(); ++n)
    a.drain_ingress();
  EXPECT_FALSE(a.has_pending_control());
}

// FX15 (skeptic1's SK3, a check of S-3): the in-flight row at each moment of two moves in a row,
// and no row outliving its process. The process moves a -> b; b adopts it and moves it on to c in
// one drain without publishing (drain_ingress is no run loop): info answers c's handed row, b keeps
// none. Then c adopts it, kills it and reaps it before any publish: no row anywhere.
TEST(Moves, FX15_InFlightRowsAcrossTwoMovesAndAReap) {
  mv_world w;
  std::unique_ptr<se::exec_group> c = w.group("c");
  se::exec_router &router = w.app.exec_router();
  const mv_proc p = mv_submit(
      w, *w.a, kMvLoop,
      [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) { o.owner = "doc.sk3"; });
  mv_pump_until(*w.a, [&] { return p.self() != nullptr; });
  const std::shared_ptr<mv_move_log> l1 = mv_move(*w.a, p.pid, *w.b);
  w.a->sched().drain_ingress();
  ASSERT_EQ(l1->done, std::optional<bool>(true));
  const std::optional<se::published_process> r1 = router.info(p.pid);
  ASSERT_TRUE(r1);
  EXPECT_EQ(r1->owner, "doc.sk3");
  const std::shared_ptr<mv_move_log> l2 = mv_move(*w.b, p.pid, *c); // behind the adopt at b
  w.b->sched().drain_ingress();
  ASSERT_EQ(l1->adopted, (mv_adopts{{p.pid, true}}));
  ASSERT_EQ(l2->done, std::optional<bool>(true));
  EXPECT_FALSE(w.b->sched().published_info(p.pid)) << "b kept a row of a process it moved on";
  ASSERT_TRUE(w.dir().find(p.pid));
  EXPECT_TRUE(w.dir().find(p.pid)->group == c->route());
  const std::optional<se::published_process> r2 = router.info(p.pid);
  ASSERT_TRUE(r2) << "in flight to c";
  EXPECT_EQ(r2->pid, p.pid);
  EXPECT_EQ(r2->owner, "doc.sk3");
  std::optional<bool> killed;
  ASSERT_TRUE(router.post_control(p.pid, mv_kill(killed))); // behind the adopt at c
  c->sched().drain_ingress();
  ASSERT_EQ(l2->adopted, (mv_adopts{{p.pid, true}}));
  ASSERT_EQ(killed, std::optional<bool>(true));
  EXPECT_EQ(p.end->calls, 1);
  {
    se::async_scheduler::pump_owner_scope token(c->sched());
    EXPECT_TRUE(c->sched().reap(p.pid));
  }
  EXPECT_FALSE(router.info(p.pid));
  EXPECT_FALSE(c->sched().published_info(p.pid)) << "c kept the row of a reaped process";
}

// FX16 (skeptic1's SK4, a check of C-3, its other half): control_as from the target for a pid whose
// spawn entry is queued there (the directory names the target, its table lacks the pid) queues
// behind the entry.
TEST(Moves, FX16_AKillFromTheTargetOfASpawnInFlightIsNotLost) {
  mv_world w;
  w.b->sched().set_parser_defaults(se::parse_options{});
  const int pid = w.app.exec_pid_source()->fetch_add(1);
  w.dir().add(pid, w.b->route(), "doc.o");
  auto pp = std::make_unique<se::posted_process>();
  pp->what = se::posted_process::kind::spawn;
  pp->pid = pid;
  pp->script = "(begin (set i 0) (while #t (set i (+ i 1))))";
  pp->opts.owner = "doc.o";
  pp->opts.max_time = kMvProcessCeiling;
  ASSERT_TRUE(w.b->sched().post_process(std::move(pp)));
  EXPECT_TRUE(w.b->sched().control_as("doc.o", pid, se::control_cmd::kind::kill));
  EXPECT_FALSE(w.b->sched().control_as("doc.x", pid, se::control_cmd::kind::kill));
  w.b->sched().drain_ingress(); // the child made, then killed
  ASSERT_TRUE(w.b->sched().get_process_info(pid));
  EXPECT_EQ(w.b->sched().get_process_info(pid)->status, se::process_status::killed);
}

// FX17 (skeptic1's SK5, a check of C-2's redirect): a pid moved a -> b -> a. The move back erased
// a's moved-to entry and wrote b's, so a command posted through either stale handle, or to b's
// scheduler, lands at a behind the adopt, in the order posted; the walk along the maps ends.
TEST(Moves, FX17_CommandsForAPidMovedBackKeepTheirOrder) {
  mv_world w;
  const mv_proc p = mv_submit(w, *w.a, kMvLoop);
  mv_pump_until(*w.a, [&] { return p.self() != nullptr; });
  const std::shared_ptr<mv_move_log> l1 = mv_move(*w.a, p.pid, *w.b);
  w.a->sched().drain_ingress();
  w.b->sched().drain_ingress();
  ASSERT_EQ(l1->adopted, (mv_adopts{{p.pid, true}}));
  const std::shared_ptr<mv_move_log> l2 = mv_move(*w.b, p.pid, *w.a);
  w.b->sched().drain_ingress();
  ASSERT_EQ(l2->done, std::optional<bool>(true));
  const se::group_ref ha = w.a->route(), hb = w.b->route();
  std::vector<int> applied;
  EXPECT_TRUE(hb.post_control(p.pid, fx_set_priority(applied, 1)));           // b -> a
  EXPECT_TRUE(ha.post_control(p.pid, fx_set_priority(applied, 2)));           // a
  EXPECT_TRUE(w.b->sched().post_control(p.pid, fx_set_priority(applied, 3))); // b -> a
  EXPECT_FALSE(w.b->sched().has_pending_control());
  EXPECT_TRUE(w.a->sched().has_pending_control());
  w.a->sched().drain_ingress(); // the adopt, then 1, 2, 3
  EXPECT_EQ(l2->adopted, (mv_adopts{{p.pid, true}}));
  EXPECT_EQ(applied, (std::vector<int>{1, 2, 3}));
  EXPECT_EQ(w.b->sched().move_counters().forwarded, 2u);
  EXPECT_EQ(w.a->sched().move_counters().forwarded, 0u);
  ASSERT_TRUE(w.a->sched().get_process_info(p.pid));
  EXPECT_EQ(w.a->sched().get_process_info(p.pid)->priority, 3);
}

// FX18 (skeptic1's SK6, a check of C-2's split): a move control whose done throws (against its
// contract) with entries behind it: the drain throws, what was behind the move is applied by the
// next drain, once.
TEST(Moves, FX18_AMoveWhoseDoneThrowsLosesNothingBehindIt) {
  mv_world w;
  const mv_proc p = mv_submit(w, *w.a, kMvLoop);
  const mv_proc q = mv_submit(w, *w.a, kMvLoop);
  mv_pump_until(*w.a, [&] { return p.self() && q.self(); });
  const std::shared_ptr<mv_move_log> log =
      mv_move(*w.a, p.pid, *w.b, [](bool) { throw std::runtime_error("done threw"); });
  std::vector<int> applied;
  EXPECT_TRUE(w.a->sched().post_control(q.pid, fx_set_priority(applied, 4)));
  EXPECT_TRUE(w.a->sched().post_control(p.pid, fx_set_priority(applied, 5))); // goes with p
  EXPECT_THROW(w.a->sched().drain_ingress(), std::runtime_error);
  EXPECT_EQ(log->done, std::optional<bool>(true));
  EXPECT_TRUE(applied.empty());
  w.a->sched().drain_ingress();
  EXPECT_EQ(applied, (std::vector<int>{4}));
  w.b->sched().drain_ingress();
  EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, true}}));
  EXPECT_EQ(applied, (std::vector<int>{4, 5}));
  EXPECT_FALSE(w.a->sched().has_pending_control());
  EXPECT_FALSE(w.b->sched().has_pending_control());
}

// --- S3a fix3 (lead): skeptic round 2's cases (skeptic1-notes.md, "Round 2") ---
//
// Checks of N-1's bounded retake: each fails with one part of it undone (FX19 without the detach's
// lowering of requeued_, FX20 without the retake's cap subtraction).

namespace {

se::control_cmd fx_query_doing(std::function<void()> fn) {
  se::control_cmd q;
  q.what = se::control_cmd::kind::query;
  q.query = [fn = std::move(fn)](se::scheduler_base &) { fn(); };
  return q;
}

} // namespace

// FX19 (skeptic2's SK7, N-1, requeued_ against the detach's carry): a's batch is [a query that
// posts P3 and Q4 while the drain runs, move P, Q1, P2]. The split puts Q1, P2 back (requeued_ 2);
// the detach carries P2 from that front and P3 from behind it (requeued_ 1); the retake takes Q1
// alone, and Q4, posted while the drain ran, waits for the next drain. P's commands land at b in
// order.
TEST(Moves, FX19_TheRetakeTakesTheSplitsRemainderLessWhatTheDetachCarried) {
  mv_world w;
  const mv_proc p = mv_submit(w, *w.a, kMvLoop);
  const mv_proc q = mv_submit(w, *w.a, kMvLoop);
  mv_pump_until(*w.a, [&] { return p.self() && q.self(); });
  se::async_scheduler &a = w.a->sched();
  std::vector<int> on_p, on_q;
  EXPECT_TRUE(a.post_control(-1, fx_query_doing([&] {
    EXPECT_TRUE(a.post_control(p.pid, fx_set_priority(on_p, 3)));
    EXPECT_TRUE(a.post_control(q.pid, fx_set_priority(on_q, 4)));
  })));
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b);
  EXPECT_TRUE(a.post_control(q.pid, fx_set_priority(on_q, 1)));
  EXPECT_TRUE(a.post_control(p.pid, fx_set_priority(on_p, 2)));
  a.drain_ingress();
  ASSERT_EQ(log->done, std::optional<bool>(true));
  EXPECT_EQ(on_q, (std::vector<int>{1})) << "the retake takes Q1 alone";
  EXPECT_TRUE(a.has_pending_control()); // Q4
  a.drain_ingress();
  EXPECT_EQ(on_q, (std::vector<int>{1, 4}));
  EXPECT_FALSE(a.has_pending_control());
  w.b->sched().drain_ingress();
  EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, true}}));
  EXPECT_EQ(on_p, (std::vector<int>{2, 3}));
}

// FX20 (skeptic2's SK8, N-1, the cap on retake): with a cap of 2, a move (refused at once) and two
// messages behind it. The split puts the messages back (on the cap again) and the retake takes them
// off it, so two posts after the drain are taken and a third is refused.
TEST(Moves, FX20_TheRetakeTakesItsMessagesOffTheCap) {
  mv_world w;
  se::async_scheduler &a = w.a->sched();
  a.set_ingress_cap(2);
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, 987654, *w.b);
  EXPECT_TRUE(a.post_message("sk8.k", value_t(std::string("m1"))));
  EXPECT_TRUE(a.post_message("sk8.k", value_t(std::string("m2"))));
  a.drain_ingress();
  EXPECT_EQ(log->done, std::optional<bool>(false));
  const std::uint64_t refused = a.ingress_counters().ingress_refused;
  EXPECT_TRUE(a.post_message("sk8.k", value_t(std::string("m3"))));
  EXPECT_TRUE(a.post_message("sk8.k", value_t(std::string("m4"))));
  EXPECT_EQ(a.ingress_counters().ingress_refused, refused)
      << "the retaken messages still counted against the cap";
  EXPECT_FALSE(a.post_message("sk8.k", value_t(std::string("m5")))); // the cap, reached
  EXPECT_EQ(a.ingress_counters().ingress_refused, refused + 1);
}

// FX21 (skeptic2's SK9, N-1, a retake that holds a move with entries behind it): [move 1, move 2,
// Q1], both moves refused at once, each done posting a query. Two splits and two retakes in one
// drain apply Q1; the dones' posts wait for the next drain.
TEST(Moves, FX21_ARetakeThatHoldsAMoveSplitsAgainAndTheDrainEnds) {
  mv_world w;
  const mv_proc q = mv_submit(w, *w.a, kMvLoop);
  mv_pump_until(*w.a, [&] { return q.self() != nullptr; });
  se::async_scheduler &a = w.a->sched();
  int late = 0;
  const auto post_late = [&](bool) {
    EXPECT_TRUE(a.post_control(-1, fx_query_doing([&] { ++late; })));
  };
  const std::shared_ptr<mv_move_log> l1 = mv_move(*w.a, 987654, *w.b, post_late);
  const std::shared_ptr<mv_move_log> l2 = mv_move(*w.a, 987655, *w.b, post_late);
  std::vector<int> on_q;
  EXPECT_TRUE(a.post_control(q.pid, fx_set_priority(on_q, 1)));
  a.drain_ingress();
  EXPECT_EQ(l1->done, std::optional<bool>(false));
  EXPECT_EQ(l2->done, std::optional<bool>(false));
  EXPECT_EQ(on_q, (std::vector<int>{1}));
  EXPECT_EQ(late, 0) << "posts made while the drain ran were applied by it";
  EXPECT_TRUE(a.has_pending_control());
  a.drain_ingress();
  EXPECT_EQ(late, 2);
  EXPECT_FALSE(a.has_pending_control());
}

// --- S3a fix4 (lead): the end-of-PR reviews' cases (R3a-notes.md, R3b-notes.md) ---
//
// FX22 and FX23 are F1's (an end hook that reaps its process during a kill; FX23 crashed the run
// before the fix); FX24..FX26 are R3a's threaded checks (4 copies on 2 cores in review); FX27 is
// R3b-1's (a process in flight counts in exactly one group), FX28 R3b-2's (published_rows has it).

namespace {

se::control_cmd r3a_kill(const std::function<void(bool)> &done) {
  se::control_cmd k;
  k.what = se::control_cmd::kind::kill;
  k.done = done;
  return k;
}

// A move of `pid` (-1: each movable ready one) posted through `at` to `to`; `done` and `placed`
// hear what came of it.
bool r3a_post_move(const se::group_ref &at, int pid, se::exec_group &to,
                   std::function<void(bool)> done, std::function<void(int, bool)> placed) {
  se::control_cmd mv;
  mv.what = se::control_cmd::kind::move;
  mv.move = std::make_shared<se::move_order>();
  mv.move->to = &to;
  mv.move->to_handle = to.route();
  mv.move->on_adopt = std::move(placed);
  mv.done = std::move(done);
  return at.post_control(pid, std::move(mv));
}

bool r3a_wait_for(const std::function<bool()> &done) {
  const mv_clock::time_point t0 = mv_clock::now();
  while (!done() && mv_since(t0) < kMvCeiling) // a hang guard only
    std::this_thread::yield();
  return done();
}

} // namespace

// FX22 (R3a's P1, finding F1): kill_process finds its process by a raw pointer, runs the end hook
// (run_on_end, S3a.3), then calls release_if_idle(*p). Nothing in the scheduler owns the process
// across the hook, so a hook that reaps it (itself, or through a tree write whose slot reaps,
// KO-1's shape) frees it there, and release_if_idle then reads and writes freed memory. The hook
// here keeps what its reap released, so this case touches no freed memory: it reads the owners, and
// 1 means the hook's copy is the only one (a hook that let it go would free it under kill_process).
TEST(Moves, FX22_AnEndHookThatReapsItsProcessDuringAKillDoesNotFreeIt) {
  mv_world w;
  se::async_scheduler &s = w.a->sched();
  se::process_ptr kept;
  long owners = -1;
  bool reaped = false;
  const mv_proc p = mv_submit(w, *w.a, kMvLoop,
                              [&](se::execute_options &o, const se::environment_ptr &, mv_ctx &) {
                                o.on_end = [&s, &kept, &owners, &reaped](const se::process &pr) {
                                  reaped = s.reap(pr.pid, &kept);
                                  owners = kept.use_count();
                                };
                              });
  mv_pump_until(*w.a, [&] { return p.self() != nullptr; });
  {
    se::async_scheduler::pump_owner_scope token(s);
    ASSERT_TRUE(s.kill(p.pid)); // a host's kill between pumps: not the stepping process
  }
  EXPECT_TRUE(reaped) << "the hook's reap";
  EXPECT_GE(owners, 2) << "only the end hook's reap held the process: kill_process's "
                          "release_if_idle(*p) runs on it after the hook";
  EXPECT_FALSE(s.get_process_info(p.pid));
}

// FX23 (R3a's P1b, F1): the same hook lets the process go. Before the fix kill_process's
// release_if_idle(*p) ran on the freed process (0xC0000374 here; a heap-use-after-free under
// ASan); now the end path holds it across the hook.
TEST(Moves, FX23_AnEndHookThatReapsAndDropsItsProcess) {
  mv_world w;
  se::async_scheduler &s = w.a->sched();
  bool reaped = false;
  const mv_proc p = mv_submit(
      w, *w.a, kMvLoop, [&](se::execute_options &o, const se::environment_ptr &, mv_ctx &) {
        o.on_end = [&s, &reaped](const se::process &pr) { reaped = s.reap(pr.pid); };
      });
  mv_pump_until(*w.a, [&] { return p.self() != nullptr; });
  {
    se::async_scheduler::pump_owner_scope token(s);
    ASSERT_TRUE(s.kill(p.pid));
  }
  EXPECT_TRUE(reaped);
}

// FX24 (R3a's P2, a check): each process gets one kill, posted through the handle of the group it
// was submitted in (a stale directory answer once it moved), while the host moves processes between
// three groups pumped on threads of their own. Every kill is queued (true), redirected along the
// moved-to maps as far as it must go, and done(true) once; every process ends once, killed by it.
TEST(Moves, FX24_KillsThroughStaleHandlesWhileProcessesMove) {
  mv_world w;
  std::unique_ptr<se::exec_group> c = w.group("c");
  constexpr int kProcs = 9;
  constexpr int kMovesBeforeKills = 60;
  const mv_tweak owned = [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) {
    o.owner = "doc.r3a";
  };
  std::vector<se::exec_group *> groups = {w.a.get(), w.b.get(), c.get()};
  std::vector<mv_proc> procs;
  std::vector<se::group_ref> born; // the handle of the group each was submitted in
  for (int i = 0; i < kProcs; ++i) {
    se::exec_group &g = *groups[i % 3];
    procs.push_back(mv_submit(w, g, kMvLoop, owned));
    born.push_back(g.route());
  }
  for (se::exec_group *g : groups)
    mv_pump(*g, 20);
  struct counts {
    std::atomic<int> move_dones{0}, moves_true{0}, placed{0};
    std::atomic<int> kill_dones{0}, kills_true{0}, kills_queued{0};
    std::atomic<bool> busy[kProcs] = {};
  };
  auto n = std::make_shared<counts>();
  std::atomic<bool> stop{false}, stop_moves{false};
  const auto pumper = [](se::exec_group &g, std::atomic<bool> &halt) {
    while (!halt.load())
      g.pump({50, kMvInf});
  };
  std::thread ta(pumper, std::ref(*w.a), std::ref(stop));
  std::thread tb(pumper, std::ref(*w.b), std::ref(stop));
  std::thread tc(pumper, std::ref(*c), std::ref(stop));
  std::thread killer([&] {
    std::mt19937 rng(7u);
    std::vector<int> order(kProcs);
    for (int i = 0; i < kProcs; ++i)
      order[i] = i;
    std::shuffle(order.begin(), order.end(), rng);
    for (int k = 0; k < kProcs; ++k) {
      const int i = order[k];
      // A few moves done between the kills (an event, not a time).
      while (n->moves_true.load() < kMovesBeforeKills + 4 * k && !stop_moves.load())
        std::this_thread::yield();
      if (born[i].post_control(procs[i].pid, r3a_kill([n](bool ok) {
                                 ++n->kill_dones;
                                 if (ok)
                                   ++n->kills_true;
                               })))
        ++n->kills_queued;
    }
  });
  std::mt19937 rng(20261201u);
  const mv_clock::time_point t0 = mv_clock::now();
  while (n->kills_queued.load() < kProcs && mv_since(t0) < kMvCeiling) { // a hang guard only
    const int i = static_cast<int>(rng() % kProcs);
    const std::optional<se::directory_entry> e = w.dir().find(procs[i].pid);
    if (!e || n->busy[i].exchange(true)) {
      std::this_thread::yield();
      continue;
    }
    std::size_t k = rng() % groups.size();
    if (groups[k]->route() == e->group)
      k = (k + 1) % groups.size();
    if (!r3a_post_move(
            e->group, procs[i].pid, *groups[k],
            [n, i](bool ok) {
              ++n->move_dones;
              if (ok)
                ++n->moves_true;
              n->busy[i] = false;
            },
            [n](int, bool) { ++n->placed; }))
      n->busy[i] = false;
  }
  stop_moves = true;
  killer.join();
  EXPECT_EQ(n->kills_queued.load(), kProcs) << "a stale handle refused a kill";
  EXPECT_TRUE(r3a_wait_for([&] {
    if (n->kill_dones.load() < kProcs)
      return false;
    for (int i = 0; i < kProcs; ++i)
      if (n->busy[i].load())
        return false;
    return n->placed.load() >= n->moves_true.load();
  })) << "kill dones "
      << n->kill_dones << "/" << kProcs;
  stop = true;
  ta.join();
  tb.join();
  tc.join();
  EXPECT_EQ(n->kill_dones.load(), kProcs);
  EXPECT_EQ(n->kills_true.load(), kProcs) << "a kill was refused for a live process";
  EXPECT_EQ(n->placed.load(), n->moves_true.load());
  EXPECT_EQ(w.app.exec_router().owner_gate("doc.r3a")->in_flight(), 0u);
  std::size_t live = 0;
  for (se::exec_group *g : groups) {
    live += g->sched().live_processes();
    EXPECT_TRUE(g->sched().check_tables()) << g->opts().name;
  }
  EXPECT_EQ(live, 0u);
  for (const mv_proc &p : procs) {
    EXPECT_EQ(p.end->calls, 1) << "pid " << p.pid;
    EXPECT_EQ(p.end->error, "killed_by_user") << "pid " << p.pid;
    int tables = 0;
    for (se::exec_group *g : groups)
      tables += g->sched().get_process_info(p.pid).has_value() ? 1 : 0;
    EXPECT_EQ(tables, 1) << "pid " << p.pid << " is in " << tables << " tables";
  }
  std::printf("FX24: %d moves done true, %d placed\n", n->moves_true.load(), n->placed.load());
}

// FX25 (R3a's P3, a check): c moved its processes to a, then is torn down while another thread
// keeps posting commands for them through c's handle (each redirected to a by c's moved-to map,
// with no handle lock held). Every post that returned true is done once; once c left the router its
// handle refuses (false, no done). No use after free of c's scheduler (ASan, TSan).
TEST(Moves, FX25_ASourceTornDownWhilePostersRedirectThroughIt) {
  mv_world w;
  std::unique_ptr<se::exec_group> c = w.group("c");
  constexpr int kProcs = 4;
  std::vector<mv_proc> procs;
  for (int i = 0; i < kProcs; ++i)
    procs.push_back(mv_submit(w, *c, kMvLoop));
  mv_pump_until(*c, [&] {
    for (const mv_proc &p : procs)
      if (!p.self())
        return false;
    return true;
  });
  const std::shared_ptr<mv_move_log> log = mv_move(*c, -1, *w.a);
  mv_pump(*c, 0);
  ASSERT_EQ(log->done, std::optional<bool>(true));
  mv_pump(*w.a, 20);
  ASSERT_EQ(log->adopted.size(), static_cast<std::size_t>(kProcs));
  const se::group_ref hc = c->route();
  struct counts {
    std::atomic<int> posted{0}, refused{0}, dones{0};
  };
  auto n = std::make_shared<counts>();
  std::atomic<bool> stop{false}, stop_posts{false};
  std::thread ta([&] {
    while (!stop.load())
      w.a->pump({50, kMvInf});
  });
  std::thread poster([&] {
    for (int round = 0; !stop_posts.load(); ++round) {
      se::control_cmd sp;
      sp.what = se::control_cmd::kind::set_priority;
      sp.value = round % 5;
      sp.done = [n](bool) { ++n->dones; };
      if (hc.post_control(procs[round % kProcs].pid, std::move(sp)))
        ++n->posted;
      else
        ++n->refused;
    }
  });
  EXPECT_TRUE(r3a_wait_for([&] { return n->posted.load() >= 200; }));
  c.reset(); // its teardown, with redirects through its handle in progress
  EXPECT_TRUE(r3a_wait_for([&] { return n->refused.load() >= 200; }));
  stop_posts = true;
  poster.join();
  EXPECT_TRUE(r3a_wait_for([&] { return n->dones.load() >= n->posted.load(); }))
      << "dones " << n->dones << "/" << n->posted;
  // Each kill's done runs on ta, the pumping thread, and is read here: atomics (0: not yet,
  // 1: done(false), 2: done(true)).
  std::atomic<int> killed[kProcs];
  for (std::atomic<int> &k : killed)
    k.store(0);
  for (int i = 0; i < kProcs; ++i) {
    se::control_cmd k;
    k.what = se::control_cmd::kind::kill;
    k.done = [&killed, i](bool r) { killed[i].store(r ? 2 : 1); };
    EXPECT_TRUE(w.app.exec_router().post_control(procs[i].pid, std::move(k)));
  }
  EXPECT_TRUE(r3a_wait_for([&] {
    for (const std::atomic<int> &k : killed)
      if (k.load() == 0)
        return false;
    return true;
  }));
  stop = true;
  ta.join();
  EXPECT_EQ(n->dones.load(), n->posted.load());
  for (int i = 0; i < kProcs; ++i) {
    EXPECT_EQ(killed[i].load(), 2) << "pid " << procs[i].pid; // done(true)
    EXPECT_EQ(procs[i].end->calls, 1) << "pid " << procs[i].pid;
  }
  EXPECT_TRUE(w.a->sched().check_tables());
}

// FX26 (R3a's P4, a check): FX12's moves with the groups attached to the app's pool (its workers
// pump them on wakes; a move's post wakes its target through the pool's notifier, under the
// source's and the target's ingress mutexes): every move's done and placed once, every process ends
// once, nothing in flight at the gate, each process in one table.
TEST(Moves, FX26_MovesBetweenPoolAttachedGroups) {
  mv_world w;
  cvc::pool_options po;
  po.threads = 2;
  po.pump_steps = 200;
  cvc::exec_pool &pool = w.app.exec_pool(po);
  constexpr int kProcs = 8;
  constexpr int kMoves = 200;
  const mv_tweak owned = [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) {
    o.owner = "doc.r3a4";
  };
  std::vector<mv_proc> procs;
  for (int i = 0; i < kProcs; ++i)
    procs.push_back(mv_submit(w, i % 2 == 0 ? *w.a : *w.b, kMvLoop, owned));
  pool.attach(*w.a);
  pool.attach(*w.b);
  struct counts {
    std::atomic<int> move_dones{0}, moves_true{0}, placed_true{0}, placed_false{0};
    std::atomic<int> kill_dones{0};
    std::atomic<bool> busy[kProcs] = {};
  };
  auto n = std::make_shared<counts>();
  std::mt19937 rng(4u);
  int posted = 0;
  const mv_clock::time_point t0 = mv_clock::now();
  while (n->moves_true.load() < kMoves && mv_since(t0) < kMvCeiling) { // a hang guard only
    if (!pool.pump_host(0.0))
      std::this_thread::yield();
    const int i = static_cast<int>(rng() % kProcs);
    const std::optional<se::directory_entry> e = w.dir().find(procs[i].pid);
    if (!e || n->busy[i].exchange(true))
      continue;
    se::exec_group &to = e->group == w.a->route() ? *w.b : *w.a;
    if (r3a_post_move(
            e->group, procs[i].pid, to,
            [n, i](bool ok) {
              ++n->move_dones;
              if (ok)
                ++n->moves_true;
              n->busy[i] = false;
            },
            [n](int, bool ok) { ++(ok ? n->placed_true : n->placed_false); }))
      ++posted;
    else
      n->busy[i] = false;
  }
  EXPECT_GE(n->moves_true.load(), kMoves) << "moves done(true) before the hang guard";
  EXPECT_TRUE(r3a_wait_for([&] {
    pool.pump_host(0.0);
    return n->move_dones.load() >= posted &&
           n->placed_true.load() + n->placed_false.load() >= n->moves_true.load();
  })) << "dones "
      << n->move_dones << "/" << posted;
  int kills = 0;
  for (const mv_proc &p : procs)
    if (w.app.exec_router().post_control(p.pid, r3a_kill([n](bool) { ++n->kill_dones; })))
      ++kills;
  EXPECT_TRUE(r3a_wait_for([&] {
    pool.pump_host(0.0);
    return n->kill_dones.load() >= kills;
  }));
  pool.detach(*w.a);
  pool.detach(*w.b);
  EXPECT_EQ(n->move_dones.load(), posted);
  EXPECT_EQ(n->placed_true.load() + n->placed_false.load(), n->moves_true.load());
  EXPECT_EQ(n->placed_false.load(), 0);
  EXPECT_EQ(kills, kProcs);
  EXPECT_EQ(n->kill_dones.load(), kProcs);
  EXPECT_EQ(w.app.exec_router().owner_gate("doc.r3a4")->in_flight(), 0u);
  EXPECT_EQ(w.a->sched().live_processes() + w.b->sched().live_processes(), 0u);
  EXPECT_TRUE(w.a->sched().check_tables());
  EXPECT_TRUE(w.b->sched().check_tables());
  for (const mv_proc &p : procs) {
    EXPECT_EQ(p.end->calls, 1) << "pid " << p.pid;
    const bool in_a = w.a->sched().get_process_info(p.pid).has_value();
    const bool in_b = w.b->sched().get_process_info(p.pid).has_value();
    EXPECT_NE(in_a, in_b) << "pid " << p.pid << " in a " << in_a << ", in b " << in_b;
  }
  std::printf("FX26: %d moves posted, %d done true\n", posted, n->moves_true.load());
}

// FX27 (R3b's P1, R3b-1): live_processes() (the rules above async_scheduler: "the live processes
// plus the spawn entries posted and not yet applied", placement's load) counts a process in flight
// in no group: the source drops it inside the post (C-5), and the target counts it only when it
// applies the adopt, while a spawn entry counts at its target from its post. Expected: the one live
// process counted once across the two groups at every moment.
TEST(Moves, FX27_AProcessInFlightCountsInOneGroup) {
  mv_world w;
  const mv_proc p = mv_submit(w, *w.a, kMvLoop);
  mv_pump_until(*w.a, [&] { return p.self() != nullptr; });
  ASSERT_EQ(w.a->sched().live_processes() + w.b->sched().live_processes(), 1u);
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b);
  mv_pump(*w.a, 0); // the detach: the adopt is posted, b has not drained
  ASSERT_EQ(log->done, std::optional<bool>(true));
  EXPECT_EQ(w.a->sched().live_processes() + w.b->sched().live_processes(), 1u)
      << "a " << w.a->sched().live_processes() << ", b " << w.b->sched().live_processes()
      << ": the process in flight is counted nowhere";
  // A spawn entry posted to b counts there from its post, before b drains (the contrast).
  const std::size_t b_before = w.b->sched().live_processes();
  auto pp = fx_movable_spawn(w, *w.b, kMvLoop);
  ASSERT_TRUE(w.b->sched().post_process(std::move(pp)));
  EXPECT_EQ(w.b->sched().live_processes(), b_before + 1);
  mv_pump(*w.b, 0); // b adopts and creates
  EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, true}}));
  EXPECT_EQ(w.a->sched().live_processes() + w.b->sched().live_processes(), 2u);
}

// FX28 (R3b's P2, R3b-2): published_rows() ("every published row", S2c's cross-group ps) has no row
// for a process in flight: the source's next publish drops it, and the target's arriving row
// (R3-mid S-3) is read by published_info only. Expected: between the source's publish and the
// target's, the pid is in one group's rows, as exec_router::info finds it (FX08).
TEST(Moves, FX28_PublishedRowsKeepAProcessAcrossItsMove) {
  mv_world w;
  const mv_proc p = mv_submit(
      w, *w.a, kMvLoop,
      [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) { o.owner = "doc.r"; });
  mv_pump_until(*w.a, [&] { return bool(p.self()); });
  const auto rows_have = [&](se::exec_group &g) {
    for (const se::published_process &r : g.sched().published_rows())
      if (r.pid == p.pid)
        return true;
    return false;
  };
  ASSERT_TRUE(rows_have(*w.a));
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b);
  mv_pump(*w.a, 20); // the detach in a's drain; a publishes without it
  ASSERT_EQ(log->done, true);
  ASSERT_TRUE(w.app.exec_router().info(p.pid)) << "info finds it (S-3)";
  ASSERT_TRUE(w.b->sched().published_info(p.pid)) << "b answers its arriving row";
  EXPECT_TRUE(rows_have(*w.b)) << "b's published_info has a row its published_rows lacks";
  EXPECT_EQ(int(rows_have(*w.a)) + int(rows_have(*w.b)), 1)
      << "a live process is in no group's published rows while in flight";
  mv_pump(*w.b, 20); // b adopts and publishes it
  EXPECT_EQ(int(rows_have(*w.a)) + int(rows_have(*w.b)), 1);
}

// --- S3a fix5 (lead): skeptic round 3's checks (skeptic1-notes.md, "Round 3") ---
//
// FX29 checks R3b-1's uncount on every end path of a queued adopt (it fails without
// kill_unadopted's uncount on the routed-out and destructor paths); FX30 and FX31 check F3's
// post_to_directory (a refused command left whole; done once or never under a flipping directory).

namespace {

// A move of `pid` from `from` to `to` whose on_adopt reads `reader` when the adopt is refused.
struct sk3_move {
  std::optional<bool> done;
  std::vector<std::pair<int, bool>> adopted;
  std::size_t live_at_refusal = ~std::size_t{0};
};

std::shared_ptr<sk3_move> sk3_post_move(se::exec_group &from, int pid, se::exec_group &to,
                                        se::async_scheduler *reader) {
  auto log = std::make_shared<sk3_move>();
  se::control_cmd cmd;
  cmd.what = se::control_cmd::kind::move;
  cmd.move = std::make_shared<se::move_order>();
  cmd.move->to = &to;
  cmd.move->to_handle = to.route();
  cmd.move->on_adopt = [log, reader](int p, bool adopted) {
    log->adopted.emplace_back(p, adopted);
    if (!adopted && reader)
      log->live_at_refusal = reader->live_processes();
  };
  cmd.done = [log](bool ok) { log->done = ok; };
  EXPECT_TRUE(from.sched().post_control(pid, std::move(cmd)));
  return log;
}

std::size_t sk3_live(mv_world &w) {
  return w.a->sched().live_processes() + w.b->sched().live_processes();
}

} // namespace

// FX29 (skeptic3's SK10, R3b-1, a check): an adopt counted at its target from the post is uncounted
// once on each way it ends unapplied or killed: at a closing gate (killed in the table), a rebind
// that throws (process_threw, in the table), a routed-out apply (kill_unadopted), the target's
// destructor (kill_unadopted; read in on_adopt, inside the destructor). Each time a + b ends at 0.
TEST(Moves, FX29_AnAdoptIsUncountedOnceOnEachEndPath) {
  const mv_tweak owned = [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) {
    o.owner = "doc.sk10";
  };
  { // a closing gate
    mv_world w;
    const mv_proc p = mv_submit(w, *w.a, kMvLoop, owned);
    mv_pump_until(*w.a, [&] { return p.self() != nullptr; });
    const auto log = sk3_post_move(*w.a, p.pid, *w.b, nullptr);
    w.a->sched().drain_ingress();
    ASSERT_EQ(log->done, std::optional<bool>(true));
    EXPECT_EQ(sk3_live(w), 1u);
    const std::shared_ptr<se::detail::owner_gate> gate = w.app.exec_router().owner_gate("doc.sk10");
    gate->close();
    w.b->sched().drain_ingress();
    gate->reopen();
    EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, false}}));
    EXPECT_EQ(p.end->calls, 1);
    EXPECT_EQ(sk3_live(w), 0u) << "a closing gate's kill";
  }
  { // a rebind that throws: killed in the table by process_threw
    mv_world w;
    const mv_proc p = mv_submit(
        w, *w.a, kMvLoop, [](se::execute_options &o, const se::environment_ptr &, mv_ctx &) {
          o.rebind = [](se::exec_group &) { throw std::runtime_error("rebind failed"); };
        });
    mv_pump(*w.a, 20);
    const auto log = sk3_post_move(*w.a, p.pid, *w.b, nullptr);
    w.a->sched().drain_ingress();
    ASSERT_EQ(log->done, std::optional<bool>(true));
    EXPECT_EQ(sk3_live(w), 1u);
    EXPECT_THROW(w.b->sched().drain_ingress(), std::runtime_error); // the throw rule
    EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, false}}));
    EXPECT_EQ(p.end->calls, 1);
    EXPECT_EQ(sk3_live(w), 0u) << "process_threw's kill";
  }
  { // a routed-out apply: kill_unadopted
    mv_world w;
    const mv_proc p = mv_submit(w, *w.a, kMvLoop, owned);
    mv_pump_until(*w.a, [&] { return p.self() != nullptr; });
    const auto log = sk3_post_move(*w.a, p.pid, *w.b, &w.b->sched());
    w.a->sched().drain_ingress();
    ASSERT_EQ(log->done, std::optional<bool>(true));
    w.b->sched().leave_router(); // step 2d keeps the adopt; the next drain refuses it
    w.b->sched().drain_ingress();
    EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, false}}));
    EXPECT_EQ(log->live_at_refusal, 0u);
    EXPECT_EQ(p.end->calls, 1);
    EXPECT_EQ(sk3_live(w), 0u) << "a routed-out apply";
    EXPECT_FALSE(w.dir().find(p.pid));
  }
  { // the target destroyed with the adopt queued: kill_unadopted in its destructor
    mv_world w;
    const mv_proc p = mv_submit(w, *w.a, kMvLoop, owned);
    mv_pump_until(*w.a, [&] { return p.self() != nullptr; });
    const auto log = sk3_post_move(*w.a, p.pid, *w.b, &w.b->sched());
    w.a->sched().drain_ingress();
    ASSERT_EQ(log->done, std::optional<bool>(true));
    EXPECT_EQ(sk3_live(w), 1u);
    w.b.reset();
    EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, false}}));
    EXPECT_EQ(log->live_at_refusal, 0u) << "b's count as its destructor refused the adopt";
    EXPECT_EQ(p.end->calls, 1);
    EXPECT_EQ(w.a->sched().live_processes(), 0u);
  }
}

// FX30 (skeptic3's SK11, R3a F3, a check): post_control_ref refused by a closed handle leaves the
// command whole (its done not called, not consumed), so it can go where the directory names now,
// and is done once there; a pid in no directory is refused with its done never called.
TEST(Moves, FX30_ARefusedCommandIsLeftWholeAndDoneOnceWhereItGoes) {
  mv_world w;
  const mv_proc p = mv_submit(w, *w.a, kMvLoop);
  mv_pump_until(*w.a, [&] { return p.self() != nullptr; });
  const std::shared_ptr<mv_move_log> log = mv_move(*w.a, p.pid, *w.b);
  w.a->sched().drain_ingress(); // the directory names b, the adopt queued there
  ASSERT_EQ(log->done, std::optional<bool>(true));
  const se::group_ref ha = w.a->route();
  ha.close(); // a leaves the router: its moved-to map is out of reach
  int calls = 0;
  std::optional<bool> got;
  se::control_cmd k;
  k.what = se::control_cmd::kind::kill;
  k.done = [&](bool r) {
    ++calls;
    got = r;
  };
  bool taken = true;
  EXPECT_FALSE(ha.post_control_ref(p.pid, k, &taken));
  EXPECT_FALSE(taken);
  EXPECT_TRUE(bool(k.done)) << "the refused command was consumed";
  EXPECT_EQ(calls, 0);
  EXPECT_TRUE(w.app.exec_router().post_control(p.pid, std::move(k)));
  w.b->sched().drain_ingress(); // the adopt, then the kill
  EXPECT_EQ(log->adopted, (mv_adopts{{p.pid, true}}));
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(got, std::optional<bool>(true));
  int calls2 = 0;
  se::control_cmd k2;
  k2.what = se::control_cmd::kind::kill;
  k2.done = [&](bool) { ++calls2; };
  EXPECT_FALSE(w.app.exec_router().post_control(987654, std::move(k2)));
  EXPECT_EQ(calls2, 0);
}

// FX31 (skeptic3's SK12, R3a F3, a concurrent check): the directory entry of a process in b flips
// between b and a group whose handle is closed (as when a source moves a pid on and then leaves the
// router) while the host posts commands through the router. Each post either is taken (true: done
// once, applied at b) or refused (false: done never); post_to_directory's re-reads take the flips
// both ways.
TEST(Moves, FX31_PostsThroughAFlippingDirectoryAreDoneOnceOrNever) {
  mv_world w;
  std::unique_ptr<se::exec_group> x = w.group("x");
  const se::group_ref hx = x->route();
  hx.close();
  const mv_proc p = mv_submit(w, *w.b, kMvLoop);
  mv_pump_until(*w.b, [&] { return p.self() != nullptr; });
  se::exec_directory &dir = w.dir();
  const se::group_ref hb = w.b->route();
  std::atomic<bool> stop{false};
  std::thread flipper([&] {
    for (int n = 0; !stop.load(); ++n)
      dir.move(p.pid, n % 2 ? hb : hx);
    dir.move(p.pid, hb);
  });
  constexpr int kPosts = 4000;
  auto dones = std::make_shared<std::atomic<int>>(0);
  auto dones_true = std::make_shared<std::atomic<int>>(0);
  int taken = 0;
  for (int i = 0; i < kPosts; ++i) {
    se::control_cmd c;
    c.what = se::control_cmd::kind::set_priority;
    c.value = i % 7;
    c.done = [dones, dones_true](bool ok) {
      ++*dones;
      if (ok)
        ++*dones_true;
    };
    if (w.app.exec_router().post_control(p.pid, std::move(c)))
      ++taken;
    if (i % 64 == 0)
      w.b->sched().drain_ingress();
  }
  stop = true;
  flipper.join();
  w.b->sched().drain_ingress();
  EXPECT_GT(taken, 0);
  EXPECT_EQ(dones->load(), taken) << "a done for a refused post, or none for a taken one";
  EXPECT_EQ(dones_true->load(), taken);
  EXPECT_FALSE(w.b->sched().has_pending_control());
  std::printf("FX31: %d of %d posts taken\n", taken, kPosts);
}

// --- S3b: isolated spawns (S3.md 4) ---
//
// K's cases (S3b.7: IS-8, MV-1), written against S3b.0's declarations (spawn_set.h,
// group_scheduler_ref.h, intrinsics.h's Stage 3 parts, async_host.h's per-call
// register_async_fn) before S3b.1-S3b.3. A parent in an exec_group whose channel prefix is its
// chroot spawns with spawn-isolated; its owner's spawn set (listed) places the child in one of the
// set's groups, which the case pumps itself; S3a's move control moves it.

#include <cvc/core/spawn_set.h>
#include <mutex>

namespace {

constexpr double kK3Ceiling = 60.0; // a hang guard only (rule 7)

// An app whose pool is built first with `threads` workers and a shared lock manager; an async call
// charged no CPU time.
struct k3_app {
  cvc::app app;
  explicit k3_app(unsigned threads) {
    app.root()("state_exec.defaults.limits.async_steps_per_cpu_ms").value(std::string("0"));
    app.root()("state_exec.locks.threading").value(std::string("shared"));
    cvc::pool_options po;
    po.threads = threads;
    app.exec_pool(po);
  }
};

// `s` as a DSL string literal.
std::string k3_lit(const std::string &s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '\\' || c == '"')
      out += '\\';
    out += c;
  }
  return out + "\"";
}

// A parent's group: named and owned `name`, chrooted at `name`, the home of the keys under it; its
// environment has the intrinsics (spawn_context given) and (note-child pid).
class k3_parent {
  std::mutex m_;
  std::vector<int> children_;

public:
  se::intrinsics_context ictx;
  se::environment_ptr env = se::builtins::make_default_environment();
  std::unique_ptr<se::exec_group> group;

  k3_parent(cvc::app &app, const std::string &name,
            std::function<se::spawn_setup(const se::intrinsics_context &)> spawn_context) {
    se::exec_group::options o;
    o.name = name;
    o.owner = name;
    o.app = &app;
    o.watch_root = &app.root();
    o.channel_prefixes = {name};
    group = std::make_unique<se::exec_group>(std::move(o));
    ictx.sched = &group->sched();
    ictx.proc = se::make_process();
    ictx.proc->pid = 0;
    se::apply_chroot(ictx, app.root(), name);
    ictx.host = &group->host();
    ictx.spawn_context = std::move(spawn_context);
    se::register_intrinsics(env, &ictx);
    se::builtins::register_fn(env, "note-child", [this](std::span<const value_t> a) -> value_t {
      if (a.size() != 1)
        return se::nil_value();
      if (const auto *pid = std::get_if<int64_t>(&a[0].v)) {
        std::lock_guard<std::mutex> lock(m_);
        children_.push_back(static_cast<int>(*pid));
      }
      return a[0];
    });
  }
  k3_parent(const k3_parent &) = delete;
  k3_parent &operator=(const k3_parent &) = delete;
  ~k3_parent() { env.reset(); }

  se::async_scheduler &sched() { return group->sched(); }
  int submit(const std::string &script) {
    se::execute_options o;
    o.env = se::environment::extend(env);
    o.max_time = kMvProcessCeiling;
    return group->execute(script, o);
  }
  std::vector<int> children() {
    std::lock_guard<std::mutex> lock(m_);
    return children_;
  }
};

std::unique_ptr<cvc::spawn_set> k3_make_set(cvc::app &app, const std::string &owner,
                                            cvc::spawn_set::options opts) {
  try {
    return std::make_unique<cvc::spawn_set>(app, owner, std::move(opts));
  } catch (const std::exception &e) {
    ADD_FAILURE() << "spawn_set(\"" << owner << "\") threw: " << e.what();
    return nullptr;
  }
}

// The group of `gs` the app's directory has `pid` in, or null.
se::exec_group *k3_holder(cvc::app &app, const std::vector<se::exec_group *> &gs, int pid) {
  const std::optional<se::directory_entry> e = app.exec_router().directory().find(pid);
  if (e)
    for (se::exec_group *g : gs)
      if (e->group == g->route())
        return g;
  return nullptr;
}

// Run `step()` until `done()` holds or the hang guard passes. Whether done() held.
bool k3_until(const std::function<void()> &step, const std::function<bool()> &done) {
  const mv_clock::time_point t0 = mv_clock::now();
  while (!done()) {
    if (mv_since(t0) > kK3Ceiling)
      return false;
    step();
  }
  return true;
}

// (grab) for a hooked child: the process that calls it, weakly.
struct k3_grabbed {
  std::mutex m;
  std::weak_ptr<se::process> self;
  std::shared_ptr<se::process> get() {
    std::lock_guard<std::mutex> lock(m);
    return self.lock();
  }
};

// IS-8's records: where each (where label) ran (the calling pid, its thread, the group whose pump
// ran it, the scheduler its context's sched resolves to), and each kernel's call's owner.
struct k3_trace {
  struct call {
    std::string label;
    int pid = -1;
    std::thread::id thread;
    se::exec_group *group = nullptr;
    const se::scheduler_base *resolved = nullptr;
  };
  std::mutex m;
  std::vector<call> calls;
  std::vector<const se::async_scheduler *> kernel_owners;
  std::atomic<bool> ready{false}, moved{false};

  std::vector<call> get() {
    std::lock_guard<std::mutex> lock(m);
    return calls;
  }
  std::vector<const se::async_scheduler *> owners() {
    std::lock_guard<std::mutex> lock(m);
    return kernel_owners;
  }
};

// A thread that pumps one group by hand until it is stopped, joined on every path.
class k3_pumper {
public:
  explicit k3_pumper(se::exec_group &g)
      : t_([this, &g] {
          while (!stop_.load()) {
            if (g.pump({200, kMvInf}).steps == 0)
              std::this_thread::yield();
          }
        }) {}
  ~k3_pumper() { join(); }
  k3_pumper(const k3_pumper &) = delete;
  k3_pumper &operator=(const k3_pumper &) = delete;
  std::thread::id id() const { return id_; }
  void join() {
    stop_.store(true);
    if (t_.joinable())
      t_.join();
  }

private:
  std::atomic<bool> stop_{false};
  std::thread t_;
  std::thread::id id_ = t_.get_id();
};

} // namespace

// MV-1 (S3-Q5): make_spawn_context's setup is movable only over its own default base (frozen) with
// no after_register, or with the host's promise (spawn_flags{movable}); a host's base or a hook
// without it is not. Placed by a set: a child of a context with a hook is not movable (its
// process::rebind is null, can_move says not_movable, a move is refused and leaves it where it
// was); one with none is (can_move says none, and the move control moves it).
TEST(Moves, MV01_MovableOnlyWithoutAHook) {
  {
    SCOPED_TRACE("the spawn setups");
    se::async_scheduler sched;
    se::intrinsics_context parent;
    parent.sched = &sched;
    parent.proc = se::make_process();
    const auto hook = [](const se::environment_ptr &, se::intrinsics_context &) {};
    const se::spawn_setup own = se::make_spawn_context()(parent);
    EXPECT_TRUE(own.movable) << "its own default base and no after_register";
    ASSERT_TRUE(own.env && own.env->outer);
    EXPECT_TRUE(own.env->outer->frozen) << "its own default base is not frozen (S3-Q4)";
    EXPECT_FALSE(se::make_spawn_context(nullptr, hook)(parent).movable) << "an after_register";
    EXPECT_FALSE(se::make_spawn_context(se::builtins::make_default_environment())(parent).movable)
        << "a host's base";
    EXPECT_TRUE(se::make_spawn_context(nullptr, hook, se::spawn_flags{true})(parent).movable)
        << "the host's promise";
    EXPECT_FALSE(se::make_spawn_context(nullptr, hook, se::spawn_flags{})(parent).movable);
  }
  for (const bool hooked : {false, true}) {
    SCOPED_TRACE(hooked ? "a child with an after_register" : "a child with none");
    k3_app w(2);
    auto grabbed = std::make_shared<k3_grabbed>();
    const auto grab_hook = [grabbed](const se::environment_ptr &env, se::intrinsics_context &c) {
      se::intrinsics_context *ctx = &c;
      se::builtins::register_fn(env, "grab", [grabbed, ctx](se::call_args) -> value_t {
        std::lock_guard<std::mutex> lock(grabbed->m);
        grabbed->self = ctx->sched->current_process();
        return se::nil_value();
      });
    };
    k3_parent p(w.app, "mv01p",
                hooked ? se::make_spawn_context(nullptr, grab_hook) : se::make_spawn_context());
    std::unique_ptr<cvc::spawn_set> set =
        k3_make_set(w.app, "mv01p", {.groups = 2, .how = cvc::spawn_set::drive::listed});
    ASSERT_TRUE(set);
    const std::vector<se::exec_group *> gs = set->groups();
    ASSERT_EQ(gs.size(), 2u);
    const std::string child = hooked ? "(begin (grab) (while #t nil))" : "(while #t nil)";
    p.submit("(begin (note-child (spawn-isolated " + k3_lit(child) + " \"mv01c\")) \"placed\")");
    ASSERT_TRUE(k3_until([&] { mv_pump(*p.group); }, [&] { return p.children().size() == 1; }));
    const int pid = p.children()[0];
    se::exec_group *const src = k3_holder(w.app, gs, pid);
    ASSERT_TRUE(src) << "the child is in none of the set's groups";
    se::exec_group *const dst = src == gs[0] ? gs[1] : gs[0];
    ASSERT_TRUE(k3_until([&] { mv_pump(*src, 20); },
                         [&] {
                           const std::optional<se::process_info> i =
                               src->sched().get_process_info(pid);
                           return i && i->step_count >= 10 && (!hooked || grabbed->get());
                         }));
    se::move_refusal why;
    {
      se::async_scheduler::pump_owner_scope token(src->sched());
      why = src->sched().can_move(pid);
    }
    EXPECT_EQ(why, hooked ? se::move_refusal::not_movable : se::move_refusal::none)
        << se::to_string(why);
    if (hooked) {
      const std::shared_ptr<se::process> self = grabbed->get();
      ASSERT_TRUE(self);
      EXPECT_FALSE(self->rebind) << "a child with an after_register has a rebind";
    }
    const std::shared_ptr<mv_move_log> log = mv_move(*src, pid, *dst);
    mv_pump(*src, 0);
    mv_pump(*dst, 0);
    ASSERT_TRUE(log->done.has_value());
    EXPECT_EQ(*log->done, !hooked);
    EXPECT_EQ(log->adopted, hooked ? mv_adopts{} : (mv_adopts{{pid, true}}));
    EXPECT_EQ(dst->sched().get_process_info(pid).has_value(), !hooked);
    EXPECT_EQ(src->sched().get_process_info(pid).has_value(), hooked);
  }
}

// IS-8 (td 8.5; B31, L4's forwarded locks and priorities): a movable child (spawn_flags{movable};
// its after_register binds an async function through the per-call register_async_fn and natives
// that read its context per call), each of the set's two groups pumped by a thread of its own, is
// moved by S3a's move control while it loops. After the move, its intrinsic calls ((where),
// self-pid, inspect), an async call (the per-call host form: the kernel's call is owned by the
// target), the await of a future made after the move (check_future_owner through resolved()),
// with-lock (the target's lock home holds it), set-priority and get-priority are served by the
// target group only: on its pumping thread, in its pump, the context resolving to its scheduler.
TEST(Moves, IS08_MovedCallsAreServedByTheTarget) {
  if (!se::threads_compiled_in)
    GTEST_SKIP() << "no threads in this build";
  k3_app w(2);
  auto trace = std::make_shared<k3_trace>();
  const auto hook = [trace](const se::environment_ptr &env, se::intrinsics_context &c) {
    se::intrinsics_context *ctx = &c;
    se::builtins::register_fn(env, "where", [trace, ctx](se::call_args a) -> value_t {
      k3_trace::call k;
      if (a.size() == 1)
        if (const auto *s = std::get_if<std::string>(&a.span()[0].v))
          k.label = *s;
      k.pid = ctx->sched->current_pid();
      k.thread = std::this_thread::get_id();
      k.group = se::exec_group::current(a.context());
      k.resolved = &ctx->sched->resolved();
      std::lock_guard<std::mutex> lock(trace->m);
      trace->calls.push_back(std::move(k));
      return se::nil_value();
    });
    se::builtins::register_fn(env, "ready-to-move", [trace](se::call_args) -> value_t {
      trace->ready.store(true);
      return se::nil_value();
    });
    se::builtins::register_fn(
        env, "moved?", [trace](se::call_args) -> value_t { return value_t(trace->moved.load()); });
    se::register_async_fn(env, ctx, "twice",
                          [trace](std::span<const value_t> a) -> se::async_kernel {
                            const int64_t x = a.empty() ? 0 : std::get<int64_t>(a[0].v);
                            return [trace, x](se::async_call &call) -> value_t {
                              std::lock_guard<std::mutex> lock(trace->m);
                              trace->kernel_owners.push_back(call.owner());
                              return value_t(2 * x);
                            };
                          });
  };
  k3_parent p(w.app, "is08p", se::make_spawn_context(nullptr, hook, se::spawn_flags{true}));
  std::unique_ptr<cvc::spawn_set> set =
      k3_make_set(w.app, "is08p", {.groups = 2, .how = cvc::spawn_set::drive::listed});
  ASSERT_TRUE(set);
  const std::vector<se::exec_group *> gs = set->groups();
  ASSERT_EQ(gs.size(), 2u);
  const std::string child = R"((begin
      (where "start")
      (ready-to-move)
      (while (not (moved?)) nil)
      (where "after")
      (set f (twice-async 21))
      (where "future")
      (set v (await f))
      (set u (twice 5))
      (set lk (with-lock "is8.k" (begin (where "lock")
          (= (nth (get-attr (nth (get-attr (lock-query "is8.k") "held") 0) "pids") 0) (self-pid)))))
      (set sp (set-priority 5))
      (set gp (get-priority))
      (set st (get-attr (inspect (self-pid)) "status"))
      (where "end")
      (msg-send "is8.out" (str-concat "v=" (str v) " u=" (str u) " sp=" (if sp "yes" "no")
                                      " base=" (str (get-attr gp "base"))
                                      " lock=" (if lk "mine" "other") " status=" st))
      "child done"))";
  const int rp = p.submit("(begin (note-child (spawn-isolated " + k3_lit(child) +
                          " \"is08c\")) (get-attr (msg-recv \"is8.out\") \"payload\"))");
  std::vector<int> kids;
  int src_k = -1;
  {
    k3_pumper t0(*gs[0]), t1(*gs[1]);
    const std::thread::id ids[2] = {t0.id(), t1.id()};
    const auto pump_parent = [&] { mv_pump(*p.group, 50); };
    ASSERT_TRUE(k3_until(pump_parent, [&] { return trace->ready.load(); }))
        << "the child never reached its loop";
    kids = p.children();
    ASSERT_EQ(kids.size(), 1u);
    const int pid = kids[0];
    se::exec_group *const src = k3_holder(w.app, gs, pid);
    ASSERT_TRUE(src);
    src_k = src == gs[0] ? 0 : 1;
    se::exec_group *const dst = gs[1 - src_k];

    struct move_state {
      std::atomic<int> done{-1}; // -1: not yet; 0: refused; 1: posted
      std::atomic<int> adopted{-1};
    };
    auto ms = std::make_shared<move_state>();
    se::control_cmd mv;
    mv.what = se::control_cmd::kind::move;
    mv.move = std::make_shared<se::move_order>();
    mv.move->to = dst;
    mv.move->to_handle = dst->route();
    mv.move->on_adopt = [ms](int, bool ok) { ms->adopted.store(ok ? 1 : 0); };
    mv.done = [ms](bool ok) { ms->done.store(ok ? 1 : 0); };
    ASSERT_TRUE(src->sched().post_control(pid, std::move(mv)));
    ASSERT_TRUE(k3_until(pump_parent, [&] {
      return ms->done.load() == 0 || (ms->done.load() == 1 && ms->adopted.load() >= 0);
    }));
    ASSERT_EQ(ms->done.load(), 1) << "the move was refused";
    ASSERT_EQ(ms->adopted.load(), 1) << "the target killed the moved child";
    trace->moved.store(true);
    ASSERT_TRUE(k3_until(pump_parent, [&] { return mv_finished(*p.group, rp); }))
        << "the parent never ended";
    t0.join();
    t1.join();

    EXPECT_EQ(mv_result(*p.group, rp), "\"v=42 u=10 sp=yes base=5 lock=mine status=running\"");
    const std::vector<k3_trace::call> calls = trace->get();
    ASSERT_EQ(calls.size(), 5u);
    EXPECT_EQ(calls[0].label, "start");
    for (const k3_trace::call &c : calls) {
      const bool before = c.label == "start";
      se::exec_group *const want = before ? src : dst;
      SCOPED_TRACE(c.label);
      EXPECT_EQ(c.pid, pid);
      EXPECT_EQ(c.group, want) << "pumped by the wrong group";
      EXPECT_EQ(c.resolved, &want->sched()) << "its context resolved to the wrong scheduler";
      EXPECT_EQ(c.thread, ids[before ? src_k : 1 - src_k]) << "on the wrong group's thread";
    }
    const std::vector<const se::async_scheduler *> owners = trace->owners();
    EXPECT_EQ(owners.size(), 2u);
    for (const se::async_scheduler *o : owners)
      EXPECT_EQ(o, &dst->sched()) << "a call after the move was not the target's";
    EXPECT_EQ(dst->sched().move_counters().adopted, 1u);
    EXPECT_FALSE(src->sched().get_process_info(pid));
    if (const std::optional<se::process_info> i = dst->sched().get_process_info(pid))
      EXPECT_EQ(mv_result(*dst, pid), "\"child done\"");
    else if (const std::optional<se::published_process> row = set->ended(pid))
      EXPECT_EQ(row->status, se::process_status::terminated);
    else
      ADD_FAILURE() << "the child is in neither its group nor the set's ring";
  }
}

// --- S3c: moves (S3.md 4) ---
//
// K's cases (S3c.4: IS-6, IS-7, MV-2), written against S3c.0's declarations (exec_pool.h's move,
// post_move and force_process_move; pool_stats::forced_moves) before S3c.1. A host's spawn set
// places movable children in its groups (make_spawn_context's default, no hook, unless a case says
// otherwise), spawned from the host (spawn_set::spawn); the pool moves them: pool.move, or forced
// moves (pool_options::force_process_move: every 10 pumps of a spawn group, a move of each movable
// ready process to the group's next peer; the cases turn force_move's group half on with it, so a
// moved process is also pumped on another thread each pump). A process moved keeps its pid: the
// app's directory says where it is. IS-9 is WK-3 (S3.md 4: "as WK-3"). Oracles are steps-only
// (pump budgets on steps, pump_seconds infinite), async calls charged no CPU time; nothing asserts
// time.

#include <condition_variable>
#include <cstdlib>

namespace {

constexpr double kS3cCeiling = 60.0; // a hang guard only (rule 7)
constexpr mv_clock::time_point kS3cNoDeadline = mv_clock::time_point::max();

// An environment variable set (or unset: nullopt) while it lives, and restored after.
class s3c_env_var {
public:
  s3c_env_var(const char *name, const std::optional<std::string> &value) : name_(name) {
    if (const char *old = std::getenv(name))
      old_ = old;
    set(value ? value->c_str() : nullptr);
  }
  ~s3c_env_var() { set(old_ ? old_->c_str() : nullptr); }
  s3c_env_var(const s3c_env_var &) = delete;
  s3c_env_var &operator=(const s3c_env_var &) = delete;

private:
  void set(const char *value) {
#ifdef _WIN32
    _putenv_s(name_.c_str(), value ? value : "");
#else
    if (value)
      setenv(name_.c_str(), value, 1);
    else
      unsetenv(name_.c_str());
#endif
  }
  std::string name_;
  std::optional<std::string> old_;
};

cvc::pool_options s3c_pool(unsigned threads, bool deterministic, bool force) {
  cvc::pool_options po;
  po.threads = threads;
  po.deterministic = deterministic;
  po.pump_steps = 64;
  po.pump_seconds = kMvInf;
  po.force_process_move = force; // the trigger's process moves
  po.force_move = force;         // and each pump on another thread than the group's last
  return po;
}

// An app whose pool is built first with `po`, with CVC_EXEC_FORCE_PROCESS_MOVE and
// CVC_EXEC_FORCE_MOVE unset while it is built (the pool reads them then), so only `po` turns
// forced moves on: an oracle's run is unmoved under the forced-move legs too. Async calls are
// charged no CPU time; the lock manager is shared.
struct s3c_app {
  cvc::app app;
  cvc::exec_pool &pool;

  explicit s3c_app(const cvc::pool_options &po) : pool(build(app, po)) {}
  static cvc::exec_pool &build(cvc::app &a, const cvc::pool_options &po) {
    a.root()("state_exec.defaults.limits.async_steps_per_cpu_ms").value(std::string("0"));
    a.root()("state_exec.locks.threading").value(std::string("shared"));
    const s3c_env_var off("CVC_EXEC_FORCE_PROCESS_MOVE", std::nullopt);
    const s3c_env_var groups_off("CVC_EXEC_FORCE_MOVE", std::nullopt);
    return a.exec_pool(po);
  }
};

// A document's group: named and owned `name`, the home of the keys under `name` (its channel
// prefix); its processes unchrooted, so a key is one string for them, for the host's posts and for
// a child the host spawned; its home queue never drops a message.
class s3c_doc {
public:
  se::intrinsics_context ictx;
  se::environment_ptr env = se::builtins::make_default_environment();
  std::unique_ptr<se::exec_group> group;

  s3c_doc(cvc::app &app, const std::string &name) {
    se::exec_group::options o;
    o.name = name;
    o.owner = name;
    o.app = &app;
    o.watch_root = &app.root();
    o.channel_prefixes = {name};
    group = std::make_unique<se::exec_group>(std::move(o));
    group->sched().max_pending_messages = 0;
    ictx.sched = &group->sched();
    ictx.proc = se::make_process();
    ictx.proc->pid = 0;
    se::apply_chroot(ictx, app.root(), "");
    ictx.host = &group->host();
    se::register_intrinsics(env, &ictx);
  }
  s3c_doc(const s3c_doc &) = delete;
  s3c_doc &operator=(const s3c_doc &) = delete;
  ~s3c_doc() { env.reset(); }

  // Before the group is attached, or from a thread that neither pumps nor holds it.
  int submit(const std::string &script) {
    se::execute_options o;
    o.env = se::environment::extend(env);
    o.max_time = kMvProcessCeiling;
    return group->execute(script, o);
  }
};

// The index in `gs` of the group the app's directory has `pid` in; -1 for none of them.
int s3c_where(cvc::app &app, const std::vector<se::exec_group *> &gs, int pid) {
  const std::optional<se::directory_entry> e = app.exec_router().directory().find(pid);
  if (e)
    for (std::size_t k = 0; k < gs.size(); ++k)
      if (e->group == gs[k]->route())
        return static_cast<int>(k);
  return -1;
}

// The groups' move_counters(), summed.
se::async_scheduler::move_stats s3c_moves(const std::vector<se::exec_group *> &gs) {
  se::async_scheduler::move_stats s;
  for (se::exec_group *g : gs) {
    const se::async_scheduler::move_stats m = g->sched().move_counters();
    s.moves += m.moves;
    s.moves_refused += m.moves_refused;
    s.adopted += m.adopted;
    s.adopt_killed += m.adopt_killed;
    s.spawned += m.spawned;
    s.spawn_refused += m.spawn_refused;
    s.forwarded += m.forwarded;
  }
  return s;
}

// What `pid` came to in `g`: its result (a string bare), or "<status exit-error>".
std::string s3c_outcome(se::exec_group &g, int pid) {
  if (const std::optional<value_t> r = g.sched().get_result(pid))
    return std::holds_alternative<std::string>(r->v) ? std::get<std::string>(r->v)
                                                     : se::to_string(*r);
  const std::optional<se::process_info> i = g.sched().get_process_info(pid);
  return std::string("<") + (i ? se::to_string(i->status) : "gone") + " " +
         g.sched().get_exit_error(pid).value_or("") + ">";
}

// Split "a;b;c;" at ';'.
std::vector<std::string> s3c_split(const std::string &s) {
  std::vector<std::string> out;
  std::string cur;
  for (const char c : s) {
    if (c == ';') {
      out.push_back(cur);
      cur.clear();
    } else {
      cur += c;
    }
  }
  if (!cur.empty())
    out.push_back(cur);
  return out;
}

// A thread that aborts the binary (with `what` on stderr) unless disarmed within `ceiling` seconds:
// a hang guard for a call that must return (rule 7: never a time assertion). None in a build
// without threads. Disarmed and joined on every path.
class s3c_watchdog {
public:
  s3c_watchdog(std::string what, double ceiling) {
    if (!se::threads_compiled_in)
      return;
    t_ = std::thread([this, what = std::move(what), ceiling] {
      std::unique_lock<std::mutex> lock(m_);
      if (!cv_.wait_for(lock, std::chrono::duration<double>(ceiling), [this] { return done_; })) {
        std::fprintf(stderr, "%s: hung past the %.0f s hang guard\n", what.c_str(), ceiling);
        std::abort();
      }
    });
  }
  ~s3c_watchdog() { disarm(); }
  s3c_watchdog(const s3c_watchdog &) = delete;
  s3c_watchdog &operator=(const s3c_watchdog &) = delete;
  void disarm() {
    {
      std::lock_guard<std::mutex> lock(m_);
      done_ = true;
    }
    cv_.notify_all();
    if (t_.joinable())
      t_.join();
  }

private:
  std::mutex m_;
  std::condition_variable cv_;
  bool done_ = false;
  std::thread t_;
};

// --- IS-6: forced moves leave every result as it was ---

constexpr int kIs6Children = 8;
constexpr std::uint64_t kIs6Pump = 60;         // a pump's steps: a child lives across many pumps
constexpr int kIs6HostFrames[] = {1, 40, 250}; // the host posts each child a message after these
constexpr int kIs6SenderRounds = 4;            // the document's sender posts each child this many
constexpr std::uint64_t kIs6Signals[] = {20, 200, 500}; // SIGUSR1 once a child's steps pass each

// IS-6's child: it computes (its signals handled meanwhile: the host posts them during this part),
// then takes its seven messages (three from the host, four from the document's sender) on its own
// key, homed at the document; its result is its sum, its handler's count and the messages in the
// order it took them.
std::string is6_child() {
  return "(begin (set box (dict \"hits\" 0)) (set key (str-concat \"is06.c\" (str (nth args 0)))) "
         "(set acc 0) (set i 0) (while (< i 400) (begin (set acc (+ acc (% (* i i) 97))) "
         "(set i (+ i 1)))) (set got \"\") (for k (range " +
         std::to_string(std::size(kIs6HostFrames) + kIs6SenderRounds) +
         ") (set got (str-concat got (get-attr (msg-recv key) \"payload\") \";\"))) "
         "(str-concat (str acc) \" \" (str (get-attr box \"hits\")) \" \" got))";
}
const char *const kIs6Handler = "(set-attr box \"hits\" (+ (get-attr box \"hits\") 1))";

// The document's sender: kIs6SenderRounds rounds of one message to each child, work between them,
// so its posts span many frames.
std::string is6_sender() {
  return "(begin (for r (range " + std::to_string(kIs6SenderRounds) + ") (begin (for k (range " +
         std::to_string(kIs6Children) +
         ") (msg-send (str-concat \"is06.c\" (str k)) (str-concat \"s:\" (str r)))) "
         "(for j (range 60) nil))) \"sent\")";
}

struct is6_run {
  bool ended = false;
  std::vector<int> pids;            // the children, in spawn order
  std::vector<std::string> results; // each child's outcome
  std::vector<std::uint64_t> steps;
  std::vector<std::string> budgets; // its limits, message counts and priorities, as it ended
  std::vector<int> moves;           // how often the directory's answer for it changed
  std::vector<std::string> trace;   // "frame pid group" at each change, in order
  std::string sender;               // the sender's pid, outcome and steps
  std::uint64_t forced = 0;         // pool_stats::forced_moves
  se::async_scheduler::move_stats counts;
};

// IS-6's run: a document "is06" (the keys' home, its sender) and a listed set of 4 groups with 8
// children spawned from the host (each with a SIGUSR1 handler and limits), pumped by one pump_all a
// frame (kIs6Pump steps each) until everything ended. After each frame the host posts its messages
// (at kIs6HostFrames) and signals (each child, as its steps pass kIs6Signals), and samples where
// the directory has each child. The document's pumps are the same in every run (it is no spawn
// group), so every child's messages reach its key's home in one order whatever moves.
is6_run run_is6(unsigned threads, bool deterministic, bool force) {
  is6_run out;
  s3c_app w(s3c_pool(threads, deterministic, force));
  s3c_doc doc(w.app, "is06");
  std::unique_ptr<cvc::spawn_set> set =
      k3_make_set(w.app, "is06c", {.groups = 4, .how = cvc::spawn_set::drive::listed});
  if (!set)
    return out;
  const std::vector<se::exec_group *> gs = set->groups();
  EXPECT_EQ(gs.size(), 4u);
  const int sender = doc.submit(is6_sender());
  const std::string child = is6_child();
  for (int k = 0; k < kIs6Children; ++k) {
    se::execute_options o;
    o.name = "c" + std::to_string(k);
    o.priority = k % 3;
    o.max_steps = 1000000;
    o.max_time = kMvProcessCeiling;
    o.max_messages = 500;
    o.max_message_bytes = 1 << 20;
    o.signal_handlers["SIGUSR1"] = se::parse(kIs6Handler);
    try {
      out.pids.push_back(set->spawn(child, o, se::make_list({value_t(int64_t(k))})));
    } catch (const std::exception &e) {
      ADD_FAILURE() << "spawn " << k << " threw: " << e.what();
      return out;
    }
  }
  std::vector<se::exec_group *> all{doc.group.get()};
  all.insert(all.end(), gs.begin(), gs.end());
  std::vector<int> where(kIs6Children, -1);
  std::vector<std::size_t> signalled(kIs6Children, 0);
  out.moves.assign(kIs6Children, 0);
  const mv_clock::time_point t0 = mv_clock::now();
  for (int frame = 1; mv_since(t0) < kS3cCeiling; ++frame) {
    w.pool.pump_all(all, {kIs6Pump, kMvInf}, kS3cNoDeadline);
    for (std::size_t j = 0; j < std::size(kIs6HostFrames); ++j)
      if (frame == kIs6HostFrames[j])
        for (int k = 0; k < kIs6Children; ++k)
          EXPECT_TRUE(w.pool.post_message("is06.c" + std::to_string(k),
                                          mv_envelope("h:" + std::to_string(j))));
    bool all_ended = true;
    for (int k = 0; k < kIs6Children; ++k) {
      const int pid = out.pids[k];
      const int at = s3c_where(w.app, gs, pid);
      if (at >= 0 && at != where[k]) {
        if (where[k] >= 0)
          ++out.moves[k];
        out.trace.push_back(std::to_string(frame) + " " + std::to_string(pid) + " " +
                            std::to_string(at));
        where[k] = at;
      }
      // In flight (the target has not applied its adopt yet): in no table.
      const std::optional<se::process_info> i =
          at >= 0 ? gs[at]->sched().get_process_info(pid) : std::nullopt;
      if (!i || !se::is_finished(i->status))
        all_ended = false;
      if (i && !se::is_finished(i->status) && signalled[k] < std::size(kIs6Signals) &&
          i->step_count >= kIs6Signals[signalled[k]]) {
        se::control_cmd sig;
        sig.what = se::control_cmd::kind::signal;
        sig.signal = "SIGUSR1";
        EXPECT_TRUE(w.pool.post_control(pid, std::move(sig)));
        ++signalled[k];
      }
    }
    if (all_ended && mv_finished(*doc.group, sender) && frame >= kIs6HostFrames[2]) {
      out.ended = true;
      break;
    }
  }
  EXPECT_TRUE(out.ended) << "the children never ended";
  for (int k = 0; k < kIs6Children; ++k) {
    EXPECT_EQ(signalled[k], std::size(kIs6Signals)) << "child " << k << " was not signalled";
    se::exec_group *const g = where[k] >= 0 ? gs[where[k]] : nullptr;
    const std::optional<se::process_info> i =
        g ? g->sched().get_process_info(out.pids[k]) : std::nullopt;
    out.results.push_back(g ? s3c_outcome(*g, out.pids[k]) : "<nowhere>");
    out.steps.push_back(i ? i->step_count : 0);
    std::ostringstream b;
    if (i)
      b << se::to_string(i->status) << " priority " << i->priority << " effective "
        << i->effective_priority << " floor " << i->priority_floor << " max_time " << i->max_time
        << " max_memory " << i->max_memory << " max_messages " << i->max_messages
        << " max_message_bytes " << i->max_message_bytes << " messages " << i->message_count
        << " message_bytes " << i->message_bytes << " name " << i->name << " owner " << i->owner;
    out.budgets.push_back(b.str());
  }
  if (const std::optional<se::process_info> i = doc.group->sched().get_process_info(sender))
    out.sender = std::to_string(sender) + " " + s3c_outcome(*doc.group, sender) + " " +
                 std::to_string(i->step_count);
  out.forced = w.pool.stats().forced_moves;
  out.counts = s3c_moves(gs);
  return out;
}

// One run equals another: the same children (pids) with the same results, steps and budgets, and
// the same sender.
void is6_same(const is6_run &a, const is6_run &b, const char *what) {
  SCOPED_TRACE(what);
  EXPECT_EQ(a.pids, b.pids);
  EXPECT_EQ(a.sender, b.sender);
  ASSERT_EQ(a.results.size(), b.results.size());
  for (std::size_t k = 0; k < a.results.size(); ++k) {
    EXPECT_EQ(a.results[k], b.results[k]) << "child " << k;
    EXPECT_EQ(a.steps[k], b.steps[k]) << "child " << k;
    EXPECT_EQ(a.budgets[k], b.budgets[k]) << "child " << k;
  }
}

} // namespace

// IS-6 (td 8.5; B32; S3-Q9): forced moves on a set of 4 groups with movable children (the library
// default spawn context, no hook; nothing in them refuses a move: no async call, watch, fork, lock
// or on_complete) move each child at least once (the directory's answer for its pid changes; the
// groups adopted at least one move per child; the pool counted forced moves), and leave every
// child as an unmoved run (the same programs, unforced) leaves it: its pid, result (its sum,
// the signals its handler took, installed before any move and run after them, and every message
// sent to it before and after its moves, in order per sender), steps and budgets. The same at
// threads 0 and in deterministic mode, where two forced runs are identical too (and in
// deterministic mode so is the sequence of moves).
TEST(Moves, IS06_ForcedMoves) {
  struct cell {
    const char *name;
    unsigned threads;
    bool deterministic;
  };
  for (const cell c :
       {cell{"threads 4", 4, false}, cell{"threads 0", 0, false}, cell{"deterministic", 2, true}}) {
    SCOPED_TRACE(c.name);
    const is6_run still = run_is6(c.threads, c.deterministic, false);
    ASSERT_TRUE(still.ended);
    EXPECT_EQ(still.forced, 0u);
    EXPECT_EQ(still.counts.adopted, 0u);
    for (int k = 0; k < kIs6Children; ++k) {
      EXPECT_EQ(still.moves[k], 0) << "child " << k << " moved without forced moves";
      // The oracle itself: three signals handled; every message, each sender's in order.
      std::istringstream in(still.results[k]);
      std::string acc, hits, got;
      in >> acc >> hits >> got;
      EXPECT_EQ(hits, "3") << "child " << k << ": " << still.results[k];
      std::map<char, int> next;
      for (const std::string &m : s3c_split(got)) {
        ASSERT_EQ(m.size(), 3u) << m;
        EXPECT_EQ(m[2] - '0', next[m[0]]++) << "child " << k << " took " << m << " out of order";
      }
      EXPECT_EQ(next['h'], static_cast<int>(std::size(kIs6HostFrames))) << still.results[k];
      EXPECT_EQ(next['s'], kIs6SenderRounds) << still.results[k];
    }
    const is6_run moved = run_is6(c.threads, c.deterministic, true);
    ASSERT_TRUE(moved.ended);
    is6_same(moved, still, "forced against unmoved");
    for (int k = 0; k < kIs6Children; ++k)
      EXPECT_GE(moved.moves[k], 1) << "child " << k << " never moved";
    EXPECT_GT(moved.forced, 0u) << "the pool posted no forced move";
    EXPECT_GE(moved.counts.adopted, static_cast<std::uint64_t>(kIs6Children));
    EXPECT_EQ(moved.counts.adopt_killed, 0u);
    std::printf("IS-6 %s: %llu forced moves posted, %llu processes moved (%llu refused)\n", c.name,
                static_cast<unsigned long long>(moved.forced),
                static_cast<unsigned long long>(moved.counts.moves),
                static_cast<unsigned long long>(moved.counts.moves_refused));
    if (c.threads == 0 || c.deterministic) {
      const is6_run again = run_is6(c.threads, c.deterministic, true);
      ASSERT_TRUE(again.ended);
      is6_same(again, moved, "two forced runs");
      if (c.deterministic)
        EXPECT_EQ(again.trace, moved.trace) << "deterministic mode moved differently";
    }
  }
}

// --- IS-7: pool.move refuses, and the process runs on ---

namespace {

// A latch the host opens; IS-7's kernel waits on it (or on its call's cancel: a teardown).
struct is7_latch {
  std::mutex m;
  std::condition_variable cv;
  bool open = false;
  void release() {
    {
      std::lock_guard<std::mutex> lock(m);
      open = true;
    }
    cv.notify_all();
  }
  void wait(se::async_call &call) {
    std::unique_lock<std::mutex> lock(m);
    const mv_clock::time_point t0 = mv_clock::now();
    while (!open && !call.cancelled() && mv_since(t0) < kMvProcessCeiling)
      cv.wait_for(lock, std::chrono::milliseconds(2)); // a cancel posts nothing here: look again
  }
};

constexpr int kIs7Loop = 2000;
std::string is7_loop(const std::string &done) {
  return "(set i 0) (while (< i " + std::to_string(kIs7Loop) + ") (set i (+ i 1))) " + done;
}

// IS-7's children, by case.
struct is7_case {
  std::string name;
  bool shared_env; // its env's outer scope is one unfrozen base two children hold
  std::string script;
};

struct is7_run {
  bool ended = false;
  std::vector<std::string> names, results;
  std::vector<std::uint64_t> steps;
  std::vector<int> pids;
  std::vector<std::pair<std::string, bool>> verdicts; // each pool.move's
  se::async_scheduler::move_stats counts, other_counts;
  int posted = 0; // moves a source was asked to apply (the rest refused before any post)
};

// IS-7's run, one drive and pool size: a document "is07" (the parked child's key's home), a set of
// 2 groups, another set of one group, a plain group. The set's children (spawned from the host;
// movable by the set's spawn contexts, spawn_flags{movable}): parked (a msg-recv waiting), an async
// call in flight (its kernel holds until the host opens the latch; not in a build without threads,
// where kernels run inline), a watch, two sharing an unfrozen outer env (the walk's `shared`), and
// one moved outside its set. With `moves`, once each is in that state the host calls pool.move for
// each (to the set's other group; the last to the plain group and to the other set's group, which
// the target rule refuses before anything is posted); then the latch opens, the parked child gets
// its message, and everything runs to its end. Without, the same but the moves.
is7_run run_is7(cvc::spawn_set::drive how, unsigned threads, bool moves) {
  is7_run out;
  s3c_app w(s3c_pool(threads, false, false));
  const bool attached = how == cvc::spawn_set::drive::attached;
  auto latch = std::make_shared<is7_latch>();
  struct opener {
    std::shared_ptr<is7_latch> l;
    ~opener() { l->release(); }
  } open_on_exit{latch};
  const auto hook = [latch](const se::environment_ptr &env, se::intrinsics_context &c) {
    se::register_async_fn(env, &c, "hold", [latch](std::span<const value_t> a) -> se::async_kernel {
      const int64_t x = a.empty() ? 0 : std::get<int64_t>(a[0].v);
      return [latch, x](se::async_call &call) -> value_t {
        latch->wait(call);
        return value_t(2 * x);
      };
    });
  };
  const auto plain_context = se::make_spawn_context(nullptr, hook, se::spawn_flags{true});
  const auto shared_context = se::make_spawn_context(se::builtins::make_default_environment(),
                                                     nullptr, se::spawn_flags{true});
  auto shared_mode = std::make_shared<bool>(false); // the host thread's: place() runs there
  s3c_doc doc(w.app, "is07");
  cvc::frame_group_handle doc_frame;
  if (how == cvc::spawn_set::drive::frame)
    doc_frame = w.app.register_frame_group(*doc.group);
  else if (attached)
    w.pool.attach(*doc.group);
  std::unique_ptr<se::exec_group> plain;
  {
    se::exec_group::options o;
    o.name = "is07plain";
    o.app = &w.app;
    plain = std::make_unique<se::exec_group>(std::move(o));
  }
  cvc::spawn_set::options so;
  so.groups = 2;
  so.how = how;
  so.context = [=](const se::intrinsics_context &view) {
    return *shared_mode ? shared_context(view) : plain_context(view);
  };
  std::unique_ptr<cvc::spawn_set> set = k3_make_set(w.app, "is07", std::move(so));
  std::unique_ptr<cvc::spawn_set> other =
      k3_make_set(w.app, "is07x", {.groups = 1, .how = cvc::spawn_set::drive::listed});
  if (!set || !other)
    return out;
  const std::vector<se::exec_group *> gs = set->groups();
  std::vector<se::exec_group *> all{doc.group.get()};
  all.insert(all.end(), gs.begin(), gs.end());

  std::vector<is7_case> cases = {
      {"parked", false,
       "(begin (set r (get-attr (msg-recv \"is07.go\") \"payload\")) (set i 0) "
       "(while (< i 50) (set i (+ i 1))) (str-concat \"parked \" r))"},
      {"async", false,
       "(begin (set f (hold-async 21)) " + is7_loop("(str-concat \"async \" (str (await f))))")},
      {"watch", false,
       "(begin (state-watch \"is07.w\" (lambda (v) nil)) " + is7_loop("\"watch done\")")},
      {"shared env", true, "(begin " + is7_loop("\"shared done\")")},
      {"its sharer", true, "(begin " + is7_loop("\"sharer done\")")},
      {"outside", false, "(begin " + is7_loop("\"outside done\")")}};
  // A verifying scheduler (a Debug build, or CVC_EXEC_VERIFY=1) checks each movable child's
  // isolation as its spawn entry makes it, and aborts on a broken promise (S3-Q15), which the
  // shared children are on purpose. So the walk's `shared` refusal is reached only where the
  // scheduler doesn't verify, and these two are spawned only there.
  const bool verifies = gs[0]->sched().verifies_pump_owner();
  for (const is7_case &c : cases) {
    if (c.name == "async" && !se::threads_compiled_in)
      continue; // kernels run inline: no call stays in flight
    if (c.shared_env && verifies)
      continue; // the spawn entry would abort (above)
    *shared_mode = c.shared_env;
    se::execute_options o;
    o.name = c.name;
    o.max_time = kMvProcessCeiling;
    try {
      out.pids.push_back(set->spawn(c.script, o, se::nil_value()));
      out.names.push_back(c.name);
    } catch (const std::exception &e) {
      ADD_FAILURE() << c.name << ": spawn threw: " << e.what();
      return out;
    }
  }
  *shared_mode = false;

  const auto read = [&](se::exec_group &g, const std::function<void()> &fn) {
    if (attached)
      w.pool.with_group(g, fn);
    else
      fn();
  };
  const auto info = [&](int pid) {
    std::optional<se::process_info> i;
    const int at = s3c_where(w.app, gs, pid);
    if (at >= 0)
      read(*gs[at], [&] { i = gs[at]->sched().get_process_info(pid); });
    return i;
  };
  // One round of the drive: pumps of `steps` (an attached set: the pool's own budget).
  const auto drive = [&](std::uint64_t steps) {
    if (attached) {
      for (int k = 0; k < 4; ++k)
        if (!w.pool.pump_host(0.0))
          break;
      w.pool.wait_for_work(0.0005);
    } else {
      w.pool.pump_all(all, {steps, kMvInf}, kS3cNoDeadline);
    }
  };
  const bool settled =
      k3_until([&] { drive(50); },
               [&] {
                 for (std::size_t k = 0; k < out.pids.size(); ++k) {
                   const std::optional<se::process_info> i = info(out.pids[k]);
                   if (!i)
                     return false;
                   if (out.names[k] == "parked" ? i->status != se::process_status::waiting
                                                : i->step_count < 10)
                     return false;
                 }
                 return true;
               });
  EXPECT_TRUE(settled) << "the cases never reached their states";

  if (moves) {
    s3c_watchdog guard("IS-7: pool.move", 2 * kS3cCeiling);
    const auto try_move = [&](const std::string &what, int pid, se::exec_group &to) {
      bool v = true;
      try {
        v = w.pool.move(pid, to);
      } catch (const std::exception &e) {
        ADD_FAILURE() << what << ": pool.move threw: " << e.what();
      }
      out.verdicts.emplace_back(what, v);
    };
    for (std::size_t k = 0; k < out.pids.size(); ++k) {
      const int at = s3c_where(w.app, gs, out.pids[k]);
      if (at < 0) {
        ADD_FAILURE() << out.names[k] << " is in none of the set's groups";
        continue;
      }
      if (out.names[k] == "its sharer")
        continue; // the shared env's other holder: it stays put
      if (out.names[k] == "outside") {
        try_move("outside: a plain group", out.pids[k], *plain);
        try_move("outside: another set's group", out.pids[k], *other->groups()[0]);
        continue;
      }
      try_move(out.names[k], out.pids[k], *gs[1 - at]);
      ++out.posted;
    }
    guard.disarm();
  }

  // The async case waits in its await before the latch opens, in both runs. Its kernel holds
  // until then, so the await always parks it, and its steps are the same with and without the
  // moves: a call that landed before the await would save the park's step, and when that happens
  // depends on the kernel's thread, not on the moves.
  if (const auto it = std::find(out.names.begin(), out.names.end(), "async");
      it != out.names.end()) {
    const int pid = out.pids[static_cast<std::size_t>(it - out.names.begin())];
    EXPECT_TRUE(k3_until([&] { drive(500); },
                         [&] {
                           const std::optional<se::process_info> i = info(pid);
                           return i && i->status == se::process_status::waiting;
                         }))
        << "the async case never reached its await";
  }

  latch->release();
  EXPECT_TRUE(w.pool.post_message("is07.go", mv_envelope("go")));
  const auto all_ended = [&] {
    for (const int pid : out.pids) {
      const std::optional<se::process_info> i = info(pid);
      if (!i || !se::is_finished(i->status))
        return false;
    }
    return true;
  };
  // To the end: Ariadne's own frames for a frame set, bigger pumps otherwise.
  out.ended = k3_until(
      [&] {
        if (how == cvc::spawn_set::drive::frame)
          w.app.exec_pump_frame();
        else
          drive(5000);
      },
      all_ended);
  EXPECT_TRUE(out.ended) << "a case never ended";
  for (const int pid : out.pids) {
    const int at = s3c_where(w.app, gs, pid);
    std::string r = "<nowhere>";
    std::uint64_t s = 0;
    if (at >= 0)
      read(*gs[at], [&] {
        r = s3c_outcome(*gs[at], pid);
        if (const std::optional<se::process_info> i = gs[at]->sched().get_process_info(pid))
          s = i->step_count;
      });
    out.results.push_back(r);
    out.steps.push_back(s);
  }
  out.counts = s3c_moves(gs);
  std::vector<se::exec_group *> outside = other->groups();
  outside.push_back(plain.get());
  out.other_counts = s3c_moves(outside);
  return out;
}

const char *is7_drive_name(cvc::spawn_set::drive how) {
  switch (how) {
  case cvc::spawn_set::drive::frame:
    return "frame";
  case cvc::spawn_set::drive::listed:
    return "listed";
  case cvc::spawn_set::drive::attached:
    return "attached";
  }
  return "?";
}

} // namespace

// IS-7 (td 8.5; S3-Q7, S3-Q9): pool.move of a parked process (a msg-recv waiting), one with an
// async call in flight, one with a watch, one sharing an env (its outer scope an unfrozen base
// another live child holds: the walk's `shared`), and one to a group outside its set (a plain
// exec_group, and a group of another set): each false; the first four refused at their source
// (moves_refused, one each; nothing moved or adopted), the last before anything is posted (no
// group's counters move); and each process unaffected: it runs on to the result and steps of a run
// with no move. Per drive (frame, listed, attached) at threads 2 and at threads 0: move never
// hangs (a hang guard of 120 s, never a time assertion). (S3a's AD-6 names each refusal at the
// scheduler.) A verifying build (Debug, CVC_EXEC_VERIFY=1) leaves the shared-env children out:
// its spawn entry aborts on them (S3-Q15).
TEST(Moves, IS07_RefusedMovesThroughThePool) {
  for (const cvc::spawn_set::drive how :
       {cvc::spawn_set::drive::frame, cvc::spawn_set::drive::listed,
        cvc::spawn_set::drive::attached}) {
    for (const unsigned threads : {2u, 0u}) {
      SCOPED_TRACE(std::string(is7_drive_name(how)) + ", threads " + std::to_string(threads));
      const is7_run still = run_is7(how, threads, false);
      const is7_run moved = run_is7(how, threads, true);
      ASSERT_TRUE(still.ended);
      ASSERT_TRUE(moved.ended);
      ASSERT_EQ(moved.names, still.names);
      EXPECT_EQ(moved.pids, still.pids);
      for (std::size_t k = 0; k < still.names.size(); ++k) {
        SCOPED_TRACE(still.names[k]);
        EXPECT_EQ(moved.results[k], still.results[k]);
        EXPECT_EQ(moved.steps[k], still.steps[k]);
        EXPECT_EQ(still.results[k].rfind("<", 0), std::string::npos) << still.results[k];
      }
      ASSERT_EQ(moved.verdicts.size(), static_cast<std::size_t>(moved.posted + 2));
      for (const auto &[what, verdict] : moved.verdicts)
        EXPECT_FALSE(verdict) << what << ": pool.move returned true";
      EXPECT_EQ(moved.counts.moves_refused, static_cast<std::uint64_t>(moved.posted))
          << "the source did not refuse each move posted to it";
      EXPECT_EQ(moved.counts.moves, 0u);
      EXPECT_EQ(moved.counts.adopted, 0u);
      EXPECT_EQ(moved.other_counts.adopted + moved.other_counts.moves_refused, 0u)
          << "a move outside the set reached a group";
      EXPECT_EQ(still.counts.moves_refused + still.counts.moves, 0u);
    }
  }
}

// --- MV-2: forced moves stay in the process's set ---

namespace {

struct mv2_set {
  const char *owner;
  int groups;
  int children;
};

struct mv2_run {
  bool ended = false;
  int samples = 0;
  std::vector<std::string> outside; // the first few samples that found a child outside its set
  std::vector<se::async_scheduler::move_stats> counts; // per set
  std::uint64_t forced = 0;
};

// MV-2's run: the sets (each its own owner), listed, forced moves on, each set's children (spawned
// from the host, movable, computing) pumped by one pump_all a frame; after each frame, where the
// directory has each child.
mv2_run run_mv2(unsigned threads, const std::vector<mv2_set> &sets) {
  mv2_run out;
  s3c_app w(s3c_pool(threads, false, true));
  std::vector<std::unique_ptr<cvc::spawn_set>> ss;
  std::vector<std::vector<se::exec_group *>> gs;
  std::vector<std::vector<int>> kids(sets.size());
  std::vector<se::exec_group *> all;
  const char *const child =
      "(begin (set i 0) (while (< i (* 300 (+ 1 (% (nth args 0) 4)))) (set i (+ i 1))) "
      "(nth args 0))";
  for (std::size_t s = 0; s < sets.size(); ++s) {
    ss.push_back(k3_make_set(w.app, sets[s].owner,
                             {.groups = sets[s].groups, .how = cvc::spawn_set::drive::listed}));
    if (!ss.back())
      return out;
    gs.push_back(ss.back()->groups());
    all.insert(all.end(), gs.back().begin(), gs.back().end());
    for (int k = 0; k < sets[s].children; ++k) {
      se::execute_options o;
      o.max_time = kMvProcessCeiling;
      kids[s].push_back(ss.back()->spawn(child, o, se::make_list({value_t(int64_t(k))})));
    }
  }
  const mv_clock::time_point t0 = mv_clock::now();
  for (int frame = 1; mv_since(t0) < kS3cCeiling; ++frame) {
    w.pool.pump_all(all, {40, kMvInf}, kS3cNoDeadline);
    bool all_ended = true;
    for (std::size_t s = 0; s < sets.size(); ++s)
      for (const int pid : kids[s]) {
        ++out.samples;
        const int at = s3c_where(w.app, gs[s], pid);
        if (at < 0) {
          if (out.outside.size() < 5) {
            const std::optional<se::directory_entry> e = w.app.exec_router().directory().find(pid);
            std::string place = "no group";
            if (e)
              place = e->group.group() ? e->group.group()->opts().name : "group 0";
            out.outside.push_back("frame " + std::to_string(frame) + ": pid " +
                                  std::to_string(pid) + " of " + sets[s].owner + " in " + place);
          }
          all_ended = false;
          continue;
        }
        const std::optional<se::process_info> i = gs[s][at]->sched().get_process_info(pid);
        if (!i || !se::is_finished(i->status))
          all_ended = false;
      }
    if (all_ended) {
      out.ended = true;
      break;
    }
  }
  EXPECT_TRUE(out.ended) << "the children never ended";
  for (const auto &g : gs)
    out.counts.push_back(s3c_moves(g));
  out.forced = w.pool.stats().forced_moves;
  return out;
}

} // namespace

// MV-2 (S3-Q3, S3-Q9): two spawn sets of 3 groups (two owners) and one set of one group, forced
// moves on: every child is only ever in a group of its own set (the directory's answer for its pid,
// sampled after every pump_all, is one of its set's groups), and every move out of a set's group
// was adopted by a group of the same set (each set's moves equal its adopts, kills included); the
// sets of 3 did move children. A set of one group makes no move: alone in its pool, no forced move
// is posted (forced_moves 0) and its group moves nothing (move_counters().moves 0); beside the
// others, it moves and adopts nothing. At threads 4 and 0.
TEST(Moves, MV02_ForcedMovesStayInTheSet) {
  for (const unsigned threads : {4u, 0u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    {
      SCOPED_TRACE("two sets of 3 and a set of 1");
      const mv2_run r = run_mv2(threads, {{"mv02a", 3, 6}, {"mv02b", 3, 6}, {"mv02c", 1, 3}});
      ASSERT_TRUE(r.ended);
      ASSERT_EQ(r.counts.size(), 3u);
      EXPECT_GT(r.samples, 0);
      EXPECT_TRUE(r.outside.empty())
          << r.outside.size()
          << " sample(s) outside the set, first: " << (r.outside.empty() ? "" : r.outside[0]);
      for (std::size_t s = 0; s < 3; ++s)
        EXPECT_EQ(r.counts[s].moves, r.counts[s].adopted + r.counts[s].adopt_killed)
            << "set " << s << ": a move left it, or one came in";
      EXPECT_GT(r.forced, 0u) << "no forced move was posted";
      EXPECT_GT(r.counts[0].adopted, 0u) << "mv02a moved nothing";
      EXPECT_GT(r.counts[1].adopted, 0u) << "mv02b moved nothing";
      EXPECT_EQ(r.counts[2].moves, 0u) << "the set of one moved a process";
      EXPECT_EQ(r.counts[2].adopted, 0u) << "the set of one adopted a process";
    }
    {
      SCOPED_TRACE("a set of 1 alone");
      const mv2_run r = run_mv2(threads, {{"mv02c", 1, 3}});
      ASSERT_TRUE(r.ended);
      ASSERT_EQ(r.counts.size(), 1u);
      EXPECT_EQ(r.forced, 0u) << "a set of one group made forced moves";
      EXPECT_EQ(r.counts[0].moves, 0u);
      EXPECT_EQ(r.counts[0].moves_refused, 0u);
      EXPECT_EQ(r.counts[0].adopted, 0u);
    }
  }
}
