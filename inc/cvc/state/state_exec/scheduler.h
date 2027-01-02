/**
 * @file scheduler.h
 * @brief Round-robin process scheduler with resource enforcement.
 *
 * Manages a set of processes, executing them in round-robin order with
 * configurable time-slice granularity.  Enforces per-process step limits,
 * timeouts, and memory limits.  Supports spawn, fork, kill, pause/resume,
 * and inter-process messaging.
 */
#ifndef CVC_STATE_EXEC_SCHEDULER_H
#define CVC_STATE_EXEC_SCHEDULER_H

#include <atomic>
#include <chrono>
#include <cvc/state/state_exec/detail/lock_home.h>
#include <cvc/state/state_exec/heap.h>
#include <cvc/state/state_exec/lock_manager.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/process_table.h>
#include <cvc/state/state_exec/scheduler_base.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/state_value_codec.h> // restore_env_fn (MC.7)
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace cvc {
class state;
}

namespace cvc::state_exec {

struct random_stream; // stdlib.h

// scheduling_policy, execute_options, process_info, scheduler_stats now live in
// scheduler_base.h (shared by the sync scheduler and async_scheduler).

/// What a pump-thread-only call raises while another thread holds the scheduler's pump owner
/// (S1-Q4): a std::runtime_error, a RuntimeError in Python.
inline constexpr const char *kPumpedElsewhereError = "scheduler: another thread is pumping it";

namespace detail {

/// The roots a scheduler's watches resolve under, other than its watch root: a chrooted
/// context's (watch_handler_entry::root; td 4.8, S0.5). Each distinct root gets its own change
/// counter on that node's signals, shared by the entries with that root and dropped with the last
/// of them, so a watch is read only after a write under its own root. Scheduler thread only.
class watch_roots {
public:
  /// The entries may have changed: a watch registered or removed, or the watch root moved.
  void invalidate() noexcept { stale_ = true; }
  /// Bring the counters in line with the entries of `watchers` when they may have changed (after
  /// invalidate(), or once the number of watching processes changed: one ended). `watch_root` is
  /// the scheduler's watch root: an entry without a root of its own, or with that one, counts
  /// toward uses_main() instead. True when it connected or dropped a counter.
  bool sync(const std::vector<process *> &watchers, const cvc::state *watch_root);
  /// Whether an entry resolves under the scheduler's watch root (as of the last sync()).
  bool uses_main() const noexcept { return uses_main_; }
  bool empty() const noexcept { return slots_.empty(); }
  /// Read every counter: true when any moved since the last poll() (a new counter has).
  bool poll();
  /// Whether `root`'s counter moved at the last poll().
  bool moved(const cvc::state *root) const;
  /// Drop every counter (nothing watches).
  void clear();

private:
  struct slot {
    boost::shared_ptr<cvc::state> root; // the entries pin it too; this keeps its signals
    tree_changes changes;
    uint64_t seen = 0;
    bool moved = false;
    bool used = false;
  };
  std::unordered_map<const cvc::state *, std::unique_ptr<slot>> slots_;
  bool stale_ = true;
  bool uses_main_ = false;
  std::size_t watchers_ = 0;
};

/// The value at `path` under `root`, or nullopt when there is none: the schedulers' settings
/// reads. The node is held while it is read, and each node of the walk while it is walked:
/// another thread's program may delete them meanwhile (R0-mid). The walk starts at `root`, which
/// the caller keeps alive, and takes no reference on it.
std::optional<std::string> setting_value(cvc::state &root, const std::string &path);
/// Write `value` at `path` under `root`, making the nodes that are missing: the schedulers'
/// settings publication. The chain below `root` is held while the write emits through it.
void publish_setting(cvc::state &root, const std::string &path, const std::string &value);

} // namespace detail

/// Synchronous process scheduler.
///
/// Manages multiple processes backed by stackless_evaluator.  Uses
/// scheduling policies to select which process(es) to step.  Enforces
/// per-process resource limits (max_steps, max_time, max_memory,
/// max_messages) at each step boundary.
///
/// Implements scheduler_base — the intrinsic-facing surface the DSL calls
/// through intrinsics_context.sched.
class scheduler : public scheduler_base {
public:
  explicit scheduler(scheduling_policy policy = scheduling_policy::round_robin);
  /// Destroys the lock home first (protocol 5.7), before any other member goes; then a posted
  /// command never applied gets done(false).
  ~scheduler() override;

  // --- Locks (docs/STATE_EXEC_LOCKS.md) ---

