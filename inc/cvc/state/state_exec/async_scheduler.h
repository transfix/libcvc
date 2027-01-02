/**
 * @file async_scheduler.h
 * @brief Coroutine-enabled scheduler using async_stackless_evaluator.
 *
 * Extends the synchronous scheduler with task<T> coroutine integration,
 * enabling cooperative multitasking via co_await.  Each run_one() call
 * advances a single process by one time slice and returns a task<T>.
 */
#ifndef CVC_STATE_EXEC_ASYNC_SCHEDULER_H
#define CVC_STATE_EXEC_ASYNC_SCHEDULER_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cvc/state/state_exec/activation.h>
#include <cvc/state/state_exec/async_stackless_evaluator.h>
#include <cvc/state/state_exec/detail/lock_home.h>
#include <cvc/state/state_exec/exec_router.h> // group_ref, route_entry (S2b)
#include <cvc/state/state_exec/heap.h>        // cycle_registry
#include <cvc/state/state_exec/lock_manager.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/process_table.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/scheduler_base.h>
#include <cvc/state/state_exec/state_value_codec.h> // restore_env_fn (MC.7)
#include <cvc/state/state_exec/task.h>
#include <cvc/state/state_exec/types.h>
#include <deque>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace cvc {
class state;
}

namespace cvc::state_exec {

class async_call;
struct random_stream; // stdlib.h

// ---------------------------------------------------------------------------
// Stage 3: posted processes and moves between groups (S3-Q4, S3-Q6, S3-Q7, S3-Q10)
// ---------------------------------------------------------------------------
//
// The rules (frozen by S3a.0; docs/STATE_EXEC_THREADED.md 4.15):
//
// - A posted process (posted_process) is the ordered ingress's fourth kind of entry: a spawn (a
//   child to create, its pid already drawn and its directory entry written by the poster) or an
//   adopt (a live process another group detached). post_process pushes it, never capped, and
//   refuses it (false) unless the scheduler is open: not routed out (leave_router's step 2d) and
//   not being destroyed; a refused entry stays with the poster. Under the ingress mutex it runs
//   the entry's under_lock, and only then pushes. Lock order: the ingress mutex, then a directory
//   shard's mutex (and in S3c the lock manager's); nothing takes them the other way. A move's post
//   (below) holds the source's and the target's ingress mutexes together (std::scoped_lock, the
//   only place two ingress mutexes nest), then the target's pub_mu_, the source's (each alone)
//   and a directory shard.
// - Never dropped. Every path that meets one has an explicit case: apply_entry applies it (a
//   spawn whose child can't be made, its script not parsing, is refused there and the drain goes
//   on: the poster's error); entry_threw (an adopt that threw) kills the process with "internal
//   error", counted; a spawn that threw (no memory) is refused; requeue_ingress puts it back, and
//   with no memory refuses it as the destructor does; leave_router's step 2d keeps it for the
//   destructor, as it keeps commands;
//   the destructor refuses it: a spawn's directory entry erased and placed(pid, false); an adopt's
//   tracking retracked into this registry, the process marked killed, its lock mirror cleared,
//   its directory entry erased, its on_end called and adopt_killed counted.
// - The owner gate (detail::owner_gate, exec_router.h): the poster entered the process's owner's
//   gate before posting; the target leaves it once it applied or refused the entry. A spawn
//   applied while the gate is closing is refused (placed(pid, false)); an adopt applied then is
//   killed, its on_end called.
// - A move (control_cmd::kind::move, applied in the source's drain: no process current, no run
//   open, its token held). Detach, on the source, in order: can_move and check_target (a heap
//   measurement in flight refuses, as other data work does: dropping and redoing it would add
//   steps to the moved process); check_isolated({p}) in counts mode with a census (on `shared`,
//   collect the source's registry once, if anything was tracked since its last collection, and
//   walk again); end a stale remote wait with its unsubscribe; take it out of the table
//   (process_table::detach) and its account out of the source's accounts; take_tracking; enter
//   the gate; the post, under both ingress mutexes: refused unless the target is open; the
//   moved-to entry (the last 4096 moved pids) and the target's in-flight row; S3c's holder rekey
//   (a failure refuses it, undoing those); the directory entry moved; the adopt pushed, then the
//   source's queued commands for the pid behind
//   it, in order (the drain puts what follows a move control back into the queue before applying
//   it, and takes back only that after); the source's counts. So one poster's commands for one pid
//   keep their order across the move: a command posted to the source afterwards is posted on to
//   the target by the posting thread (post_control), and one already in a batch is forwarded.
//   Refused: leave the gate, re-insert the process untouched (insert_ordered at its place, the
//   round-robin index as it was), note its account, retrack into the source; done(false). Posted:
//   done(true).
// - Adopt, in the target's drain: the allocating steps first, so a throw leaves nothing half done;
//   inherited_priority = INT_MAX, insert_ordered, adopt_account; retrack into this registry; if
//   the owner's gate was closing (read before the insert), kill it there (its on_end called); else
//   rebind(target group); for a holder
//   in a priority home, read_inh and update (dead until S3c); the generation moves (the directory
//   moved at the post). The process keeps its pid, inbox, signals, handlers and budgets, and no
//   step is charged for the move.

/// Why can_move refuses a process (S3-Q7), or none. Each single check is public
/// (async_scheduler::check_*), so can_move and Stage M's can_snapshot compose them differently.
enum class move_refusal : std::uint8_t {
  none,
  unknown,        ///< no such pid here
  not_ready,      ///< parked, paused, frozen (MC.3a), running or ended
  current,        ///< being stepped, or inside a run
  reap_marked,    ///< to be reaped after its step
  data_work,      ///< deep-data work or a heap measurement in flight
  reading,        ///< its script is still being read
  async_call,     ///< an async call in flight (async_calls_ scanned)
  watches,        ///< state watches, or watch events pending, or in a watch handler
  fork_family,    ///< it forked, or was forked from, a live process here (shared frames)
  lock_wait,      ///< a lock waiter, or a ticket, or a lock expiry pending
  holder,         ///< it holds a lock (until S3c: lock_home::moves_holders())
  on_complete,    ///< an on_complete callback, which may capture its group
  not_movable,    ///< not created movable (process::rebind is null)
  shared_account, ///< another live process shares its frame account
  other_manager,  ///< the target attaches another lock manager
  owner_closing,  ///< its owner's gate is closing (pool.kill_owner)
  shared,         ///< the isolation walk refused it (any verdict but isolated)
  target_closed,  ///< the target refused the post (routed out, destroying, or not a group)
  unwritable,     ///< Stage M: the codec refused to write it (a closure generator)
  channel_flow,   ///< IO-1: a parked sender, or a channel with a policy or an end, that a move
                  ///< can't carry until the codec part of IO-1 (channel_flow.h)
  os_process      ///< IO-9b: a live resource of the host's it started, an OS program
                  ///< (host_handles.h), which stays where its host runs it
};
/// "none", "unknown", "not ready", ..., "shared", "target closed".
std::string to_string(move_refusal r);

/// A move control's order (control_cmd::move; S3-Q7, S3-Q9): where to, posted with the control
/// by pool.move, a forced move or a test.
struct move_order {
  /// The target group: a process's rebind is called with it. Must be the group to_handle names.
  exec_group *to = nullptr;
  /// The target's handle, taken while the target was known alive: the post goes through it, so a
  /// target torn down meanwhile refuses it.
  group_ref to_handle;
  /// Called on the target's thread once per moved process: true once adopted, false when the
  /// target killed it (its owner's gate closing, an adopt that threw, the target destroyed).
  std::function<void(int pid, bool adopted)> on_adopt;
  /// The walk's cap (isolation_options::max_nodes): forced moves pass 1 << 16.
  std::size_t max_nodes = std::size_t{1} << 20;
};

/// Stage M's family unit (MC.6; docs/roadmap/ARIADNE_SHELL_SH17.md 4.14): what snapshot_family
/// carries besides the processes, and how it checks them.
struct family_options {
  /// The channel keys whose waiting messages travel with the family: each key equal to one of
  /// these, or under it (the root, a '.', then more). A mount's are under its chroot (SH17 4.4).
  std::vector<std::string> key_roots;
  /// The isolation walk's cap (isolation_options::max_nodes).
  std::size_t max_nodes = std::size_t{1} << 20;
  /// Take a member whose stdin, stdout and stderr are its host's own edge's
  /// (stdio_binding::host_edge), without them: where it is restored, that host's take their place.
  /// False: any binding refuses, as the snapshot carries none.
  bool host_stdio = false;
  /// The snapshot verb's, whose restore gives the process its restorer's binding: a member bound
  /// to its host's own edge keys alone may be written (snapshot(pid, node, by_verb) too). A host's
  /// own snapshot leaves it false: nothing would give the process its binding back.
  bool by_verb = false;
};

/// Whether a family can be snapshotted (async_scheduler::can_snapshot). A refusal names the
/// member, and for one the isolation walk found shared with a process outside the family, that
/// process and the object's path.
struct family_check {
  /// none; unknown, current, reap_marked, data_work, async_call, lock_wait, holder (S3a's single
  /// checks); shared (the isolation walk: any verdict but isolated).
  /// unwritable: the codec refused to write the family (snapshot_family: a closure generator;
  /// the message says where).
  /// channel_flow: a member parked as a sender, or waiting on a key with IO-1 state, or a key
  /// under key_roots has such state (channel_flow.h): the codec carries none of it yet.
  /// os_process: a member started a program that is still live, or one of a live program's channels
  /// is under key_roots, whoever started it (host_handles.h). The message names it.
  move_refusal what = move_refusal::none;
  int pid = -1;        ///< the member refused (current: the process being stepped)
  int outsider = -1;   ///< shared: the process outside the family that reaches it, if one does
  std::string message; ///< "snapshot: pid 12 has an async call in flight"; "" when none
  /// snapshot_family: how many waiting messages it wrote, by key (take_pending_messages).
  std::unordered_map<std::string, std::size_t> carried;
  bool ok() const noexcept { return what == move_refusal::none; }
};

/// restore_family's pids: each member keeps its pid (refused if one is taken here), or gets a new
/// one (the map is returned; pids inside values are not rewritten).
enum class family_pids : std::uint8_t { keep, remap };

/// What restore_family did.
struct family_restored {
  std::vector<int> pids;                ///< the members' pids here, in the snapshot's order
  std::unordered_map<int, int> pid_map; ///< each member's pid in the snapshot -> its pid here
  std::string refused;                  ///< why nothing was restored; "" when the family was
  bool ok() const noexcept { return refused.empty(); }
};

/// A process posted to a group's ordered ingress (S3-Q4, S3-Q7): a spawn or an adopt. Boxed in the
/// ingress (a unique_ptr), so the variant does not grow.
struct posted_process {
  enum class kind : std::uint8_t { spawn, adopt };
  kind what = kind::spawn;
  // spawn: the child to create, with `pid` (drawn by the poster from the app's pid source, its
  // directory entry already written), from `script` with `opts` (its env, keep_alive, rebind and
  // on_end set), at the target's next drain, in pid order (insert_ordered).
  int pid = -1;
  std::string script;
  execute_options opts;
  // adopt: the detached process, the registry entries its walk took, and the target group.
  process_ptr p;
  moved_tracking tracking;
  exec_group *to = nullptr;
  /// The owner's gate the poster entered (null: none); the target leaves it.
  std::shared_ptr<detail::owner_gate> gate;
  /// Run by post_process under the target's ingress mutex, once it is known open, before the
  /// push: a move's directory move (and S3c's holder rekey). It must not throw, block or post.
  std::function<void()> under_lock;
  /// On the target's thread: a spawn created (true) or refused (false); an adopt applied (true)
  /// or killed (false). Never called when post_process returned false.
  std::function<void(int pid, bool created)> placed;
};

/// Async process scheduler using C++20 coroutines.
///
/// Same semantics as the sync scheduler. step() and run() are coroutines for a coroutine
/// executor to await; a step never suspends inside (a process's step runs to its end on the
/// calling thread), so sync_step() and sync_run() step without making a coroutine frame.
///
/// Implements scheduler_base — the intrinsic-facing surface — so the DSL
/// intrinsics (spawn/sleep/msg-send/msg-recv/self/ps/kill/pause/resume + the
/// state-watch registry) drive it identically to the sync scheduler.
class async_scheduler : public scheduler_base {
public:
  explicit async_scheduler(scheduling_policy policy = scheduling_policy::round_robin);
  /// A group's scheduler (docs/STATE_EXEC_THREADED.md 4.2): its global environment is
  /// environment::extend(base). A program's `set` binds in its process's own run env, and nothing
  /// a program writes reaches `base` (which may be frozen: the shared builtins).
  async_scheduler(scheduling_policy policy, environment_ptr base);
  /// Destroys the lock home first (protocol 5.7), before any other member goes; then a posted
  /// command never applied gets done(false).
  ~async_scheduler() override;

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

