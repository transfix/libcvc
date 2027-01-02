/**
 * @file scheduler_base.h
 * @brief Abstract scheduler interface + shared scheduler vocabulary.
 *
 * `scheduler_base` is the intrinsic-facing surface of a process scheduler: the
 * exact set of operations the DSL intrinsics (spawn/sleep/msg-send/msg-recv/
 * self/ps/kill/pause/resume + the state-watch registry) invoke through
 * `intrinsics_context.sched`.  Both the synchronous `scheduler` and the
 * coroutine `async_scheduler` derive from it, so the same intrinsics drive
 * either executor without knowing which one it is (§8 P2-prereq: "re-type
 * intrinsics_context.sched to a shared base").
 *
 * The driver-facing surface (step/run/stop/has_runnable/load_settings/…) is
 * deliberately NOT here — the host that pumps a scheduler holds the concrete
 * type and calls those directly.  This keeps the base minimal and its
 * implementers honest about the contract the DSL actually depends on.
 *
 * The shared value types (`scheduling_policy`, `execute_options`,
 * `process_info`, `scheduler_stats`) live here so both schedulers and the base
 * share one definition; `scheduler.h` / `async_scheduler.h` include this.
 */
#ifndef CVC_STATE_EXEC_SCHEDULER_BASE_H
#define CVC_STATE_EXEC_SCHEDULER_BASE_H

#include <atomic>
#include <boost/shared_ptr.hpp>
#include <cstdint>
#include <cvc/state/state_exec/channel_flow.h>
#include <cvc/state/state_exec/host_handles.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace cvc {
class state;
}