  /// Use `mgr` for this scheduler's locks: the home is made and attached now, with `attach`
  /// (lock_attach::cross_thread when this scheduler may be pumped on another thread than the
  /// manager's other homes; a single-mode manager refuses it). Throws std::logic_error when a
  /// process of this scheduler holds or waits for a lock, or when `mgr` refuses the attach; the
  /// scheduler then keeps the home and manager it had.
  void set_lock_manager(std::shared_ptr<lock_manager> mgr, lock_attach attach = {});
  detail::lock_home *locks() override;
  /// Whether the scheduler has its lock home yet (made by set_lock_manager, or by locks() on first
  /// use); locks() makes one when it doesn't.
  bool has_lock_home() const noexcept { return home_ != nullptr; }
  /// The processes parked on a with-lock request: the process table's count (0: none, and
  /// nothing to look for).
  std::size_t lock_waiting_count() const noexcept { return procs_.lock_waiting_count(); }
  /// Clear `out`, then append the pid of every process parked on a with-lock request, in pid
  /// order. Walks the processes only while lock_waiting_count() is not zero.
  void lock_waiting_pids(std::vector<int> &out) const;
  bool check_tables() const override { return procs_.check(); }
  /// Close the lock home's port, if it has a home (lock_port::close, idempotent): no post lands
  /// after it. A group's teardown does it first, before its kills (td 4.2, S1-Q1).
  void close_lock_port();

  // --- Groups (docs/STATE_EXEC_THREADED.md 4.1, 4.7, 4.10; Stage 1) ---

  /// Use `r` (null: none) for this scheduler's tracked objects: its evaluation context has it, and
  /// its due check and its exit notes name it, so they reach `r` whichever thread drives it. The
  /// owner keeps `r` alive, and collects and frees it after this scheduler and its environments
  /// are gone. Unset, its evaluator's own registry is used (made at the first use, collected and
  /// freed with the scheduler).
  void set_cycle_registry(cycle_registry *r);
  /// The registry set_cycle_registry() gave, or null.
  cycle_registry *registry() const noexcept { return registry_; }
  /// Use `s` (null: none) for math.random, in its evaluation context. The owner keeps it alive.
  void set_random_stream(random_stream *s);
  /// DSL coverage (coverage.h): count what its processes run into a shard of its own, bound in
  /// its evaluation context, and register the scripts it parses in `r`. The shard merges into `r`
  /// when the scheduler goes, at merge_coverage(), and when coverage is set again (null: off,
  /// after merging what was counted). The owner keeps `r` alive past the scheduler. Call it while
  /// nothing steps the scheduler.
  void set_coverage(coverage_registry *r);
  coverage_registry *coverage() const noexcept { return coverage_; }
  /// Merge what the shard counted so far into the registry set_coverage() gave (nothing without
  /// one). Only while nothing steps the scheduler: between pumps, or on its pump owner's thread.
  void merge_coverage();
  /// The context its processes' steps run in (exec_context): its registry and random stream, and
  /// during a step the step's deadline and allocation guard. An exec_group's pump sets the group
  /// in it.
  exec_context &evaluation_context() { return evaluator_.context(); }

  /// RAII: the calling thread is this scheduler's pump owner while the scope lives (S1-Q4). The
  /// rule is "no owner, or me": it takes an unset owner, nests in a scope of the same thread, and
  /// restores what it found. Another thread's owner makes the constructor throw
  /// std::runtime_error(kPumpedElsewhereError). A driver holds one while it drives.
  class pump_owner_scope {
  public:
    explicit pump_owner_scope(scheduler &s);
    ~pump_owner_scope();
    pump_owner_scope(const pump_owner_scope &) = delete;
    pump_owner_scope &operator=(const pump_owner_scope &) = delete;

  private:
    scheduler &s_;
    std::thread::id outer_;
  };
  /// Any thread (one relaxed load): whether a thread other than the caller holds the pump owner.
  bool pumped_elsewhere() const noexcept;

  // --- Process submission ---

  /// Parse and execute a script, returning the assigned PID.
  int execute(const std::string &script, const execute_options &opts = {});

  /// Execute a pre-parsed expression.
  int execute(const value_t &expr, const execute_options &opts = {});

  // --- Stepping ---

  /// Execute one step on the next eligible process.
  /// Returns number of steps executed (0 or 1).
  int step();