  // --- Groups (docs/STATE_EXEC_THREADED.md 4.1, 4.5, 4.7, 4.10; Stage 1) ---

  /// Use `r` (null: none) for this scheduler's tracked objects: its evaluation context has it, and
  /// its due check and its exit notes name it, so they reach `r` whichever thread drives it (a
  /// host's kill(pid) between pumps included). The owner keeps `r` alive, and collects and frees
  /// it after this scheduler and its environments are gone. Unset, its evaluator's own registry is
  /// used (made at the first use, collected and freed with the scheduler).
  void set_cycle_registry(cycle_registry *r);
  /// The registry set_cycle_registry() gave, or null.
  cycle_registry *registry() const noexcept { return registry_; }
  /// Use `s` (null: none) for math.random, in its evaluation context. The owner keeps it alive.
  void set_random_stream(random_stream *s);
  /// DSL coverage (coverage.h): count what its processes run into a shard of its own, bound in
  /// its evaluation context, and register the scripts it parses (and its spawns') in `r`. The
  /// shard merges into `r` when the scheduler goes, at merge_coverage(), and when coverage is set
  /// again (null: off, after merging what was counted). The owner keeps `r` alive past the
  /// scheduler. Call it while nothing steps the scheduler (an exec_group's options::coverage
  /// calls it as the group is made).
  void set_coverage(coverage_registry *r);
  coverage_registry *coverage() const noexcept { return coverage_; }
  /// Merge what the shard counted so far into the registry set_coverage() gave (nothing without
  /// one). Only while nothing steps the scheduler: between pumps, or under its pump token.
  void merge_coverage();
  /// The context its processes' steps run in (exec_context): its registry and random stream, and
  /// during a step the step's deadline and allocation guard. An exec_group's pump sets the group
  /// in it.
  exec_context &evaluation_context() { return evaluator_.context(); }
  /// Draw new pids from `source` (its fetch_add(1)) instead of this scheduler's own counter, so the
  /// schedulers sharing it never repeat a pid (td 4.5, B32): the app pool's groups and the app
  /// scheduler. `source` must be above every pid this scheduler has issued (process_table's
  /// insert rule).
  void set_pid_source(std::shared_ptr<std::atomic<int>> source);

  /// RAII: the calling thread is this scheduler's pump owner while the scope lives (S1-Q4). The
  /// rule is "no owner, or me": it takes an unset owner, nests in a scope of the same thread, and
  /// restores what it found. Another thread's owner makes the constructor throw
  /// std::runtime_error(kPumpedElsewhereError). A driver holds one while it drives: an exec_group's
  /// pump (the group's token, taken per pump by the pool), pycvc's Exec::run until it quiesces,
  /// the Python pump wrappers per call.
  class pump_owner_scope {
  public:
    explicit pump_owner_scope(async_scheduler &s);
    ~pump_owner_scope();
    pump_owner_scope(const pump_owner_scope &) = delete;
    pump_owner_scope &operator=(const pump_owner_scope &) = delete;

  private:
    async_scheduler &s_;
    std::thread::id outer_;
  };
  /// Any thread (one relaxed load): whether a thread other than the caller holds the pump owner.
  bool pumped_elsewhere() const noexcept;

  // --- Stage 2: the continuous pool (S2a; docs/STATE_EXEC_THREADED.md 4.4, 4.9) ---

  /// Install `fn(ctx)` as the notifier of this scheduler's wakeup, which its lock home's port
  /// shares (detail::wakeup::set_notifier, S2-Q2). While one is installed, every post calls it,
  /// whatever idle_waiting_ says: post_message, post_async_completion and post_control under the
  /// ingress mutex, a lock post under the port's mu_ (lock_port::post, unchanged); and
  /// wait_for_work() must not be called (asserted). nullptr clears it. Any thread; returns once no
  /// call of the old notifier runs. exec_pool::attach installs one and detach clears it;
  /// ExecPool.run_all installs one per pooled group for its batch (S2-Q6).
  void set_wake_notifier(detail::wake_notifier fn, void *ctx);
  /// Whether a notifier is installed (any thread).
  bool has_wake_notifier() const noexcept;

  /// What the last run loop left (S2-Q4), computed at its end on the pump owner's thread while a
  /// wake notifier is installed (a pool attached the group, or a host batch waits on it:
  /// ExecPool.run_all, the bench's fork-join async point), the only readers; otherwise it is left
  /// as it was, so a scheduler with no notifier runs master's loop exactly (R2b S-m2: the timer
  /// peek pops stale heap entries). exec_group::pump copies it into pump_result. Pump owner only.
  struct run_report {
    /// A process was ready when the run loop ended (its step or time budget ran out first).
    bool runnable = false;
    /// The earliest time the scheduler has work of its own that no post announces: its earliest
    /// timer (a sleeper's wake, a timed receive's deadline, a lock wait's deadline), an async
    /// call's registration timeout or next charge (the 1 ms beat of a process with a step or time
    /// limit), its cycle collection falling due, and now + 1 ms while a process waits for the
    /// next frame (yield_frame, which a pump's wake_awaiting readies); time_point::max(): none.
    std::chrono::steady_clock::time_point next_deadline =
        std::chrono::steady_clock::time_point::max();
    /// next_deadline is a sleeper's or a timed wait's, to be kept precisely (detail::wakeup's
    /// precise wait, S2-Q3); every other deadline is coarse.
    bool precise = false;
    /// process_table::best_runnable() when the run loop ended.
    std::optional<int> best_runnable;
    /// A process waits for the next frame (yield_frame) when the run loop ended.
    bool awaiting_frame = false;
  };
  const run_report &last_run_report() const noexcept { return run_report_; }

  /// The long-step monitor (S2a.7, S2-Q11): a step that takes longer than the threshold (at
  /// slice_steps above 1, a run's 16-step window), one that throws included, is counted
  /// (long_steps()) and reported to the sink with the call-site name of the native it ended in
  /// ("native" on the higher-order path, "(no native)" when it applied none), at most once per name
  /// per minute. The threshold is the tree's state_exec.long_step_ms when it is set, else the
  /// default set here; 0: off. A pool with workers gives the groups it pumps a default of 1 ms.
  /// With no sink, caught steps are only counted. Pump owner, or before the first pump.
  using long_step_sink = std::function<void(const std::string &native, double seconds)>;
  void set_long_step_sink(long_step_sink sink);
  void set_long_step_default(double seconds);
  /// The steps (or windows) the monitor caught since the scheduler was made (any thread).
  std::uint64_t long_steps() const noexcept { return long_steps_.load(std::memory_order_relaxed); }

  // --- Stage 2: the router and process control across groups (S2b; td 4.5, 4.6; S2-Q7..S2-Q10;
  // the rules are exec_router.h's) ---

  /// Join the app's routing as the group `self` names: exec_group's constructor (an app's group)
  /// and app::exec_scheduler() (group 0). From then on messaging on a key homed in another group
  /// goes through `router` while it is active, the pids this scheduler issues are written to its
  /// directory at their creation and erased at their reap, and each run loop publishes the
  /// processes' rows. Once, before the first process. A scheduler never given one (a plain pycvc
  /// Exec, a bare scheduler, a group with no app) never routes, writes or publishes anything.
  void set_router(exec_router *router, group_ref self);
  exec_router *router() const noexcept { return router_; }
  /// The handle set_router gave (empty with none).
  const group_ref &route_self() const noexcept { return route_self_; }
  /// The teardown's step (S2b.4, S2b.R3; exec_router.h, "Teardown and rehoming"): close this
  /// group's handle, send what it holds on (pending messages, remote-waiter records, broadcast
  /// trackers, queued messages and router entries, then its handle's late entries until none are
  /// left, sealing the handle if they keep coming), each key's to one target, and then, under the
  /// handle's lock, unregister its prefixes, keep the targets as the handle's forwarding addresses
  /// and mark it done. The token holder, before the kills (the lock port's close may come before
  /// or not; the kills may already have run: Ariadne's move). A second call finds the handle done;
  /// a throw still unregisters and marks it done. Nothing without a router.
  void leave_router();
  /// Any thread (group_ref::post, which keeps the scheduler alive): push a router entry into the
  /// ordered ingress, as post_message's posts are pushed (a wait or the notifier is woken). False
  /// when the scheduler is being destroyed, or `e` is a send (not uncapped) and the ingress holds
  /// ingress_cap() capped entries (counted in ingress_counters().ingress_refused).
  bool post_route(detail::route_entry e);
  /// Per-pid delivery (td 4.6's deliver; S2b.1): when `pid` waits on `key` with recv_seq `seq`,
  /// give it `msg` as deliver_to_receivers gives a waiter its message, ready it, and return true;
  /// else false (stale). Scheduler thread.
  bool deliver_to(int pid, std::uint64_t seq, const std::string &key, const value_t &msg);
  /// IO-1: as deliver_to, for a key its home closed with an end other than done: the wait raises
  /// `error` at its receive instead of getting a message.
  bool raise_to(int pid, std::uint64_t seq, const std::string &key, const value_t &error);

  /// The ingress cap (S2-Q10): the capped entries (send entries and host post_message posts) the
  /// ingress may hold undrained; 0: none. The tree's state_exec.groups.ingress_cap, else 65536; a
  /// value set here wins over the tree's. Scheduler thread.
  void set_ingress_cap(std::size_t cap);
  std::size_t ingress_cap() const noexcept { return ingress_cap_; }
  /// The ingress's counters since the scheduler was made (td 4.17, S2-Q10), any thread.
  struct ingress_stats {
    std::uint64_t ingress_refused = 0; ///< capped entries refused at the cap
    std::uint64_t requeued = 0;        ///< messages a requeue gave back to this home
    std::uint64_t stale_dropped =
        0; ///< stale deliveries dropped (a waiter already had the message)
    std::uint64_t pending_dropped = 0; ///< messages a full pending FIFO dropped
    std::uint64_t control_refused = 0; ///< commands refused (never applied, or one that threw)
    std::uint64_t throw_dropped = 0;   ///< entries a drain's throw left unapplied, not put back
    /// messages and router entries no home took: the destructor's, a teardown's ('#' keys, an
    /// island's own messages) and a forward that found no home left (~app)
    std::uint64_t destroy_dropped = 0;
    /// set_priority_as commands the target's check refused (S2c, S2-Q8: silent, counted here, not
    /// in control_refused), and one settled false for a pid moved away (MC.8). One refused before
    /// that check (the destructor's, a drain's throw, a requeue or forward that failed) counts in
    /// control_refused, as any command does. Last, as fields are appended (S2.md section 8).
    std::uint64_t priority_refused = 0;
  };
  ingress_stats ingress_counters() const noexcept;