namespace cvc::state_exec {

/// Scheduling policies for process selection.
enum class scheduling_policy {
  round_robin, // Equal time slices for all runnable processes
  priority,    // Unix nice-style (-20..19, lower = higher priority)
  priority_rr  // Priority-based, round-robin within same priority
};

/// Options for executing a new process.
struct execute_options {
  std::string name;
  int priority = 0;
  std::string uid;
  std::string gid;
  std::string root_path; // Chroot: confine to subtree (empty = full tree)
  std::string owner;     // Owner-scope tag (Ariadne document/Runtime); "" = unowned
  /// The prefix the owner's scopes are written from: process_info::scope is root_path relative to
  /// it. An Ariadne Runtime gives its document's prefix; "" = the tree's root.
  std::string owner_root;
  uint64_t max_steps = 0;
  double max_time = 0.0;      // TOTAL run-time seconds (a time_budget: see process::time_left)
  double max_step_time = 0.0; // §13.8 per-STEP time cap (fresh each step); 0 = unlimited
  uint64_t max_memory = 0;
  uint64_t max_messages = 0;
  uint64_t max_message_bytes = 0;
  /// The process's own limits.async_steps_per_cpu_ms (docs/STATE_EXEC_EXCEPTIONS.md 3.8): the
  /// steps a CPU millisecond of its async calls is charged, ahead of the tree's settings.
  /// Unset: the tree's, read live (async_steps_per_cpu_ms_from_state): a change applies to the
  /// next charge.
  std::optional<double> async_steps_per_cpu_ms;
  std::unordered_map<std::string, value_t> signal_handlers;
  std::function<void(value_t)> on_complete;
  environment_ptr env;
  /// What the process holds for its life (a spawned child's intrinsics context, td 4.15): freed
  /// with the process object, after its frames.
  std::shared_ptr<void> keep_alive;
  /// The dialect a script's text is read in (docs/CLEW.md), in place of the scheduler's parser
  /// settings' (s-expressions). A process started from a value has no text, and ignores it.
  std::optional<text_dialect> dialect;
  /// The priority floor (docs/STATE_EXEC_LOCKS.md 7.2): how far the process may raise its own
  /// priority. Unset: the submit priority. Given by a host, it clamps under every policy.
  std::optional<int> priority_floor;
  /// Whether a given priority_floor is a host's. False carries a floor that is not, with the
  /// process it belongs to (a migration): the process may still come back to it, and it clamps
  /// only as the submit priority's floor does.
  bool priority_floor_explicit = true;
  /// The spawning process (the DSL's spawn), or -1.
  int parent_pid = -1;
  /// The frame budget the process shares (an Ariadne mount's, docs/roadmap/ARIADNE_SHELL.md
  /// 4.11), or null: see frame_account. The async scheduler keeps it; the sync one ignores it.
  std::shared_ptr<frame_account> account;
  /// Stage 3 (S3-Q5): process::rebind. Non-null: the process is created movable. The async
  /// scheduler keeps it; the sync one ignores it (its processes never move).
  std::function<void(exec_group &)> rebind;
  /// Stage 3 (S3-Q7): process::on_end, called on every end of the process and on a refusal. The
  /// async scheduler calls it; the sync one ignores it (its processes never move).
  std::function<void(const process &)> on_end;
  /// IO-2: the process's stdin, stdout and stderr (process::stdio, stdio_binding.h). Null keeps
  /// today's path. A host with an edge (stdio_pump::binding) sets it; spawn copies the parent's.
  stdio_ptr stdio;
};

/// Snapshot of a single process for query purposes.
struct process_info {
  int pid;
  std::string name;
  process_status status;
  int priority;
  std::string uid;
  std::string gid;
  /// Whose process it is (docs/roadmap/ARIADNE_SHELL.md 4.10): its chroot relative to its owner's
  /// root (process_scope). "" for a document's own programs and an unchrooted process,
  /// "includes.<as>" for a loaded document's.
  std::string scope;
  /// Its owner tag (process::owner; "" = unowned): what S2-Q8's owner rule compares (S2b).
  std::string owner;
  uint64_t step_count;
  // What the steps were spent on (step_kind): reading the script a slice at a time
  // (parser.step_tokens), deep-data work a slice at a time (data.step_nodes), evaluating the
  // rest. data_nodes counts the deep-data work in nodes, whichever steps did it; the times are
  // seconds of scheduler-timed steps.
  uint64_t read_steps = 0;
  uint64_t eval_steps = 0;
  uint64_t data_steps = 0;
  uint64_t data_nodes = 0;
  double read_time = 0.0;
  double eval_time = 0.0;
  double data_time = 0.0;
  double elapsed_time;
  uint64_t current_memory;
  uint64_t peak_memory;
  uint64_t heap_memory = 0;       // measured heap share (heap.h); max_memory covers it too
  uint64_t heap_measurements = 0; // measurements taken so far
  uint64_t heap_alloc_bytes = 0;  // what natives and async kernels reported allocating since
  // What its async calls were charged (docs/STATE_EXEC_EXCEPTIONS.md 3.8): calls made, their run
  // time and CPU time (seconds), and the steps (step_kind::async, in step_count too).
  // elapsed_time includes their run time.
  uint64_t async_calls = 0;
  double async_time = 0.0;
  double async_cpu_time = 0.0;
  uint64_t async_steps = 0;
  uint64_t max_memory;
  double max_time;
  uint64_t message_count;
  uint64_t max_messages;
  uint64_t message_bytes;
  uint64_t max_message_bytes;
  int parent_pid;
  /// Why it ended, when it didn't terminate normally: the kill reason, or "Class: message".
  std::optional<std::string> exit_error;
  /// A failed process's exception (docs/STATE_EXEC_EXCEPTIONS.md 2.6).
  std::optional<value_t> exit_exception;
  /// Its holds (docs/STATE_EXEC_LOCKS.md 5.10), and what it waits for while waiting: "lock
  /// /<absolute key>" (the request's first key; inspect shows it relative to the caller), "msg
  /// <channel>", "send <channel>" (a sender parked on a full `wait` channel, IO-1), "sleep" or
  /// "frame" (gap G-17).
  std::size_t locks_held = 0;
  std::optional<std::string> waiting_on;
  /// The priority the scheduler picks by (the base, or better while it holds a lock a better
  /// process waits for, under a priority policy), and the floor (docs/STATE_EXEC_LOCKS.md 7.2).
  int effective_priority = 0;
  int priority_floor = 0;
  /// The host's live resources it started, by name (host_handles.h): "proc:3", an OS program.
  std::vector<std::string> os;
};

/// One process as its group publishes it (S2-Q9; td 4.5's published info), for readers on other
/// threads: exec_pool::info(pid), and in S2c cross-group ps, inspect, set-priority's check and the
/// pool's weights. No value_t, so a reader shares nothing with the group. Status and identity are
/// as of the publishing run loop's end; steps, run_seconds, memory, peak_memory and message_count
/// may lag up to 100 ms; the gid and the limits are as of the row's last rebuild.
struct published_process {
  int pid = -1;
  std::string name;
  std::string owner;
  std::string uid;
  /// process_info::scope (process_scope of its chroot and its owner's root), computed when the row
  /// is rebuilt; the row carries no chroot or owner root (S2-Q9, Joe 2026-11-23).
  std::string scope;
  int parent_pid = -1;
  process_status status = process_status::ready;
  int base_priority = 0;
  int effective_priority = 0;
  int floor = 0;
  /// The absolute keys of its holds (docs/STATE_EXEC_LOCKS.md 5.10), in the order it took them.
  std::vector<std::string> locks_held;
  /// process_info::waiting_on, or "" when it waits for nothing.
  std::string waits_on;
  std::uint64_t steps = 0;
  double run_seconds = 0.0;
  std::size_t memory = 0;
  /// Its group's policy and whether its floor is a host's (priority_info's, S2c): get-priority of
  /// a pid in another group reads them from the row.
  scheduling_policy policy = scheduling_policy::round_robin;
  bool floor_explicit = false;
  /// process_info's fields of the same names (S2c): a pool-attached exec_coordinator's status
  /// broadcast gives its peers these from the row.
  std::string gid;
  std::uint64_t peak_memory = 0;
  std::uint64_t max_memory = 0;
  double max_time = 0.0;
  std::uint64_t message_count = 0;
  std::uint64_t max_messages = 0;
  std::vector<std::string> os; ///< process_info::os
};

/// Fill `info`'s budget-by-kind fields from a process's evaluation stats.
inline void fill_budget_usage(process_info &info, const evaluation_stats &stats) {
  info.read_steps = stats.steps(step_kind::read);
  info.eval_steps = stats.steps(step_kind::eval);
  info.data_steps = stats.steps(step_kind::data);
  info.data_nodes = stats.data_nodes();
  info.read_time = stats.step_time(step_kind::read);
  info.eval_time = stats.step_time(step_kind::eval);
  info.data_time = stats.step_time(step_kind::data);
}

/// A process's scope (process_info::scope): `root_path` relative to `owner_root`, "" when they are
/// the same. A chroot outside the owner's root is written whole after a '/', as a key outside a
/// program's chroot is.
inline std::string process_scope(const std::string &root_path, const std::string &owner_root) {
  if (owner_root.empty())
    return root_path;
  if (root_path == owner_root)
    return std::string();
  if (root_path.size() > owner_root.size() && root_path[owner_root.size()] == '.' &&
      root_path.compare(0, owner_root.size(), owner_root) == 0)
    return root_path.substr(owner_root.size() + 1);
  return "/" + root_path;
}

/// Fill `info`'s async-call fields from the process.
inline void fill_async_usage(process_info &info, const process &proc) {
  info.async_calls = proc.async_calls;
  info.async_time = proc.async_time;
  info.async_cpu_time = proc.async_cpu_time;
  info.async_steps = proc.async_steps;
  info.heap_alloc_bytes = proc.heap_alloc_bytes;
}

/// Aggregate scheduler statistics.
struct scheduler_stats {
  int total_processes = 0;
  int running = 0;
  int ready = 0;
  int paused = 0;
  int terminated = 0;
  int killed = 0;
  int failed = 0;
  uint64_t total_steps = 0;
  /// Spawns whose priority was clamped to the spawner's floor (docs/STATE_EXEC_LOCKS.md 7.2).
  uint64_t priority_clamped = 0;
};

/// A process's priorities as get-priority reports them (docs/STATE_EXEC_LOCKS.md 7.1, 7.4).
struct priority_info {
  int base = 0;
  int effective = 0;
  int floor = 0;
  scheduling_policy policy = scheduling_policy::round_robin;
  bool floor_explicit = false; // the floor is a host's: it clamps the spawns under every policy
};

/// What a checked priority change came to: applied; unknown (a pid the caller may not see, 7.2);
/// or refused (better than the caller may set).
enum class priority_change { applied, unknown, refused };

/// Who asks for a priority change in another group (S2-Q8, S2c; td 4.5, docs/STATE_EXEC_LOCKS.md
/// 7.2, 7.5): the caller's pid, owner, uid and floor (detail::floor_of: its priority_floor, else
/// its priority) as its own group has them when it asks. The caller's side checks the target's
/// published row against it; a posted control_cmd::kind::set_priority_as carries it, and the
/// target's group checks the change again against its live table. Across groups the rule is the
/// same owner, then the same uid: descent by parent_pid is followed only within one group's table.
struct caller_identity {
  int pid = -1;
  std::string owner;
  std::string uid;
  int floor = 0;
};

class scheduler_base;
class exec_router; // exec_router.h
struct move_order; // async_scheduler.h (Stage 3)

/// A command posted to a scheduler from another thread, applied between its steps (td Stage 0's
/// post_control; gap G-20). L2 has set_priority, and a query (pycvc's between-steps reads); Stage
/// 0 adds kill, pause, resume and signal, each the direct call's host path, unchecked. Stage 2
/// (S2b, S2-Q8) adds kill_owner: async_scheduler::kill_owner(owner), its done given true once
/// applied (a destroyed scheduler refuses it, done(false), rather than dropping it); the pid it is
/// posted with is not read. Stage 3 (S3-Q7) adds move: the async scheduler detaches the pid (-1:
/// each movable ready process) and posts its adopt to `move->to_handle`; done(true) once an adopt
/// is posted, done(false) when nothing moved. The sync scheduler refuses it. S2c (S2-Q8) adds
/// set_priority_as: a program's set-priority of a pid in another group, `value` checked again at
/// the target against `caller` and its live table (detail::check_priority_change on the identity);
/// done(true) once applied, done(false) for a refusal there, which is silent and counted
/// (async_scheduler::ingress_stats::priority_refused). Like set_priority it follows the pid across
/// a move; a moved-away pid's forwarder does not take it, so the target settles it false, counted
/// in priority_refused (R2b N-1). The sync scheduler refuses it.
struct control_cmd {
  enum class kind {
    set_priority,
    query,
    kill,
    pause,
    resume,
    signal,
    kill_owner,
    move,
    set_priority_as
  };
  kind what = kind::set_priority;
  int value = 0;
  std::function<void(scheduler_base &)> query;
  std::string signal; // kind::signal: the name send_signal takes ("SIGKILL" kills)
  std::string owner;  // kind::kill_owner: the owner whose processes it kills
  /// Optional, not used for a query: called once, on the scheduler's thread, with what the direct
  /// call returned, or with false from the scheduler's destructor when the command was never
  /// applied (Stage 3: or with false on the posting thread, inside async_scheduler::post_control,
  /// for a pid that moved on to a group that has closed since). It must not throw, block or take
  /// the GIL.
  std::function<void(bool)> done;
  /// kind::move (Stage 3): where to, and what to call at the target; null for the other kinds.
  std::shared_ptr<move_order> move;
  /// kind::set_priority_as (S2c): who asks; null for the other kinds (and a set_priority_as with
  /// none is refused).
  std::shared_ptr<const caller_identity> caller;
};

/// state_exec.policy under `root` (round_robin, priority, priority_rr), else `fallback`; an
/// unknown value is `fallback` too, and sets *unknown when given.
scheduling_policy policy_from_state(cvc::state &root, scheduling_policy fallback,
                                    bool *unknown = nullptr);

namespace detail {
class lock_home;
/// A new scheduler_base::serial(): 64 random bits (std::random_device), never 0. No counter is
/// shared between schedulers or apps; two schedulers draw the same serial with probability 2^-64.
std::uint64_t new_scheduler_serial();
/// Whether a scheduler made now checks the pump owner's rule in its public mutators (S1-Q4):
/// always in a debug build of the library, else when CVC_EXEC_VERIFY is set (and not 0), read
/// now.
bool pump_owner_verification() noexcept;
} // namespace detail

/// Abstract scheduler — the surface the DSL intrinsics call through
/// `intrinsics_context.sched`.  Implemented by both `scheduler` (sync) and
/// `async_scheduler` (coroutine).  Every method here is invoked by
/// intrinsics.cpp, or by the async host (async_host.h), which charges a call
/// to the process a scheduler is stepping; nothing else belongs in this
/// interface.
///
/// No default arguments on the virtuals (a default arg on a virtual is bound
/// to the static type, a well-known footgun) — the intrinsics always pass
/// arguments explicitly, and the concrete schedulers keep their own defaults
/// for direct callers.
class scheduler_base {
public:
  virtual ~scheduler_base() = default;