  /// Run until all processes complete or global limits reached.
  /// Returns map of pid → exit_code for terminated processes.
  ///
  /// `max_steps` counts the loop's iterations, the idle ones (nothing ready) included, and
  /// `max_time` the run's own time (a time_budget). While nothing is ready and processes sleep
  /// (or wait for a message with a time limit), run() blocks until the earliest of their
  /// deadlines instead of spinning, burning no CPU, and charges the wait to both budgets as the
  /// spin it replaces spent them: to `max_time` as run time, to `max_steps` at 100 ns an idle
  /// iteration. So it returns at once when the step budget would run out before the deadline
  /// (a frame's run(N) pump), waits when it would not (a bounded run to completion), and
  /// returns when the time budget runs out first. While only processes waiting for a message
  /// with no time limit are left, nothing can wake them in a synchronous run: run() returns at
  /// once when `max_steps` bounds it, else waits out `max_time`, else waits until stop(). A post
  /// to the scheduler's lock port (a grant for a lock waiter, made on another home's thread) or a
  /// post_control ends any such wait, and run() steps again (design 8.7; td 4.12).
  std::unordered_map<int, value_t> run(std::optional<uint64_t> max_steps = std::nullopt,
                                       std::optional<double> max_time = std::nullopt);

  /// run() without collecting the results: for a host that pumps the scheduler and reads the
  /// results it needs (get_result) or none, so a run doesn't cost a map entry for every
  /// finished process not yet reaped. Returns the process steps it took.
  uint64_t run_steps(std::optional<uint64_t> max_steps = std::nullopt,
                     std::optional<double> max_time = std::nullopt);

  /// Any thread: end the run loop at its next check, an idle wait included (td 4.12). Not
  /// async-signal-safe: it notifies the idle wait, which takes a lock on POSIX. A stop() with no
  /// run active is discarded by the next run, which starts by clearing it.
  void stop();

  /// Any thread: is the run loop active? Once this is true, a stop() ends that run.
  bool is_running() const { return running_.load(std::memory_order_acquire); }

  /// Erase a finished (terminated, killed or failed) process, freeing what it kept (its
  /// result, error and statistics). False for an unknown pid or a live one. Until then a
  /// finished process stays readable (get_result, get_process_info, get_results).
  bool reap(int pid);

  // --- Process control ---

  bool pause(int pid);
  bool resume(int pid);
  bool kill(int pid);
  /// kill(pid) with `reason` as the process's exit error (get_exit_error), as
  /// async_scheduler::kill(pid, reason): a process the snapshot verb ends is "moved"
  /// (kMovedExitError). False for an unknown or finished pid.
  bool kill(int pid, const std::string &reason);

  /// Put a process to sleep for the given number of seconds.
  /// The process enters `waiting` status and is automatically woken
  /// by the scheduler loop once the deadline expires.
  bool sleep(int pid, double seconds) override;

  /// No-op on the synchronous scheduler (no frame boundary): `(await …)` degrades to
  /// identity. Returns false (nothing parked).
  bool yield_frame(int pid) override;

  /// Put a process into `waiting` status until a message arrives at
  /// the given state-tree path.  Returns false if the PID is invalid
  /// or the process is not in a runnable state.
  bool receive_message(int pid, const std::string &path);
  bool receive_message_until(int pid, const std::string &path, double seconds) override;

  /// Deliver a message dict to all processes waiting on `path`.
  /// Each matching process has the message pushed to its inbox,
  /// its evaluator result set to the message, and its status
  /// changed to `ready`.  Returns the number of processes woken.
  ///
  /// When no process is currently waiting on `path`, the message
  /// is stored in a per-path FIFO queue so that a future
  /// `msg-recv` call can retrieve it without blocking.  The queue
  /// is bounded by `max_pending_messages` (default 1024); excess
  /// messages are silently dropped.
  int deliver_to_receivers(const std::string &path, const value_t &msg);

  /// Pop one queued message for `path`, or nullopt if the queue
  /// is empty.  Called by `msg-recv` before suspending.
  std::optional<value_t> pop_pending_message(const std::string &path);

  /// Number of queued (undelivered) messages for `path`.
  std::size_t pending_message_count(const std::string &path) const;