  /// What the last run loop published (S2-Q9), any thread. Zero before the first publish, and
  /// always for a scheduler with no router.
  struct published_summary {
    bool runnable = false;
    std::chrono::steady_clock::time_point next_deadline =
        std::chrono::steady_clock::time_point::max();
    std::optional<int> best_runnable;
    int processes = 0;           ///< its live processes (not ended ones awaiting their reap)
    std::uint64_t publishes = 0; ///< run loops that published so far
  };
  published_summary published() const noexcept;
  /// `pid`'s published row, any thread; nullopt for a pid the last publish did not have.
  std::optional<published_process> published_info(int pid) const;
  /// Every published row, in pid order, any thread (S2c's cross-group ps filters them by owner).
  std::vector<published_process> published_rows() const;
  /// S2c (MS-11): `key`'s pending count as this home last published it, any thread: what
  /// msg-pending in another group reads (exec_router::published_pending). While the router is
  /// on, each publish writes the count of every key whose pending FIFO changed since the last
  /// one, so it is at most a pump stale. 0 for a key with none, and always with no router.
  std::size_t published_pending(const std::string &key) const;
  /// IO-9b: whether `key` is a name this home keeps for its host (reserve_channels), any thread:
  /// what channel_reserved in another group asks.
  bool published_reserved(const std::string &key) const;
  /// S2c (MS-11): whether any key's count is published, any thread. A run loop that sees the
  /// router off drops them all; until one runs, what was published while it was on stays (the
  /// router's wake of group 0 reads it, exec_router::register_prefix).
  bool has_published_pending() const;

  // --- Stage 3: posted processes and moves (S3a; the rules above the class) ---

  /// Any thread: push `pp` (a spawn or an adopt) into the ordered ingress, never capped, after
  /// running its under_lock under the ingress mutex. False (nothing run, `pp` not taken, its placed
  /// never called) unless the scheduler is open: not routed out and not being destroyed.
  bool post_process(std::unique_ptr<posted_process> &&pp);
  /// Any thread (relaxed): the live processes plus the spawn entries posted and not yet applied,
  /// for spawn-isolated's placement (the fewest wins).
  std::size_t live_processes() const noexcept;
  /// Scheduler thread: why `pid` cannot move now, or none. Composed of the single checks below
  /// (the target's check_target is the detach's).
  move_refusal can_move(int pid) const;
  /// The single checks (S3-Q7), each the refusal it finds in `p` (a process of this scheduler),
  /// or none. Scheduler thread.
  move_refusal check_status(const process &p) const noexcept;      ///< not_ready
  move_refusal check_not_current(const process &p) const noexcept; ///< current, reap_marked
  move_refusal check_data_work(const process &p) const noexcept;   ///< data_work, reading
  move_refusal check_async_calls(const process &p) const noexcept; ///< async_call
  move_refusal check_watches(const process &p) const noexcept;     ///< watches
  move_refusal check_fork_family(const process &p) const noexcept; ///< fork_family
  move_refusal check_locks(const process &p) const noexcept;       ///< lock_wait, holder
  move_refusal check_on_complete(const process &p) const noexcept; ///< on_complete
  move_refusal check_movable(const process &p) const noexcept;     ///< not_movable
  move_refusal check_account(const process &p) const noexcept;     ///< shared_account
  move_refusal check_owner_gate(const process &p) const;           ///< owner_closing
  /// other_manager: `to`'s lock manager is not this one's.
  move_refusal check_target(const async_scheduler &to) const noexcept;
  /// What moves did here (S3-Q16's counters), any thread.
  struct move_stats {
    std::uint64_t moves = 0;         ///< processes detached and posted to a target
    std::uint64_t moves_refused = 0; ///< moves refused (a check, the walk, or the target's post)
    std::uint64_t adopted = 0;       ///< adopts applied here
    std::uint64_t adopt_killed = 0;  ///< adopts killed here (gate, a throw, the destructor)
    std::uint64_t spawned = 0;       ///< spawn entries created here
    std::uint64_t spawn_refused = 0; ///< spawn entries refused here (gate, destructor, a throw)
    std::uint64_t forwarded = 0;     ///< commands the moved-to map sent on (one a target since
                                     ///< closed refuses included)
  };
  move_stats move_counters() const noexcept;
  /// Pump owner, between steps: `out` cleared, then each live process of this scheduler created
  /// movable (process::rebind set), in no particular order (S3-Q15: exec_group::pump's verify
  /// hook walks each on its own).
  void movable_processes(std::vector<const process *> &out) const;
  /// The router set_router gave (scheduler_base::app_router), or null.
  exec_router *app_router() const noexcept override { return router_; }

  // --- Process submission ---

  int execute(const std::string &script, const execute_options &opts = {}) override;

  int execute(const value_t &expr, const execute_options &opts = {}) override;

  // --- Stepping (coroutines) ---

  /// Execute one step as a coroutine (the same step as sync_step()).
  task<int> step();

  /// Run until all done or limits. `max_steps` counts the steps the run's processes were charged,
  /// not the picks: a pick's evaluator step is one, and what that step charged on top of it is
  /// counted too (add_steps: a script engine's slice, an inline async call's run time), so work
  /// done inside a step can't stretch a run. An iteration that picks nothing counts one.
  task<std::unordered_map<int, value_t>> run(std::optional<uint64_t> max_steps = std::nullopt,
                                             std::optional<double> max_time = std::nullopt);

  /// Blocking wrappers: the same steps, with no coroutine frame.
  int sync_step();

  /// How the last pick's process ended its step or run, as every slice-at-a-time runner says it
  /// (activation.h, W-1): sliced while it has more to do, waiting with what it waits on, done when
  /// it terminated, trapped when it failed or was killed. Its steps are what the pick charged the
  /// process, as run() counts them. last_poll_pid() is whose: -1 before any pick, and after a pick
  /// that found nothing to run or whose step threw. A record of the pick, read after it: nothing
  /// is changed by it.
  const poll_result &last_poll() const { return last_poll_; }
  int last_poll_pid() const { return last_poll_pid_; }
  std::unordered_map<int, value_t> sync_run(std::optional<uint64_t> max_steps = std::nullopt,
                                            std::optional<double> max_time = std::nullopt);
  /// sync_run() without collecting the results: for a host that pumps the scheduler and reads
  /// the results it needs (get_result) or none, so a run doesn't cost a map entry for every
  /// finished process not yet reaped. Returns the steps it took, counted as run()'s `max_steps`.
  uint64_t sync_run_steps(std::optional<uint64_t> max_steps = std::nullopt,
                          std::optional<double> max_time = std::nullopt);

  /// Stage S (docs/STATE_EXEC_THREADED.md 4.4): a pick runs up to `steps` steps of its process, a
  /// run, on one step's guards, clock reading and accounting. 1, the default, is today's loop
  /// exactly. A run ends early at a park or any other status change, a post from another thread
  /// (a message, a completion, a control, a lock post), a process made ready at a better priority
  /// level or the runner's own level getting worse, a pending signal or watch event, a stop,
  /// max_steps or the message limits, the run's step budget, or, at a
  /// clock check after its steps 2, 4, 8 and 16 and then every 16, past `seconds`, the process's
  /// time, the pump's time budget (charged as the steps since its last check), a due timer or a
  /// due charge of an async call in flight (its timeout, or the 1 ms charge beat of a process with
  /// limits). A process with max_step_time or max_memory keeps one step a pick (a per-step guard;
  /// heap measured step by step). `seconds` applies only to a run loop with a time budget, so a
  /// run on steps alone (a deterministic pump) ends on steps only; infinite never ends a run, and
  /// 0 or less means 1 ms. Set here, the values win over the tree's state_exec.slice_steps and
  /// state_exec.slice_seconds, which win over CVC_EXEC_SLICE_STEPS, read when the scheduler is
  /// made. set_slice is set_slice_steps(steps) and set_slice_seconds(seconds). Scheduler thread.
  void set_slice(std::uint64_t steps, double seconds = 1e-3);
  /// One half of set_slice (0 steps means 1): the tree's other setting still applies, as for an
  /// exec_group given only one of its options. Each wins over its tree setting from then on.
  void set_slice_steps(std::uint64_t steps);
  void set_slice_seconds(double seconds);
  std::uint64_t slice_steps() const noexcept { return slice_steps_; }
  double slice_seconds() const noexcept { return slice_seconds_; }

  /// Any thread: end the run loop at its next step boundary (td 4.12). A stop() with no run
  /// active is discarded by the next run, which starts by clearing it.
  void stop();
  /// Any thread: is the run loop active? Once this is true, a stop() ends that run.
  bool is_running() const { return running_.load(std::memory_order_acquire); }

  // --- Process control ---

  bool pause(int pid) override;
  bool resume(int pid) override;
  bool kill(int pid) override;
  int fork(int pid) override;

  /// Kill every live process tagged with `owner` — an Ariadne Runtime reaping its
  /// process group on teardown. Returns the number killed. Parked processes
  /// (sleep/msg-recv/await) are killed too, so nothing lingers after the document
  /// that owned them closes. `owner` == "" reaps the unowned group.
  /// The live processes are taken first, so one a kill's slots submit is not killed; every kill
  /// is tried, and the first that threw is rethrown after the rest (S1.4).
  int kill_owner(const std::string &owner);
  /// kill(pid) with `reason` as the process's exit error (get_exit_error): a pool failing a group
  /// kills its processes with "internal error" (S1.6). False for an unknown or finished pid.
  bool kill(int pid, const std::string &reason);

  /// Stage M (MC.3a; docs/roadmap/ARIADNE_SHELL_SH17.md 4.14): freeze process `pid`, so it is not
  /// picked to run until thaw(pid), whatever its status. A parked process stays parked in its wait,
  /// and a wake that falls due while it is frozen (a delivery, its timer or timeout, a frame
  /// boundary) is applied as it comes, so the first one wins, in order; the process runs only once
  /// thawed. A ready one keeps its place. pause and resume keep their meaning: a frozen paused
  /// process is still paused once thawed, and one resumed while frozen runs once thawed. A kill
  /// ends a frozen process as any other. A move refuses it (not ready), and the codec writes it as
  /// what its status says (ready, paused or parked), not as frozen. False, with nothing done, for
  /// an unknown, ended, running or already frozen pid, or the one being stepped. A lock waiter
  /// frozen may be granted its lock meanwhile, and holds it until it is thawed and runs; SH17f's
  /// eligibility refuses lock waiters, and thaws the family when it refuses. Scheduler thread.
  bool freeze(int pid);
  /// Let a frozen process run again: false for a pid that is not frozen (one killed while frozen
  /// included). Scheduler thread.
  bool thaw(int pid);
  /// Whether `pid` is frozen: a live process freeze() took and thaw() has not let go. Scheduler
  /// thread.
  bool is_frozen(int pid) const;

  /// Cooperative sleep: put a process into `waiting`; woken by the pump
  /// (wake_sleeping_processes, called at the top of step()) once the deadline
  /// passes.  Identical semantics to the sync scheduler.
  bool sleep(int pid, double seconds) override;

  /// (await expr): park the process (`waiting` + awaiting_frame) until the next frame
  /// boundary; re-readied by wake_awaiting(). Returns false for an unknown/non-runnable pid.
  bool yield_frame(int pid) override;
  /// Re-ready every process parked by yield_frame — call ONCE per frame (the Ariadne pump
  /// does, at the top of a drain, NOT inside step()/sync_run, so an await crosses exactly one
  /// frame). Returns the number re-readied.
  int wake_awaiting();
  /// Frame budgets (frame_account): wake_awaiting() starts a new frame on every account a
  /// process it holds was given, before it readies the processes parked for theirs. A process
  /// whose account is spent parks at its next pick, as yield_frame parks it.
  std::size_t accounts_seen() const { return accounts_.size(); }

  // --- Inter-process messaging (msg-send/msg-recv) ---
  bool receive_message(int pid, const std::string &path) override;
  bool receive_message_until(int pid, const std::string &path, double seconds) override;
  int deliver_to_receivers(const std::string &path, const value_t &msg) override;
  std::optional<value_t> pop_pending_message(const std::string &path) override;
  std::size_t pending_message_count(const std::string &path) const override;
  std::size_t total_pending_messages() const;
  /// Max messages queued per path when no receiver waits (0 = unlimited).
  std::size_t max_pending_messages = 1024;