  /// This scheduler's serial: random (detail::new_scheduler_serial), so no later scheduler takes
  /// it up as one can its address once it is gone (the foreign-future check, S1-Q2).
  std::uint64_t serial() const noexcept { return serial_; }
  /// Whether its public mutators check the pump owner's rule (S1-Q4), fixed when it was made
  /// (detail::pump_owner_verification).
  bool verifies_pump_owner() const noexcept { return verify_pump_owner_; }

  /// Whether an async function's kernel of this scheduler runs on the calling thread now: on its
  /// executor, in a fan-out chunk of it, or inline in the step that calls it (kernel_thread_scope;
  /// docs/STATE_EXEC_EXCEPTIONS.md 3.7). Its entry points refuse such a call.
  bool kernel_runs_here() const noexcept;
  /// Throw std::logic_error naming `what` when kernel_runs_here().
  void check_not_in_kernel(const char *what) const;

  /// RAII: mark the calling thread as running a kernel of `sched` (null: nothing) while alive;
  /// or, `running` false, lift the marks the thread has (the host's own work inside a kernel's
  /// call: an inline kernel's progress delivered on its scheduler). The scheduler keeps the mark
  /// (by thread), so another scheduler's entry points, and another thread's calls, see nothing of
  /// it.
  class kernel_thread_scope {
  public:
    explicit kernel_thread_scope(scheduler_base *sched, bool running = true);
    ~kernel_thread_scope();
    kernel_thread_scope(const kernel_thread_scope &) = delete;
    kernel_thread_scope &operator=(const kernel_thread_scope &) = delete;

