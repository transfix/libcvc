// A host's spawn set (Stage 3, S3-Q3, S3-Q4; spawn_set.h has the rules): its groups, made and
// driven at construction, the placement of spawn-isolated's children (detail::spawn_targets), the
// ended ring, and the teardown.
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cvc/core/app.h>
#include <cvc/core/exec_pool.h>
#include <cvc/core/spawn_set.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/detail/priority.h>
#include <cvc/state/state_exec/detail/spawn_targets.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/exec_router.h>
#include <cvc/state/state_exec/group_scheduler_ref.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/scheduler_base.h>
#include <cvc/state/state_exec/types.h>
#include <exception>
#include <iostream>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace cvc {

namespace se = cvc::state_exec;

namespace {

// A teardown note through the app (interruption held off: the teardown is noexcept), else stderr.
void note(cvc::app *app, const std::string &text) noexcept {
  try {
    if (app) {
      boost::this_thread::disable_interruption hold;
      app->log(1, text);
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
    return "unknown exception";
  }
}

// The last 1024 ended children's rows (spawn_set.h's ended ring). The children's on_end hooks
// hold it, and nothing else of the set: they run on the thread ending the child, possibly in a
// group's destructor after the group's host is gone, or after the set itself is gone.
struct ended_ring {
  static constexpr std::size_t kRows = 1024;

  // `memory`: its group's tracker's count for it at its end (ring_hook's).
  void record(const se::process &p, std::size_t memory) {
    se::published_process r;
    r.pid = p.pid;
    r.name = p.name;
    r.owner = p.owner;
    r.uid = p.uid;
    r.scope = se::process_scope(p.root_path, p.owner_root);
    r.parent_pid = p.parent_pid;
    r.status = p.status;
    r.base_priority = p.priority;
    r.effective_priority = p.priority; // ended: nothing inherited
    r.floor = se::detail::floor_of(p);
    r.steps = p.step_count();
    r.run_seconds = p.elapsed_time();
    r.memory = memory;
    std::lock_guard<std::mutex> lock(mu_);
    if (rows_.size() < kRows) {
      rows_.push_back(std::move(r));
    } else {
      rows_[next_] = std::move(r);
      next_ = (next_ + 1) % kRows;
    }
  }

  std::optional<se::published_process> find(int pid) const {
    std::lock_guard<std::mutex> lock(mu_);
    for (const se::published_process &r : rows_)
      if (r.pid == pid)
        return r;
    return std::nullopt;
  }

private:
  mutable std::mutex mu_;
  std::vector<se::published_process> rows_; // grows to kRows, then the oldest at next_ goes
  std::size_t next_ = 0;
};

// A child's on_end: its row in the ring, with its memory as its group's last row would give it
// (R2b N-6: the count of the tracker of the group it ends in), then the request's own hook. The
// tracker is the group's it was placed in, or a movable child's context's, which a move's rebind
// repoints at the adopting group's (S3-Q5). It is read, on the thread ending the child (the
// group's), only while the directory has the child: then that group's table has it. A refused
// spawn entry and an adopt that was not taken end after their entry went (async_scheduler's
// refuse_spawn and end_untabled), and a movable one's tracker may then be another group's: 0.
struct ring_hook {
  std::shared_ptr<ended_ring> ring;
  se::exec_router *router = nullptr;
  const se::memory_tracker *placed_in = nullptr; // set for each group tried (place)
  se::memory_tracker *const *follows = nullptr;  // a movable child's context's tracker
  std::function<void(const se::process &)> also;

  void operator()(const se::process &p) const {
    std::size_t memory = 0;
    try {
      if (const std::optional<se::directory_entry> e = router->directory().find(p.pid);
          e && !e->moved)
        if (const se::memory_tracker *t = follows ? *follows : placed_in)
          memory = t->current_bytes(p.pid);
    } catch (...) { // no memory for the lookup: the row has 0
    }
    ring->record(p, memory);
    if (also)
      also(p);
  }
};

} // namespace

struct spawn_set::impl final : se::detail::spawn_targets {
  // Set by the constructor (the host thread), read only after it, until the teardown's step (5).
  std::string owner_;
  drive how_ = drive::frame;
  cvc::app *app_ = nullptr;
  cvc::exec_pool *pool_ = nullptr;
  se::exec_router *router_ = nullptr;
  std::shared_ptr<std::atomic<int>> pids_;
  std::shared_ptr<se::detail::owner_gate> gate_; // the owner's, held: the one pool.kill_owner gets
  std::function<se::spawn_setup(const se::intrinsics_context &)> context_;
  // make_spawn_context()'s default, made once, so its base is shared by the set's children.
  std::function<se::spawn_setup(const se::intrinsics_context &)> default_context_;
  se::environment_ptr args_base_; // for a spawn context that gives no env: the groups' own base
  std::vector<std::unique_ptr<se::exec_group>> groups_;
  std::shared_ptr<ended_ring> ring_ = std::make_shared<ended_ring>();
  // The drive's handles (the host thread).
  std::vector<cvc::frame_group_handle> frames_;
  std::vector<se::exec_group *> attached_;
  bool retired_ = false;
  // The close and the place() calls in flight (the teardown's (1) and (2)).
  mutable std::mutex mu_;
  std::condition_variable idle_;
  std::size_t in_flight_ = 0; // under mu_
  std::atomic<bool> closed_{false};