  // --- Channel flow (IO-1: channel_flow.h) ---
  // A key's state lives at its home: declare_channel and close_channel refuse a key homed in
  // another group, and get_channel_stats gives such a key's published count (remote).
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
  const channel_end *channel_closed(const std::string &key) const override;
  bool channel_declared(const std::string &key) const override;
  channel_stats get_channel_stats(const std::string &key) const override;
  bool reserve_channels(const std::string &prefix) override;
  bool channel_reserved(const std::string &key) const override;
  bool channel_host_sends(const std::string &key) const override;
  bool hold_handle(host_handle h) override;
  bool drop_handle(const std::string &name) override;

  /// THREAD-SAFE ingress: post a message from ANY thread (e.g. an app.computePool()
  /// worker that finished the async work a `(msg-recv "path")` action is parked on).
  /// The message is queued under a lock and delivered on the scheduler's own thread at
  /// the next step (drain_ingress → deliver_to_receivers), so no scheduler state is
  /// mutated off-thread. deliver_to_receivers itself is NOT thread-safe — external
  /// threads must use this, only the scheduler thread may call deliver_to_receivers.
  /// Stage 2 (S2b, S2-Q10): it counts against the ingress cap, and returns false, posting nothing,
  /// once the cap is reached (or the scheduler is being destroyed); and on a key the router homes
  /// in another group it forwards the message there as a send (the home's cap then applies).
  bool post_message(const std::string &path, const value_t &msg);

  /// Block the calling (scheduler) thread until there is work for the next drain_ingress() and
  /// run: a post_message() or a settled async call (from any thread), a post to the lock port
  /// (another home's wake or relevel for one of its processes), a sleeper's or a timed
  /// wait's deadline, an async call's registration timeout, the next charge of a call whose
  /// process has a step or time limit (every millisecond while one runs: the charge may find
  /// the limit reached, docs/STATE_EXEC_EXCEPTIONS.md 3.8), or `deadline`, whichever comes
  /// first. Returns at once when a process is ready or such work is already waiting. True when
  /// there is work; false when `deadline` passed with none. Processes parked until the next
  /// frame (yield_frame) are the driver's to wake (wake_awaiting): they don't end the wait (see
  /// awaiting_frame_count()). A call's timeout and charges count only while its process still
  /// runs: a call whose process ended without awaiting it (an abandoned future) is no drain's
  /// to time out or charge, so it doesn't end the wait, and a NaN or infinite timeout never
  /// does. A sleeper's or a timed wait's deadline is kept to well under a millisecond, which on
  /// Windows costs up to ~0.6 ms of spinning at its end, at above-normal priority for a thread
  /// at normal (detail::wakeup); the other deadlines may be met up to ~0.5 ms late, burning no
  /// CPU. The wait never ends before a deadline on the steady clock.
  bool wait_for_work(std::chrono::steady_clock::time_point deadline);
  /// wait_for_work() for at most `seconds` (infinity: no deadline of its own).
  bool wait_for_work(double seconds);
  /// Processes parked until the next frame (yield_frame), which the next wake_awaiting() readies.
  std::size_t awaiting_frame_count() const { return procs_.awaiting_count(); }

  /// Apply any queued post_message() deliveries NOW, on the calling (scheduler) thread.
  /// step() calls this, but a driver must ALSO call it before a run whose has_runnable()
  /// gate would otherwise be false — a delivery can READY a parked receiver, and
  /// sync_run/run skip stepping (so never drain the ingress) when nothing is runnable yet.
  /// It also takes the async calls that finished, and charges the ones still running
  /// (docs/STATE_EXEC_EXCEPTIONS.md 3.8): a driver that calls it often (every frame) keeps
  /// their processes' budgets current. And it wakes the sleepers and timed waits that are due.
  /// Before all of it, it applies the lock port's posts (protocol 5.9): a lock waiter granted on
  /// another thread becomes ready here.
  void drain_ingress();

  // --- Async calls (docs/STATE_EXEC_EXCEPTIONS.md 3; for async_host) ---

  /// Track `call`, made by the process stepping now, as in flight: drain_ingress() charges its
  /// process as it runs, times it out, and cancels it if its process is killed or reaped.
  void track_async_call(std::shared_ptr<async_call> call);
  /// THREAD-SAFE: `call` has settled. The next drain_ingress() makes its final charge and
  /// resumes the processes waiting for it. A call this scheduler no longer tracks is dropped.
  void post_async_completion(std::shared_ptr<async_call> call);
  /// Async calls tracked and not yet finished.
  std::size_t async_calls_in_flight() const { return async_calls_.size(); }
  /// Tests (AR-3b): the post_message() and post_async_completion() calls this scheduler has
  /// taken, from any thread.
  std::uint64_t ingress_posts_for_test() const noexcept {
    return ingress_posts_.load(std::memory_order_relaxed);
  }

  /// The steps a CPU millisecond of `proc`'s async calls is charged: its own
  /// execute_options::async_steps_per_cpu_ms, else limits.async_steps_per_cpu_ms from the tree
  /// (async_steps_per_cpu_ms_from_state). The tree's value is read again only once something
  /// under the watch root changed since it was last read, so a change applies to the next charge
  /// while a quiet tree costs no read.

  double async_steps_per_cpu_ms(const process &proc) override;

  /// A unique identifier for this scheduler, the key under `state_exec.schedulers.<id>` its
  /// live settings are read from (limits.async_steps_per_cpu_ms) and the effective values
  /// published to (`effective.*`). Empty: the defaults only, nothing published.
  void set_id(const std::string &id) {
    id_ = id;
    rate_valid_ = false; // the id decides which limits.async_steps_per_cpu_ms applies
  }
  const std::string &id() const { return id_; }

  /// Adopt a process decoded from a snapshot (decode_process): it gets a new pid. A process that
  /// was parked waits again (MC.3, detail::keep_park): on its channel (taking a message already
  /// waiting there, or subscribing at the key's home in another group), in its sleep or for the
  /// next frame, with what was left of its time. Any other live process is ready; an ended one
  /// stays ended. Its counters and budget so far are kept, and a handler it was running finishes
  /// and goes back to the program it interrupted. Its watches are pinned at its root (MC.4): a
  /// chrooted process's node at its root_path under the watch root (std::invalid_argument, with
  /// nothing done, when there is no watch root), else the watch root; a watched value that changed
  /// since the snapshot is delivered as a watch event. A call it was waiting for can't resume: the
  /// call raises RuntimeError when the process runs. Returns the pid.
  int restore(process_ptr proc);
  /// Snapshot process `pid` into `node` (encode_process). False for an unknown pid, and (IO-1) for
  /// a sender parked on a full channel or a receiver waiting on a key with a policy or an end,
  /// which the codec can't carry yet: can_snapshot names why. `by_verb` as
  /// family_options::by_verb: only the snapshot verb passes it.
  bool snapshot(int pid, cvc::state &node, bool by_verb = false) const;
  /// Restore a snapshot(): restore_with(node, env_for) with an env_for that returns `natives`
  /// alone (rebind_natives over every decoded scope, not only the frames'). Pass the environment
  /// the process ran with (execute_options::env) or null for none. Returns the new pid.
  int restore(cvc::state &node, environment_ptr natives = nullptr);
  /// Stage M (MC.7): restore() with the process's environment built by its host. `env_for` is
  /// called once, with the process as decoded; its natives are bound again for every closure the
  /// snapshot held (rebind_natives over the decoded scopes), its keep_alive becomes the process's,
  /// and with a context each restored watch is pinned at the context's root and recorded in its
  /// watch registry, as state-watch does. Returns the new pid.
  int restore_with(cvc::state &node, const restore_env_fn &env_for);

  // --- Families (Stage M, MC.6-MC.8; docs/roadmap/ARIADNE_SHELL_SH17.md 4.14) ---

  /// Whether the processes `pids` can be snapshotted together: each must be here, not being
  /// stepped or marked to be reaped, with no deep-data work, no async call in flight, and no lock
  /// held or waited for (S3a's single checks); a frozen, paused or parked member, a fork family,
  /// watches and a running handler are members like any other. Then the isolation walk, in reach
  /// mode: the members are the set, every other process here an outsider, the messages waiting on
  /// the family's keys (opts.key_roots) count as the members' own, and those on other keys as
  /// outsiders' values. Anything a member holds that an outsider reaches refuses it, naming both.
  /// Between steps, on the scheduler's thread.
  family_check can_snapshot(std::span<const int> pids, const family_options &opts = {}) const;
  /// can_snapshot, then encode_family at `node`, which must be empty (std::invalid_argument
  /// otherwise, once the check passed): the members, in `pids`'
  /// order; which of them shared a context (one keep_alive, a fork family, or one global scope:
  /// restore_family builds one environment for each such group); and the messages waiting on
  /// their keys (counted in `carried`). A fork child is told from a spawned one by the program it
  /// shares with its parent. `node` is untouched when the check refuses; when the codec refuses a
  /// value (unwritable: a closure generator), it holds what was written before it.
  family_check snapshot_family(std::span<const int> pids, cvc::state &node,
                               const family_options &opts = {}) const;
  /// Restore a family snapshot_family wrote, frozen (freeze): thaw each member to let it run.
  /// `env_for` builds the environment of each group of members that shared a context, called once
  /// per group with its first member as decoded, its pid already the one it gets here; the group's
  /// members share it (its natives, keep_alive and context), as restore_with(node, env_for) uses
  /// one. With family_pids::keep each keeps its pid: refused, with nothing restored, if a pid is 0
  /// or less or INT_MAX, or a process here (or, with a router, anywhere in the app) has one of
  /// them. The pid source draws past the kept pids first, even when the restore is then refused;
  /// two restores keeping one pid at once, in two groups, are the host's to avoid (SH17 4.4 gives
  /// each sandbox its own range). With remap each gets a new pid: a parent link inside the family
  /// follows, one outside it becomes -1. The messages that waited on the family's keys wait here
  /// again (a receiver here takes them as a send would; a key homed in another group gets them
  /// there) before the members are restored, so a restored receiver takes the first. A chrooted
  /// member with watches and no root to pin them under (neither its context's nor a watch root)
  /// refuses the family, with nothing restored, but after env_for ran. What restore(process_ptr)
  /// can throw after its insert (an allocation, the tree) can leave the members before it here.
  family_restored restore_family(cvc::state &node, const restore_env_fn &env_for,
                                 family_pids pids = family_pids::keep);
  /// Once the family moved on: take the messages waiting on every key under `key_roots` out of
  /// their queues. The first `carried[key]` of each (snapshot_family wrote them: its
  /// family_check::carried) are dropped; the rest, sent since the snapshot, are returned, oldest
  /// first per key, for the host to send on to where the family went. The count is from the front
  /// of each queue: from the snapshot to the take, nothing but the family may take from its keys
  /// (no outsider's receive, no waiter in another group, whose stale delivery would come back to
  /// the front). A message that a frozen copy here took since the snapshot (frozen receivers still
  /// take deliveries) is in no queue: the host holds or forwards sends under the family's keys from
  /// the snapshot until it switches their route (SH17 4.14). Scheduler thread.
  std::vector<family_messages>
  take_pending_messages(std::span<const std::string> key_roots,
                        const std::unordered_map<std::string, std::size_t> &carried);
  /// Stage M (MC.8): the family `pids` moved to `place` (the host's name for where they went:
  /// SH17f's sandbox process), and the host kills its copies here (call it before they are reaped:
  /// before the kills, or right after; a live copy still takes its own controls). Each pid's
  /// directory entry says "moved to <place>, pid <n>" (n from `pid_map`, else the pid itself) until
  /// the host forgets it (exec_directory::forget_moved_away, or forget_moved_away_to(place) once
  /// the family ended there); the reap of the copy here leaves it. Only an entry that names this
  /// scheduler's group is written: a pid that is not this scheduler's, already moved, or reaped is
  /// skipped. A kill, pause, resume, signal or set_priority for such a pid goes to the router's
  /// forwarder (exec_router::set_moved_away_forwarder). Needs the app's router (set_router):
  /// returns how many entries were written, 0 without one.
  std::size_t moved_away(std::span<const int> pids, const std::string &place,
                         const std::unordered_map<int, int> &pid_map = {});