  private:
    scheduler_base *sched_;
    bool running_;
    int slot_ = -1; // its slot in the scheduler's slots, or -1: the overflow list
  };

  // --- Process submission (spawn) ---
  virtual int execute(const std::string &script, const execute_options &opts) = 0;
  virtual int execute(const value_t &expr, const execute_options &opts) = 0;

  // --- Process control (kill/pause/resume/fork/sleep) ---
  virtual bool pause(int pid) = 0;
  virtual bool resume(int pid) = 0;
  virtual bool kill(int pid) = 0;
  virtual int fork(int pid) = 0;

  /// Cooperative sleep: put a process into `waiting`; the pump wakes it once
  /// the deadline passes.
  virtual bool sleep(int pid, double seconds) = 0;

  /// (await expr): yield the process until the next frame boundary. On a frame-driven
  /// scheduler (async_scheduler under the Ariadne pump) it parks the process, re-readied by
  /// wake_awaiting() once per pump. On a scheduler with no frame concept (the sync scheduler,
  /// CLI/pycvc) it is a no-op and `await` degrades to identity (returns its value, no park).
  virtual bool yield_frame(int pid) = 0;

  // --- Inter-process messaging (msg-send/msg-recv) ---
  // Stage 2 (S2b, S2-Q10): on an async scheduler in an app whose router is on, a key homed in
  // another group goes through the router (exec_router.h): receive_message parks the process and
  // subscribes at the home; deliver_to_receivers posts a send to the home and returns 0 once the
  // home took it, or -1 when the home's ingress refused it (its cap: msg-send's "ingress full") or
  // no home is left (~app);
  // pop_pending_message finds nothing for such a key, and pending_message_count gives the count
  // its home last published (MS-11: at most a pump stale; 0 once that home is closed). Never for
  // a '#' key.
  virtual bool receive_message(int pid, const std::string &path) = 0;
  virtual int deliver_to_receivers(const std::string &path, const value_t &msg) = 0;
  virtual std::optional<value_t> pop_pending_message(const std::string &path) = 0;
  virtual std::size_t pending_message_count(const std::string &path) const = 0;