  const std::string &owner() const noexcept override { return owner_; }
  int place(se::detail::spawn_request &&req) override;
  std::optional<se::published_process> ended(int pid) const override { return ring_->find(pid); }

  // The child's context, made on the view of `parent` (or of the host, `opts`) for `target`
  // (spawn_set.h's rules).
  se::spawn_setup make_setup(const se::intrinsics_context *parent, const se::execute_options &opts,
                             se::exec_group &target) const;
  // The teardown's (1)-(4), each step caught and logged.
  void retire() noexcept;
  // Its drive undone (the teardown's (4)).
  void undrive() noexcept;
  // The teardown's (5): the groups, last made first.
  void destroy_groups() noexcept;
};

namespace {

// place()'s count in flight, dropped on every way out; the last one out of a closed set wakes the
// teardown's wait.
struct in_flight_scope {
  std::mutex &mu;
  std::condition_variable &idle;
  std::size_t &count;
  ~in_flight_scope() {
    std::lock_guard<std::mutex> lock(mu);
    if (--count == 0)
      idle.notify_all();
  }
};

// One group tried: what is undone unless its post took the entry.
struct attempt_scope {
  se::exec_router &router;
  se::detail::owner_gate &gate;
  int pid = -1;
  bool entered = false;
  bool written = false;
  void undo() noexcept {
    if (written)
      router.directory().remove(pid);
    if (entered)
      gate.leave();
    written = entered = false;
  }
  ~attempt_scope() { undo(); }
};

se::dsl_error refusal(const std::string &owner, const std::string &why) {
  return se::dsl_error("RuntimeError", "spawn-isolated: the spawn set of '" + owner + "' " + why);
}

} // namespace

se::spawn_setup spawn_set::impl::make_setup(const se::intrinsics_context *parent,
                                            const se::execute_options &opts,
                                            se::exec_group &target) const {
  // The view: the parent's context, or a fresh one over the app's root for a host's call, with the
  // target's sched, host and tracker, a document only when it may cross threads, and no watches or
  // pins of the call in progress. Made and read here, on the parent's thread.
  se::intrinsics_context view;
  if (parent) {
    view = *parent;
    view.watches.clear();
    view.pin_scratch.clear();
  } else {
    view.root = &app_->root();
    se::apply_chroot(view, app_->root(), opts.root_path);
    view.uid = opts.uid;
  }
  view.sched = &target.sched();
  view.host = &target.host(); // built by the constructor: only read here
  // Intrinsics only read the tracker through the context.
  view.tracker = const_cast<se::memory_tracker *>(&target.sched().mem_tracker());
  if (view.document && !view.document->shared_across_threads())
    view.document = nullptr;
  if (context_)
    return context_(view);
  if (parent && parent->spawn_context)
    return parent->spawn_context(view);
  return default_context_(view);
}

int spawn_set::impl::place(se::detail::spawn_request &&req) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (closed_.load(std::memory_order_relaxed))
      throw refusal(owner_, "is closed");
    ++in_flight_;
  }
  const in_flight_scope counted{mu_, idle_, in_flight_};

  // The entry, kept across the groups tried: what does not depend on the target.
  auto pp = std::make_unique<se::posted_process>();
  pp->what = se::posted_process::kind::spawn;
  pp->script = std::move(req.script);
  pp->call = std::move(req.call);
  pp->opts = std::move(req.opts);
  pp->opts.owner = owner_;
  if (req.parent)
    pp->opts.root_path = req.parent->root_path;
  pp->opts.account = nullptr; // its own (S3-Q4)
  pp->opts.on_end = ring_hook{ring_, router_, nullptr, nullptr, std::move(pp->opts.on_end)};

  // The fewest live processes first, ties by creation order (S3-Q4 step 1); a group that refuses
  // the post gives way to the next.
  std::vector<std::pair<std::size_t, std::size_t>> order;
  order.reserve(groups_.size());
  for (std::size_t i = 0; i < groups_.size(); ++i)
    order.emplace_back(groups_[i]->sched().live_processes(), i);
  std::sort(order.begin(), order.end());

  // The args are the child's alone once it is posted (R3a F1): taken from the request, which
  // outlives this call, moved into each group's env as it is tried, and taken back when refused.
  std::optional<se::value_t> args = std::exchange(req.args, std::nullopt);
  const bool has_args = args.has_value();
  int pid = -1;
  for (const auto &candidate : order) {
    se::exec_group &target = *groups_[candidate.second];
    attempt_scope attempt{*router_, *gate_};
    if (!gate_->enter())
      throw refusal(owner_, "can't place a child: its owner is being torn down");
    attempt.entered = true;
    se::spawn_setup setup = make_setup(req.parent, pp->opts, target);
    // The tracker its end reads (ring_hook): a movable child's context is its intrinsics_context
    // (spawn_setup::movable), held by the process across moves.
    ring_hook &hook = *pp->opts.on_end.target<ring_hook>();
    hook.placed_in = &target.sched().mem_tracker();
    hook.follows = setup.movable && setup.context
                       ? &static_cast<se::intrinsics_context *>(setup.context.get())->tracker
                       : nullptr;
    // A movable child's forwarder follows it from this group (S3-Q5); make_movable wraps the
    // context, so it goes first.
    pp->opts.rebind = setup.movable ? se::make_movable(setup, target) : nullptr;
    se::environment_ptr env = std::move(setup.env);
    // `args` needs an env, and so does a function's child, whose copy's natives come from it.
    if (!env && (has_args || !pp->call.empty()))
      env = se::environment::extend(args_base_);
    if (has_args) {
      env->set("args", std::move(*args));
      args.reset();
    }
    pp->opts.env = std::move(env);
    pp->opts.keep_alive = std::move(setup.context);
    // The setup's spawned, on the target's thread once the child exists (spawn_set.h).
    if (setup.spawned)
      pp->placed = [spawned = std::move(setup.spawned)](int child, bool created) {
        if (created)
          spawned(child);
      };
    else
      pp->placed = nullptr;
    if (pid < 0)
      pid = pids_->fetch_add(1, std::memory_order_relaxed); // never used if no group takes it
    pp->pid = pid;
    attempt.pid = pid;
    router_->directory().add(pid, target.route(), owner_);
    attempt.written = true;
    pp->gate = gate_;
    if (target.sched().post_process(std::move(pp))) {
      // The target's now: it leaves the gate, and erases the entry if it refuses the child.
      attempt.entered = attempt.written = false;
      return pid;
    }
    // Refused (the target is closing): the entry is still ours, for the next group, and so are the
    // args, taken back from the env it bound them in.
    pp->gate.reset();
    if (has_args) {
      std::unordered_map<std::string, se::value_t> &bound = pp->opts.env->bindings;
      const auto it = bound.find("args");
      args = std::move(it->second);
      bound.erase(it);
    }
  }
  throw refusal(owner_, "has no group that took the child");
}