  /// S2b (S2-Q8): the local half as scheduler_base's, plus the directory's: a pid in another group
  /// of the caller's (non-empty) owner is posted there.
  bool control_as(const std::string &caller_owner, int pid, control_cmd::kind what) override;

  bool set_priority(int pid, int priority) override;
  std::optional<priority_info> get_priority(int pid) const override;
  priority_change set_priority_checked(int caller_pid, int pid, int priority) override;
  std::optional<priority_info> get_priority_as(int caller_pid, int pid) const override;
  bool set_priority_floor(int pid, int floor) override;
  void note_priority_clamped() override;
  /// Thread-safe: `cmd` for process `pid`, applied between steps on the scheduler's thread by the
  /// next drain (a step's, or drain_ingress()'s), as post_message's posts are; a driver blocked
  /// in wait_for_work() wakes. Commands are applied one at a time in the order they were posted
  /// with the messages and router entries (the ordered ingress, S2b.1), before the drain's settled
  /// calls (S0.7's throw rule is kept). kill,
  /// pause, resume, signal and set_priority are the direct calls' host paths, unchecked (kill's
  /// reason is killed_by_user; signal "SIGKILL" kills); an unknown pid is found, and refused,
  /// then. Each one's `done`, when set, gets what its call returned (a kill that throws has still
  /// killed its process: true); one that throws otherwise, or is never applied, gets false. A
  /// query runs its function, and must not throw. True once queued. A done that the destructor
  /// calls (with false) may post again: that post returns false, and the destructor refuses it in
  /// turn, never applying it (one for a pid this scheduler moved on goes on to its target). Any
  /// other post to a scheduler being destroyed is undefined: a host must not post to a scheduler it
  /// is destroying, except from a done.
  bool post_control(int pid, control_cmd cmd);
  /// Thread-safe: whether a posted command waits for a drain (a posted message is no command).
  bool has_pending_control() const noexcept {
    return controls_waiting_.load(std::memory_order_acquire) != 0;
  }
  /// Thread-safe (S2b): whether anything posted waits for a drain: a message, a command, a router
  /// entry or a settled call. A driver that pumps a scheduler only while it has live processes
  /// (group 0's) pumps it for this too, so a router entry homed there is never stranded (S2.md
  /// section 0, row 22).
  bool has_pending_ingress() const noexcept {
    return ingress_pending_.load(std::memory_order_acquire);
  }
  bool set_max_steps(int pid, uint64_t max_steps);
  bool set_max_time(int pid, double seconds);
  bool set_max_memory(int pid, uint64_t bytes);
  bool set_max_messages(int pid, uint64_t count);
  bool set_max_message_bytes(int pid, uint64_t bytes);

  // --- Signal handling ---

  bool send_signal(int pid, const std::string &signal);

  // --- Process info ---

  std::vector<process_info> list_processes() const override;
  std::optional<process_info> get_process_info(int pid) const override;
  std::optional<value_t> get_result(int pid) const;
  /// The failure reason of a killed process (e.g. the message of a native_fn that threw, or a
  /// resource-limit tag), or nullopt if the pid is unknown or did not fail. A driver reports this
  /// so a caught exception is not flattened to a generic "killed".
  std::optional<std::string> get_exit_error(int pid) const;
  /// A failed process's exception (docs/STATE_EXEC_EXCEPTIONS.md 2.6), or nullopt.
  std::optional<value_t> get_exit_exception(int pid) const;
  /// Throw a failed process's exception as a dsl_exception (with the C++ exception it was made
  /// from, if any, as its original()); returns for any other process.
  void raise_exit_exception(int pid) const;
  /// Erase a FINISHED (terminated or killed) process and its side-table entries from the scheduler,
  /// freeing its env/state/captured values. Returns false (no-op) for an unknown pid or a live one
  /// — never drops a runnable/waiting process. A one-shot driver (pycvc.Exec.run) reaps its pid
  /// after collecting the result so a long-lived scheduler does not accumulate dead processes.
  /// Its async calls still in flight (futures it never awaited) are cancelled. With `released`, the
  /// erased process is handed out there instead of destroyed, so a caller that reaps under a lock
  /// frees it, and whatever its captured values run as they go (a Python finalizer), after the
  /// unlock (pycvc's Exec, docs/STATE_EXEC_LOCKS.md 7.4). A process reaped while it steps is erased
  /// once its step is over, and `released` is left empty.
  bool reap(int pid, process_ptr *released = nullptr);
  /// Cancel a finished `pid`'s async calls still in flight, as reap() does first; what they ran so
  /// far stays charged. The charge reads the async step rate, which a scheduler with an id
  /// publishes to the tree, whose slots run then. A caller that reaps under a lock cancels first,
  /// before taking it, and the reap then finds nothing left to cancel. A live process's calls are
  /// left alone: dropped, they would leave it waiting on them for good (its kill cancels them).
  void cancel_async_calls_of(int pid);
  std::unordered_map<int, value_t> get_results() const;
  scheduler_stats get_stats() const override;

  // --- Accessors ---

  scheduling_policy policy() const override { return policy_; }
  const memory_tracker &mem_tracker() const { return mem_tracker_; }
  int process_count() const { return static_cast<int>(procs_.size()); }
  bool has_runnable() const;
  /// The earliest sleeper's or timed wait's deadline, or nullopt, as scheduler::next_deadline().
  /// Pump owner only.
  std::optional<std::chrono::steady_clock::time_point> next_deadline() {
    return procs_.next_timer();
  }

  /// PID / process pointer of the process currently being stepped (-1 / nullptr
  /// if none).  Set around evaluator_.step() so intrinsics can query `self`.
  int current_pid() const override { return current_pid_; }
  const process_ptr &current_process() const override {
    return current_proc_ ? *current_proc_ : no_process_;
  }

  void queue_watch_event(int pid, process::watch_event evt);

  /// The 5-argument form with a null root (the scheduler's watch root).
  void register_watch_handler(int pid, int watch_id, value_t handler,
                              const std::string &path) override;
  /// Resolves `path` under `root` when it is non-null (a chrooted context's root, which the entry
  /// pins; td 4.8). The watch is read only after a write under its own root.
  void register_watch_handler(int pid, int watch_id, value_t handler, const std::string &path,
                              boost::shared_ptr<cvc::state> root) override;
  void unregister_watch_handler(int pid, int watch_id) override;

  /// The root for watch polling, settings and the async step rate: a host's call (app, pycvc),
  /// which keeps the root alive. A step makes only the pinned form below (td 4.8).
  void set_watch_root(cvc::state *root) override;
  /// The same for a root a program's step gives (state-watch's): kept by `pin` while it is the
  /// watch root (scheduler_base).
  void set_watch_root(cvc::state *root, boost::shared_ptr<cvc::state> pin) override;
  /// The root set_watch_root() gave, or null.
  cvc::state *watch_root() const override { return watch_root_; }

  /// The watch entries poll_watches() has looked up so far, one each time it polls a watch,
  /// whether or not its node exists. A watch is polled only after a write under the root it
  /// resolves under (td 4.8: per-root gating).
  uint64_t watch_polls() const noexcept { return watch_polls_; }

  /// This scheduler's built-in parser settings: what a submitted script is parsed with when the
  /// watch root's `state_exec.defaults.parser.*` keys don't say otherwise. parse_options{} (parse
  /// at submit) unless the host sets it.
  void set_parser_defaults(const parse_options &defaults) {
    parser_defaults_ = defaults;
    if (coverage_) // set_coverage's registry stays
      parser_defaults_.coverage = coverage_;
    submit_valid_ = false;
  }
  const parse_options &parser_defaults() const { return parser_defaults_; }

  /// The parser defaults libcvc's own hosts give their async schedulers, so a script behaves the
  /// same in each: app::exec_scheduler() (Ariadne) and pycvc's Exec. Scripts are read inside
  /// their process, 1024 tokens per step (docs/STATE_EXEC_GRAMMAR.md, "Reading inside the
  /// scheduler"). Every script the repo carries fits in one slice (the largest is 159 tokens;
  /// .ari scripts are at most 24), so a normal action pays one extra step of its 5000. A slice
  /// costs about 80 us at the parser's measured ~80 ns per token, so a pathologically large
  /// script is spread over steps instead of stalling a drain.
  static parse_options host_parser_defaults() {
    parse_options defaults;
    defaults.step_tokens = 1024;
    return defaults;
  }

  /// This scheduler's built-in deep-data settings: what a submitted process runs with when the
  /// watch root's `state_exec.defaults.data.*` keys don't say otherwise. data_options{} (no
  /// slicing) unless the host sets it.
  void set_data_defaults(const data_options &defaults) {
    data_defaults_ = defaults;
    submit_valid_ = false;
  }
  const data_options &data_defaults() const { return data_defaults_; }

  /// The deep-data settings a process submitted now gets: the watch root's keys over
  /// data_defaults(). Read on every submit, like the parser settings.
  data_options data_settings() const {
    return watch_root_ ? data_options_from_state(*watch_root_, {}, data_defaults_) : data_defaults_;
  }

  /// The deep-data defaults libcvc's own hosts give their async schedulers (app::exec_scheduler()
  /// and pycvc's Exec), next to host_parser_defaults(): deep-data work runs 1024 nodes per step
  /// (docs/STATE_EXEC_GRAMMAR.md, "Deep data on the executor"). At the measured ~45 ns a node
  /// to free, ~70 to print, ~250 to compare and ~380 to copy, a slice costs 0.05-0.4 ms, so a huge
  /// value is spread over steps instead of stalling a drain, while the data of a normal program
  /// (far under 1024 nodes a step) costs it no extra steps.
  static data_options host_data_defaults() {
    data_options defaults;
    defaults.step_nodes = 1024;
    return defaults;
  }

private:
  friend class async_call; // async_call::outcome() finishes a call before the program sees it

  /// What this scheduler gives its lock home (design 8.4).
  struct lock_ops_impl final : detail::lock_sched_ops {
    explicit lock_ops_impl(async_scheduler &sched) : s(sched) {}
    async_scheduler &s;
    bool park_lock(process &p) override;
    void ready_lock_waiter(process &p) override;
    void relevel(process &p) override;
    std::size_t lock_expired_count() const override;
    void take_lock_expired(std::vector<process *> &out) override;
    process *find_process(int pid) override;
    void for_each_process(const std::function<void(process &)> &fn) override;
  };

  scheduling_policy policy_;
  std::string id_;
  double published_rate_ = -1.0; // the effective.async_steps_per_cpu_ms last published
  int next_pid_ = 1;
  int rr_index_ = 0;
  /// The run loop's flags, which stop() and is_running() touch from any thread (td B17), as the
  /// sync scheduler's: a run clears stop_requested_ before it publishes running_, and reads it with
  /// acquire, pairing with stop()'s release.
  std::atomic<bool> running_{false};
  std::atomic<bool> stop_requested_{false};
  static_assert(std::atomic<bool>::is_always_lock_free, "stop() must not take a lock");
  uint64_t total_steps_ = 0;
  uint64_t step_charge_ = 0; // the steps the last pick charged its process (run_loop's)
  poll_result last_poll_;    // how the last pick's process ended it (last_poll)
  int last_poll_pid_ = -1;   // whose: -1 for none
  // Note how `proc`'s pick ended, in last_poll_: its status after the step or run.
  void note_poll(const process &proc) noexcept;
  uint64_t priority_clamped_ = 0; // spawns clamped to the spawner's floor (note_priority_clamped)