  // --- Channel flow (IO-1: channel_flow.h) ---
  bool declare_channel(const std::string &key, const channel_flow_policy &policy) override;
  send_gate check_send(const std::string &key, std::size_t bytes) override;
  bool park_sender(int pid, const std::string &key, value_t msg, value_t reply,
                   std::optional<double> seconds, send_admit_fn admit) override;
  int close_channel(const std::string &key, const std::string &code,
                    const std::string &reason) override;
  std::size_t release_channels(const std::string &prefix) override;
  bool release_channel(const std::string &key) override;
  int deliver_past_capacity(const std::string &key, const value_t &msg) override;
  host_send_result host_send(const std::string &key, value_t msg, host_sent_fn done) override;
  host_send_result host_send_copy(const std::string &key, value_t msg, host_sent_fn done) override;
  bool cancel_host_send(const std::string &key, std::uint64_t ticket) override;
  bool admit_host_send(const std::string &key, std::uint64_t ticket) override;
  host_receive_result host_receive(const std::string &key, host_take_fn take) override;
  bool cancel_host_receive(const std::string &key, std::uint64_t ticket) override;
  bool post_call(std::function<void(scheduler_base &)> fn) override;
  /// Told after each posted call has run, on the scheduler's thread; null for none. A loop that
  /// moves messages between runs (run_with_stdio) hears there that a call may have brought some,
  /// which no process step shows.
  void set_on_call(std::function<void()> fn) { on_call_ = std::move(fn); }
  const channel_end *channel_closed(const std::string &key) const override;
  bool channel_declared(const std::string &key) const override;
  channel_stats get_channel_stats(const std::string &key) const override;
  bool reserve_channels(const std::string &prefix) override;
  bool channel_reserved(const std::string &key) const override;
  bool channel_host_sends(const std::string &key) const override;
  bool hold_handle(host_handle h) override;
  bool drop_handle(const std::string &name) override;

  /// Why `pid` can't be moved for want of a codec for IO-1's channel state (channel_flow.h), or
  /// "": it has a stdio binding (IO-2's own working default, its Q6 (b): a snapshot carries
  /// none), it is parked as a sender, or it waits on a key with state, or a key under its chroot
  /// has state (any key, unchrooted), or it started a live resource of the host's, or such a
  /// resource has a channel under its chroot (IO-9b, host_handles.h). The coordinator's migrate and
  /// snapshot(pid) refuse it.
  /// `by_verb`, for the snapshot verb, whose restore gives the process its restorer's binding: a
  /// binding to its host's own edge keys alone is no refusal, and those keys' state is the
  /// host's, not the process's. A slot rebound to another channel or to null still is.
  std::string channel_move_refusal(int pid, bool by_verb = false) const;

  /// Total queued messages across all paths.
  std::size_t total_pending_messages() const;

  /// Maximum messages that can be queued per path (0 = unlimited).
  std::size_t max_pending_messages = 1024;

  /// Fork a running/ready process.  Returns child PID or -1 on failure.
  int fork(int pid);

  bool set_priority(int pid, int priority) override;
  std::optional<priority_info> get_priority(int pid) const override;
  priority_change set_priority_checked(int caller_pid, int pid, int priority) override;
  std::optional<priority_info> get_priority_as(int caller_pid, int pid) const override;
  bool set_priority_floor(int pid, int floor) override;
  void note_priority_clamped() override;
  /// Thread-safe: `cmd` for process `pid`, applied between steps on the scheduler's thread, at
  /// the top of the next step (step(), or run()'s next iteration). A post ends an idle run()'s
  /// wait, and run() applies what is posted before it tests has_runnable(), so a resume of the
  /// only process, or a kill of the last one, takes effect in a run with nothing else to do.
  /// Commands are applied one at a time, first in, first out. kill, pause, resume, signal and
  /// set_priority are the direct calls' host paths, unchecked (kill's reason is killed_by_user;
  /// signal "SIGKILL" kills); an unknown pid is found, and refused, then. Each one's `done`, when
  /// set, gets what its call returned (a kill that throws has still killed its process: true);
  /// one that throws otherwise, or is never applied, gets false. A query runs its function, and
  /// must not throw. True once queued. A done that the destructor calls (with false) may post
  /// again: that post returns false, and the destructor refuses it in turn, never applying it.
  /// Any other post to a scheduler being destroyed is undefined: a host must not post to a
  /// scheduler it is destroying, except from a done.
  bool post_control(int pid, control_cmd cmd);
  /// Thread-safe: whether a posted command waits to be applied (the CLI's serve loop steps for
  /// one even with nothing runnable).
  bool has_pending_control() const noexcept {
    return controls_waiting_.load(std::memory_order_acquire) != 0;
  }
  bool set_max_steps(int pid, uint64_t max_steps);
  bool set_max_time(int pid, double seconds);
  bool set_max_memory(int pid, uint64_t bytes);
  bool set_max_messages(int pid, uint64_t count);
  bool set_max_message_bytes(int pid, uint64_t bytes);

  // --- Signal handling ---

  /// Send a signal to a process.  SIGKILL kills immediately.
  bool send_signal(int pid, const std::string &signal);

  // --- Process info ---