void spawn_set::impl::undrive() noexcept {
  for (cvc::frame_group_handle &h : frames_)
    h.reset();
  frames_.clear();
  for (se::exec_group *g : attached_) {
    try {
      pool_->detach(*g);
    } catch (...) {
      note(app_, "spawn_set '" + owner_ + "': detaching group '" + g->opts().name +
                     "': " + what_of(std::current_exception()));
    }
  }
  attached_.clear();
}

void spawn_set::impl::retire() noexcept {
  if (retired_)
    return;
  retired_ = true;
  // (1) closed, so new spawns raise; (2) the place() calls in flight waited for.
  {
    std::unique_lock<std::mutex> lock(mu_);
    closed_.store(true, std::memory_order_release);
    idle_.wait(lock, [this] { return in_flight_ == 0; });
  }
  // (3) unregistered, so the intrinsic no longer finds it.
  try {
    router_->unregister_spawn_targets(owner_);
  } catch (...) {
    note(app_, "spawn_set '" + owner_ + "': unregistering: " + what_of(std::current_exception()));
  }
  // (4) no longer driven.
  undrive();
}

void spawn_set::impl::destroy_groups() noexcept {
  // Taken out first: nothing reads groups_ once the set is closed and its calls are over, and a
  // child's hook that runs in a group's teardown holds only the ring.
  std::vector<std::unique_ptr<se::exec_group>> groups = std::move(groups_);
  groups_.clear();
  while (!groups.empty())
    groups.pop_back(); // each group's teardown kills and reaps its processes, refuses its entries
}