  int current_pid_ = -1;
  uint32_t cycle_check_ = 0; // steps, for checking every 64th whether a cycle collection is due
  const process_ptr *current_proc_ = nullptr; // the stepping process's entry in procs_
  int reap_after_step_ = -1; // reaped while it stepped: erased once the step is over
  // Stage S: the steps a pick may run of its process, and the time a run may take (set_slice).
  uint64_t slice_steps_ = 1;
  // The default (a tree slice_steps deleted): CVC_EXEC_SLICE_STEPS as the scheduler was made, or 1.
  uint64_t slice_steps_default_ = 1;
  double slice_seconds_ = 1e-3;
  bool slice_steps_set_ = false;       // set_slice_steps was called: the tree's doesn't apply
  bool slice_seconds_set_ = false;     // set_slice_seconds was called: the tree's doesn't apply
  uint64_t slice_seen_ = ~uint64_t{0}; // the settings version the tree's slice was last read at
  uint64_t run_steps_ = 1;             // the steps the last pick ran (execute_process_step)
  // The last run's steps after its last clock reading, which the run loop's next check of its time
  // budget stands for (time_budget::spent(now, checks)); 1 after a pick of one step.
  uint64_t run_unchecked_ = 1;
  time_budget *run_budget_ = nullptr; // the run loop's time budget, while it runs

  // The scheduled evaluator IS the async_stackless_evaluator (roadmap §8.12). Its step never
  // suspends, so the scheduler calls its step_now() directly (no coroutine frame per step).
  async_stackless_evaluator evaluator_;
  memory_tracker mem_tracker_;
  cvc::state *watch_root_ = nullptr;
  /// What keeps watch_root_ alive when a step gave it (set_watch_root's pin); null for a host's.
  /// Declared before what connects to the root, so it goes after them.
  boost::shared_ptr<cvc::state> watch_root_pin_;
  parse_options parser_defaults_;
  data_options data_defaults_;

  /// Every process by pid (finished ones until reaped), its run queue, timers and waiters.
  detail::process_table procs_;

  lock_ops_impl lock_ops_{*this};
  /// Made by locks() or set_lock_manager(); null until a with-lock needs it.
  std::unique_ptr<detail::lock_home> home_;
  std::vector<process *> lock_expired_; // reused by drain's lock expiries
  /// An expiry pass (at `now`) threw: the lock waiters it had not timed out get a deadline due
  /// `now`, back on the timer heap, and lock_expired_ is emptied.
  void keep_lock_expiries(std::chrono::steady_clock::time_point now);

  /// A steady_clock reading the next step may start from (see scheduler.h).
  using clock = std::chrono::steady_clock;
  clock::time_point chain_now_{};
  bool chain_valid_ = false;
  double chain_cpu_ = -1.0;
  clock::time_point now_for_step();

  /// Counts tree changes under watch_root_ while a watch resolves under it or async calls are in
  /// flight: poll_watches() reads those watched nodes, and async_steps_per_cpu_ms() the rate,
  /// only once the count moved. A watch with a root of its own is counted in watch_roots_
  /// instead (td 4.8).
  detail::tree_changes tree_changes_;
  uint64_t watch_seen_ = 0;
  detail::watch_roots watch_roots_;
  uint64_t watch_polls_ = 0; // watch entries polled (watch_polls())
  uint64_t rate_seen_ = 0;
  bool rate_valid_ = false;
  double rate_ = kDefaultAsyncStepsPerCpuMs;
  void track_tree_changes();
  double tree_rate();

  /// What a submission reads from the tree (the allocation limit, the heap check, the parser
  /// and deep-data settings), read again only when settings_changes_ moved.
  struct submit_settings {
    uint64_t max_alloc_bytes = kDefaultMaxAllocBytes;
    std::size_t heap_check_steps = 0;
    parse_options parse;
    std::size_t data_step_nodes = 0;
  };
  detail::settings_changes settings_changes_;
  submit_settings submit_;
  uint64_t submit_seen_ = 0;
  bool submit_valid_ = false;
  const submit_settings &settings_for_submit();

  std::vector<process *> woken_; // reused by the waiter wakes
  // The frame budgets of the processes it has held (frame_account), each once; one no process
  // holds any more goes at the next frame boundary.
  std::vector<std::weak_ptr<frame_account>> accounts_;
  // Give `proc` the account `a` (null: none), and note the account for the frame boundaries.
  void adopt_account(process &proc, const std::shared_ptr<frame_account> &a);
  // Park `proc`, ready or running, until the next frame boundary because its account is spent;
  // false when it is neither.
  bool park_for_account(process &proc);
  std::vector<int> charged_; // the pids charge_async_calls charged (reused)

  const process_ptr no_process_; // null: current_process() while none is stepped

  /// Per-path FIFO for messages sent when no receiver is waiting (mirrors sync scheduler). A deque:
  /// a requeue goes to its front (S2b.4).
  std::unordered_map<std::string, std::deque<value_t>> pending_messages_;
  /// IO-1: the keys with a policy or an end, or that a host waits on (channel_flow.h). Empty, every
  /// message path takes
  /// today's way after one check.
  detail::channel_table channels_;
  detail::handle_table handles_; ///< IO-9b: the host's live resources (host_handles.h)
  // After a message of `bytes` payload bytes left `key`'s queue: admit the senders parked on it
  // that fit now, in the order they parked.
  void channel_popped(const std::string &key, std::size_t bytes);
  // Drop the senders parked on `key` that no longer wait there (timed out, killed, restarted).
  void prune_senders(detail::channel_table::entry &e, const std::string &key);
  // Whether `p` waits as the sender parked on `key`.
  bool parked_sender(const process &p, const std::string &key) const;
  // Why `p` can't be snapshotted for its channels (a stdio binding, a parked sender, or a
  // receiver waiting on a key with a policy or an end), or empty: snapshot(pid) and can_snapshot
  // share it, so the two refuse alike. `by_verb` (family_options::by_verb): a binding to the
  // host's own edge keys alone is none. `host_stdio`: family_options'.
  std::string channel_wait_refusal(const process &p, bool by_verb = false,
                                   bool host_stdio = false) const;
  // Wake `p`, waiting on a channel, with `v` as what its wait gives.
  void wake_with(process &p, const value_t &v);
  // Wake `p`, waiting on a channel, raising `error` at its receive (an end other than done).
  void raise_with(process &p, const value_t &error);
  // Wake the senders parked on `key` with the closed reply, or a print's raise with `end`
  // (IO-2); their messages are dropped.
  void wake_senders_closed(std::deque<detail::channel_table::parked> &senders,
                           const std::string &key, const channel_end &end);
  // The remote waiters this home recorded on `key`, answered with its end (end_answer).
  void end_remote_waiters(const std::string &key, const value_t &answer);
  // A deliver of `key`'s end to the wait (pid, seq) of group `to`: nil after done, else the
  // close's error, which its receiver raises. Never requeued: a stale one is dropped.
  void post_end(const std::string &key, const group_ref &to, int pid, std::uint64_t seq,
                const value_t &answer);
  // What a receive of a drained channel that ended so gives: nil after done, else the error.
  static value_t end_answer(const channel_end &end);
  // IO-1b, a tee (channel_flow.h). `key`'s entry, made when it has none: its queued bytes
  // counted, and the keys whose policies copy into it as its pacing.
  detail::channel_table::entry &flow_entry(const std::string &key);
  // Whether a receiver waits on `key`, here (a host's included) or (recorded at this home) in
  // another group.
  bool taker_waits(const std::string &key) const;
  // Whether a copy of `bytes` into `key` may go now: always, unless `key` is homed here, open,
  // declared `wait`, with no receiver waiting and no room (its own parked senders hold none).
  bool copy_room(const std::string &key, std::size_t bytes) const;
  // A copy of `msg` (its own envelope) to each of `policy`'s copies: delivered here without their
  // own copies (one hop), or sent to their home marked `copy`. A full or closed target drops it,
  // and counts it.
  void tee_out(const channel_flow_policy &policy, const value_t &msg);
  // check_send for a key whose policy copies: the primary's own answer, then its `wait` copies'.
  send_gate check_tee_send(detail::channel_table::entry &e, const std::string &key,
                           std::size_t bytes);
  // Settle the oldest live sender parked on `key`, if it can be: admitted (delivered, and copied),
  // or, its copies having room and a `drop` or `refuse` primary none, dropped or refused. True
  // when one was settled.
  bool admit_head(const std::string &key);
  // check_send for a key with a policy that copies nothing, or whose copies this send leaves out.
  send_gate check_policy_send(detail::channel_table::entry &e, const std::string &key,
                              std::size_t bytes);
  host_send_result send_for_host(const std::string &key, value_t msg, host_sent_fn done, bool copy);
  // After a pop or a close on `key`: the senders parked on it and on the keys it paces, oldest
  // first, while one can be settled.
  void admit_tee(const std::string &key);
  // Every key with tee senders parked, after a release took some keys' state away.
  void admit_all_tees();

  /// The ordered ingress (S2b.1; exec_router.h): post_message's messages, post_control's commands
  /// and router entries in one queue, applied in post order by a drain, after the lock port's posts
  /// and before the settled calls. Guarded by ingress_mutex_.
  struct posted_message {
    posted_message(std::string k, value_t v) : key(std::move(k)), value(std::move(v)) {}
    std::string key;
    value_t value;
  };
  struct posted_control {
    posted_control(int p, control_cmd c) : pid(p), cmd(std::move(c)) {}
    int pid;
    control_cmd cmd;
  };
  /// Stage 3: a posted process, boxed (post_process). Never dropped (the rules above the class).
  using posted_process_box = std::unique_ptr<posted_process>;
  using ingress_entry =
      std::variant<posted_message, posted_control, detail::route_entry, posted_process_box>;
  std::mutex ingress_mutex_;
  std::vector<ingress_entry> ingress_;
  /// The capped entries in ingress_ (host messages and sends not uncapped), against ingress_cap_.
  std::size_t ingress_capped_ = 0;
  /// Stage 3 (skeptic1 N-1): how many entries at the front of ingress_ and completions_ a move's
  /// split put back for its drain to take again (that drain takes only those: what was posted since
  /// waits for the next one). Under ingress_mutex_; a detach that carries some of them lowers it.
  std::size_t requeued_ = 0, requeued_calls_ = 0;
  /// Stage 3 (skeptic round 3, R3-N1): false while the drain applies a move whose split could not
  /// put the rest of its batch back (no memory); its detach then carries no queued command.
  /// Scheduler thread only.
  bool carry_commands_ = true;
  std::vector<std::shared_ptr<async_call>> completions_; // settled calls, guarded likewise
  /// Set (under ingress_mutex_) while ingress_ or completions_ holds something, so a drain finds
  /// an empty ingress without the lock.
  std::atomic<bool> ingress_pending_{false};
  /// post_message() and post_async_completion() calls taken (ingress_posts_for_test()).
  std::atomic<std::uint64_t> ingress_posts_{0};
  /// The commands posted and not yet applied or refused, queued or in a batch a drain is
  /// applying: has_pending_control(). A command stops counting once its call is made, before its
  /// done runs, or as it is refused. destroying_ (under ingress_mutex_): the destructor took the
  /// queue, and a post (a done's) is queued for it to refuse.
  std::atomic<std::size_t> controls_waiting_{0};
  bool destroying_ = false;
  /// leave_router's (2d) took the queue (under ingress_mutex_): a posted message is refused from
  /// then on, and post_message sends it through the closed handle instead (S2b.R3, K-3).
  bool routed_out_ = false;
  /// A wait_for_work() is (about to be) blocked: a post notifies wakeup_.
  std::atomic<bool> idle_waiting_{false};
  /// What wait_for_work() blocks on. Made at construction and shared with the lock home's port,
  /// whose posts notify it whatever idle_waiting_ says (protocol 2.3).
  std::shared_ptr<detail::wakeup> wakeup_;
  // Notify a wait_for_work() in progress (any thread, after ingress_pending_ is set).
  void notify_work();

