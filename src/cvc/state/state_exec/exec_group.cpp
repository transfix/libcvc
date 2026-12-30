// An execution group (exec_group.h; docs/STATE_EXEC_THREADED.md 4.1, 4.2, 4.7, 4.9; S1.md S1.5,
// and S1.8's host_proxied wrapping).

#include <algorithm>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/core/exec_pool.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/lock_manager.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/stdlib.h>
#include <exception>
#include <iostream>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>

namespace cvc::state_exec {

namespace {

// What the groups built with an app keep on it: how many were made (each one's seq, its creation
// order in the app), how many are alive (detail::live_groups), and whether the note that the app's
// lock manager is single was logged (S1-Q1, once per app).
struct app_groups {
  static constexpr const char *app_slot = "cvc.state_exec.exec_groups";
  std::atomic<std::uint64_t> made{0};
  std::atomic<std::size_t> live{0};
  std::atomic<bool> single_noted{false};
};

// Log a teardown or construction note through the group's app (interruption held off: this runs
// in a noexcept destructor), else stderr. Never throws.
void note(cvc::app *app, unsigned level, const std::string &text) noexcept {
  try {
    if (app) {
      boost::this_thread::disable_interruption hold;
      app->log(level, text);
    } else {
      std::cerr << text << '\n';
    }
  } catch (...) {
  }
}

std::string what_of(std::exception_ptr e) {
  try {
    std::rethrow_exception(e);
  } catch (const std::exception &x) {
    return x.what();
  } catch (...) {
    return "an exception of unknown type";
  }
}

// A copy of `v`'s lists and dicts, keeping their sharing and cycles; everything else shared (an
// AST's atoms, td B12). No native recursion: a deep AST costs heap, not stack.
value_t copy_lists_and_dicts(const value_t &v) {
  std::unordered_map<const void *, value_t> made;   // source container -> its copy
  std::vector<std::pair<value_t, value_t>> pending; // (source, copy) containers left to fill
  const auto copy_of = [&](const value_t &src) -> value_t {
    const void *key = nullptr;
    value_t out;
    if (const list_ptr *l = std::get_if<list_ptr>(&src.v); l && *l) {
      key = l->get();
      if (auto it = made.find(key); it != made.end())
        return it->second;
      out = make_list(std::vector<value_t>((*l)->size()));
    } else if (const dict_ptr *d = std::get_if<dict_ptr>(&src.v); d && *d) {
      key = d->get();
      if (auto it = made.find(key); it != made.end())
        return it->second;
      out = make_dict(std::vector<std::pair<std::string, value_t>>((*d)->size()));
    } else {
      return src;
    }
    made.emplace(key, out);
    pending.emplace_back(src, out);
    return out;
  };
  const value_t root = copy_of(v);
  while (!pending.empty()) {
    const auto [src, dst] = std::move(pending.back());
    pending.pop_back();
    if (const list_ptr *l = std::get_if<list_ptr>(&src.v)) {
      std::vector<value_t> &out = *std::get<list_ptr>(dst.v);
      for (std::size_t i = 0; i < (*l)->size(); ++i)
        out[i] = copy_of((**l)[i]);
    } else {
      const dict_ptr &in = std::get<dict_ptr>(src.v);
      auto &out = *std::get<dict_ptr>(dst.v);
      for (std::size_t i = 0; i < in->size(); ++i) {
        out[i].first = (*in)[i].first;
        out[i].second = copy_of((*in)[i].second);
      }
    }
  }
  return root;
}

} // namespace

std::size_t detail::live_groups(cvc::app &app) noexcept {
  return app.slot<app_groups>().live.load(std::memory_order_acquire);
}

namespace {
// A TSan build, whose legs run the verify pump hook too (S3-Q15).
#if defined(__SANITIZE_THREAD__)
constexpr bool kThreadSanitizer = true;
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
constexpr bool kThreadSanitizer = true;
#else
constexpr bool kThreadSanitizer = false;
#endif
#else
constexpr bool kThreadSanitizer = false;
#endif
} // namespace

struct exec_group::impl {
  // Declared first, so it goes last: collected and freed after the host, the scheduler and its
  // environments are gone (S1.5).
  cycle_registry_ptr registry = make_cycle_registry();
  random_stream random;
  options opts;
  std::uint64_t seq = 0;
  std::unique_ptr<async_scheduler> sched;
  std::once_flag host_once;
  std::unique_ptr<async_host> host; // declared after the scheduler it posts to, so it goes first
  std::atomic<bool> failed{false};
  detail::group_pool_link link;
  group_ref route; // its handle in the app's router and directory (S2b; empty with no app)
  app_groups *of_app = nullptr; // its app's counts (null: no app)
  // The thread pumping the group now, if any (pumping_here; a group destroyed from inside its own
  // pump aborts).
  std::atomic<std::thread::id> pumper{};
  // An inline on_complete threw in this pump (as today, it ends the pump): pump() rethrows it
  // rather than failing the group.
  bool callback_threw = false;
  // The verify pump hook (S3-Q15), under the token: whether it walks (the scheduler verifies, or
  // a TSan build), the pumps it counted, what it walked and refused, and its scratch.
  bool walks_movable = false;
  std::uint64_t pumps = 0;
  detail::verify_walk_counts_result walked;
  std::vector<const process *> movable;
};

exec_group::exec_group(options o) : impl_(std::make_unique<impl>()) {
  impl &m = *impl_;
  m.opts = std::move(o);
  cvc::app *const app = m.opts.app;
  app_groups *const of_app = app ? &app->slot<app_groups>() : nullptr;
  // Its creation order among the app's groups; a group with no app has none (0), and a pool keeps
  // such groups in the order it is given them.
  m.of_app = of_app;
  m.seq = of_app ? of_app->made.fetch_add(1, std::memory_order_relaxed) + 1 : 0;
  m.link.seq = m.seq;
  m.link.random = &m.random;
  cvc::state *const tree = app ? &app->root() : m.opts.watch_root;
  // As app::exec_scheduler() builds the app's (S1.5): the policy, fixed now (the home takes it at
  // attach), from state_exec.policy.
  bool unknown = false;
  const scheduling_policy policy =
      tree ? policy_from_state(*tree, scheduling_policy::round_robin, &unknown)
           : scheduling_policy::round_robin;
  if (unknown)
    note(app, 1,
         "exec_group '" + m.opts.name + "': state_exec.policy: unknown value; using " +
             "round_robin");
  // Its global env extends the base: the host's, else the app's frozen builtins scope (td 4.2,
  // S1.3), so a group of an app builds no default environment of its own. A group with no app
  // builds one, frozen as the app's is.
  environment_ptr base = m.opts.base;
  if (!base && app) {
    base = frozen_builtins(*app);
  } else if (!base) {
    base = builtins::make_default_environment();
    base->frozen = true;
  }
  m.sched = std::make_unique<async_scheduler>(policy, std::move(base));
  m.walks_movable = m.sched->verifies_pump_owner() || kThreadSanitizer;
  if (cvc::state *root = m.opts.watch_root ? m.opts.watch_root : tree)
    m.sched->set_watch_root(root);
  m.sched->set_parser_defaults(async_scheduler::host_parser_defaults());
  m.sched->set_data_defaults(async_scheduler::host_data_defaults());
  // Its own registry and math.random stream, which its scheduler binds (S1.1, S1.2); a fixed seed
  // when given (a deterministic pool seeds an unseeded stream from the name, S1.6).
  if (m.opts.seed)
    m.random.seed = *m.opts.seed;
  m.sched->set_cycle_registry(m.registry.get());
  m.sched->set_random_stream(&m.random);
  if (m.opts.coverage) // DSL coverage: the group's shard, which its scheduler binds and merges
    m.sched->set_coverage(m.opts.coverage);
  // Stage S: the group's runs, each setting it gives; the one it doesn't give stays the tree's
  // (else CVC_EXEC_SLICE_STEPS and 1 ms).
  if (m.opts.slice_steps)
    m.sched->set_slice_steps(*m.opts.slice_steps);
  if (m.opts.slice_seconds)
    m.sched->set_slice_seconds(*m.opts.slice_seconds);
  if (app) {
    // The long-step monitor's line (S2a.7, S2-Q11), as group 0's (app.cpp): through the app at
    // level 2, inside the pump, interruption held off. Off unless a threshold is set (the tree's
    // state_exec.long_step_ms, or the default a pool with workers gives the groups it pumps).
    m.sched->set_long_step_sink([app, name = m.opts.name](const std::string &native, double s) {
      char ms[32];
      std::snprintf(ms, sizeof ms, "%.1f", s * 1e3);
      note(app, 2, "long step: " + native + " took " + ms + " ms (group '" + name + "')");
    });
    // Pids no other group or the app scheduler repeats (S1.4).
    m.sched->set_pid_source(app->exec_pid_source());
    // The app's lock manager, in its own mode, as the app scheduler attaches (S1-Q1): with-lock
    // here excludes the same keys app-wide.
    const bool pool_built = app->exec_pool_probe() != nullptr;
    const std::shared_ptr<lock_manager> locks = app->lock_manager();
    const bool shared = locks->threading() == lock_threading::shared;
    m.sched->set_lock_manager(locks, lock_attach{shared});
    // A single manager's tables have one thread: every pool pumps this group on its caller only.
    m.link.caller_only = !shared;
    // The app's routing (S2b, exec_router.h): its handle, and the prefixes it is the home of,
    // registered before the scheduler joins (set_router remembers it had one, S2b.R2 C-M4). A
    // throw from here to the constructor's end unregisters it and closes the handle for good (no
    // destructor runs: S2b.R2 C-m2, S2b.R3 K-4), so no group stays closed and registered.
    exec_router &router = app->exec_router();
    m.route = group_ref::make(*m.sched, this);
    struct registration_guard {
      exec_router &router;
      const group_ref &route;
      bool armed = true;
      ~registration_guard() {
        if (!armed)
          return;
        try {
          router.unregister(route);
        } catch (...) {
        }
        route.close_for_good(); // nothing was posted through it yet that its scheduler won't see
      }
    } registered{router, m.route};
    for (const std::string &prefix : m.opts.channel_prefixes)
      router.register_prefix(m.route, prefix);
    // A group that is not an island and has no prefix registers the empty prefix (S3d.0): the
    // router counts it as a group with a prefix (has_prefix, active()) and never makes it a home.
    if (!m.opts.island && m.opts.channel_prefixes.empty())
      router.register_prefix(m.route, std::string());
    m.sched->set_router(&router, m.route);
    if (!shared && !pool_built) {
      const bool first = !of_app->single_noted.exchange(true, std::memory_order_relaxed);
      if (first)
        note(app, 2,
             "exec_group '" + m.opts.name +
                 "': this app's lock manager is single, made before any " +
                 "exec_pool asked for workers: its groups are pumped on the caller of pump_all " +
                 "(S1-Q1; give app::exec_pool(opts) first, or set state_exec.threads)");
    }
    registered.armed = false;
  }
  if (of_app)
    of_app->live.fetch_add(1, std::memory_order_release);
}

exec_group::~exec_group() {
  impl &m = *impl_;
  cvc::app *const app = m.opts.app;
  // Never from inside its own pump (an inline native or callback of it): its token would nest,
  // and the teardown would free the scheduler under its run loop. That aborts, in every build.
  if (m.pumper.load(std::memory_order_acquire) == std::this_thread::get_id()) {
    std::fputs("exec_group: destroyed from inside its own pump\n", stderr);
    std::fflush(stderr);
    std::abort();
  }
  // Nor inside its own with_group, host body or waiting body, on the thread holding it (Stage 2,
  // the amended transitions in exec_group.h): the caller would go on using it after the teardown
  // (a waiting body's worker waits for it), and its token would nest. That aborts, in every build.
  if (cvc::detail::host_held_here(*this)) {
    std::fputs("exec_group: destroyed from inside its own with_group, host body or waiting body\n",
               stderr);
    std::fflush(stderr);
    std::abort();
  }
  // Nor while a pump_all holds it (a host body or callback of that call, or another thread): the
  // call would go on using it after the teardown (N3). That aborts, in every build, too.
  if (m.link.call.load(std::memory_order_relaxed) != nullptr) {
    std::fputs("exec_group: destroyed while a pump_all holds it\n", stderr);
    std::fflush(stderr);
    std::abort();
  }
  // Not from a host_proxied body or an on_complete callback at all (S1.6; a debug assertion).
  assert(!cvc::detail::in_pool_callback(app) && "an exec_group destroyed inside a pump_all");
  const auto step = [&](const char *what, auto &&fn) noexcept {
    try {
      fn();
    } catch (...) {
      note(app, 1,
           "exec_group '" + m.opts.name + "' teardown: " + what + ": " +
               what_of(std::current_exception()));
    }
  };
  // An attached group (Stage 2, S2-Q4's order): (1) detaching is set and (2) a pump in progress,
  // and another thread's with_group or host body, are waited for, servicing this thread's host
  // queue. A group whose pump failed attached is detaching already. Nothing for one not attached.
  cvc::detail::detach_begin(*this);
  // (3) The token: free by now for an attached group; else waiting for a pump in progress (no pool
  // holds it outside a pump_all).
  std::optional<async_scheduler::pump_owner_scope> token;
  for (;;) {
    try {
      token.emplace(*m.sched);
      break;
    } catch (...) {
      std::this_thread::sleep_for(std::chrono::microseconds(100));
    }
  }
  // Then, in td 4.2's order: no lock post lands from here on; the test hook (GL-2); (4) the group
  // leaves its pool (the ready queue, the timer heap, its notifier), so nothing the kills post
  // reaches the pool; (5) the kills, which settle the processes' calls as cancelled; the host,
  // waiting for its kernels; the host-call queue's entries (its attaching thread's too), dropped
  // unrun; the reap.
  step("closing the lock port", [&] { m.sched->close_lock_port(); });
  if (m.opts.teardown_hook_for_test)
    step("the teardown hook", [&] { m.opts.teardown_hook_for_test(*this); });
  cvc::detail::detach_end(*this);
  // (S2b) Its handle closed, what it holds for the router goes to the keys' new homes, then its
  // prefixes are unregistered, before the kills post their unsubscribes (exec_router.h).
  step("leaving the router", [&] { m.sched->leave_router(); });
  step("listing its processes", [&] {
    for (const process_info &p : m.sched->list_processes())
      if (!is_finished(p.status))
        step("a kill", [&] { m.sched->kill(p.pid); });
  });
  if (m.host)
    step("shutting its async host down", [&] { m.host->shutdown(); });
  cvc::detail::purge_host_calls(*this);
  step("listing its processes", [&] {
    for (const process_info &p : m.sched->list_processes())
      step("a reap", [&] { m.sched->reap(p.pid); });
  });
  token.reset();
  if (m.of_app) // alive: a group never outlives its app (~app asserts it)
    m.of_app->live.fetch_sub(1, std::memory_order_release);
  // The members go now: the host, the scheduler and its envs, and last the registry, whose
  // deleter collects it under its own binding.
}

async_scheduler &exec_group::sched() { return *impl_->sched; }

async_host &exec_group::host() {
  std::call_once(impl_->host_once, [this] {
    impl_->host = std::make_unique<async_host>(*impl_->sched, impl_->opts.app);
  });
  return *impl_->host;
}

pump_result exec_group::pump(const pump_budget &budget) {
  impl &m = *impl_;
  // The token: the scheduler's pump owner, from unset (S1.4). Held by another thread here is a
  // bug of the pool or the host (two pumps at once): asserted, and refused with the S1-Q4 text.
  std::optional<async_scheduler::pump_owner_scope> token;
  try {
    token.emplace(*m.sched);
  } catch (...) {
    assert(false && "exec_group::pump: another thread holds the group's token");
    throw;
  }
  // The group the pump runs, in the context its scheduler's evaluator runs in (current(ctx)), and
  // the thread pumping it (pumping_here()).
  struct current_scope {
    impl &m;
    exec_context &ctx;
    exec_group *outer;
    std::thread::id outer_pumper;
    current_scope(impl &m, exec_context &c, exec_group *g)
        : m(m), ctx(c), outer(c.group),
          outer_pumper(m.pumper.exchange(std::this_thread::get_id(), std::memory_order_acq_rel)) {
      c.group = g;
    }
    ~current_scope() {
      ctx.group = outer;
      m.pumper.store(outer_pumper, std::memory_order_release);
    }
  } bind(m, m.sched->evaluation_context(), this);
  pump_result r;
  m.callback_threw = false;
  try {
    if (m.opts.pump_hook_for_test)
      m.opts.pump_hook_for_test(*this);
    async_scheduler &s = *m.sched;
    s.drain_ingress();
    if (budget.frame)
      r.woken = s.wake_awaiting();
    const std::optional<double> seconds = std::isfinite(budget.seconds)
                                              ? std::optional<double>(std::max(0.0, budget.seconds))
                                              : std::nullopt;
    r.steps = s.sync_run_steps(budget.steps, seconds);
    // What the run loop left (S2-Q4), read here under the token: a worker's release reads this,
    // never the scheduler. `runnable` comes from the scheduler itself (O(1), the value the report
    // takes when it is computed): pump_all's short-changed rule reads it, and a fork-join group
    // has no wake notifier, so its report is not recomputed.
    const async_scheduler::run_report &left = s.last_run_report();
    r.runnable = s.has_runnable();
    r.next_deadline = left.next_deadline;
    r.deadline_precise = left.precise;
    r.best_runnable = left.best_runnable;
    r.awaiting_frame = left.awaiting_frame;
    // The verify pump hook (S3-Q15): every 1000th pump, each movable process walked on its own
    // (counts mode, no census), between steps under the token. The walk itself stops an enforced
    // build on an impossible count (fewer owners than references). Any other refusal is counted,
    // its first logged, never asserted: two processes of one group may share a value (a broadcast's
    // envelope, a host's value, a fork's frames). Off: one test of a bool.
    if (m.walks_movable && ++m.pumps % 1000 == 0) {
      s.movable_processes(m.movable);
      for (const process *p : m.movable) {
        const process *const members[] = {p};
        const isolation_report v = check_isolated(members);
        ++m.walked.walks;
        if (!v && m.walked.refusals++ == 0)
          note(m.opts.app, 2, "exec_group '" + m.opts.name + "': verify walk: " + v.message());
      }
      m.movable.clear();
    }
  } catch (...) {
    if (m.callback_threw) {
      // An on_complete callback run inline threw: the host's exception, as today.
      m.callback_threw = false;
      throw;
    }
    m.failed.store(true, std::memory_order_release);
    m.link.failure = what_of(std::current_exception());
    r.failed = true;
  }
  return r;
}

bool exec_group::wants_pump() const {
  async_scheduler &s = *impl_->sched;
  // A runnable process, a process waiting for the next frame (the pump's wake_awaiting readies
  // it), or (wait_for_work's checks, with a deadline already passed) pending ingress, lock posts,
  // a timer due or a call to charge.
  return s.has_runnable() || s.awaiting_frame_count() > 0 ||
         s.wait_for_work(std::chrono::steady_clock::time_point::min());
}

namespace {

// on_complete for a process of `m`'s group (S1.6, td 4.9): queued for the pump_all's caller when a
// threaded pump_all pumps the group (on a worker or on its caller), or for its attaching thread's
// host queue when a worker pumps it attached (Stage 2, S2-Q5), else run inline, as today.
std::function<void(value_t)> group_on_complete(exec_group *group, bool *threw,
                                               std::function<void(value_t)> cb) {
  return [group, threw, cb = std::move(cb)](value_t result) {
    if (cvc::detail::defer_on_complete(*group, [cb, result] { cb(result); }))
      return;
    try {
      cb(std::move(result));
    } catch (...) {
      *threw = true;
      throw;
    }
  };
}

} // namespace

namespace {

// A submission: under the pool's with_group when the group is attached and the calling thread
// neither pumps nor holds it (Stage 2: it waits for a pump in progress, and the group is woken
// after, since a submission posts nothing), else here. Refused (std::logic_error, from
// with_attached) inside a pump of the pool it is attached to (K-2).
int submitted(exec_group &g, const std::function<int()> &submit) {
  int pid = 0;
  if (!cvc::detail::with_attached(g, [&] { pid = submit(); }))
    pid = submit();
  return pid;
}

} // namespace

int exec_group::execute(const std::string &script, const execute_options &opts) {
  impl &m = *impl_;
  if (!opts.on_complete && (!opts.owner.empty() || m.opts.owner.empty()))
    return submitted(*this, [&] { return m.sched->execute(script, opts); });
  execute_options o = opts;
  if (o.owner.empty())
    o.owner = m.opts.owner; // the group's owner by default (options::owner)
  if (o.on_complete)
    o.on_complete = group_on_complete(this, &m.callback_threw, std::move(o.on_complete));
  return submitted(*this, [&] { return m.sched->execute(script, o); });
}

int exec_group::execute(const value_t &expr, const execute_options &opts) {
  impl &m = *impl_;
  // td B12: a quoted literal is the AST's own node, so the group gets its own copy of every list
  // and dict. The caller's reference is always there (use_count() is never below 1 here), and a
  // nested literal another group's process kept outlives the top's sharing (AS-1): copying always
  // is what keeps two groups, and the host's AST, from sharing one.
  const value_t given = copy_lists_and_dicts(expr);
  if (!opts.on_complete && (!opts.owner.empty() || m.opts.owner.empty()))
    return submitted(*this, [&] { return m.sched->execute(given, opts); });
  execute_options o = opts;
  if (o.owner.empty())
    o.owner = m.opts.owner;
  if (o.on_complete)
    o.on_complete = group_on_complete(this, &m.callback_threw, std::move(o.on_complete));
  return submitted(*this, [&] { return m.sched->execute(given, o); });
}

namespace {

// A host_proxied native's body, run on the host thread (S1.8, td 4.9): `fn` on private copies of
// its arguments, in a context of its own with the group's registry and math.random stream (no
// other thread pumps the group meanwhile).
struct proxied_body {
  exec_group *group;
  native_fn fn;
  std::vector<value_t> args;
  value_t run(std::exception_ptr &error) const {
    try {
      exec_context ctx; // no pump runs it: exec_group::current(ctx) is null
      ctx.registry = group->registry();
      ctx.random = group->pool_link().random;
      return fn(call_args(args, &ctx));
    } catch (...) {
      error = std::current_exception();
      return nil_value();
    }
  }
};

// Where the calling thread is a worker of `pool`: park the calling process (whose call runs in
// `ctx`) on the body, queued for the pump_all's caller (an attached group's attaching thread,
// Stage 2), and resume it with the body's value at the group's next pump; at a point that cannot
// park (a generator body), block this worker until that thread has run it.
value_t proxy_on_worker(exec_context *ctx, cvc::exec_pool &pool, exec_group &group,
                        const std::string &name, proxied_body body) {
  if (can_await(ctx)) {
    value_t result;
    async_host &host = group.host();
    const std::shared_ptr<async_call> call = host.begin_external(ctx, name, false, result);
    pool.run_on_host(group, [&host, call, body = std::move(body)] {
      std::exception_ptr error;
      value_t value = body.run(error);
      call->settle(std::move(value), std::move(error));
      host.finish(call);
    });
    return result;
  }
  struct rendezvous {
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    value_t value;
    std::exception_ptr error;
  };
  auto meet = std::make_shared<rendezvous>();
  cvc::detail::run_on_host_waiting(pool, group, [meet, body = std::move(body)] {
    std::exception_ptr error;
    value_t value = body.run(error);
    std::lock_guard<std::mutex> lock(meet->m);
    meet->value = std::move(value);
    meet->error = std::move(error);
    meet->done = true;
    meet->cv.notify_all();
  });
  std::unique_lock<std::mutex> lock(meet->m);
  const auto t0 = std::chrono::steady_clock::now();
  if (!meet->cv.wait_for(lock, std::chrono::milliseconds(10), [&] { return meet->done; })) {
    // Over 10 ms: counted and logged while it waits (S2-Q5, an attached group's), then waited out.
    lock.unlock();
    cvc::detail::long_host_wait(
        group, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    lock.lock();
    meet->cv.wait(lock, [&] { return meet->done; });
  }
  if (meet->error)
    std::rethrow_exception(meet->error);
  return std::move(meet->value);
}

// The group a host_proxied wrapper's call belongs to: the one whose pump runs it (current), else
// the group that installed it. Hosts install into the envs of their own group's processes, so
// the two differ only for a movable child that moved on (S3-Q5).
exec_group *holding_group(const exec_context *cx, exec_group *installed) noexcept {
  exec_group *const pumping = exec_group::current(cx);
  return pumping ? pumping : installed;
}

} // namespace

void exec_group::install(const environment_ptr &env, const std::string &name, native_fn fn,
                         provider_affinity kind) {
  // In a host-affinity group every kind is installed as it is (td 4.9).
  if (impl_->opts.affinity == group_affinity::host || kind == provider_affinity::any) {
    builtins::register_fn(env, name, std::move(fn));
    return;
  }
  if (kind == provider_affinity::host_only)
    return; // not installed: a call is a NameError, never a race
  // host_proxied: inline where the caller of the pump_all (or no pump_all) runs the step, as
  // today, at threads 0 included; through the host-call queue on a worker.
  const std::uint32_t paths = path_args_of(fn); // the proxy keeps them (path_native)
  auto shared_fn = std::make_shared<const native_fn>(std::move(fn));
  exec_group *const installed = this;
  builtins::register_fn(
      env, name,
      with_path_args(
          [installed, name, shared_fn](call_args args) -> value_t {
            // The group whose pump runs the call (S3-Q5): a movable child keeps the env its first
            // group installed this in, and may have moved on since. Outside a pump, the installing
            // group.
            exec_context *const cx = args.context();
            exec_group *const group = holding_group(cx, installed);
            cvc::exec_pool *pool = cvc::detail::worker_pool(*group);
            if (!pool)
              return (*shared_fn)(args);
            // The body reads its arguments on the host thread while this worker steps the group's
            // other processes: it gets copies, made as deep-data work, as an async function's do.
            // (The copy finishes in a step of the same scheduler: its context.)
            auto start = [cx, group, name, shared_fn](value_t copied) -> value_t {
              const std::vector<value_t> &argv = *std::get<list_ptr>(copied.v);
              cvc::exec_pool *pool = cvc::detail::worker_pool(*group); // may end on the caller
              if (!pool)
                return (*shared_fn)(call_args(argv, cx));
              return proxy_on_worker(cx, *pool, *group, name,
                                     proxied_body{group, *shared_fn, argv});
            };
            value_t argv = make_list(std::vector<value_t>(args.begin(), args.end()));
            if (std::none_of(args.begin(), args.end(),
                             [](const value_t &a) { return is_compound(a); }))
              return start(std::move(argv));
            return run_data_job(cx,
                                make_copy_job(std::move(argv), copy_mode::share, "host_proxied"),
                                std::move(start));
          },
          paths));
}

bool exec_group::failed() const { return impl_->failed.load(std::memory_order_acquire); }

cycle_registry *exec_group::registry() const { return impl_->registry.get(); }

void exec_group::merge_coverage() {
  impl &m = *impl_;
  const async_scheduler::pump_owner_scope token(*m.sched); // nothing steps it meanwhile
  m.sched->merge_coverage();
}

detail::verify_walk_counts_result detail::verify_walk_counts(const exec_group &group) noexcept {
  return group.impl_->walked;
}

exec_group *exec_group::current(const exec_context *ctx) { return ctx ? ctx->group : nullptr; }

bool exec_group::pumping_here() const {
  return impl_->pumper.load(std::memory_order_acquire) == std::this_thread::get_id();
}

const exec_group::options &exec_group::opts() const { return impl_->opts; }

const group_ref &exec_group::route() const noexcept { return impl_->route; }

detail::group_pool_link &exec_group::pool_link() noexcept { return impl_->link; }

} // namespace cvc::state_exec