  std::vector<process_info> list_processes() const;
  std::optional<process_info> get_process_info(int pid) const;
  std::optional<value_t> get_result(int pid) const;
  /// Why a process ended, when it didn't terminate normally: the kill reason, or a failed
  /// process's "Class: message". nullopt for an unknown pid or one still running or terminated.
  std::optional<std::string> get_exit_error(int pid) const;
  /// A failed process's exception (docs/STATE_EXEC_EXCEPTIONS.md 2.6), or nullopt.
  std::optional<value_t> get_exit_exception(int pid) const;
  /// Throw a failed process's exception as a dsl_exception (with the C++ exception it was made
  /// from, if any, as its original()); returns for any other process.
  void raise_exit_exception(int pid) const;
  std::unordered_map<int, value_t> get_results() const;
  scheduler_stats get_stats() const;

  // --- Accessors ---

  scheduling_policy policy() const override { return policy_; }
  const memory_tracker &mem_tracker() const { return mem_tracker_; }
  int process_count() const { return static_cast<int>(procs_.size()); }

  /// Check if any process is still runnable.
  bool has_runnable() const;

  /// The earliest sleeper's or timed wait's deadline, or nullopt: for a host that waits between
  /// bounded runs (run_with_stdio, IO-2b).
  std::optional<std::chrono::steady_clock::time_point> next_deadline() {
    return procs_.next_timer();
  }

  /// PID of the process currently being stepped (-1 if none).
  int current_pid() const { return current_pid_; }

  /// Process pointer of the process currently being stepped (nullptr if none).
  const process_ptr &current_process() const {
    return current_proc_ ? *current_proc_ : no_process_;
  }

  /// Queue a watch event for a process by PID.
  void queue_watch_event(int pid, process::watch_event evt);

  /// Register a watch handler with its watched path on the scheduler's process: the 5-argument
  /// form with a null root (the scheduler's watch root).
  void register_watch_handler(int pid, int watch_id, value_t handler, const std::string &path);
  /// The same, resolving `path` under `root` when it is non-null (a chrooted context's root, which
  /// the entry pins; td 4.8). The watch is read only after a write under its own root.
  void register_watch_handler(int pid, int watch_id, value_t handler, const std::string &path,
                              boost::shared_ptr<cvc::state> root) override;

  /// Remove a watch handler from the scheduler's process object.
  void unregister_watch_handler(int pid, int watch_id);

  /// Set the state-tree root for watch polling and settings: a host's call (app, pycvc, the CLI),
  /// which keeps the root alive. A step makes only the pinned form below (td 4.8).
  void set_watch_root(cvc::state *root);
  /// The same for a root a program's step gives (state-watch's): kept by `pin` while it is the
  /// watch root (scheduler_base).
  void set_watch_root(cvc::state *root, boost::shared_ptr<cvc::state> pin) override;
  /// The root set_watch_root() gave, or null.
  cvc::state *watch_root() const override { return watch_root_; }

  /// The watch entries poll_watches() has looked up so far, one each time it polls a watch,
  /// whether or not its node exists. A watch is polled only after a write under the root it
  /// resolves under (td 4.8: per-root gating).
  uint64_t watch_polls() const noexcept { return watch_polls_; }

  /// Set a unique identifier for this scheduler instance.
  /// Used as the key under `state_exec.schedulers.<id>` in the state tree.
  void set_id(const std::string &id) {
    id_ = id;
    rate_valid_ = false; // the id decides which limits.async_steps_per_cpu_ms applies
  }
  const std::string &id() const { return id_; }

  /// Load settings from the state tree.
  ///
  /// Resolution order (per setting):
  ///   1. Per-scheduler: `state_exec.schedulers.<id>.<key>` (if id set)
  ///   2. Global default: `state_exec.defaults.<key>`
  ///   3. Hardcoded fallback
  ///
  /// After resolution, effective values are published back to the
  /// per-scheduler subtree so they are visible in the state tree.
  /// Requires set_watch_root() and (for per-scheduler) set_id() first.
  ///
  /// Settings: `max_pending_messages`, the parser's `parser.*`
  /// (parse_options_from_state) and the deep-data `data.*`
  /// (data_options_from_state), which apply to every process submitted
  /// afterwards.
  void load_settings();

  /// The parser settings execute() parses scripts with (defaults until
  /// load_settings() runs).
  const parse_options &parser_settings() const { return parse_options_; }

  /// The deep-data settings execute() gives processes (defaults until
  /// load_settings() runs).
  const data_options &data_settings() const { return data_options_; }

  /// Well-known state tree paths for scheduler configuration.
  static constexpr const char *settings_root = "state_exec";
  static constexpr const char *defaults_prefix = "state_exec.defaults";
  static constexpr const char *sched_prefix = "state_exec.schedulers";