  /// The async calls in flight (scheduler thread only).
  std::vector<std::shared_ptr<async_call>> async_calls_;
  // A settled call: its final charge, then wake who waits for it.
  void finish_async_call(const std::shared_ptr<async_call> &call);
  // Charge the calls still running, time them out, kill the processes past their budget.
  void charge_async_calls(clock::time_point now);
  // When a drain next has work for the calls in flight (a timeout, a charge that may hit a
  // limit), or nullopt (wait_for_work).
  std::optional<clock::time_point> next_call_charge(clock::time_point now) const;
  // charge_async_calls from the `i`th call on, over a copy of the list (a timeout changes it),
  // at the tree's rate `tree` as read before the walk.
  void charge_async_calls_from(std::size_t i, clock::time_point now, std::optional<double> tree);
  // The tree's rate for the walk, read before it when a started call needs it (else nullopt).
  std::optional<double> tree_rate_for_calls();
  // The rate a call is charged at in the walk: its process's own, else `tree`; nullopt when the
  // call isn't started, or needs the tree's and it wasn't read.
  static std::optional<double> walk_rate(const process &proc, const async_call &call,
                                         std::optional<double> tree);
  // Check the processes the walk charged against their limits.
  void check_charged(clock::time_point now);
  // Cancel and drop the calls of `pid` (killed or reaped).
  void cancel_async_calls(int pid);
  // Resume the processes waiting on `channel` in the await_call phase.
  void wake_async_waiters(const std::string &channel);

  const process_ptr *select_process();
  // One step of the run loop (sync_step() and step() start a fresh clock chain).
  int step_once();
  // What a step does before picking a process: the lock port's posts, the ingress, the calls,
  // the due timers.
  void drain(bool in_step);
  // Apply one post_control command (scheduler thread), then tell its done what the call returned.
  void apply_control(int pid, control_cmd &cmd, bool &counted_out);
  // Apply one entry of the ordered ingress (drain); `counted_out` as apply_control's.
  void apply_entry(ingress_entry &e, bool &counted_out);
  // The entry that threw in a drain (the throw rule, exec_router.h): not put back, and counted; a
  // command refused unless its call returned; a deliver that patched nothing goes home as a
  // requeue.
  void entry_threw(ingress_entry &e, bool counted_out) noexcept;
  // A drain that threw: what it had not applied (batch[m..], finished[f..]) goes back to the front
  // of the ingress, ahead of what was posted since (S0.7). `for_move`: a move's split (drain),
  // which notes what it put back in requeued_ and requeued_calls_, and which, with no room to put
  // them back, moves nothing and returns false (the drain then applies them in place). True once
  // they are back in the queue.
  bool requeue_ingress(std::vector<ingress_entry> &batch, std::size_t m,
                       std::vector<std::shared_ptr<async_call>> &finished, std::size_t f,
                       bool for_move = false) noexcept;
  // The destructor's end of an entry never applied: a command refused, a message dropped and
  // counted, a router entry bounced to its home (bounce_route).
  void refuse_entry(ingress_entry &e) noexcept;
  // Push a message or router entry into the ingress under ingress_mutex_: false when it is being
  // destroyed, or `capped` and the cap is reached (counted).
  int push_capped(ingress_entry &&e, bool capped);

  // --- Stage 3 (S3a.3, S3a.4): posted processes and moves. T owns these, and may add private
  // members and helpers here; the public declarations and the rules above the class are frozen.
  // Apply a posted process (drain): a spawn created at its pid, an adopt adopted.
  void apply_process(posted_process_box &pp);
  // A posted process that threw while applied (the throw rule): an adopt killed with "internal
  // error", a spawn refused; counted, never dropped.
  void process_threw(posted_process_box &pp) noexcept;
  // The destructor's end of a posted process never applied (and requeue_ingress's, with no
  // memory): a spawn refused, an adopt killed (the rules above the class).
  void refuse_process(posted_process_box &pp) noexcept;
  // The move control (apply_control): detach `pid` (-1: each movable ready process) to the order's
  // target; true when an adopt was posted.
  bool apply_move(int pid, const move_order &order);
  // A move's detach of one process, in the order the rules give: none once its adopt is posted,
  // else the refusal (the process here, untouched).
  move_refusal detach(int pid, const move_order &order);
  // A move's adopt (apply_process's adopt case), in the order the rules give.
  void adopt(posted_process &pp);
  // post_control's first half, any thread, under ingress_mutex_: queue `cmd` here (true; false
  // when this scheduler is being destroyed, whose destructor then refuses it), or, for a pid in
  // the moved-to map, leave `cmd` as it is, set `moved` to where the pid went and count it
  // forwarded, for the caller to post it on with no lock held (group_ref::post_control: with its
  // handle's lock released, as exec_router.h's lock order requires).
  bool post_control_here(int pid, control_cmd &cmd, group_ref &moved);
  friend class group_ref;
  // The table's owner of `pid` (null for none): an end path holds it across on_end, which may reap
  // the process (R3a F1).
  process_ptr hold(int pid) const;
  // The moved-to map (S3-Q7): pid -> the target it was posted to, the last 4096 moved pids.
  // Written under ingress_mutex_ only (this scheduler's detach, or a detach posting the pid back
  // here), read under it (post_control, apply_control); moved_count_ is its size, for the
  // unlocked test that it is empty.
  std::unordered_map<int, group_ref> moved_to_;
  std::deque<int> moved_order_;
  std::atomic<std::size_t> moved_count_{0};
  // move_counters()'s counts, and live_processes()'s.
  struct move_counter_set {
    std::atomic<std::uint64_t> moves{0}, moves_refused{0}, adopted{0}, adopt_killed{0}, spawned{0},
        spawn_refused{0}, forwarded{0};
  };
  move_counter_set move_counts_;
  std::atomic<std::size_t> live_count_{0};
  // post_process's body, which takes `pp` only when it returns true.
  bool push_process(posted_process_box &pp);
  // The process execute() submits with `pid`: every field from `opts`, its state not made yet;
  // `set` gets the submit settings it was made with.
  process_ptr make_submitted(int pid, const execute_options &opts, const submit_settings *&set);
  // A spawn entry's apply, and its refusal: its directory entry erased, its on_end given a
  // stand-in ended `reason`, placed(pid, false), counted, the gate left.
  void apply_spawn(posted_process &pp);
  void refuse_spawn(posted_process &pp, const std::string &reason) noexcept;
  // An adopt not in the table killed (`reason`): retracked here, marked killed, its lock mirror
  // cleared, its directory entry erased, on_end, placed(pid, false), counted, the gate left.
  void kill_unadopted(posted_process &pp, const char *reason) noexcept;
  // apply_control's case for a pid in moved_to_: posted on to where it went, its done with it.
  void forward_control(int pid, control_cmd &cmd, group_ref to, bool &counted_out);
  // moved_to_'s bookkeeping, under ingress_mutex_: a pid posted away (the last 4096 kept), or
  // posted back here.
  void note_moved(int pid, const group_ref &to);
  void forget_moved(int pid) noexcept;
  // moved_to_'s entry for `pid` (ingress_mutex_ taken here), or an empty handle.
  group_ref moved_to(int pid);
  // The detach's post (R3-mid C-2, C-5, S-3), under both ingress mutexes: the adopt pushed to `t`,
  // this scheduler's queued controls for the pid behind it, the moved-to entry, the source's
  // counts, `row` as the pid's published row at `t` until `t` publishes one. False (nothing done)
  // when `t` is not open or the rekey refuses.
  bool post_adopt(async_scheduler &t, posted_process_box &box, detail::lock_home *rekey_from,
                  const group_ref &to, published_process &row);
  // A row of `p` as publish_info builds one.
  published_process make_row(const process &p, clock::time_point now) const;
  // End a process that is in no table (a put-back that found no room; kill_unadopted's core):
  // retracked here, lock mirror cleared, killed with `reason`, directory entry erased, on_end.
  void end_untabled(process &p, moved_tracking &&tracking, const char *reason) noexcept;
  uint64_t run_loop(std::optional<uint64_t> max_steps, std::optional<double> max_time);
  // The run loop's report (run_report_), at its end, while a wake notifier is installed.
  void fill_run_report();
  // The tree's state_exec.slice_steps and slice_seconds, read at a run's start when a setting
  // under state_exec may have changed (settings_changes), each unless its own setter
  // (set_slice_steps, set_slice_seconds, or set_slice for both) was called.
  void refresh_slice();
  // A pick that runs up to min(slice_steps_, budget) steps of its process: step_once, with a run
  // in place of one step. step_once is today's loop, and run_loop takes it at slice_steps_ 1.
  int step_run(uint64_t budget);
  // One step, or with max_run above 1 a run of up to max_run steps on that step's guards, clock
  // reading and accounting (continue_run). run_steps_ is set to the steps it ran.
  void execute_process_step(const process_ptr &pp, uint64_t max_run = 1);
  // The rest of a run after its first step, counting each step in run_steps_ as it begins (a step
  // that throws counts): returns whether the evaluation is done.
  // count0 is the process's step count before the run: the run ends once it has charged max_run.
  // charge_cpu and cpu0 are the run's CPU charging, as execute_process_step set it at its start:
  // max_time's second half ends the run at its clock reads.
  bool continue_run(process &proc, uint64_t max_run, clock::time_point start, uint64_t count0,
                    bool charge_cpu, double cpu0);
  void handle_signal(process &proc);
  void handle_watch_event(process &proc);
  void restore_from_signal(process &proc);
  // restore()'s receiver (MC.3), parked again and in the table: it takes a message already waiting
  // on its key, or subscribes at the key's home in another group.
  void park_restored_receiver(process &p);
  // restore()'s watches (MC.4), before the process is in the table: each pinned at the process's
  // root, as state-watch pins it (the root of `ctx`, the context its host built, MC.7, which
  // records them too; else its root_path's node), and a change made since the snapshot queued.
  void pin_restored_watches(process &p, intrinsics_context *ctx);
  // restore()'s body for one decoded process at `pid` (drawn, or kept by restore_family, which
  // inserts it at its place: `ordered`), parked again or ready, with its watches pinned.
  process &restore_at(process_ptr proc, int pid, bool ordered, intrinsics_context *ctx);
  // restore_family's waiting message on a key homed in another group: sent there as a copy
  // (exec_router.cpp, beside copy_envelope).
  void send_routed_copy(group_ref home, const std::string &key, const value_t &msg);
  void poll_watches();
  void check_limits(process &proc);
  void check_limits(process &proc, clock::time_point now);
  void terminate_process(process &proc, value_t result);
  void kill_process(process &proc, const std::string &reason);
  // End a process `failed` with the exception it didn't catch (docs/STATE_EXEC_EXCEPTIONS.md 2.6).
  void fail_process(process &proc, value_t exc, std::exception_ptr original);
  /// After a process ended: note it for the cycle collector and, unless it is the one stepping
  /// now, release its evaluation state (process::release_state).
  void release_if_idle(process &proc);
  process_info make_info(const process &proc) const;

  /// Stage 1: the registry and stream the owner set (null: the thread's own), the pid source
  /// (null: next_pid_), and the pump owner, the thread driving this scheduler (none:
  /// std::thread::id()).
  cycle_registry *registry_ = nullptr;
  random_stream *random_ = nullptr;
  std::shared_ptr<std::atomic<int>> pid_source_;
  std::atomic<std::thread::id> pump_owner_{};
  /// DSL coverage (set_coverage): the registry, and the shard its evaluation context counts into.
  coverage_registry *coverage_ = nullptr;
  std::unique_ptr<coverage_shard> coverage_shard_;

  /// Stage 2 (S2a): the last run loop's report (last_run_report), and the long-step monitor's
  /// sink, default threshold and count.
  run_report run_report_;
  long_step_sink long_step_sink_;
  double long_step_default_ = 0.0;
  std::atomic<std::uint64_t> long_steps_{0};
  /// CVC_EXEC_FUZZ's yields at the ingress posts (S2-Q15), read as the scheduler is made; null
  /// when it is off.
  std::unique_ptr<detail::lock_fuzz> ingress_fuzz_;