spawn_set::spawn_set(cvc::app &app, std::string owner, options opts) {
  if (owner.empty())
    throw std::invalid_argument("spawn_set: owner \"\" has no spawn set");
  se::exec_router &router = app.exec_router();
  if (router.spawn_targets_of(owner))
    throw std::logic_error("spawn_set: owner '" + owner + "' has a spawn set already");
  auto m = std::make_shared<impl>();
  m->owner_ = std::move(owner);
  m->how_ = opts.how;
  m->app_ = &app;
  m->pool_ = &app.exec_pool();
  m->router_ = &router;
  m->pids_ = app.exec_pid_source();
  m->gate_ = router.owner_gate(m->owner_);
  m->context_ = std::move(opts.context);
  if (!m->context_)
    m->default_context_ = se::make_spawn_context();
  m->args_base_ = se::frozen_builtins(app);
  try {
    // The groups, all now (S3-Q3), each given every group's handle once all are made.
    const int n =
        opts.groups > 0 ? opts.groups : std::max(1, static_cast<int>(m->pool_->threads()));
    auto peers = std::make_shared<std::vector<se::group_ref>>();
    peers->reserve(static_cast<std::size_t>(n));
    m->groups_.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
      se::exec_group::options o;
      o.name = m->owner_ + ".spawn." + std::to_string(i);
      o.owner = m->owner_;
      o.affinity = se::group_affinity::any;
      o.app = &app;
      o.island = false; // a key no prefix covers goes to group 0 (S3d.0)
      o.host_family = opts.host_family;
      o.pump_hook_for_test = opts.pump_hook_for_test;
      o.spawn_peers = peers;
      m->groups_.push_back(std::make_unique<se::exec_group>(std::move(o)));
    }
    for (const auto &g : m->groups_) {
      peers->push_back(g->route());
      g->host(); // built here, so place() only reads it
    }
    // Driven as the host drives its own groups.
    if (m->how_ == drive::frame) {
      m->frames_.reserve(m->groups_.size());
      for (const auto &g : m->groups_)
        m->frames_.push_back(app.register_frame_group(*g));
    } else if (m->how_ == drive::attached) {
      m->attached_.reserve(m->groups_.size());
      for (const auto &g : m->groups_) {
        m->pool_->attach(*g);
        m->attached_.push_back(g.get());
      }
    }
    // Last: a taken owner throws here, with everything above undone below.
    router.register_spawn_targets(m->owner_, m);
  } catch (...) {
    m->closed_.store(true, std::memory_order_release);
    m->retired_ = true;
    m->undrive();
    m->destroy_groups();
    throw;
  }
  impl_ = std::move(m);
}

spawn_set::~spawn_set() {
  if (!impl_)
    return;
  impl_->retire();
  impl_->destroy_groups();
}

void spawn_set::retire() { impl_->retire(); }

int spawn_set::spawn(const std::string &script, se::execute_options opts, se::value_t args) {
  se::detail::spawn_request req;
  req.script = script;
  req.opts = std::move(opts);
  if (!args.is_nil()) {
    // The host's value, isolated as the intrinsic isolates a parent's (a closure refuses it).
    const std::unique_ptr<se::data_job> copy =
        se::make_copy_job(std::move(args), se::copy_mode::isolate, "spawn-isolated");
    req.args = se::run_to_completion(nullptr, *copy);
  }
  return impl_->place(std::move(req));
}

std::vector<se::exec_group *> spawn_set::groups() const {
  std::vector<se::exec_group *> out;
  out.reserve(impl_->groups_.size());
  for (const auto &g : impl_->groups_)
    out.push_back(g.get());
  return out;
}

void spawn_set::service() {
  impl &m = *impl_;
  if (m.how_ != drive::attached || m.retired_)
    return;
  // One pump_host pass is every queued group once in deterministic mode; otherwise each call
  // pumps one queued caller-pumped group (none while workers pump them), so one call per group.
  if (m.pool_->deterministic()) {
    m.pool_->pump_host(0.0);
    return;
  }
  for (std::size_t i = 0; i < m.groups_.size(); ++i)
    if (!m.pool_->pump_host(0.0))
      break;
}

std::optional<se::published_process> spawn_set::ended(int pid) const { return impl_->ended(pid); }

const std::string &spawn_set::owner() const noexcept { return impl_->owner_; }

bool spawn_set::closed() const noexcept { return impl_->closed_.load(std::memory_order_acquire); }

} // namespace cvc