  // --- Channel flow (IO-1: channel_flow.h; docs/roadmap/ARIADNE_STDIO.md 5.3) ---
  // These defaults keep no state for any key: every key is undeclared and open, a declaration
  // and a close are refused, and the stats are the queue's length alone. Both schedulers
  // override them; a forwarder (group_scheduler_ref) passes them on.

  /// Declare `policy` for `key`, a key homed here. True once it holds (declared now, or the same
  /// policy was before); false when `key` has another policy (the first declared stays) or its
  /// home is another group's.
  virtual bool declare_channel(const std::string &key, const channel_flow_policy &policy) {
    (void)key;
    (void)policy;
    return false;
  }
  /// What a program's send of a message of `bytes` payload bytes on `key` comes to now: open
  /// for a key with no state. A `full` answer is counted as a refusal.
  virtual send_gate check_send(const std::string &key, std::size_t bytes) {
    (void)key;
    (void)bytes;
    return send_gate::open;
  }
  /// Park `pid`, the process being stepped, as a sender on `key`, once check_send said park: it
  /// waits as a receiver on detail::send_wait_key(key), for at most `seconds` when given (its
  /// process's time_left: then it is killed time_limit_exceeded, wait_time_limit_exceeded),
  /// behind the senders parked before it. Once `msg` is admitted (when a receive made room)
  /// `admit` runs (its state-bus send), `msg` is queued and the frame gets `reply`; at a close it
  /// gets {status "error" path reason "closed"}, and `msg` is dropped, unpublished. False when it
  /// can't park.
  /// IO-2: a `reply` that is a symbol (print's and eprint's, naming the verb) gives the frame nil
  /// once admitted, and at a close raises channel_closed_error(verb, end) at the frame instead, so
  /// a parked print raises as a later one does (IO-Q2 (a)).
  virtual bool park_sender(int pid, const std::string &key, value_t msg, value_t reply,
                           std::optional<double> seconds, send_admit_fn admit) {
    (void)pid;
    (void)key;
    (void)msg;
    (void)reply;
    (void)seconds;
    (void)admit;
    return false;
  }
  /// Close `key` with `code` (one of is_channel_close_code's) and `reason`: 1 when it was open, 0
  /// when it was closed already, -1 when it can't be closed here (its home is another group's).
  /// Every process parked on it wakes: a receiver with nil after `done`, else raising; a parked
  /// sender with the closed reply. What is queued stays, for receivers to drain.
  virtual int close_channel(const std::string &key, const std::string &code,
                            const std::string &reason) {
    (void)key;
    (void)code;
    (void)reason;
    return -1;
  }
  /// Forget the state of every key that starts with `prefix` (a document's `<root>.channels.`):
  /// its policy, its end and its counts, so the keys take today's path again until declared. A
  /// sender parked on one wakes with the closed reply, its message dropped. What is queued stays.
  /// A document's load (Runtime::set_channel_flow), its move off group 0 and its unload (its
  /// Runtime's teardown) call it. The keys released.
  virtual std::size_t release_channels(const std::string &prefix) {
    (void)prefix;
    return 0;
  }
  /// IO-2: forget one key entirely, its state and its queue (an edge's per-run keys, pycvc's).
  /// False, and nothing changes, while a process, or a host, is parked as a sender on it or waits
  /// on it, or when its home is another group's.
  virtual bool release_channel(const std::string &key) {
    (void)key;
    return false;
  }
  /// IO-2: deliver `msg` to `key` as deliver_to_receivers does, queued past the capacity of a key
  /// with a policy when it doesn't fit (counted as sent). For a print that can't park on a full
  /// `wait` stdout (IO-Q3 (a)): at most one line per such print goes over. A key homed in another
  /// group goes there as deliver_to_receivers sends it.
  virtual int deliver_past_capacity(const std::string &key, const value_t &msg) {
    return deliver_to_receivers(key, msg);
  }
  // --- A host's ends of a channel (IO-9b; ARIADNE_STDIO.md 5.10) ---
  // A host that holds one end of a key homed here, as a running OS program's stdin, stdout and
  // stderr do. On the scheduler's thread, like every call here but post_call. A host whose own
  // thread has something to send posts a call, which sends it.