  /// The effective limits.max_alloc_bytes (kDefaultMaxAllocBytes until load_settings() reads
  /// the tree); each process submitted afterwards takes it as its max_alloc_bytes.
  uint64_t max_alloc_bytes() const { return max_alloc_bytes_; }

  /// The steps a CPU millisecond of `proc`'s async calls is charged: its own
  /// execute_options::async_steps_per_cpu_ms, else limits.async_steps_per_cpu_ms read from the
  /// tree now (no load_settings() needed: async_steps_per_cpu_ms_from_state), else the default.
  /// The tree's value is read again only once something under its `state_exec` node changed
  /// since the last read, so a change applies to the next call while a quiet tree costs no read.
  /// The sync scheduler runs a call's kernel inline, in the step that makes it.
  double async_steps_per_cpu_ms(const process &proc) override;

  /// Adopt a process decoded from a snapshot (decode_process): it gets a new pid. A process that
  /// was parked waits again (MC.3, detail::keep_park): on its channel (taking a message already
  /// waiting there) or in its sleep, with what was left of its time; a wait for the next frame is
  /// over at once, as (await v) is here. Any other live process is ready; an ended one stays ended.
  /// Its counters and budget so far are kept, and a handler it was running finishes and goes back
  /// to the program it interrupted. Its watches are pinned as async_scheduler::restore pins them (a
  /// chrooted process needs a watch root: std::invalid_argument without one). A call it was waiting
  /// for can't resume: the call raises RuntimeError when the process runs. Returns the pid.
  int restore(process_ptr proc);
  /// Snapshot process `pid` into `node` (encode_process). False for an unknown pid, and (IO-1) for
  /// a process with channel state the codec can't carry yet (channel_move_refusal, `by_verb` as
  /// there: only the snapshot verb passes it).
  bool snapshot(int pid, cvc::state &node, bool by_verb = false) const;
  /// Why process `pid` can't be snapshotted now, as async_scheduler::can_snapshot says for a
  /// family of one, or "" when it can: it is not here, or is being stepped; it has deep-data work
  /// in flight; it waits for a lock or holds one; it has channel state the codec can't carry yet
  /// (channel_move_refusal); or the isolation walk finds something it holds reached by another
  /// process here, or by a message waiting on a channel. `what`, when given, gets the refusal's
  /// name as to_string(move_refusal) gives it ("unknown", "current", "data work", "lock wait",
  /// "holder", "channel flow", "shared"). The snapshot verb reads it between steps, with
  /// `by_verb` (channel_move_refusal).
  std::string snapshot_refusal(int pid, std::string *what = nullptr, bool by_verb = false) const;
  /// Restore a snapshot(): restore_with(node, env_for) with an env_for that returns `natives`
  /// alone (rebind_natives over every decoded scope, not only the frames'). Pass the environment
  /// the process ran with (execute_options::env) or null for none. Returns the new pid.
  int restore(cvc::state &node, environment_ptr natives = nullptr);
  /// Stage M (MC.7): restore() with the process's environment built by its host, as
  /// async_scheduler::restore_with(node, env_for) does: env_for sees the process with the pid it
  /// gets; its natives bound again for every closure the snapshot held, its keep_alive, and its
  /// watches pinned at the given context's root and recorded in its registry. Returns the pid.
  int restore_with(cvc::state &node, const restore_env_fn &env_for);

private:
  std::string id_;
  uint64_t max_alloc_bytes_ = kDefaultMaxAllocBytes;
  double published_rate_ = -1.0; // the effective.async_steps_per_cpu_ms last published
  scheduling_policy policy_;
  parse_options parse_options_;
  data_options data_options_;
  heap_options heap_options_;
  uint32_t cycle_check_ = 0; // steps, for checking every 64th whether a cycle collection is due
  int next_pid_ = 1;
  int rr_index_ = 0;
  /// run()'s flags, which stop() and is_running() touch from any thread (td B17). A run clears
  /// stop_requested_ before it publishes running_, so a stop() made once is_running() is true is
  /// never lost. The scheduler's lifetime rides on stop_requested_: the loop reads it with acquire,
  /// pairing with stop()'s release, so an owner may destroy the scheduler once a stopped run
  /// returns.
  std::atomic<bool> running_{false};
  std::atomic<bool> stop_requested_{false};
  static_assert(std::atomic<bool>::is_always_lock_free, "stop() must not take a lock");
  uint64_t total_steps_ = 0;
  uint64_t priority_clamped_ = 0; // spawns clamped to the spawner's floor (note_priority_clamped)
  int current_pid_ = -1;
  const process_ptr *current_proc_ = nullptr; // the stepping process's entry in procs_
  int reap_after_step_ = -1; // reaped while it stepped: erased once the step is over

