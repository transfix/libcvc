/*
  Copyright 2026 The University of Texas at Austin

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/core/exec_pool.h>
#include <cvc/core/spawn_set.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_membership.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exec_coordinator.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/exec_router.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/state_value_codec.h>
#include <cvc/state/state_message.h>
#include <cvc/state/state_message_bus.h>
#include <exception>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <utility>

namespace cvc::state_exec {

// ===========================================================================
// Lightweight JSON helpers (no external dependency)
// ===========================================================================

namespace {

void jkv(std::ostringstream &os, const char *key, const std::string &val, bool &f) {
  if (!f)
    os << ',';
  // Escape basic special characters in val
  os << '"' << key << "\":\"";
  for (char c : val) {
    switch (c) {
    case '"':
      os << "\\\"";
      break;
    case '\\':
      os << "\\\\";
      break;
    case '\n':
      os << "\\n";
      break;
    case '\r':
      os << "\\r";
      break;
    case '\t':
      os << "\\t";
      break;
    default:
      os << c;
      break;
    }
  }
  os << '"';
  f = false;
}

void jkv(std::ostringstream &os, const char *key, int64_t val, bool &f) {
  if (!f)
    os << ',';
  os << '"' << key << "\":" << val;
  f = false;
}

void jkv(std::ostringstream &os, const char *key, uint64_t val, bool &f) {
  if (!f)
    os << ',';
  os << '"' << key << "\":" << val;
  f = false;
}

void jkv(std::ostringstream &os, const char *key, int val, bool &f) {
  jkv(os, key, static_cast<int64_t>(val), f);
}

void jkv(std::ostringstream &os, const char *key, double val, bool &f) {
  if (!f)
    os << ',';
  os << '"' << key << "\":" << val;
  f = false;
}

void jkv(std::ostringstream &os, const char *key, bool val, bool &f) {
  if (!f)
    os << ',';
  os << '"' << key << "\":" << (val ? "true" : "false");
  f = false;
}

bool xstr(const std::string &json, const char *key, std::string &out) {
  std::string needle = std::string("\"") + key + "\":\"";
  auto pos = json.find(needle);
  if (pos == std::string::npos)
    return false;
  pos += needle.size();
  std::string result;
  for (size_t i = pos; i < json.size(); ++i) {
    if (json[i] == '\\' && i + 1 < json.size()) {
      ++i;
      switch (json[i]) {
      case '"':
        result += '"';
        break;
      case '\\':
        result += '\\';
        break;
      case 'n':
        result += '\n';
        break;
      case 'r':
        result += '\r';
        break;
      case 't':
        result += '\t';
        break;
      default:
        result += json[i];
        break;
      }
    } else if (json[i] == '"') {
      break;
    } else {
      result += json[i];
    }
  }
  out = std::move(result);
  return true;
}

bool xi64(const std::string &json, const char *key, int64_t &out) {
  std::string needle = std::string("\"") + key + "\":";
  auto pos = json.find(needle);
  if (pos == std::string::npos)
    return false;
  pos += needle.size();
  while (pos < json.size() && json[pos] == ' ')
    ++pos;
  char *end = nullptr;
  out = std::strtoll(json.c_str() + pos, &end, 10);
  return end != json.c_str() + pos;
}

bool xu64(const std::string &json, const char *key, uint64_t &out) {
  std::string needle = std::string("\"") + key + "\":";
  auto pos = json.find(needle);
  if (pos == std::string::npos)
    return false;
  pos += needle.size();
  while (pos < json.size() && json[pos] == ' ')
    ++pos;
  char *end = nullptr;
  out = std::strtoull(json.c_str() + pos, &end, 10);
  return end != json.c_str() + pos;
}

bool xint(const std::string &json, const char *key, int &out) {
  int64_t v = 0;
  if (!xi64(json, key, v))
    return false;
  out = static_cast<int>(v);
  return true;
}

bool xdbl(const std::string &json, const char *key, double &out) {
  std::string needle = std::string("\"") + key + "\":";
  auto pos = json.find(needle);
  if (pos == std::string::npos)
    return false;
  pos += needle.size();
  while (pos < json.size() && json[pos] == ' ')
    ++pos;
  char *end = nullptr;
  out = std::strtod(json.c_str() + pos, &end);
  return end != json.c_str() + pos;
}

bool xbool(const std::string &json, const char *key, bool &out) {
  std::string needle = std::string("\"") + key + "\":";
  auto pos = json.find(needle);
  if (pos == std::string::npos)
    return false;
  pos += needle.size();
  while (pos < json.size() && json[pos] == ' ')
    ++pos;
  if (json.compare(pos, 4, "true") == 0) {
    out = true;
    return true;
  }
  if (json.compare(pos, 5, "false") == 0) {
    out = false;
    return true;
  }
  return false;
}

std::string make_path(const std::string &cluster_id, const std::string &suffix) {
  return std::string(PATH_EXEC_PREFIX) + "." + cluster_id + "." + suffix;
}

control_cmd control_of(control_cmd::kind what) {
  control_cmd cmd;
  cmd.what = what;
  return cmd;
}

// S2c.5's refusals by name (D2, SM2-Q10).
constexpr const char *kMigrateOnPool = "migrate is not supported on a pool-attached coordinator";
constexpr const char *kExprOnPool =
    "expression submission is not supported on a pool-attached coordinator";

// `opts` with `policy`'s limits, as submit_local validates them.
execute_options with_limits(const resource_policy &policy, const execute_options &opts) {
  const process_limits validated =
      validate_limits(policy, {opts.max_steps, opts.max_time, opts.max_memory, opts.max_messages});
  execute_options out = opts;
  out.max_steps = validated.max_steps;
  out.max_time = validated.max_time;
  out.max_memory = validated.max_memory;
  out.max_messages = validated.max_messages;
  return out;
}

// A published row (S2-Q9) as ps_all lists it: the fields a row has, the rest default.
process_info info_of(const published_process &r) {
  process_info pi{};
  pi.pid = r.pid;
  pi.name = r.name;
  pi.status = r.status;
  pi.priority = r.base_priority;
  pi.effective_priority = r.effective_priority;
  pi.priority_floor = r.floor;
  pi.uid = r.uid;
  pi.gid = r.gid;
  pi.scope = r.scope;
  pi.owner = r.owner;
  pi.step_count = r.steps;
  pi.elapsed_time = r.run_seconds;
  pi.current_memory = r.memory;
  pi.peak_memory = r.peak_memory;
  pi.max_memory = r.max_memory;
  pi.max_time = r.max_time;
  pi.message_count = r.message_count;
  pi.max_messages = r.max_messages;
  pi.parent_pid = r.parent_pid;
  pi.locks_held = r.locks_held.size();
  if (!r.waits_on.empty())
    pi.waiting_on = r.waits_on;
  pi.os = r.os;
  return pi;
}

// The rows' counts by status, as a scheduler's get_stats counts its table, their steps summed.
scheduler_stats stats_of(const std::vector<process_info> &rows) {
  scheduler_stats s;
  s.total_processes = static_cast<int>(rows.size());
  for (const process_info &pi : rows) {
    s.total_steps += pi.step_count;
    switch (pi.status) {
    case process_status::running:
      ++s.running;
      break;
    case process_status::ready:
      ++s.ready;
      break;
    case process_status::paused:
      ++s.paused;
      break;
    case process_status::terminated:
      ++s.terminated;
      break;
    case process_status::killed:
      ++s.killed;
      break;
    case process_status::failed:
      ++s.failed;
      break;
    default:
      break;
    }
  }
  return s;
}

std::string what_of(std::exception_ptr e) {
  try {
    std::rethrow_exception(e);
  } catch (const std::exception &x) {
    return x.what();
  } catch (...) {
    return "unknown exception";
  }
}

} // anonymous namespace

// ===========================================================================
// Construction / destruction
// ===========================================================================

// S2c.5 (S2-Q14, td 4.12, AR-7): a pool-attached coordinator's jobs. They run under owner
// "coordinator:<node>" in a spawn set's job groups (spawn_set.h: placed by the fewest live
// processes, driven attached on the attaching thread) or, per job, in an exec_group of their own,
// attached on that thread too and destroyed once its processes ended and were reaped. The
// attaching thread alone changes the groups (attach_pool, service_jobs, detach_pool): it services,
// reaps and tears them down outside their pumps, under their tokens (exec_pool::with_group). Any
// thread submits (spawn_set::spawn places from any thread; an own-group job off the attaching
// thread is queued for service_jobs), controls (exec_router::post_control) and reads (the groups'
// published rows through their handles, group_ref::visit), holding pool_mu_ shared throughout,
// except for two calls made once it is released, since each may run a host callback that calls in
// again: start_own on the attaching thread (R2a N-1) and a control's post (counted in `routing`,
// which detach_pool waits for; R2a N-2). Lock order: pool_mu_, then submit_mu (the max_processes
// check and the post it admits, so concurrent submissions don't pass one check together), then mu
// (a leaf), then the pool's own (a group_ref's lock, a spawn set's, an ingress mutex, its
// notifier's, the pool's). Nothing the coordinator posts carries a done or hook of its own, so no
// post calls back into it; and it sends no message while it holds any of these.
//
// Pool work (R2a SF-1, N-7): service_jobs, a pool callback (a deferred on_complete or a host body,
// which pump_host, wait_for_work, with_group and detach run) and a pump of one of the coordinator's
// groups (an inline on_complete, at threads 0) may run a job's callback on the attaching thread.
// There an own-group submission is queued as another thread's is, and detach_pool is refused. So
// while service_jobs runs only it changes `own`, and it holds no iterator into `own` across a call
// that runs callbacks.
struct exec_coordinator::pool_state {
  cvc::app *app = nullptr;
  std::thread::id attaching; // the thread that called attach_pool
  std::string owner;
  // The host's default job context, made once (as spawn_set makes its own): an own group's job
  // gets what a job group's gets.
  std::function<spawn_setup(const intrinsics_context &)> context;
  std::unique_ptr<cvc::spawn_set> jobs;
  std::vector<exec_group *> job_groups; // jobs->groups(), the attaching thread's
  std::vector<group_ref> job_routes;    // their handles, fixed at attach: any thread reads them
  // The attaching thread's: each own group, and per group the publish count service_jobs last
  // looked at (async_scheduler::published).
  struct own_group {
    std::unique_ptr<exec_group> group;
    std::uint64_t seen = ~std::uint64_t{0};
  };
  std::vector<own_group> own;
  std::vector<std::uint64_t> job_seen;
  std::uint64_t own_made = 0; // names
  // The attaching thread's: the job groups whose attach after a failure threw (R2a N-6), room for
  // each reserved at attach. The set still places in them (it has no way not to): service_jobs
  // attaches each again when it can and, until then, kills what is placed there.
  std::vector<exec_group *> unattached;
  // The attaching thread's: service_jobs is on its stack (pool work, below).
  bool servicing = false;
  std::mutex submit_mu;
  // Under mu: the own groups' handles (for any thread's reads), the own-group submissions queued
  // for service_jobs, those being started now (counted by max_processes until their group's
  // handle is listed), and the controls being posted outside pool_mu_ (`routed` notified when the
  // last ends).
  struct queued_job {
    std::string script;
    execute_options opts;
  };
  mutable std::mutex mu;
  std::vector<group_ref> own_routes;
  std::vector<queued_job> queued;
  std::size_t starting = 0;
  std::size_t routing = 0;
  std::condition_variable routed;
  // Tests only (pool_test_point_for_test), set on the attaching thread before another thread uses
  // the pool: called on the thread that reaches a point, with its name: "own_started" (start_own:
  // the job executed, its group not listed yet), "admission" (the max_processes check: its
  // snapshot taken), "reattach" (service_jobs, before it attaches a failed job group again: a
  // throw is the attach's) and "rows_read" (pool_rows, after each group's rows are read).
  std::function<void(const char *)> test_point;
  // Tests only (pool_pump_hook_for_test): each own group's exec_group::options::pump_hook_for_test,
  // as the job groups' (spawn_set::options).
  std::function<void(exec_group &)> pump_hook;

  bool on_attaching_thread() const noexcept { return std::this_thread::get_id() == attaching; }
  // The attaching thread: whether it is inside pool work now (above).
  bool in_pool_work() const;
  // Every group's handle: the job groups', then the own groups'. With `pending`, the own-group
  // jobs queued or being started, read in the same hold of mu, so a job that start_own's guard
  // moves from `starting` to its group's handle meanwhile is counted once (R2a SF-2).
  std::vector<group_ref> routes(std::size_t *pending = nullptr) const {
    std::vector<group_ref> out = job_routes;
    std::lock_guard<std::mutex> lock(mu);
    out.insert(out.end(), own_routes.begin(), own_routes.end());
    if (pending)
      *pending = queued.size() + starting;
    return out;
  }
  // The attaching thread, outside pool work: run `script` in a group of its own, made and attached
  // now; its pid. Consumes one `starting`, which the caller took.
  int start_own(const std::string &script, execute_options opts);
  // The attaching thread, outside its pump: destroy own group `g`, if it is one still (detached
  // first, unless take_failed did it), the steps of its jobs left added to `reaped_steps`.
  void drop_own(exec_group *g, std::atomic<std::uint64_t> &reaped_steps);
};

bool exec_coordinator::pool_state::in_pool_work() const {
  if (servicing || cvc::detail::in_pool_callback(app))
    return true;
  for (const exec_group *g : job_groups)
    if (g->pumping_here())
      return true;
  for (const own_group &o : own)
    if (o.group && o.group->pumping_here())
      return true;
  return false;
}

int exec_coordinator::pool_state::start_own(const std::string &script, execute_options opts) {
  // `starting` dropped with the group's handle listed, or on a throw. Nothing allocates there
  // (R2a N-4): the room is reserved before the execute, and no other start can take it, since
  // only this thread starts one, outside pool work.
  struct started {
    pool_state &ps;
    const group_ref *route = nullptr;
    ~started() {
      std::lock_guard<std::mutex> lock(ps.mu);
      if (route)
        ps.own_routes.push_back(*route);
      --ps.starting;
    }
  } done{*this};
  own.reserve(own.size() + 1);
  {
    std::lock_guard<std::mutex> lock(mu);
    own_routes.reserve(own_routes.size() + 1);
  }
  exec_group::options o;
  o.name = owner + ".own." + std::to_string(own_made++);
  o.owner = owner;
  o.affinity = group_affinity::any;
  o.app = app;
  o.island = false; // as a job group: a key no prefix covers goes to group 0 (S3d.0)
  o.pump_hook_for_test = pump_hook;
  auto g = std::make_unique<exec_group>(std::move(o));
  // The job's context as the spawn set makes a host's (spawn_set.h): on a view over the app's
  // root, chrooted at opts.root_path, with the group's sched, host and tracker.
  intrinsics_context view;
  view.root = &app->root();
  apply_chroot(view, app->root(), opts.root_path);
  view.uid = opts.uid;
  view.sched = &g->sched();
  view.host = &g->host();
  view.tracker = const_cast<memory_tracker *>(&g->sched().mem_tracker());
  spawn_setup setup = context(view);
  opts.env = std::move(setup.env);
  opts.keep_alive = std::move(setup.context);
  app->exec_pool().attach(*g);
  // A throw (a script that doesn't parse) destroys the group here, on its attaching thread.
  const int pid = g->execute(script, opts);
  if (setup.spawned)
    setup.spawned(pid);
  if (test_point)
    test_point("own_started");
  own.push_back({std::move(g)});
  done.route = &own.back().group->route();
  return pid;
}

void exec_coordinator::pool_state::drop_own(exec_group *g,
                                            std::atomic<std::uint64_t> &reaped_steps) {
  const auto at =
      std::find_if(own.begin(), own.end(), [&](const own_group &o) { return o.group.get() == g; });
  if (at == own.end())
    return;
  std::unique_ptr<exec_group> held = std::move(at->group);
  {
    std::lock_guard<std::mutex> lock(mu);
    const auto r = std::find(own_routes.begin(), own_routes.end(), held->route());
    if (r != own_routes.end())
      own_routes.erase(r);
  }
  own.erase(at);                  // before the detach, which runs the group's queued callbacks
  app->exec_pool().detach(*held); // nothing when take_failed detached it
  // The steps of the jobs left (a failed group's, killed), which its teardown reaps uncounted, are
  // added now (skeptic F-F): nothing pumps it, and its handle is out of routes(), so pool_stats
  // counts none of them both here and in its rows.
  try {
    app->exec_pool().with_group(*held, [&] {
      for (const process_info &info : held->sched().list_processes())
        reaped_steps.fetch_add(info.step_count, std::memory_order_release);
    });
  } catch (...) {
    // Its token held by another thread's drain (a kill_owner's): those steps go uncounted.
  }
  held.reset(); // its teardown kills and reaps what is left
}

void pool_test_point_for_test(exec_coordinator &c, std::function<void(const char *)> fn) {
  // Under pool_mu_ held exclusively, so a test may also use the call to find a shared hold in
  // progress. A point set is kept until cleared: a call never replaces one another thread runs.
  std::unique_lock<std::shared_mutex> lock(c.pool_mu_);
  if (c.pool_ && static_cast<bool>(fn) != static_cast<bool>(c.pool_->test_point))
    c.pool_->test_point = std::move(fn);
}

void pool_pump_hook_for_test(exec_coordinator &c, std::function<void(exec_group &)> fn) {
  // Before attach_pool, on the thread that calls it: attach_pool gives it to the groups it makes.
  c.pool_pump_hook_ = std::move(fn);
}

exec_coordinator::exec_coordinator() = default;

exec_coordinator::~exec_coordinator() {
  // S2c.5: on the attaching thread, outside pool work (exec_coordinator.h). Elsewhere detach_pool
  // throws; a destructor can't, so it aborts there, as ~exec_group does inside its own pump.
  const pool_state *ps = nullptr;
  {
    std::shared_lock<std::shared_mutex> attached(pool_mu_);
    ps = pool_.get();
  }
  if (ps && !ps->on_attaching_thread()) {
    std::fputs("exec_coordinator: destroyed off its pool's attaching thread\n", stderr);
    std::fflush(stderr);
    std::abort();
  }
  if (ps && ps->in_pool_work()) {
    std::fputs("exec_coordinator: destroyed inside service_jobs, a pool callback or a pump of its "
               "groups\n",
               stderr);
    std::fflush(stderr);
    std::abort();
  }
  if (running_)
    stop();
  detach_pool();  // S2c.5: after stop(), on the attaching thread; nothing with no pool attached
  alive_.reset(); // what is still queued on the scheduler finds the coordinator gone
}

void exec_coordinator::attach_pool(cvc::app &app, int groups) {
  if (pool_attached())
    throw std::logic_error("exec_coordinator::attach_pool: a pool is attached already");
  if (sched_)
    throw std::logic_error("exec_coordinator::attach_pool: a scheduler is attached");
  auto ps = std::make_unique<pool_state>();
  ps->app = &app;
  ps->attaching = std::this_thread::get_id();
  ps->owner = "coordinator:" + node_id_;
  ps->context = make_spawn_context();
  // The set builds the app's pool, makes the job groups and attaches them here; a second set for
  // the owner (another coordinator of this node id on the app) throws.
  cvc::spawn_set::options so;
  so.groups = groups;
  so.how = cvc::spawn_set::drive::attached;
  so.pump_hook_for_test = pool_pump_hook_;
  ps->pump_hook = pool_pump_hook_;
  ps->jobs = std::make_unique<cvc::spawn_set>(app, ps->owner, std::move(so));
  ps->job_groups = ps->jobs->groups();
  for (exec_group *g : ps->job_groups)
    ps->job_routes.push_back(g->route());
  ps->job_seen.assign(ps->job_groups.size(), ~std::uint64_t{0});
  ps->unattached.reserve(ps->job_groups.size()); // service_jobs' push never allocates
  std::unique_lock<std::shared_mutex> lock(pool_mu_);
  pool_ = std::move(ps);
  pool_on_.store(true, std::memory_order_release);
}

bool exec_coordinator::pool_attached() const noexcept {
  return pool_on_.load(std::memory_order_acquire);
}

bool exec_coordinator::service_jobs() {
  // The attaching thread's call (skeptic F-C): refused elsewhere, where pool_ may change meanwhile,
  // so it is read under pool_mu_. Only the attaching thread changes it, so it uses it unlocked.
  pool_state *ps = nullptr;
  {
    std::shared_lock<std::shared_mutex> attached(pool_mu_);
    ps = pool_.get();
    if (ps && !ps->on_attaching_thread())
      throw std::logic_error("exec_coordinator::service_jobs: not the attaching thread");
  }
  if (!ps)
    return false;
  // Nothing inside pool work (skeptic F-A): a job's callback that calls it waits for the next call.
  // A pass inside another would start own groups inside a pump (K-2, the job lost) or destroy one
  // the outer pass is reaping; the outer pass, or the next, does the work.
  if (ps->in_pool_work())
    return false;
  cvc::exec_pool &pool = ps->app->exec_pool();
  bool did = false;
  // Pool work until it returns (the pool_state comment): a job's callback run here queues its
  // own-group submissions and can't detach the pool.
  struct servicing_scope {
    bool &flag;
    const bool outer;
    ~servicing_scope() { flag = outer; }
  } servicing{ps->servicing, std::exchange(ps->servicing, true)};

  // The groups pumped here (caller-pumped: threads 0, deterministic mode) and this thread's host
  // queue served: spawn_set::service()'s pass, widened to the own groups, with its result.
  if (pool.deterministic()) {
    did = pool.pump_host(0.0) || did;
  } else {
    for (std::size_t i = 0, n = ps->job_groups.size() + ps->own.size(); i < n; ++i) {
      if (!pool.pump_host(0.0))
        break;
      did = true;
    }
  }

  // Every ended process of `s` reaped, under its token. Its steps are counted once the reap has
  // taken it out of the directory, which pool_stats reads after the count (R2b SF-3).
  const auto reap_finished = [&](async_scheduler &s) {
    for (const process_info &info : s.list_processes())
      if (is_finished(info.status) && s.reap(info.pid))
        pool_reaped_steps_.fetch_add(info.step_count, std::memory_order_release);
  };

  // The groups whose pump failed (their processes killed with "internal error"), detached by
  // take_failed: an own group is dropped; a job group is logged, counted and attached again, so
  // its placements (it has the fewest live processes now) are pumped (never a crash). take_failed
  // returns every failed group attached on this thread: one of the host's own is logged and left
  // detached (a host attaches no other group on the coordinator's attaching thread).
  for (exec_group *failed : pool.take_failed()) {
    did = true;
    if (std::any_of(ps->own.begin(), ps->own.end(),
                    [&](const pool_state::own_group &o) { return o.group.get() == failed; })) {
      ps->drop_own(failed, pool_reaped_steps_);
      continue;
    }
    if (std::find(ps->job_groups.begin(), ps->job_groups.end(), failed) == ps->job_groups.end()) {
      ps->app->log(1, "exec_coordinator '" + node_id_ + "': group '" + failed->opts().name +
                          "' failed on the coordinator's attaching thread; it is not one of its "
                          "job groups, and is left detached");
      continue;
    }
    {
      std::lock_guard<std::mutex> lock(stats_mu_);
      ++stats_.job_groups_failed;
    }
    std::string note = "exec_coordinator '" + node_id_ + "': job group '" + failed->opts().name +
                       "' failed; its jobs were killed, and it takes new ones";
    try {
      if (ps->test_point)
        ps->test_point("reattach");
      pool.attach(*failed);
    } catch (...) {
      ps->unattached.push_back(failed); // reserved
      note = "exec_coordinator '" + node_id_ + "': job group '" + failed->opts().name +
             "' failed, and attaching it again threw (" + what_of(std::current_exception()) +
             "): what is placed there is killed until it attaches";
    }
    ps->app->log(1, note);
  }

  // R2a N-6: a job group whose attach threw, which the set still places in and nothing pumps:
  // attached again once that works; until then what is placed there is made (its spawn entries
  // drained), killed and reaped here, under its token, so no job waits on it.
  for (std::size_t i = 0; i < ps->unattached.size();) {
    exec_group &g = *ps->unattached[i];
    try {
      if (ps->test_point)
        ps->test_point("reattach");
      pool.attach(g);
      ps->unattached.erase(ps->unattached.begin() + static_cast<std::ptrdiff_t>(i));
      ps->app->log(1, "exec_coordinator '" + node_id_ + "': job group '" + g.opts().name +
                          "' is attached again");
      did = true;
      continue;
    } catch (...) {
    }
    std::size_t killed = 0;
    try {
      pool.with_group(g, [&] {
        async_scheduler &s = g.sched();
        try {
          s.drain_ingress();
        } catch (...) {
          // What it applied is killed below; the rest is drained at the next service_jobs.
        }
        for (const process_info &info : s.list_processes())
          if (!is_finished(info.status) &&
              s.kill(info.pid, "its job group is not attached: its pump failed, and attaching "
                               "it again threw"))
            ++killed;
        reap_finished(s);
      });
    } catch (...) {
      // Its token held elsewhere (a kill_owner's drain): tried again at the next service_jobs.
    }
    if (killed > 0) {
      did = true;
      ps->app->log(1, "exec_coordinator '" + node_id_ + "': killed " + std::to_string(killed) +
                          " job(s) placed in job group '" + g.opts().name +
                          "', which is not attached");
    }
    ++i;
  }

  // The own-group submissions queued (by other threads, or by callbacks in pool work), each in a
  // group made now; those queued while this loop runs wait for the next service_jobs.
  std::size_t left = 0;
  {
    std::lock_guard<std::mutex> lock(ps->mu);
    left = ps->queued.size();
  }
  for (; left > 0; --left) {
    pool_state::queued_job job;
    {
      std::lock_guard<std::mutex> lock(ps->mu);
      if (ps->queued.empty())
        break;
      job = std::move(ps->queued.front());
      ps->queued.erase(ps->queued.begin());
      ++ps->starting; // counted on until its group is listed
    }
    did = true;
    try {
      ps->start_own(job.script, std::move(job.opts));
    } catch (...) {
      ps->app->log(1, "exec_coordinator '" + node_id_ +
                          "': a queued own-group job: " + what_of(std::current_exception()));
    }
  }

  // The ended jobs reaped, under each group's token, in a group whose published rows (S2-Q9) show
  // one the directory still has there; looked at once per publish of the group. An own group left
  // with no process is destroyed. with_group and drop_own's detach run callbacks: no iterator into
  // `own` is held across them (R2a SF-1).
  const exec_directory &dir = ps->app->exec_router().directory();
  // Whether `g`'s rows show an ended job, once per publish (`seen`); runs no callback.
  const auto ended = [&](exec_group &g, std::uint64_t &seen) {
    async_scheduler &s = g.sched();
    const std::uint64_t publishes = s.published().publishes;
    if (publishes == seen)
      return false;
    seen = publishes;
    for (const published_process &r : s.published_rows()) {
      if (!is_finished(r.status))
        continue;
      const std::optional<directory_entry> e = dir.find(r.pid);
      if (e && e->group == g.route())
        return true;
    }
    return false;
  };
  // Reap `g`'s ended jobs; whether it has no process left.
  const auto reap = [&](exec_group &g) {
    did = true;
    bool empty = false;
    pool.with_group(g, [&] {
      async_scheduler &s = g.sched();
      reap_finished(s);
      empty = s.process_count() == 0 && s.live_processes() == 0;
    });
    return empty;
  };
  for (std::size_t i = 0; i < ps->job_groups.size(); ++i)
    if (ended(*ps->job_groups[i], ps->job_seen[i]))
      reap(*ps->job_groups[i]);
  std::vector<exec_group *> owns; // by pointer, each found again in `own` before it is used
  owns.reserve(ps->own.size());
  for (const pool_state::own_group &o : ps->own)
    owns.push_back(o.group.get());
  for (exec_group *g : owns) {
    const auto at = std::find_if(ps->own.begin(), ps->own.end(),
                                 [&](const auto &o) { return o.group.get() == g; });
    if (at == ps->own.end() || !ended(*g, at->seen))
      continue;
    if (reap(*g))
      ps->drop_own(g, pool_reaped_steps_);
  }
  return did;
}

void exec_coordinator::detach_pool() {
  // The attaching thread's call (skeptic F-C), as service_jobs' is: refused elsewhere, before
  // anything is torn down. Only the attaching thread changes pool_: past the check, it reads it
  // unlocked.
  {
    std::shared_lock<std::shared_mutex> attached(pool_mu_);
    const pool_state *const live = pool_.get();
    if (!live)
      return;
    if (!live->on_attaching_thread())
      throw std::logic_error("exec_coordinator::detach_pool: not the attaching thread");
  }
  // Refused in pool work (R2a N-7, U-1), before anything is torn down: the teardown would take a
  // token the caller holds, or destroy a group inside its own callback or pump, and service_jobs
  // would go on with a freed pool_state.
  if (pool_->in_pool_work())
    throw std::logic_error("exec_coordinator::detach_pool: inside service_jobs, a pool callback "
                           "or a pump of the coordinator's groups; call it outside them");
  std::unique_ptr<pool_state> ps;
  {
    // Exclusive: waits for the submissions, controls and reads in progress on other threads.
    std::unique_lock<std::shared_mutex> lock(pool_mu_);
    if (!pool_)
      return;
    ps = std::move(pool_);
    pool_on_.store(false, std::memory_order_release);
  }
  {
    // And for the controls posted after their pool_mu_ was released (route_control), so no thread
    // uses the app for this coordinator once this returns.
    std::unique_lock<std::mutex> lock(ps->mu);
    ps->routed.wait(lock, [&] { return ps->routing == 0; });
  }
  // No thread reaches the groups now. The set first closed (a job's spawn-isolated raises), its
  // groups no longer driven; then the own groups, last made first; then the set's groups (the
  // spawn set's teardown). Each group's teardown kills and reaps its processes, so no job is
  // left; the own-group submissions still queued are dropped.
  ps->jobs->retire();
  while (!ps->own.empty())
    ps->own.pop_back();
  ps->jobs.reset();
}

submit_result exec_coordinator::submit(const std::string &script, const execute_options &opts,
                                       job_group where) {
  if (!pool_attached())
    return submit(script, opts); // with a scheduler (or none) `where` is ignored
  if (is_leader_ || leader_node_id().empty())
    return submit_pool(script, opts, where);
  return forward_submit(script, opts, where == job_group::own);
}

submit_result exec_coordinator::submit_pool(const std::string &script, const execute_options &opts,
                                            job_group where) {
  // Validated as submit_local validates: the limits, the floor, max_processes.
  const resource_policy policy = policy_snapshot();
  execute_options v = with_limits(policy, opts);
  apply_priority_floor(policy, v);

  std::shared_lock<std::shared_mutex> attached(pool_mu_);
  pool_state *const ps = pool_.get();
  if (!ps)
    return {-1, false, "no scheduler attached", ""}; // detached meanwhile
  v.owner = ps->owner;
  // An own group is made here only on the attaching thread outside pool work (the pool_state
  // comment; R2a SF-1); elsewhere the job is queued for service_jobs.
  const bool start_here =
      where == job_group::own && ps->on_attaching_thread() && !ps->in_pool_work();
  int pid = -1;
  {
    std::lock_guard<std::mutex> admit(ps->submit_mu);
    if (policy.max_processes > 0) {
      // The live processes of every group (spawn entries posted and not yet applied included),
      // with the own-group jobs queued or being started (taken with the handles, R2a SF-2).
      std::size_t live = 0;
      const std::vector<group_ref> all = ps->routes(&live);
      if (ps->test_point)
        ps->test_point("admission");
      for (const group_ref &r : all)
        r.visit([&](async_scheduler &s) { live += s.live_processes(); });
      if (live >= static_cast<std::size_t>(policy.max_processes)) {
        std::lock_guard<std::mutex> lk(stats_mu_);
        ++stats_.submissions_received;
        ++stats_.submissions_rejected;
        return {-1, false, "max_processes limit reached", node_id_};
      }
    }
    if (where == job_group::shared) {
      pid = ps->jobs->spawn(script, v, nil_value());
    } else {
      std::lock_guard<std::mutex> lock(ps->mu);
      if (start_here)
        ++ps->starting;
      else
        ps->queued.push_back({script, std::move(v)});
    }
  }
  // An own group, made on the attaching thread now; elsewhere the job waits for the next
  // service_jobs and the result is pending, as a forwarded submission's is. Made after pool_mu_ is
  // released (R2a N-1): its execute's with_group may run host callbacks, which may submit or route
  // a control (pool_mu_ shared, taken again) or detach the pool (refused: pool work). Safe
  // unlocked: only the attaching thread, this one, frees ps, in detach_pool, which a callback here
  // can't reach.
  if (start_here) {
    attached.unlock();
    pid = ps->start_own(script, std::move(v));
  }
  {
    std::lock_guard<std::mutex> lk(stats_mu_);
    ++stats_.submissions_received;
    ++stats_.submissions_accepted;
  }
  if (where == job_group::own && !start_here)
    return {-1, true, "", node_id_};
  return {pid, true, "", node_id_};
}

submit_result exec_coordinator::forward_submit(const std::string &script,
                                               const execute_options &opts, bool own_group) {
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "action", std::string("submit"), f);
  jkv(os, "script", script, f);
  jkv(os, "name", opts.name, f);
  jkv(os, "priority", opts.priority, f);
  if (opts.priority_floor)
    jkv(os, "priority_floor", *opts.priority_floor, f);
  jkv(os, "uid", opts.uid, f);
  jkv(os, "gid", opts.gid, f);
  jkv(os, "max_steps", opts.max_steps, f);
  jkv(os, "max_time", opts.max_time, f);
  jkv(os, "max_memory", opts.max_memory, f);
  jkv(os, "max_messages", opts.max_messages, f);
  jkv(os, "reply_node", node_id_, f);
  if (own_group)
    jkv(os, "own_group", true, f); // S2c.5: the leader runs it in a group of its own
  os << '}';

  send_message(make_path(cluster_id_, "submit"), MIME_EXEC_SUBMIT, os.str());

  // For forwarded submissions, we return a pending result
  return {-1, true, "", leader_node_id()};
}

bool exec_coordinator::route_control(int pid, control_cmd cmd) {
  if (sched_)
    return sched_->post_control(pid, std::move(cmd));
  // On a pool: the app's directory finds the job's group, a moved job's included, and the router
  // posts it there. Only this node's jobs: the directory spans the whole app.
  pool_state *ps = nullptr;
  exec_router *router = nullptr;
  {
    std::shared_lock<std::shared_mutex> attached(pool_mu_);
    ps = pool_.get();
    if (!ps)
      return false;
    router = &ps->app->exec_router();
    const std::optional<directory_entry> e = router->directory().find(pid);
    if (!e || e->owner != ps->owner)
      return false;
    std::lock_guard<std::mutex> lock(ps->mu);
    ++ps->routing;
  }
  // Posted once pool_mu_ is released (R2a N-2): a moved-away pid's forwarder is a host callback,
  // which may call in again (a bus message delivered at once). detach_pool waits for `routing` to
  // fall to 0 before ps goes, and the app outlives the attachment (attach_pool), so the router and
  // ps live until the post returns.
  struct routed {
    pool_state &ps;
    ~routed() {
      std::lock_guard<std::mutex> lock(ps.mu);
      if (--ps.routing == 0)
        ps.routed.notify_all(); // under mu: the waiter frees ps only once mu is released
    }
  } done{*ps};
  return router->post_control(pid, std::move(cmd));
}

bool exec_coordinator::pool_stats(std::vector<process_info> &rows, scheduler_stats &out) const {
  // The reaped jobs' steps first, then the rows (R2b SF-3): service_jobs counts a job's steps once
  // its reap has taken it out of the directory, and pool_rows lists only what the directory
  // places, so a job reaped meanwhile is counted in neither, never in both; a failed own group's
  // jobs are counted as it is dropped (drop_own). The high-water mark hides only a dip: that one,
  // and a job's moving out of these groups, whose steps total_steps loses (it stays flat until the
  // others' steps make them up). total_steps never falls, as get_stats' never does.
  const std::uint64_t reaped = pool_reaped_steps_.load(std::memory_order_acquire);
  if (!pool_rows(rows))
    return false;
  out = stats_of(rows);
  const std::uint64_t total = out.total_steps + reaped;
  std::uint64_t seen = pool_steps_seen_.load(std::memory_order_relaxed);
  while (seen < total &&
         !pool_steps_seen_.compare_exchange_weak(seen, total, std::memory_order_relaxed)) {
  }
  out.total_steps = std::max(seen, total);
  return true;
}

bool exec_coordinator::pool_rows(std::vector<process_info> &out) const {
  std::shared_lock<std::shared_mutex> attached(pool_mu_);
  const pool_state *const ps = pool_.get();
  if (!ps)
    return false;
  // Each group's rows of this node's owner (its any-thread read, never its table), one per job:
  // the rule of exec_router::owner_rows (exec_control.cpp), repeated here. A job moving between two
  // of the groups always has a row in one of them (post_adopt writes the target's arriving row
  // before the directory names the target and before the source can publish again), but a read of
  // the groups one by one can miss it (the target read first, then the move and the source's
  // republish, then the source): so the groups are read twice, routes() taken again. Each pid the
  // directory still places in a group read is listed once, from that group, else (mid-move, its
  // row there not read) from the lowest group id that has one; of two reads of one group, the
  // second. A reaped job is gone; one the directory places in no group read (moved away, or out
  // of these groups) is not listed. (A job moved twice during one call can be missed.)
  const exec_directory &dir = ps->app->exec_router().directory();
  struct found {
    published_process row;
    group_ref group;
  };
  std::vector<found> rows;
  std::vector<group_ref> read;
  for (int pass = 0; pass < 2; ++pass)
    for (const group_ref &r : ps->routes()) {
      std::vector<published_process> got;
      if (!r.visit([&](async_scheduler &s) { got = s.published_rows(); }))
        continue; // torn down meanwhile
      if (ps->test_point)
        ps->test_point("rows_read");
      read.push_back(r);
      for (published_process &row : got)
        if (row.owner == ps->owner)
          rows.push_back({std::move(row), r});
    }
  // Outside every visit: the directory's shard mutex is a leaf.
  std::stable_sort(rows.begin(), rows.end(),
                   [](const found &a, const found &b) { return a.row.pid < b.row.pid; });
  for (auto at = rows.begin(); at != rows.end();) {
    const auto end = std::find_if(at, rows.end(),
                                  [pid = at->row.pid](const found &f) { return f.row.pid != pid; });
    const std::optional<directory_entry> e = dir.find(at->row.pid);
    if (e && e->group && std::find(read.begin(), read.end(), e->group) != read.end()) {
      const found *pick = &*at;
      for (auto f = std::next(at); f != end; ++f) {
        const bool placed = f->group == e->group, pick_placed = pick->group == e->group;
        if (placed != pick_placed ? placed : f->group.id() <= pick->group.id())
          pick = &*f;
      }
      out.push_back(info_of(pick->row));
    }
    at = end;
  }
  return true;
}

// ===========================================================================
// Wiring
// ===========================================================================

void exec_coordinator::attach_scheduler(scheduler *sched) {
  if (pool_attached())
    throw std::logic_error("exec_coordinator::attach_scheduler: a pool is attached");
  sched_ = sched;
}

void exec_coordinator::attach_shard(cvc::state_cluster_shard *shard) { shard_ = shard; }

void exec_coordinator::attach_membership(cvc::state_cluster_membership *m) { membership_ = m; }

void exec_coordinator::attach_message_bus(cvc::state_message_bus *bus) { bus_ = bus; }

void exec_coordinator::set_resource_policy(const resource_policy &p) {
  std::lock_guard lk(remote_mu_);
  policy_ = p;
}

resource_policy exec_coordinator::policy_snapshot() const {
  std::lock_guard lk(remote_mu_);
  return policy_;
}

bool exec_coordinator::post_entry(std::function<void(exec_coordinator &, scheduler &)> body) {
  if (!sched_)
    return false;
  // Applied on the scheduler's thread between its steps. The entry holds the token weakly, never
  // a bare this: the scheduler may apply it, or drop it, after the coordinator is gone.
  control_cmd cmd = control_of(control_cmd::kind::query);
  cmd.query = [alive = std::weak_ptr<exec_coordinator *>(alive_), s = sched_,
               body = std::move(body)](scheduler_base &) {
    const std::shared_ptr<exec_coordinator *> self = alive.lock();
    if (!self)
      return;
    try {
      body(**self, *s);
    } catch (...) {
      // An entry must not throw (post_control): what a body lets escape (a send that failed) is
      // dropped, as the bus drops what a subscriber throws.
    }
  };
  return sched_->post_control(-1, std::move(cmd));
}

void exec_coordinator::set_config(const config &cfg) { cfg_ = cfg; }

void exec_coordinator::set_node_id(const std::string &id) { node_id_ = id; }

void exec_coordinator::set_cluster_id(const std::string &id) { cluster_id_ = id; }

// ===========================================================================
// Lifecycle
// ===========================================================================

void exec_coordinator::start() {
  if (running_)
    return;
  if (!bus_)
    throw std::runtime_error("exec_coordinator: message bus required");
  if (!sched_ && !pool_attached())
    throw std::runtime_error("exec_coordinator: scheduler required");

  // Subscribe to all state_exec messages
  std::string prefix = std::string(PATH_EXEC_PREFIX);
  bus_sub_id_ = bus_->subscribe(prefix, [this](const cvc::state_message &m) { on_message(m); });

  running_ = true;

  // If no leader known, start election. leader_mu_ is released first: the announcement goes
  // through the bus, which hands it to its subscribers with its own lock held, and a victory
  // delivered there (on this thread or another) takes leader_mu_ in accept_leader.
  bool no_leader;
  {
    std::lock_guard lk(leader_mu_);
    no_leader = leader_node_id_.empty();
  }
  if (no_leader)
    start_election();
}

void exec_coordinator::stop() {
  if (!running_)
    return;
  running_ = false;

  if (bus_ && bus_sub_id_) {
    bus_->unsubscribe(bus_sub_id_);
    bus_sub_id_ = 0;
  }

  is_leader_ = false;
  election_in_progress_ = false;
}

// ===========================================================================
// Election protocol (Step 28)
// ===========================================================================

std::string exec_coordinator::leader_node_id() const {
  std::lock_guard lk(leader_mu_);
  return leader_node_id_;
}

void exec_coordinator::request_election() { start_election(); }

void exec_coordinator::start_election() {
  // The start first: handle_heartbeat reads it only after it sees the election in progress.
  election_start_ticks_.store(std::chrono::steady_clock::now().time_since_epoch().count(),
                              std::memory_order_relaxed);
  election_in_progress_ = true;

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.elections_initiated;
  }

  // Send election announcement
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "type", std::string("election-start"), f);
  jkv(os, "node_id", node_id_, f);
  jkv(os, "priority", cfg_.election_priority, f);
  auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
  jkv(os, "timestamp", static_cast<int64_t>(ts), f);
  os << '}';

  send_message(make_path(cluster_id_, "election"), MIME_EXEC_ELECTION, os.str());
}

void exec_coordinator::declare_victory() {
  {
    std::lock_guard lk(leader_mu_);
    leader_node_id_ = node_id_;
  }
  is_leader_ = true;
  election_in_progress_ = false;

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.elections_won;
  }

  // Broadcast victory
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "type", std::string("election-victory"), f);
  jkv(os, "node_id", node_id_, f);
  os << '}';

  send_message(make_path(cluster_id_, "election"), MIME_EXEC_ELECTION, os.str());
}

void exec_coordinator::accept_leader(const std::string &new_leader) {
  {
    std::lock_guard lk(leader_mu_);
    leader_node_id_ = new_leader;
  }
  is_leader_ = (new_leader == node_id_);
  election_in_progress_ = false;
}

void exec_coordinator::handle_election(const cvc::state_message &msg) {
  const auto &json = msg.string_value;
  std::string type, sender;
  xstr(json, "type", type);
  xstr(json, "node_id", sender);

  if (type == "election-start") {
    if (sender == node_id_)
      return; // ignore own start messages

    int sender_pri = 0;
    xint(json, "priority", sender_pri);

    // Bully protocol: respond if we have higher priority or higher node_id
    bool we_win = (cfg_.election_priority > sender_pri) ||
                  (cfg_.election_priority == sender_pri && node_id_ > sender);

    if (we_win) {
      // Send alive (we're taking over)
      std::ostringstream os;
      os << '{';
      bool f = true;
      jkv(os, "type", std::string("election-alive"), f);
      jkv(os, "node_id", node_id_, f);
      jkv(os, "priority", cfg_.election_priority, f);
      os << '}';

      send_message(make_path(cluster_id_, "election"), MIME_EXEC_ELECTION, os.str());

      // Start our own election
      if (!election_in_progress_) {
        start_election();
      }
    }
  } else if (type == "election-alive") {
    if (sender == node_id_)
      return; // ignore own alive messages

    int sender_pri = 0;
    xint(json, "priority", sender_pri);

    // A higher-priority node is alive — stand down
    bool they_win = (sender_pri > cfg_.election_priority) ||
                    (sender_pri == cfg_.election_priority && sender > node_id_);
    if (they_win) {
      election_in_progress_ = false;
    }
  } else if (type == "election-victory") {
    accept_leader(sender);
  }
}

void exec_coordinator::on_membership_event(int kind, const std::string &nid) {
  // kind: 0=joined, 1=suspect, 2=dead, 3=evicted
  if (kind >= 2) { // dead or evicted
    std::string current_leader;
    {
      std::lock_guard lk(leader_mu_);
      current_leader = leader_node_id_;
    }
    if (nid == current_leader) {
      // Leader died — trigger re-election
      start_election();
    }

    // Clean up remote state for dead node
    {
      std::lock_guard lk(remote_mu_);
      remote_stats_.erase(nid);
      remote_procs_.erase(nid);
      remote_last_seen_.erase(nid);
    }
  }
}

// ===========================================================================
// Heartbeat (Step 28)
// ===========================================================================

void exec_coordinator::emit_heartbeat() {
  scheduler_stats s;
  if (sched_) {
    s = sched_->get_stats();
  } else {
    std::vector<process_info> rows; // S2c.5: on a pool, the jobs' published rows (S2-Q9)
    if (!pool_stats(rows, s))
      return;
  }

  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "node_id", node_id_, f);
  jkv(os, "is_leader", is_leader_.load(), f);
  jkv(os, "stats", serialize_scheduler_stats(s), f);
  os << '}';

  send_message(make_path(cluster_id_, "heartbeat"), MIME_EXEC_HEARTBEAT, os.str());

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.heartbeats_sent;
  }
}

void exec_coordinator::handle_heartbeat(const cvc::state_message &msg) {
  const auto &json = msg.string_value;
  std::string sender;
  xstr(json, "node_id", sender);
  if (sender == node_id_)
    return;

  scheduler_stats rs;
  std::string stats_json;
  xstr(json, "stats", stats_json);
  deserialize_scheduler_stats(stats_json, rs);

  {
    std::lock_guard lk(remote_mu_);
    remote_stats_[sender] = rs;
    remote_last_seen_[sender] = std::chrono::steady_clock::now();
  }

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.heartbeats_received;
  }

  // If election is in progress and we haven't heard a victory yet,
  // check if enough time has passed to declare ourselves winner
  if (election_in_progress_) {
    const std::chrono::steady_clock::time_point start{
        std::chrono::steady_clock::duration{election_start_ticks_.load(std::memory_order_relaxed)}};
    auto elapsed = std::chrono::steady_clock::now() - start;
    if (elapsed >= cfg_.election_timeout) {
      declare_victory();
    }
  }
}

// ===========================================================================
// Status broadcast (Step 31)
// ===========================================================================

void exec_coordinator::emit_status_broadcast() {
  std::vector<process_info> procs;
  scheduler_stats s;
  if (sched_) {
    procs = sched_->list_processes();
    s = sched_->get_stats();
  } else {
    if (!pool_stats(procs, s)) // S2c.5: on a pool, the jobs' published rows (S2-Q9)
      return;
  }
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "node_id", node_id_, f);
  jkv(os, "processes", serialize_process_list(procs), f);
  jkv(os, "stats", serialize_scheduler_stats(s), f);
  os << '}';

  send_message(make_path(cluster_id_, "status"), MIME_EXEC_STATUS, os.str());

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.status_broadcasts;
  }
}

void exec_coordinator::handle_status(const cvc::state_message &msg) {
  const auto &json = msg.string_value;
  std::string sender;
  xstr(json, "node_id", sender);
  if (sender == node_id_)
    return;

  std::vector<process_info> procs;
  std::string procs_json;
  if (xstr(json, "processes", procs_json)) {
    deserialize_process_list(procs_json, procs);
  }

  scheduler_stats rs;
  std::string stats_json;
  if (xstr(json, "stats", stats_json)) {
    deserialize_scheduler_stats(stats_json, rs);
  }

  {
    std::lock_guard lk(remote_mu_);
    remote_procs_[sender] = std::move(procs);
    remote_stats_[sender] = rs;
    remote_last_seen_[sender] = std::chrono::steady_clock::now();
  }
}

// ===========================================================================
// Process submission (Step 29)
// ===========================================================================

submit_result exec_coordinator::submit(const std::string &script, const execute_options &opts) {
  if (pool_attached())
    return submit(script, opts, job_group::shared); // S2c.5
  if (!sched_)
    return {-1, false, "no scheduler attached", ""};

  // If we're the leader (or no leader known), submit locally
  bool local = is_leader_ || leader_node_id().empty();
  if (local) {
    return submit_local(*sched_, script, opts);
  }

  // Forward to leader via message
  return forward_submit(script, opts, false);
}

submit_result exec_coordinator::submit(const value_t &expr, const execute_options &opts) {
  if (pool_attached()) {
    // S2c.5: a job group takes a script only (spawn_set::spawn).
    std::lock_guard lk(stats_mu_);
    ++stats_.submissions_received;
    ++stats_.submissions_rejected;
    return {-1, false, kExprOnPool, node_id_};
  }
  if (!sched_)
    return {-1, false, "no scheduler attached", ""};

  bool local = is_leader_ || leader_node_id().empty();
  if (local) {
    return submit_local(*sched_, expr, opts);
  }

  // For remote submission of expressions, we'd need to serialize the
  // value_t. For now, convert to string representation.
  return {-1, false, "expression submission requires local leader", ""};
}

submit_result exec_coordinator::submit_local(scheduler &s, const std::string &script,
                                             const execute_options &opts) {
  // Validate against resource policy
  const resource_policy policy = policy_snapshot();
  process_limits req{opts.max_steps, opts.max_time, opts.max_memory, opts.max_messages};
  auto validated = validate_limits(policy, req);

  execute_options validated_opts = opts;
  validated_opts.max_steps = validated.max_steps;
  validated_opts.max_time = validated.max_time;
  validated_opts.max_memory = validated.max_memory;
  validated_opts.max_messages = validated.max_messages;
  apply_priority_floor(policy, validated_opts);

  // Check process count limit
  if (policy.max_processes > 0 && s.process_count() >= policy.max_processes) {
    std::lock_guard lk(stats_mu_);
    ++stats_.submissions_received;
    ++stats_.submissions_rejected;
    return {-1, false, "max_processes limit reached", node_id_};
  }

  int pid = s.execute(script, validated_opts);

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.submissions_received;
    ++stats_.submissions_accepted;
  }

  return {pid, true, "", node_id_};
}

submit_result exec_coordinator::submit_local(scheduler &s, const value_t &expr,
                                             const execute_options &opts) {
  const resource_policy policy = policy_snapshot();
  process_limits req{opts.max_steps, opts.max_time, opts.max_memory, opts.max_messages};
  auto validated = validate_limits(policy, req);

  execute_options validated_opts = opts;
  validated_opts.max_steps = validated.max_steps;
  validated_opts.max_time = validated.max_time;
  validated_opts.max_memory = validated.max_memory;
  validated_opts.max_messages = validated.max_messages;
  apply_priority_floor(policy, validated_opts);

  if (policy.max_processes > 0 && s.process_count() >= policy.max_processes) {
    std::lock_guard lk(stats_mu_);
    ++stats_.submissions_received;
    ++stats_.submissions_rejected;
    return {-1, false, "max_processes limit reached", node_id_};
  }

  int pid = s.execute(expr, validated_opts);

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.submissions_received;
    ++stats_.submissions_accepted;
  }

  return {pid, true, "", node_id_};
}

void exec_coordinator::apply_priority_floor(const resource_policy &policy, execute_options &opts) {
  if (!policy.priority_floor)
    return;
  // The policy's floor is a host's (docs/STATE_EXEC_LOCKS.md 7.2): the process gets it, or the
  // stricter floor it came with, and a better priority is clamped to it. The count is the record
  // (state_exec has no log of its own, gap G-5).
  const int floor =
      std::max(*policy.priority_floor, opts.priority_floor.value_or(*policy.priority_floor));
  opts.priority_floor = floor;
  opts.priority_floor_explicit = true;
  if (opts.priority < floor) {
    opts.priority = floor;
    std::lock_guard lk(stats_mu_);
    ++stats_.priority_clamped;
  }
}

void exec_coordinator::handle_submit(const cvc::state_message &msg) {
  const auto &json = msg.string_value;
  std::string action;
  xstr(json, "action", action);

  if (action == "submit") {
    // Only the leader processes submissions
    if (!is_leader_)
      return;

    std::string script, name, uid, gid, reply_node;
    int priority = 0;
    uint64_t max_steps = 0, max_memory = 0, max_messages = 0;
    double max_time = 0.0;

    xstr(json, "script", script);
    xstr(json, "name", name);
    xstr(json, "uid", uid);
    xstr(json, "gid", gid);
    xstr(json, "reply_node", reply_node);
    xint(json, "priority", priority);
    xu64(json, "max_steps", max_steps);
    xdbl(json, "max_time", max_time);
    xu64(json, "max_memory", max_memory);
    xu64(json, "max_messages", max_messages);

    execute_options opts;
    opts.name = std::move(name);
    opts.priority = priority;
    int floor = 0;
    if (xint(json, "priority_floor", floor))
      opts.priority_floor = floor; // the submitter's; submit_local applies this node's policy too
    opts.uid = std::move(uid);
    opts.gid = std::move(gid);
    opts.max_steps = max_steps;
    opts.max_time = max_time;
    opts.max_memory = max_memory;
    opts.max_messages = max_messages;

    // A bus thread is not the scheduler's: the submission runs in a posted entry, between the
    // scheduler's steps, and answers the requesting node from there (td 4.12).
    std::string reply_path;
    if (!reply_node.empty())
      reply_path = make_path(cluster_id_, "submit.reply." + reply_node);
    if (pool_attached()) {
      // S2c.5: on a pool any thread submits, this bus thread too; an own-group job is queued.
      bool own_group = false;
      xbool(json, "own_group", own_group);
      submit_result result;
      try {
        result = submit_pool(script, opts, own_group ? job_group::own : job_group::shared);
      } catch (const std::exception &e) {
        result = {-1, false, e.what(), node_id_};
        std::lock_guard lk(stats_mu_);
        ++stats_.submissions_received;
        ++stats_.submissions_rejected;
      }
      if (!reply_path.empty())
        send_submit_response(reply_path, result);
      return;
    }
    post_entry([script = std::move(script), opts = std::move(opts),
                reply_path = std::move(reply_path)](exec_coordinator &self, scheduler &s) {
      submit_result result;
      try {
        result = self.submit_local(s, script, opts);
      } catch (const std::exception &e) {
        // An entry must not throw (post_control): a script execute refuses is a rejection.
        result = {-1, false, e.what(), self.node_id_};
        std::lock_guard lk(self.stats_mu_);
        ++self.stats_.submissions_received;
        ++self.stats_.submissions_rejected;
      }
      if (!reply_path.empty())
        self.send_submit_response(reply_path, result);
    });
  } else if (action == "submit-response") {
    // Response from leader — the requesting node can process this
    // (e.g., update a promise). Currently tracked via stats only.
  }
}

void exec_coordinator::send_submit_response(const std::string &reply_path,
                                            const submit_result &result) {
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "action", std::string("submit-response"), f);
  jkv(os, "pid", static_cast<int64_t>(result.pid), f);
  jkv(os, "accepted", result.accepted, f);
  jkv(os, "error", result.error, f);
  jkv(os, "node_id", result.node_id, f);
  os << '}';

  send_message(reply_path, MIME_EXEC_SUBMIT, os.str());
}

// ===========================================================================
// Process migration (Step 30)
// ===========================================================================

migrate_result exec_coordinator::migrate(int pid, const std::string &target_node_id) {
  if (pool_attached()) {
    // S2c.5 (D2, SM2-Q10): refused by name until Stage M's PR E ports migrate to the pool.
    std::lock_guard lk(stats_mu_);
    ++stats_.migrations_failed;
    return {false, -1, target_node_id, kMigrateOnPool};
  }
  if (!sched_)
    return {false, -1, target_node_id, "no scheduler"};
  if (target_node_id == node_id_)
    return {false, -1, target_node_id, "cannot migrate to self"};

  // The caller need not be the scheduler's thread: the rest runs there, in one posted entry, and
  // the result says only that the migration was requested (td 4.12).
  post_entry([pid, target_node_id](exec_coordinator &self, scheduler &s) {
    self.migrate_posted(s, pid, target_node_id);
  });
  return {true, -1, target_node_id, ""};
}

void exec_coordinator::migrate_posted(scheduler &s, int pid, const std::string &target_node_id) {
  // Pause the process: one that is gone, or neither ready nor running, fails the migration. So
  // does one with channel state the process codec can't carry yet (IO-1, channel_flow.h): its
  // channel's policy, end or parked senders would stay here while it ran there.
  if (!s.channel_move_refusal(pid).empty() || !s.pause(pid)) {
    std::lock_guard lk(stats_mu_);
    ++stats_.migrations_failed;
    return;
  }

  // Serialize it and send it to the target.
  bool sent = false;
  try {
    const std::string data = serialize_process_for_migration(s, pid);
    if (!data.empty()) {
      std::ostringstream os;
      os << '{';
      bool f = true;
      jkv(os, "action", std::string("migrate-request"), f);
      jkv(os, "source_node", node_id_, f);
      jkv(os, "source_pid", static_cast<int64_t>(pid), f);
      jkv(os, "process_data", data, f);
      os << '}';
      send_message(make_path(cluster_id_, "migrate." + target_node_id), MIME_EXEC_MIGRATE,
                   os.str());
      sent = true;
    }
  } catch (...) {
    // A send that throws (a shard's transport) fails the migration; an entry must not throw
    // (post_control).
  }
  if (!sent) {
    s.resume(pid); // the pause is undone: the process runs on here
    std::lock_guard lk(stats_mu_);
    ++stats_.migrations_failed;
    return;
  }
  {
    std::lock_guard lk(stats_mu_);
    ++stats_.migrations_initiated;
  }

  // Kill the original process (migration is fire-and-forward): it is the target's now. A kill
  // that throws from its locks' release has killed it already. One that throws before killing it
  // is tried once more, and a process still alive then is left paused, never resumed, and
  // counted, rather than run here as well as on the target.
  for (int attempt = 0; attempt < 2; ++attempt) {
    try {
      s.kill(pid);
    } catch (...) {
      // an entry must not throw (post_control); whether it was killed is read below
    }
    const std::optional<process_info> pi = s.get_process_info(pid);
    if (!pi || is_finished(pi->status))
      return;
  }
  std::lock_guard lk(stats_mu_);
  ++stats_.migrations_kill_failed;
}

void exec_coordinator::handle_migrate(const cvc::state_message &msg) {
  // Only this node's: a coordinator subscribes to the whole prefix, so on a shared bus it also sees
  // the requests and acks addressed to other nodes, its own requests to them included.
  if (msg.path != make_path(cluster_id_, "migrate." + node_id_))
    return;

  const auto &json = msg.string_value;
  std::string action;
  xstr(json, "action", action);

  if (action == "migrate-request") {
    std::string source_node, process_data;
    int64_t source_pid = -1;
    xstr(json, "source_node", source_node);
    xi64(json, "source_pid", source_pid);
    xstr(json, "process_data", process_data);

    if (pool_attached()) {
      // S2c.5 (D2, SM2-Q10): refused by name, nothing ingested, until Stage M's PR E. The source
      // hears it as a failed ingest (migrate-ack, success false), with the reason.
      std::ostringstream os;
      os << '{';
      bool f = true;
      jkv(os, "action", std::string("migrate-ack"), f);
      jkv(os, "source_pid", source_pid, f);
      jkv(os, "new_pid", static_cast<int64_t>(-1), f);
      jkv(os, "target_node", node_id_, f);
      jkv(os, "success", false, f);
      jkv(os, "error", std::string(kMigrateOnPool), f);
      os << '}';
      {
        std::lock_guard lk(stats_mu_);
        ++stats_.migrations_failed;
      }
      send_message(make_path(cluster_id_, "migrate." + source_node), MIME_EXEC_MIGRATE, os.str());
      return;
    }

    // The ingest makes a process: it runs in a posted entry, on the scheduler's thread (td 4.12).
    // A request reaches here on the bus's thread, or on the source's scheduler thread when both
    // nodes share one bus in a process; it is posted either way.
    post_entry([source_node = std::move(source_node), source_pid,
                process_data = std::move(process_data)](exec_coordinator &self, scheduler &s) {
      self.ingest_posted(s, source_node, source_pid, process_data);
    });
  } else if (action == "migrate-ack") {
    // Source receives ack — update stats.
    // Skip if we sent this ack ourselves (target == self).
    std::string target_node;
    xstr(json, "target_node", target_node);
    if (target_node == node_id_)
      return;

    bool success = false;
    xbool(json, "success", success);
    if (success) {
      std::lock_guard lk(stats_mu_);
      ++stats_.migrations_completed;
    } else {
      std::lock_guard lk(stats_mu_);
      ++stats_.migrations_failed;
    }
  }
}

void exec_coordinator::ingest_posted(scheduler &s, const std::string &source_node,
                                     int64_t source_pid, const std::string &process_data) {
  int new_pid = -1;
  try {
    new_pid = ingest_migrated_process(s, process_data);
  } catch (...) {
    new_pid = -1; // an entry must not throw (post_control): the source hears it failed
  }

  // Send ack back to source
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "action", std::string("migrate-ack"), f);
  jkv(os, "source_pid", source_pid, f);
  jkv(os, "new_pid", static_cast<int64_t>(new_pid), f);
  jkv(os, "target_node", node_id_, f);
  jkv(os, "success", new_pid >= 0, f);
  os << '}';

  send_message(make_path(cluster_id_, "migrate." + source_node), MIME_EXEC_MIGRATE, os.str());

  if (new_pid >= 0) {
    std::lock_guard lk(stats_mu_);
    ++stats_.migrations_completed;
  } else {
    std::lock_guard lk(stats_mu_);
    ++stats_.migrations_failed;
  }
}

std::string exec_coordinator::serialize_process_for_migration(scheduler &s, int pid) {
  auto pi = s.get_process_info(pid);
  if (!pi)
    return {};

  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "name", pi->name, f);
  jkv(os, "priority", pi->priority, f);
  // The floor goes with the base (docs/STATE_EXEC_LOCKS.md 7.2), and whether a host gave it; the
  // target applies its own policy's floor over it.
  if (const std::optional<priority_info> prio = s.get_priority(pid)) {
    jkv(os, "priority_floor", prio->floor, f);
    jkv(os, "priority_floor_explicit", prio->floor_explicit, f);
  }
  jkv(os, "uid", pi->uid, f);
  jkv(os, "gid", pi->gid, f);
  jkv(os, "max_memory", pi->max_memory, f);
  jkv(os, "max_time", pi->max_time, f);
  jkv(os, "max_messages", pi->max_messages, f);
  jkv(os, "parent_pid", pi->parent_pid, f);
  jkv(os, "step_count", pi->step_count, f);
  jkv(os, "elapsed_time", pi->elapsed_time, f);
  // Note: full evaluator state serialization would use
  // state_value_codec::encode_evaluator_state via state tree.
  // For the coordinator-level migration message, we include the
  // process metadata. Full state goes through a state tree subtree.
  os << '}';
  return os.str();
}

int exec_coordinator::ingest_migrated_process(scheduler &s, const std::string &data) {
  if (data.empty())
    return -1;

  std::string name, uid, gid;
  int priority = 0;
  uint64_t max_memory = 0, max_messages = 0;
  double max_time = 0.0;

  xstr(data, "name", name);
  xint(data, "priority", priority);
  xstr(data, "uid", uid);
  xstr(data, "gid", gid);
  xu64(data, "max_memory", max_memory);
  xdbl(data, "max_time", max_time);
  xu64(data, "max_messages", max_messages);

  // Create a new process with the migrated metadata.
  // The actual evaluator state would be reconstructed from the
  // state tree via state_value_codec::decode_evaluator_state.
  // For now, the migrated process starts with a no-op script
  // (the state tree carries the real evaluator state).
  execute_options opts;
  opts.name = name.empty() ? "migrated" : name;
  opts.priority = priority;
  int floor = 0;
  if (xint(data, "priority_floor", floor)) { // the source's (absent from one older than the floor)
    opts.priority_floor = floor;
    // A host's there stays a host's here; a floor no host gave (the submit priority's, or one the
    // process lowered itself from) stays one the process may come back to and that clamps only
    // as such a floor does. A source older than the flag sent a host's floor.
    bool floor_explicit = true;
    xbool(data, "priority_floor_explicit", floor_explicit);
    opts.priority_floor_explicit = floor_explicit;
  }
  // The target re-applies its own floor: no better base or floor than its policy allows (PR-11).
  apply_priority_floor(policy_snapshot(), opts);
  opts.uid = uid;
  opts.gid = gid;
  opts.max_memory = max_memory;
  opts.max_time = max_time;
  opts.max_messages = max_messages;

  // Submit a minimal process — in production, restoring the full
  // evaluator_state involves decode_evaluator_state from the tree
  int pid = s.execute(std::string("nil"), opts);
  return pid;
}

// ===========================================================================
// Cross-cluster observation (Step 31)
// ===========================================================================

std::vector<cluster_process_info> exec_coordinator::ps_all() const {
  std::vector<cluster_process_info> result;

  // Local processes
  if (sched_) {
    for (const auto &pi : sched_->list_processes()) {
      result.push_back({pi, node_id_});
    }
  } else {
    // S2c.5: on a pool, the jobs' published rows (S2-Q9), any thread.
    std::vector<process_info> rows;
    if (pool_rows(rows))
      for (process_info &pi : rows)
        result.push_back({std::move(pi), node_id_});
  }

  // Remote processes from status broadcasts
  {
    std::lock_guard lk(remote_mu_);
    for (const auto &[nid, procs] : remote_procs_) {
      for (const auto &pi : procs) {
        result.push_back({pi, nid});
      }
    }
  }

  return result;
}

cluster_exec_stats exec_coordinator::cluster_stats() const {
  cluster_exec_stats result;

  if (sched_) {
    result.local = sched_->get_stats();
    result.total_processes += result.local.total_processes;
    result.total_running += result.local.running;
  } else {
    std::vector<process_info> rows; // S2c.5: on a pool, from the published rows, as ps_all
    if (pool_stats(rows, result.local)) {
      result.total_processes += result.local.total_processes;
      result.total_running += result.local.running;
    }
  }

  {
    std::lock_guard lk(remote_mu_);
    for (const auto &[nid, rs] : remote_stats_) {
      result.per_node[nid] = rs;
      result.total_processes += rs.total_processes;
      result.total_running += rs.running;
    }
  }

  return result;
}

// ===========================================================================
// Admin controls (Step 32)
// ===========================================================================

bool exec_coordinator::admin_pause(int pid, const std::string &node_id) {
  {
    std::lock_guard lk(stats_mu_);
    ++stats_.admin_commands;
  }

  // Local operation: posted, not applied here, as admin_set_priority is (td 4.12)
  if (node_id.empty() || node_id == node_id_) {
    return route_control(pid, control_of(control_cmd::kind::pause));
  }

  // Remote: send control message
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "command", std::string("pause"), f);
  jkv(os, "pid", static_cast<int64_t>(pid), f);
  jkv(os, "from", node_id_, f);
  os << '}';

  send_message(make_path(cluster_id_, "control." + node_id), MIME_EXEC_CONTROL, os.str());
  return true;
}

bool exec_coordinator::admin_resume(int pid, const std::string &node_id) {
  {
    std::lock_guard lk(stats_mu_);
    ++stats_.admin_commands;
  }

  if (node_id.empty() || node_id == node_id_) {
    return route_control(pid, control_of(control_cmd::kind::resume));
  }

  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "command", std::string("resume"), f);
  jkv(os, "pid", static_cast<int64_t>(pid), f);
  jkv(os, "from", node_id_, f);
  os << '}';

  send_message(make_path(cluster_id_, "control." + node_id), MIME_EXEC_CONTROL, os.str());
  return true;
}

bool exec_coordinator::admin_kill(int pid, const std::string &node_id) {
  {
    std::lock_guard lk(stats_mu_);
    ++stats_.admin_commands;
  }

  if (node_id.empty() || node_id == node_id_) {
    return route_control(pid, control_of(control_cmd::kind::kill));
  }

  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "command", std::string("kill"), f);
  jkv(os, "pid", static_cast<int64_t>(pid), f);
  jkv(os, "from", node_id_, f);
  os << '}';

  send_message(make_path(cluster_id_, "control." + node_id), MIME_EXEC_CONTROL, os.str());
  return true;
}

bool exec_coordinator::admin_set_priority(int pid, const std::string &node_id, int priority) {
  {
    std::lock_guard lk(stats_mu_);
    ++stats_.admin_commands;
  }

  if (node_id.empty() || node_id == node_id_) {
    // Posted, not applied here: the caller need not be the scheduler's thread (td B17).
    control_cmd cmd = control_of(control_cmd::kind::set_priority);
    cmd.value = priority;
    return route_control(pid, std::move(cmd));
  }

  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "command", std::string("set_priority"), f);
  jkv(os, "pid", static_cast<int64_t>(pid), f);
  jkv(os, "priority", priority, f);
  jkv(os, "from", node_id_, f);
  os << '}';

  send_message(make_path(cluster_id_, "control." + node_id), MIME_EXEC_CONTROL, os.str());
  return true;
}

bool exec_coordinator::admin_set_policy(const resource_policy &policy,
                                        const std::string &target_cluster) {
  {
    std::lock_guard lk(stats_mu_);
    ++stats_.admin_commands;
  }

  // Apply locally
  set_resource_policy(policy);

  // Broadcast to cluster
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "from", node_id_, f);
  jkv(os, "policy", serialize_resource_policy(policy), f);
  os << '}';

  std::string cid = target_cluster.empty() ? cluster_id_ : target_cluster;
  send_message(make_path(cid, "policy"), MIME_EXEC_POLICY, os.str());
  return true;
}

bool exec_coordinator::admin_handoff(const std::string &target_node_id) {
  if (!is_leader_)
    return false;

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.admin_commands;
  }

  // Announce handoff as a victory for the target
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "type", std::string("election-victory"), f);
  jkv(os, "node_id", target_node_id, f);
  os << '}';

  send_message(make_path(cluster_id_, "election"), MIME_EXEC_ELECTION, os.str());

  // Accept the new leader locally
  accept_leader(target_node_id);
  return true;
}

void exec_coordinator::handle_control(const cvc::state_message &msg) {
  // Only this node's: on a shared bus every coordinator sees every node's control messages, and a
  // pid names a process on each node.
  if (msg.path != make_path(cluster_id_, "control." + node_id_))
    return;

  const auto &json = msg.string_value;
  std::string command;
  xstr(json, "command", command);

  int pid = 0;
  {
    int64_t v = 0;
    xi64(json, "pid", v);
    pid = static_cast<int>(v);
  }

  // A bus thread is not the scheduler's: every command is posted and applied between its steps
  // (post_control, td 4.12), fire and forget; on a pool, routed to the job's group (S2c.5, D2).
  control_cmd cmd;
  if (command == "pause") {
    cmd = control_of(control_cmd::kind::pause);
  } else if (command == "resume") {
    cmd = control_of(control_cmd::kind::resume);
  } else if (command == "kill") {
    cmd = control_of(control_cmd::kind::kill);
  } else if (command == "send_signal") {
    cmd = control_of(control_cmd::kind::signal);
    xstr(json, "signal", cmd.signal);
  } else if (command == "set_priority") {
    cmd = control_of(control_cmd::kind::set_priority);
    if (!xint(json, "priority", cmd.value))
      return; // no priority: ignored
  } else {
    return;
  }
  route_control(pid, std::move(cmd));
}

void exec_coordinator::handle_policy(const cvc::state_message &msg) {
  const auto &json = msg.string_value;
  std::string from;
  xstr(json, "from", from);
  if (from == node_id_)
    return;

  std::string policy_json;
  if (xstr(json, "policy", policy_json)) {
    resource_policy p;
    if (deserialize_resource_policy(policy_json, p)) {
      std::lock_guard lk(remote_mu_);
      policy_ = p;
    }
  }
}

// ===========================================================================
// Message dispatch
// ===========================================================================

void exec_coordinator::on_message(const cvc::state_message &msg) {
  if (!running_)
    return;

  const auto &ct = msg.content_type.empty() ? msg.effective_content_type() : msg.content_type;

  if (ct == MIME_EXEC_ELECTION) {
    handle_election(msg);
    return;
  }
  if (ct == MIME_EXEC_HEARTBEAT) {
    handle_heartbeat(msg);
    return;
  }
  if (ct == MIME_EXEC_SUBMIT) {
    handle_submit(msg);
    return;
  }
  if (ct == MIME_EXEC_MIGRATE) {
    handle_migrate(msg);
    return;
  }
  if (ct == MIME_EXEC_CONTROL) {
    handle_control(msg);
    return;
  }
  if (ct == MIME_EXEC_STATUS) {
    handle_status(msg);
    return;
  }
  if (ct == MIME_EXEC_POLICY) {
    handle_policy(msg);
    return;
  }
}

// ===========================================================================
// Stats
// ===========================================================================

coordinator_stats exec_coordinator::stats() const {
  std::lock_guard lk(stats_mu_);
  return stats_;
}

// ===========================================================================
// Message sending helper
// ===========================================================================

void exec_coordinator::send_message(const std::string &path, const std::string &content_type,
                                    const std::string &payload) {
  auto m = cvc::state_message::make_text(path, payload, content_type);
  m.cluster_id = cluster_id_;
  // Leave origin_node_id and message_id empty for fire-and-forget
  // (dedup bypass — both empty means every admit fires).
  // Node identity is carried inside the JSON payload.

  if (shard_) {
    // Shard will stamp origin_node_id from its local_node_id
    shard_->send_message(std::move(m));
  } else if (bus_) {
    bus_->admit(m);
  }
}

// ===========================================================================
// Serialization: scheduler_stats
// ===========================================================================

std::string exec_coordinator::serialize_scheduler_stats(const scheduler_stats &s) {
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "total_processes", s.total_processes, f);
  jkv(os, "running", s.running, f);
  jkv(os, "ready", s.ready, f);
  jkv(os, "paused", s.paused, f);
  jkv(os, "terminated", s.terminated, f);
  jkv(os, "killed", s.killed, f);
  jkv(os, "failed", s.failed, f);
  jkv(os, "total_steps", s.total_steps, f);
  os << '}';
  return os.str();
}

bool exec_coordinator::deserialize_scheduler_stats(const std::string &json, scheduler_stats &s) {
  if (json.empty())
    return false;
  xint(json, "total_processes", s.total_processes);
  xint(json, "running", s.running);
  xint(json, "ready", s.ready);
  xint(json, "paused", s.paused);
  xint(json, "terminated", s.terminated);
  xint(json, "killed", s.killed);
  xint(json, "failed", s.failed);
  xu64(json, "total_steps", s.total_steps);
  return true;
}

// ===========================================================================
// Serialization: process_info
// ===========================================================================

std::string exec_coordinator::serialize_process_info(const process_info &pi) {
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "pid", pi.pid, f);
  jkv(os, "name", pi.name, f);
  jkv(os, "status", std::string(to_string(pi.status)), f);
  jkv(os, "priority", pi.priority, f);
  jkv(os, "effective_priority", pi.effective_priority, f);
  jkv(os, "priority_floor", pi.priority_floor, f);
  jkv(os, "uid", pi.uid, f);
  jkv(os, "gid", pi.gid, f);
  jkv(os, "scope", pi.scope, f);
  jkv(os, "step_count", pi.step_count, f);
  jkv(os, "elapsed_time", pi.elapsed_time, f);
  jkv(os, "current_memory", pi.current_memory, f);
  jkv(os, "peak_memory", pi.peak_memory, f);
  jkv(os, "max_memory", pi.max_memory, f);
  jkv(os, "max_time", pi.max_time, f);
  jkv(os, "message_count", pi.message_count, f);
  jkv(os, "max_messages", pi.max_messages, f);
  jkv(os, "parent_pid", pi.parent_pid, f);
  jkv(os, "locks_held", static_cast<uint64_t>(pi.locks_held), f);
  if (pi.waiting_on)
    jkv(os, "waiting_on", *pi.waiting_on, f);
  os << '}';
  return os.str();
}

bool exec_coordinator::deserialize_process_info(const std::string &json, process_info &pi) {
  if (json.empty())
    return false;
  xint(json, "pid", pi.pid);
  xstr(json, "name", pi.name);
  std::string status_str;
  if (xstr(json, "status", status_str))
    pi.status = parse_process_status(status_str);
  xint(json, "priority", pi.priority);
  // A node from before priorities sends neither: no boost, and the floor reads as the priority.
  pi.effective_priority = pi.priority;
  pi.priority_floor = pi.priority;
  xint(json, "effective_priority", pi.effective_priority);
  xint(json, "priority_floor", pi.priority_floor);
  xstr(json, "uid", pi.uid);
  xstr(json, "gid", pi.gid);
  xstr(json, "scope", pi.scope); // "" from a node that sends none
  xu64(json, "step_count", pi.step_count);
  xdbl(json, "elapsed_time", pi.elapsed_time);
  xu64(json, "current_memory", pi.current_memory);
  xu64(json, "peak_memory", pi.peak_memory);
  xu64(json, "max_memory", pi.max_memory);
  xdbl(json, "max_time", pi.max_time);
  xu64(json, "message_count", pi.message_count);
  xu64(json, "max_messages", pi.max_messages);
  xint(json, "parent_pid", pi.parent_pid);
  uint64_t held = 0;
  if (xu64(json, "locks_held", held))
    pi.locks_held = static_cast<std::size_t>(held);
  std::string waiting;
  if (xstr(json, "waiting_on", waiting))
    pi.waiting_on = std::move(waiting);
  return true;
}

// ===========================================================================
// Serialization: process list (JSON array)
// ===========================================================================

std::string exec_coordinator::serialize_process_list(const std::vector<process_info> &procs) {
  std::ostringstream os;
  os << '[';
  for (size_t i = 0; i < procs.size(); ++i) {
    if (i > 0)
      os << ',';
    os << serialize_process_info(procs[i]);
  }
  os << ']';
  return os.str();
}

bool exec_coordinator::deserialize_process_list(const std::string &json,
                                                std::vector<process_info> &out) {
  out.clear();
  if (json.empty() || json[0] != '[')
    return false;

  // Simple parser: find each { ... } block
  size_t pos = 1;
  while (pos < json.size()) {
    auto start = json.find('{', pos);
    if (start == std::string::npos)
      break;

    // Find matching closing brace (handles nested braces), skipping the strings: a name or a
    // waiting_on ("msg <channel>", "lock /<key>") may hold either brace.
    int depth = 0;
    bool in_string = false;
    size_t end = start;
    for (; end < json.size(); ++end) {
      const char c = json[end];
      if (in_string) {
        if (c == '\\')
          ++end; // the escaped character
        else if (c == '"')
          in_string = false;
      } else if (c == '"') {
        in_string = true;
      } else if (c == '{') {
        ++depth;
      } else if (c == '}') {
        --depth;
        if (depth == 0)
          break;
      }
    }
    if (depth != 0)
      break;

    process_info pi{};
    if (deserialize_process_info(json.substr(start, end - start + 1), pi)) {
      out.push_back(pi);
    }
    pos = end + 1;
  }
  return true;
}

// ===========================================================================
// Serialization: resource_policy
// ===========================================================================

std::string exec_coordinator::serialize_resource_policy(const resource_policy &p) {
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "max_time_min", p.max_time_min, f);
  jkv(os, "max_time_max", p.max_time_max, f);
  jkv(os, "max_time_default", p.max_time_default, f);
  jkv(os, "max_memory_min", p.max_memory_min, f);
  jkv(os, "max_memory_max", p.max_memory_max, f);
  jkv(os, "max_memory_default", p.max_memory_default, f);
  jkv(os, "max_messages_min", p.max_messages_min, f);
  jkv(os, "max_messages_max", p.max_messages_max, f);
  jkv(os, "max_messages_default", p.max_messages_default, f);
  jkv(os, "max_steps_min", p.max_steps_min, f);
  jkv(os, "max_steps_max", p.max_steps_max, f);
  jkv(os, "max_steps_default", p.max_steps_default, f);
  jkv(os, "max_processes", p.max_processes, f);
  jkv(os, "max_total_memory", p.max_total_memory, f);
  jkv(os, "enforce", static_cast<int64_t>(static_cast<int>(p.enforce)), f);
  if (p.priority_floor)
    jkv(os, "priority_floor", *p.priority_floor, f);
  os << '}';
  return os.str();
}

bool exec_coordinator::deserialize_resource_policy(const std::string &json, resource_policy &p) {
  if (json.empty())
    return false;
  xdbl(json, "max_time_min", p.max_time_min);
  xdbl(json, "max_time_max", p.max_time_max);
  xdbl(json, "max_time_default", p.max_time_default);
  xu64(json, "max_memory_min", p.max_memory_min);
  xu64(json, "max_memory_max", p.max_memory_max);
  xu64(json, "max_memory_default", p.max_memory_default);
  xu64(json, "max_messages_min", p.max_messages_min);
  xu64(json, "max_messages_max", p.max_messages_max);
  xu64(json, "max_messages_default", p.max_messages_default);
  xu64(json, "max_steps_min", p.max_steps_min);
  xu64(json, "max_steps_max", p.max_steps_max);
  xu64(json, "max_steps_default", p.max_steps_default);
  xint(json, "max_processes", p.max_processes);
  xu64(json, "max_total_memory", p.max_total_memory);
  int enforce_int = 0;
  if (xint(json, "enforce", enforce_int))
    p.enforce = static_cast<resource_policy::mode>(enforce_int);
  int floor = 0;
  if (xint(json, "priority_floor", floor))
    p.priority_floor = floor;
  return true;
}

} // namespace cvc::state_exec