  /// Send `msg` on `key` for a host, with a program's msg-send's rules: on a full `wait` channel it
  /// is parked, behind the senders parked before it, and `done` is told once, when a receive made
  /// room and the channel took it, or when the channel closed or was released. `done` is told of a
  /// parked send only; every other answer is the result's. A host that keeps the order of what it
  /// sends sends one at a time: the next once this one is over.
  virtual host_send_result host_send(const std::string &key, value_t msg, host_sent_fn done) {
    (void)key;
    (void)msg;
    (void)done;
    return {};
  }
  /// The same for a copy a host's own tee makes (proc-spawn's `{tee: [...]}`): one hop, as
  /// channel_flow_policy::copies are, so a channel that copies on does not copy this one. Of a key
  /// homed in another group it is sent there, where its own rule holds, and is `taken` here.
  virtual host_send_result host_send_copy(const std::string &key, value_t msg, host_sent_fn done) {
    (void)key;
    (void)msg;
    (void)done;
    return {};
  }
  /// Forget a parked send: its message is dropped and its `done` is never told. False when it is
  /// over already.
  virtual bool cancel_host_send(const std::string &key, std::uint64_t ticket) {
    (void)key;
    (void)ticket;
    return false;
  }
  /// Let a parked send go now, whatever the room: it is queued past the capacity (counted as sent,
  /// and copied), and its `done` is told it was taken. For the last of what a host sends, when what
  /// made it has ended and its channel's reader may never make room: a host bounds how much. False
  /// when it is over already.
  virtual bool admit_host_send(const std::string &key, std::uint64_t ticket) {
    (void)key;
    (void)ticket;
    return false;
  }
  /// Receive one message from `key` for a host, as msg-recv does: what is queued, or the end of a
  /// closed and drained channel, at once; else `take` is given the next message sent there, or the
  /// end, once. While it waits a send finds a receiver, so a capacity doesn't hold it back. A
  /// message goes to every receiver waiting, the processes' included.
  virtual host_receive_result host_receive(const std::string &key, host_take_fn take) {
    (void)key;
    (void)take;
    return {};
  }
  /// Stop waiting: `take` is never called. False when it was called already.
  virtual bool cancel_host_receive(const std::string &key, std::uint64_t ticket) {
    (void)key;
    (void)ticket;
    return false;
  }
  /// Any thread: run `fn` on this scheduler's thread, given this scheduler, at its next drain, in
  /// the order posted (post_control's query). An idle run, and a driver waiting for work, wakes for
  /// it. It must not throw. False when it will not run. The caller keeps the scheduler alive for
  /// the call; `fn` is destroyed unrun with a scheduler that goes first. Of a group's scheduler,
  /// and never of a forwarder (resolved()), whose group may change as another thread posts.
  virtual bool post_call(std::function<void(scheduler_base &)> fn) {
    (void)fn;
    return false;
  }

  /// How `key` ended, or null while it is open. Good until the scheduler next changes.
  virtual const channel_end *channel_closed(const std::string &key) const {
    (void)key;
    return nullptr;
  }
  /// Whether a policy was declared for `key`, a key homed here (get_channel_stats' `declared`,
  /// without counting anything): a send on such a key carries its sender's scope (5.3 item 4).
  virtual bool channel_declared(const std::string &key) const {
    return get_channel_stats(key).declared;
  }
  /// (msg-stats ch).
  virtual channel_stats get_channel_stats(const std::string &key) const {
    channel_stats s;
    s.queued = pending_message_count(key);
    return s;
  }

  /// IO-9b: keep the keys that start with `prefix` (`<root>.channels.proc.`), homed here, for the
  /// host's own channels (channel_flow.h): one with no state here has ended, and one that is
  /// closed is forgotten once it is drained. False when its home is another group's, and from a
  /// scheduler that keeps none (this default). release_channels ends it.
  virtual bool reserve_channels(const std::string &prefix) {
    (void)prefix;
    return false;
  }
  /// Whether `key` is under such a prefix, at its home: a strict `channels:` block does not have to
  /// list it, in any group.
  virtual bool channel_reserved(const std::string &key) const {
    (void)key;
    return false;
  }
  /// Whether only the host sends on `key` (channel_flow_policy::host_sends).
  virtual bool channel_host_sends(const std::string &key) const {
    (void)key;
    return false;
  }

  // --- A host's live resources (IO-9b: host_handles.h) ---
  /// Record that the process `h.pid` started a resource the host runs, with its channels homed
  /// here: listed in its row (process_info::os), and refused by a move or a snapshot that would
  /// leave it behind, until it is dropped. False for a name held already, and from a scheduler
  /// that keeps none (this default).
  virtual bool hold_handle(host_handle h) {
    (void)h;
    return false;
  }
  /// The resource is over, and its channels released. False for a name not held.
  virtual bool drop_handle(const std::string &name) {
    (void)name;
    return false;
  }