  stackless_evaluator evaluator_;
  memory_tracker mem_tracker_;
  cvc::state *watch_root_ = nullptr;
  /// What keeps watch_root_ alive when a step gave it (set_watch_root's pin); null for a host's.
  /// Declared before what connects to the root, so it goes after them.
  boost::shared_ptr<cvc::state> watch_root_pin_;

  /// Every process by pid (finished ones until reaped), its run queue, timers and waiters.
  detail::process_table procs_;

  /// A steady_clock reading the next step may start from: the end of the step before, when
  /// nothing ran between the two but the scheduler's own bookkeeping (within one run()).
  using clock = std::chrono::steady_clock;
  clock::time_point chain_now_{};
  bool chain_valid_ = false;
  double chain_cpu_ = -1.0; // the thread's CPU time then, when it was read (else < 0)
  clock::time_point now_for_step();

  /// Counts tree changes under watch_root_ while a watch resolves under it: poll_watches() reads
  /// those watched nodes only when the count moved. A watch with a root of its own is counted in
  /// watch_roots_ instead (td 4.8).
  detail::tree_changes tree_changes_;
  uint64_t watch_seen_ = 0;
  detail::watch_roots watch_roots_;
  uint64_t watch_polls_ = 0; // watch entries polled (watch_polls())
  /// limits.async_steps_per_cpu_ms as last read from the tree, and the settings version then.
  detail::settings_changes settings_changes_;
  uint64_t rate_seen_ = 0;
  bool rate_valid_ = false;
  double rate_ = kDefaultAsyncStepsPerCpuMs;
  /// run()'s idle wait, made at construction (td 4.12). The lock home shares it with its port, so
  /// a post ends the wait (protocol 2.3), and stop() notifies it.
  std::shared_ptr<detail::wakeup> idle_;
  std::vector<process *> woken_; // reused by deliver_to_receivers

  /// Per-path FIFO queue for messages sent when no receiver is waiting.
  std::unordered_map<std::string, std::queue<value_t>> pending_messages_;
  /// IO-1: the keys with a policy or an end, or that a host waits on (channel_flow.h). Empty, every
  /// message path takes
  /// today's way after one check.
  detail::channel_table channels_;
  detail::handle_table handles_; ///< IO-9b: the host's live resources (host_handles.h)
  // As async_scheduler's (IO-1).
  void channel_popped(const std::string &key, std::size_t bytes);
  void prune_senders(detail::channel_table::entry &e, const std::string &key);
  bool parked_sender(const process &p, const std::string &key) const;
  // Answer `p`, waiting on a closed channel with nothing queued: nil after done, else a raise of
  // a fresh error at its receive.
  void answer_closed(process &p, const channel_end &end);
  void wake_with(process &p, const value_t &v);
  // Wake the senders parked on `key` with the closed reply, or a print's raise with `end`
  // (IO-2); their messages are dropped.
  void wake_senders_closed(std::deque<detail::channel_table::parked> &senders,
                           const std::string &key, const channel_end &end);
  std::size_t queued_bytes(const std::string &key) const;
  // IO-1b (tee), as async_scheduler's: a delivery that copies (`tee`) once the key took it, or
  // that doesn't (a copy).
  int deliver_local(const std::string &path, const value_t &msg, bool tee);
  int deliver_uncapped(const std::string &key, const value_t &msg, bool tee);
  detail::channel_table::entry &flow_entry(const std::string &key);
  bool taker_waits(const std::string &key) const;
  bool copy_room(const std::string &key, std::size_t bytes) const;
  void tee_out(const channel_flow_policy &policy, const value_t &msg);
  send_gate check_tee_send(detail::channel_table::entry &e, const std::string &key,
                           std::size_t bytes);
  bool admit_head(const std::string &key);
  // check_send for a key with a policy that copies nothing, or whose copies this send leaves out.
  send_gate check_policy_send(detail::channel_table::entry &e, const std::string &key,
                              std::size_t bytes);
  host_send_result send_for_host(const std::string &key, value_t msg, host_sent_fn done, bool copy);
  void admit_tee(const std::string &key);
  void admit_all_tees();

  std::function<void()> on_call_; // set_on_call
  const process_ptr no_process_;  // null: current_process() while none is stepped

  /// Select the next process to run based on scheduling policy.
  const process_ptr *select_process();