  /// Stage 2 (S2b): the app's router and this scheduler's handle (set_router; null and empty:
  /// none), the ingress cap and whether a host set it, and the ingress's counters
  /// (ingress_counters()). The ordered queue itself, its home records (remote waiters, tracked
  /// broadcasts) and the cache of homes are S2b.1's and S2b.4's, beside the members they replace.
  exec_router *router_ = nullptr;
  group_ref route_self_;
  std::atomic<std::size_t> ingress_cap_{65536}; // written under ingress_mutex_ (S2b.R2, C-m7)
  bool ingress_cap_set_ = false;
  struct ingress_counter_set {
    std::atomic<std::uint64_t> ingress_refused{0}, requeued{0}, stale_dropped{0},
        pending_dropped{0}, control_refused{0}, throw_dropped{0}, destroy_dropped{0},
        priority_refused{0};
  };
  ingress_counter_set ingress_counts_;
  /// Channel homes (S2b.4; exec_router.h's protocol, as amended in S2b.0a), scheduler thread. As a
  /// home: the remote waiters of its keys, in subscription order (a std::map: its teardown
  /// forwards them in key order, DT-4), and its tracked broadcasts by id (unique in the app). As a
  /// receiver: its processes' waits on keys homed elsewhere, by pid, with the home each subscribed
  /// at. The park count recv_seq is drawn from (a requeue's next local waiter is the earliest), the
  /// cache of homes (capped, checked against the router's epoch) with whether this group registered
  /// a prefix (an island keeps the keys no other prefix covers), and whether the deliver being
  /// applied patched its frame.
  struct remote_waiter {
    group_ref from;
    int pid = -1;
    std::uint64_t seq = 0;
    std::optional<clock::time_point> deadline;
  };
  std::map<std::string, std::deque<remote_waiter>> remote_waiters_;
  struct tracked_broadcast {
    std::string key;
    value_t value;
    std::size_t outstanding = 0; // copies not yet answered (taken or requeue)
    bool taken = false;
  };
  std::unordered_map<std::uint64_t, tracked_broadcast> tracked_;
  std::uint64_t broadcast_seq_ = 0; // ids with no router (never routed: tests' bare schedulers)
  struct remote_wait {
    std::string key;
    std::uint64_t seq = 0;
    group_ref home;
    bool timed = false; // a timed wait, which a timer pass may end (sweep_remote_waits)
  };
  std::unordered_map<int, remote_wait> remote_waits_;
  std::size_t remote_timed_waits_ = 0; // the timed ones among them
  /// Erase `it` from remote_waits_, keeping the timed count.
  void forget_remote_wait(std::unordered_map<int, remote_wait>::iterator it);
  std::uint64_t recv_clock_ = 0;
  mutable std::unordered_map<std::string, group_ref> home_cache_;
  mutable std::uint64_t home_cache_epoch_ = 0;
  mutable bool home_cache_prefixed_ = false; // this group registered a prefix, as of that epoch
  /// It registered a prefix once (S2b.R2, C-M4): its teardown forwards what it holds even once
  /// unregistered. Set by set_router (exec_group registers its prefixes first) and the cache;
  /// read by post_message on any thread too.
  mutable std::atomic<bool> prefixed_once_{false};
  bool deliver_patched_ = false;
  /// `key`'s home through the cache (router set; not a '#' key).
  group_ref cached_home(const std::string &key) const;
  /// Whether a router is set and on: inline, the whole cost of every message operation while it
  /// is not (RT-1: one null test, or two atomic loads).
  bool routing_on() const noexcept { return router_ != nullptr && router_->active(); }
  /// Whether `key` is homed in another group (router on, not '#'; an island's keys no other
  /// group's prefix covers stay its own), which `home` gets. Scheduler thread.
  bool homed_elsewhere(const std::string &key, group_ref *home) const {
    return routing_on() && homed_elsewhere_slow(key, home);
  }
  bool homed_elsewhere_slow(const std::string &key, group_ref *home) const;
  /// Post `e` to `home` (exec_router.cpp, post_with_rehome; S2b.R3): a closed home takes it into
  /// its late queue; a sealed one makes the poster wait until it is done (never a `teardown`'s
  /// forward, which it still takes); a done one sends the poster on by its forwarding address, else
  /// the key's home (home_of; new_home_of for a `teardown`'s forward, which goes to open groups
  /// only). `posted_to` gets the group that took it. 1: taken; 0: refused by the home (its cap);
  /// -1: no home took it.
  int post_routed(group_ref home, detail::route_entry e, group_ref *posted_to = nullptr,
                  bool teardown = false) const;
  /// A message sent at its home (a local msg-send, a host message, a send entry): every waiter,
  /// local at once and remote by a deliver, else the back of the pending FIFO (past
  /// max_pending_messages when `uncapped`: a rehomed message). The waiters reached. With `tee`,
  /// a message the key takes is copied as its policy says (IO-1b): its first delivery, never a
  /// rehomed, restored or copied one.
  int deliver_home(const std::string &key, const value_t &msg, bool uncapped, bool tee);
  /// IO-9b: whether a post, or another group's send, to `key` is dropped, and counted, as only its
  /// host sends there (channel_flow_policy::host_sends).
  bool drop_forged(const std::string &key);
  /// The remote waiters of `key` at this home get `msg` (deliver entries; broadcast tracking);
  /// nonzero when the message was handed on.
  std::size_t deliver_remote(const std::string &key, const value_t &msg, bool local_took);
  /// A requeue at its home: the next waiter (the earliest local waiter, else the earliest record),
  /// else the front of the pending FIFO, past its cap.
  void give_next(const std::string &key, value_t msg);
  /// A stale copy back at its home (a requeue entry, or a deliver a closed receiver refused):
  /// tracked broadcasts by `broadcast`, else give_next.
  void apply_requeue(const std::string &key, value_t msg, std::uint64_t broadcast);
  /// A tracked broadcast's id (exec_router::new_broadcast_id).
  std::uint64_t new_broadcast_id();
  /// receive_message's park (recv_seq moves), and its subscribe at a remote home.
  process *park_receiver(int pid, const std::string &path); // null: not parked
  void subscribe_if_remote(process &proc, const std::string &path);
  /// `pid`'s remote wait ended (a timeout, a kill, a reap, a local delivery): unsubscribe.
  void end_remote_wait(int pid) noexcept;
  /// After timed waits expired: unsubscribe the remote waits that no longer wait.
  void sweep_remote_waits() noexcept;
  void apply_route(detail::route_entry &e);
  void home_subscribe(detail::route_entry &e);
  void home_unsubscribe(const detail::route_entry &e);
  void home_taken(const detail::route_entry &e);
  void home_adopt(detail::route_entry &e);
  void receiver_deliver(detail::route_entry &e);
  /// A deliver that threw before patching its frame (the throw rule): stale, and its wait
  /// subscribed again with the same seq.
  void deliver_threw(detail::route_entry &&e) noexcept;
  /// A router entry the destructor will not apply, sent on as a teardown's queued one is
  /// (forward_on, no memo), or dropped and counted.
  void bounce_route(detail::route_entry &&e) noexcept;
  /// A teardown's targets, one per key (exec_router.h, "Teardown and rehoming"; S2b.R3): kept by
  /// the handle as its forwarding addresses once done.
  using forward_memo = std::unordered_map<std::string, group_ref>;
  /// Whether its teardown forwards the messages it holds (it registered a prefix once).
  bool forwards_messages() const;
  /// A teardown's entry for `e.key`, to the key's target in `memo` (chosen now when it has none:
  /// new_home_of), which then records where it went; null `memo`: new_home_of. Dropped, counted,
  /// when no home takes it.
  void forward_keyed(detail::route_entry &&e, forward_memo *memo);
  /// A teardown's queued or late router entry sent on (exec_router.h): a deliver as a stale one, a
  /// send by the homed rule (`prefixed`, no '#'), the rest as they are, through forward_keyed.
  void forward_on(detail::route_entry &&e, forward_memo *memo, bool prefixed) noexcept;
  /// Published info (S2-Q9; S2b.3): the summary's atomics, the rows under their mutex, the
  /// generation they were built at, and when their counters were last refreshed. Written at the
  /// run loop's end (publish_info), read by any thread.
  std::atomic<bool> pub_runnable_{false};
  std::atomic<std::int64_t> pub_deadline_{std::numeric_limits<std::int64_t>::max()};
  std::atomic<int> pub_best_{std::numeric_limits<int>::min()}; // min(): none
  std::atomic<int> pub_processes_{0};
  std::atomic<std::uint64_t> pub_count_{0};
  mutable std::mutex pub_mu_;
  std::vector<published_process> pub_rows_; // in pid order, under pub_mu_
  /// Stage 3 (R3-mid S-3): the rows of processes posted here by a move and not yet in pub_rows_
  /// (a detach writes one under its post), under pub_mu_; pub_arriving_count_ is its size, read
  /// without the lock. published_info falls back to them; publish_info drops each once its rows
  /// have the pid.
  std::unordered_map<int, published_process> pub_arriving_;
  std::atomic<std::size_t> pub_arriving_count_{0};
  /// Drop `pid`'s arriving row, if any (the adopt killed, the process reaped or moved on).
  void drop_arriving(int pid) noexcept;
  std::uint64_t pub_generation_ = ~std::uint64_t{0};
  clock::time_point pub_refreshed_{};
  /// S2c (MS-11): the published pending counts (published_pending), under pub_mu_, a key whose
  /// count fell to 0 erased; and the keys whose pending FIFO changed since the last publish,
  /// scheduler thread. publish_pending, called by publish_info, writes the first from the second.
  std::unordered_map<std::string, std::size_t> pub_pending_;
  /// IO-9b: channels_' reserved prefixes, under pub_mu_ (published_reserved). Written as they
  /// change, which is seldom: one for each scope that starts programs.
  std::vector<std::string> pub_reserved_;
  void publish_reserved();
  /// Recorded only while the router is on (S2c-report D4), each key with its FIFO's size at its
  /// last change ('#' keys, never routed, are not). The next publish takes every key instead when
  /// the last one saw the router off (none recorded meanwhile), the router's epoch moved since (an
  /// off and on again between two publishes moves it), or `all` is set (a record found no memory,
  /// a teardown emptied the FIFOs).
  struct pending_record {
    std::unordered_map<std::string, std::size_t> keys;
    bool on = false;         // the last publish saw the router on
    bool all = false;        // the next publish takes every key
    std::uint64_t epoch = 0; // the router's epoch at the last publish
    /// `key`'s FIFO holds `size` now; never throws (no memory: `all`).
    void note(const std::string &key, std::size_t size) noexcept {
      if (key.find('#') != std::string::npos)
        return;
      try {
        keys.insert_or_assign(key, size);
      } catch (...) {
        all = true;
      }
    }
  } pending_changed_;
  void publish_pending();
  /// Publish at the run loop's end (S2-Q9): the summary always; the rows when the table's
  /// generation moved, their counters at most every 100 ms. Pump owner; nothing without a router.
  void publish_info();
  /// The long-step monitor (S2a.7): the threshold in force in seconds (0: off), the tree's
  /// state_exec.long_step_ms in seconds while it is set (else the default applies), when the step
  /// or the run's window being timed began, and when each native was last reported.
  double long_step_seconds_ = 0.0;
  std::optional<double> long_step_tree_;
  clock::time_point long_window_{};
  std::unordered_map<std::string, clock::time_point> long_step_reported_;
  /// The step or window that began at long_window_ ends `now`: counted and reported if it was
  /// long (async_scheduler.cpp); the next one begins `now`.
  void time_long_step(const process &proc, clock::time_point now) noexcept;
};

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_ASYNC_SCHEDULER_H