  // --- Process info (self/ps) ---
  virtual std::vector<process_info> list_processes() const = 0;
  virtual std::optional<process_info> get_process_info(int pid) const = 0;
  virtual scheduler_stats get_stats() const = 0;
  virtual int current_pid() const = 0;
  virtual const process_ptr &current_process() const = 0;

  // --- State-watch registry (state-watch/state-unwatch) ---
  virtual void set_watch_root(cvc::state *root) = 0;
  /// The same for a root a program's step gives (state-watch's, S0.md section 0, item 20): the
  /// scheduler keeps `pin` (a hold on `root`, and on its ancestors when the caller's pin holds
  /// them) for as long as `root` is its watch root, since no host keeps it alive. A later
  /// set_watch_root, of either form, replaces or drops it. This default ignores `pin`.
  virtual void set_watch_root(cvc::state *root, boost::shared_ptr<cvc::state> pin) {
    (void)pin;
    set_watch_root(root);
  }
  /// The root set_watch_root() gave, or null. state-watch sets one only on a scheduler that has
  /// none (S0.md section 0, item 20).
  virtual cvc::state *watch_root() const { return nullptr; }
  virtual void register_watch_handler(int pid, int watch_id, value_t handler,
                                      const std::string &path) = 0;
  /// A watch that resolves `path` under its own `root` (a chrooted context's: td 4.8), pinned by
  /// the entry; null resolves under the scheduler's watch root. This default ignores `root`, and
  /// state-watch no longer moves the watch root for a chrooted context, so a scheduler that keeps
  /// it resolves a chrooted watch under its own watch root: override it.
  virtual void register_watch_handler(int pid, int watch_id, value_t handler,
                                      const std::string &path, boost::shared_ptr<cvc::state> root) {
    (void)root;
    register_watch_handler(pid, watch_id, std::move(handler), path);
  }
  virtual void unregister_watch_handler(int pid, int watch_id) = 0;

  // --- Async calls (await, and the async host: docs/STATE_EXEC_EXCEPTIONS.md 3) ---

  /// receive_message with a time limit: past `seconds`, a call waiting in the await_call phase
  /// raises TimeoutError ((await f seconds)).
  virtual bool receive_message_until(int pid, const std::string &path, double seconds) = 0;
  /// The steps a CPU millisecond of `proc`'s async calls is charged: its own
  /// async_steps_per_cpu_ms, else the tree's (async_steps_per_cpu_ms_from_state), read now.
  virtual double async_steps_per_cpu_ms(const process &proc) = 0;

  // --- Locks (with-lock: docs/STATE_EXEC_LOCKS.md) ---

  /// The scheduler's lock home, made on first use, with a private manager when the host gave it
  /// none (design 8.4); null from a scheduler without lock support. Only a with-lock that
  /// reaches the manager, and lock-query, ask for it: a path a non-locking program can reach
  /// reads process::locks instead, so such a program never makes a home.
  virtual detail::lock_home *locks() { return nullptr; }
  /// Whether the process table's indexes agree with its processes (O(n); for tests: gap G-38).
  virtual bool check_tables() const { return true; }

  // --- Priorities (docs/STATE_EXEC_LOCKS.md 7.4) ---

  /// A host's change of a process's base priority, unchecked. False for an unknown pid.
  virtual bool set_priority(int pid, int priority) {
    (void)pid;
    (void)priority;
    return false;
  }
  virtual std::optional<priority_info> get_priority(int pid) const {
    (void)pid;
    return std::nullopt;
  }
  /// The DSL's set-priority: `caller_pid` changes `pid`'s base as design 7.2 allows. The async
  /// scheduler also takes a pid the app's directory has in another group (S2c, S2-Q8): checked
  /// against its published row (same owner, then same uid; the floors), then posted as
  /// control_cmd::kind::set_priority_as, and `applied` means requested; a moved-away pid is
  /// unknown until Stage M's control forwarding (SM2-Q6).
  virtual priority_change set_priority_checked(int caller_pid, int pid, int priority) {
    (void)caller_pid;
    (void)pid;
    (void)priority;
    return priority_change::unknown;
  }
  /// The DSL's get-priority: nullopt for a pid the caller may not see. The async scheduler also
  /// reads a pid in another group from its published row (S2c), by the same rule as
  /// set_priority_checked's.
  virtual std::optional<priority_info> get_priority_as(int caller_pid, int pid) const {
    (void)caller_pid;
    (void)pid;
    return std::nullopt;
  }
  virtual bool set_priority_floor(int pid, int floor) {
    (void)pid;
    (void)floor;
    return false;
  }
  virtual scheduling_policy policy() const { return scheduling_policy::round_robin; }
  /// A spawn's priority was clamped to the spawner's floor: count it (gap G-40).
  virtual void note_priority_clamped() {}

  // --- Process control across groups (S2b; td 4.5; S2-Q7, S2-Q8) ---