  /// One step of the run loop (step() starts a fresh clock chain). It first applies the lock
  /// port's posts, when there are any (protocol 5.9).
  int step_once();
  /// run()'s wait while nothing is ready, charged to its budgets (`steps`, the loop's
  /// iterations so far, and `budget`, running): false to end the run. A post to the lock port or
  /// to post_control ends it (true: the run's loop applies the post).
  bool idle_wait(std::optional<uint64_t> max_steps, uint64_t &steps, time_budget *budget);

  /// Execute one step on a specific process and check resource limits.
  void execute_process_step(const process_ptr &pp);

  /// Handle pending signals for a process.
  void handle_signal(process &proc);

  /// Handle pending watch events for a process.
  void handle_watch_event(process &proc);

  /// Restore process state after signal/watch handler completes.
  void restore_from_signal(process &proc);
  // restore()'s body, with the context a host built for the process (MC.7), or null.
  int restore_in(process_ptr proc, intrinsics_context *ctx, int at = -1); // at: a drawn pid

  /// Poll all watch_handlers entries for value changes, queuing events.
  void poll_watches();

  /// Check resource limits after a step.  May kill the process.
  void check_limits(process &proc);
  /// check_limits with the steady_clock reading the step ended at.
  void check_limits(process &proc, clock::time_point now);

  /// Mark a process as terminated with a result.
  void terminate_process(process &proc, value_t result);

  /// Mark a process as killed with an error.
  void kill_process(process &proc, const std::string &reason);

  /// Mark a process as failed with the exception it didn't catch.
  void fail_process(process &proc, value_t exc, std::exception_ptr original);

  /// After a process ended: note it for the cycle collector and, unless it is the one stepping
  /// now, release its evaluation state (process::release_state).
  void release_if_idle(process &proc);

  /// Build process_info from a process.
  process_info make_info(const process &proc) const;

  /// What this scheduler gives its lock home (design 8.4).
  struct lock_ops_impl final : detail::lock_sched_ops {
    explicit lock_ops_impl(scheduler &sched) : s(sched) {}
    scheduler &s;
    bool park_lock(process &p) override;
    void ready_lock_waiter(process &p) override;
    void relevel(process &p) override;
    std::size_t lock_expired_count() const override;
    void take_lock_expired(std::vector<process *> &out) override;
    process *find_process(int pid) override;
    void for_each_process(const std::function<void(process &)> &fn) override;
  };
  lock_ops_impl lock_ops_{*this};
  /// Made by locks() or set_lock_manager(); null until a with-lock needs it.
  std::unique_ptr<detail::lock_home> home_;
  std::vector<process *> lock_expired_; // reused by step_once's lock expiries
  /// An expiry pass (at `now`) threw: the lock waiters it had not timed out get a deadline due
  /// `now`, back on the timer heap, and lock_expired_ is emptied.
  void keep_lock_expiries(clock::time_point now);

  /// post_control's commands, from any thread: guarded by control_mutex_, applied at the top of
  /// step_once and of run()'s loop. controls_waiting_ counts the commands posted and not yet
  /// applied or refused, queued or in a batch being applied: has_pending_control(), and a step
  /// finds none without the lock. A command stops counting once its call is made, before its done
  /// runs, or as it is refused. destroying_ (under the mutex): the destructor took the queue, and
  /// a post (a done's) is queued for it to refuse.
  std::mutex control_mutex_;
  std::vector<std::pair<int, control_cmd>> controls_;
  std::atomic<std::size_t> controls_waiting_{0};
  bool destroying_ = false;
  /// Apply the queued commands in order. One that throws gets done(false), and the rest go back
  /// to the front of the queue before the exception propagates.
  void apply_controls();
  void apply_control(int pid, control_cmd &cmd, bool &counted_out);

  /// Stage 1: the registry and stream the owner set (null: the thread's own), and the pump owner,
  /// the thread driving this scheduler (none: std::thread::id()).
  cycle_registry *registry_ = nullptr;
  random_stream *random_ = nullptr;
  std::atomic<std::thread::id> pump_owner_{};
  /// DSL coverage (set_coverage): the registry, and the shard its evaluation context counts into.
  coverage_registry *coverage_ = nullptr;
  std::unique_ptr<coverage_shard> coverage_shard_;
};

/// limits.max_alloc_bytes from the state tree under `root`:
/// `state_exec.schedulers.<scheduler_id>.limits.max_alloc_bytes` (when scheduler_id is not
/// empty), then `state_exec.defaults.limits.max_alloc_bytes`, then `base`. A missing or
/// unparsable value is skipped. 0 means no limit of its own; the process's max_memory still
/// bounds each allocation.
uint64_t max_alloc_bytes_from_state(cvc::state &root, const std::string &scheduler_id,
                                    uint64_t base = kDefaultMaxAllocBytes);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_SCHEDULER_H