  /// A program's kill, pause or resume (`what`) of `pid`, for a caller whose owner is
  /// `caller_owner` ("" for an unowned process or a host's context), under the owner rule
  /// (exec_router.h). A pid of this scheduler: the direct call's result when the caller is
  /// unowned or the pid has its owner, else false, as for an unknown pid. A pid the app's directory
  /// has in another group with the caller's owner, which is not "": posted there, true
  /// ("requested", even where the direct call would say false). Anything else: false. This
  /// default is the local half (the async scheduler adds the directory's); `what` other than kill,
  /// pause or resume gives false.
  virtual bool control_as(const std::string &caller_owner, int pid, control_cmd::kind what) {
    if (what != control_cmd::kind::kill && what != control_cmd::kind::pause &&
        what != control_cmd::kind::resume)
      return false;
    if (!caller_owner.empty()) {
      const std::optional<process_info> info = get_process_info(pid);
      if (!info || info->owner != caller_owner)
        return false;
    }
    if (what == control_cmd::kind::kill)
      return kill(pid);
    return what == control_cmd::kind::pause ? pause(pid) : resume(pid);
  }

  // --- Stage 3 (S3-Q4) ---

  /// The app's router this scheduler routes through (async_scheduler::set_router), where
  /// spawn-isolated finds its owner's spawn set and the pid source; null for a scheduler outside
  /// the routing (the sync scheduler, a plain pycvc Exec's, a bare one), whose spawn-isolated
  /// children run in it.
  virtual exec_router *app_router() const noexcept { return nullptr; }

  // --- Stage 3 (S3b; S3-Q4, S3-Q5) ---

  /// The scheduler that runs the calling context's process: this one, except for a movable
  /// process's forwarder (group_scheduler_ref), which gives the group's scheduler holding it now.
  /// A check that compares a scheduler's identity or reads its non-virtual members (serial(),
  /// kernel_runs_here(); check_future_owner) reads them here, and a context copied for a plain
  /// spawn copies it (make_spawn_context).
  virtual scheduler_base &resolved() noexcept { return *this; }
  /// spawn-isolated's fallback (S3-Q4: no spawn set for the caller's owner, so the child runs in
  /// this scheduler) is logged once per scheduler: true on the first call only. Any thread.
  bool first_isolated_fallback() noexcept {
    return !isolated_fallback_logged_.exchange(true, std::memory_order_relaxed);
  }

private:
  std::atomic<bool> isolated_fallback_logged_{false}; // first_isolated_fallback
  const std::uint64_t serial_ = detail::new_scheduler_serial();
  const bool verify_pump_owner_ = detail::pump_owner_verification();
  // The threads running a kernel of it now, and those whose marks are lifted
  // (kernel_thread_scope), one slot per scope: each thread writes and looks for its own id only.
  // Scopes past the slots go to the overflow list, under kernel_mu_. `kernels_` counts the marking
  // scopes alive, so a check with none reads one atomic.
  static constexpr int kKernelSlots = 16;
  static constexpr int kLiftedSlots = 4;
  std::atomic<int> kernels_{0};
  std::atomic<int> lifted_{0};
  std::atomic<std::thread::id> kernel_threads_[kKernelSlots] = {};
  std::atomic<std::thread::id> lifted_threads_[kLiftedSlots] = {};
  std::atomic<int> kernel_overflow_count_{0};
  mutable std::mutex kernel_mu_;
  std::vector<std::pair<std::thread::id, bool>> kernel_overflow_; // (thread, running)
};

/// limits.async_steps_per_cpu_ms when nothing sets it: what the steps cost, a step being about
/// 0.09 to 0.13 CPU microseconds on the async scheduler and 0.08 to 0.1 on the sync one (a loop
/// of arithmetic, DSL function calls, list and dict work; MSVC Release, x64, 2026-10-28, after
/// the evaluator's hot-path work: the StepCostSetsTheDefaultRate case of
/// state_exec_async_calls_test), rounded down. A macOS arm64 runner measured 8,100 to 8,700 steps
/// per CPU millisecond.
inline constexpr double kDefaultAsyncStepsPerCpuMs = 8000.0;

/// limits.async_steps_per_cpu_ms from the state tree under `root`:
/// `state_exec.schedulers.<scheduler_id>.limits.async_steps_per_cpu_ms` (when scheduler_id is
/// not empty), then `state_exec.defaults.limits.async_steps_per_cpu_ms`, then
/// kDefaultAsyncStepsPerCpuMs. A node that isn't a non-negative decimal number is skipped.
double async_steps_per_cpu_ms_from_state(cvc::state &root, const std::string &scheduler_id);

/// Publish the effective limits.async_steps_per_cpu_ms under the scheduler's own subtree, at
/// `state_exec.schedulers.<scheduler_id>.effective.async_steps_per_cpu_ms`. Not at its
/// `limits.` key: that one is an input, read ahead of the defaults, so writing the value there
/// would pin it.
void publish_async_steps_per_cpu_ms(cvc::state &root, const std::string &scheduler_id, double rate);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_SCHEDULER_BASE_H
