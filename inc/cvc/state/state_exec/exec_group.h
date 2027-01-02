/**
 * @file exec_group.h
 * @brief An execution group: one async_scheduler with its own async host, cycle registry and
 * math.random stream, pumped by one thread at a time (docs/STATE_EXEC_THREADED.md 4.1, 4.2, 4.7,
 * 4.9; Stage 1).
 *
 * A group is the unit the app's exec_pool (exec_pool.h) pumps: an isolated Ariadne document, a
 * pooled pycvc Exec, a host's own groups. Its token is its scheduler's pump owner
 * (async_scheduler::pump_owner_scope), which pump() takes for the pump: the pool takes it per
 * pump, and hands the group between threads through it (an acquire and a release), so one thread
 * pumps a group at a time. Between pumps the host touches the group from its own thread.
 */
#ifndef CVC_STATE_EXEC_EXEC_GROUP_H
#define CVC_STATE_EXEC_EXEC_GROUP_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cvc/core/thread_class.h>
#include <cvc/state/state_exec/exec_router.h>    // group_ref (S2b)
#include <cvc/state/state_exec/heap.h>           // cycle_registry
#include <cvc/state/state_exec/intrinsics.h>     // provider_affinity
#include <cvc/state/state_exec/scheduler_base.h> // execute_options
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace cvc {
class app;
class state;
} // namespace cvc

namespace cvc::state_exec {

class async_host;
class async_scheduler;
struct random_stream; // stdlib.h

namespace detail {
/// What the pools keep on a group, between pumps and during a pump_all (exec_pool.cpp, S1.6); not
/// for hosts. A pump_all's caller and its workers touch it under the pool's mutex, `call` under
/// `membership`, `failure` on the thread pumping the group.
struct group_pool_link {
  std::uint64_t seq = 0;           ///< creation order in its app (deterministic mode; threads 0)
  double last_pump_seconds = 0.0;  ///< its last pump's time: the LPT order and the helper wake
  /// Not started before its pump_all's deadline, or short-changed by it (started with under half
  /// the call left, and the deadline ended its pump with work left): first next time.
  bool skipped = false;
  std::uint64_t skipped_since = 0; ///< the pump_all that first skipped it (the oldest goes first)
  int last_thread = -1;            ///< which thread pumped it last (CVC_EXEC_FORCE_MOVE)
  std::atomic<void *> call{nullptr}; ///< the pump_all it belongs to now, or null
  /// Guards `call`: which pump_all the group belongs to (S1-Q11), read by its teardown to purge
  /// its host calls. Taken before a pool's mutex, never after it, and never two at once.
  std::mutex membership;
  random_stream *random = nullptr;   ///< its math.random stream (seeded from its name)
  std::string failure;               ///< what failed its last failed pump
  /// Its lock home is attached to a single-mode manager (S1-Q1): every pool pumps it on the
  /// caller of pump_all only, as a host-affinity group. That keeps one pump_all's pumps of it on
  /// one thread; a single manager also needs one thread to drive the whole app (every pump_all of
  /// its groups, group 0's drivers, direct pumps), which the host keeps.
  bool caller_only = false;
  /// Stage 3 (S3c.1, S3-Q9): the forced-move trigger's (pool_options::force_process_move) on a
  /// spawn group: its pumps counted, and the index in its spawn_peers of the peer its next forced
  /// move goes to (-1: none yet, so the one after it). The thread that just pumped it writes them,
  /// before it takes the pool's mutex for the pump's release, which orders them before the
  /// next pump's.
  std::uint64_t forced_pumps = 0;
  int forced_next = -1;

  // --- Stage 2: continuous mode (S2a; td 4.4; S2.md S2-Q2, S2-Q4, S2-Q5) ---

  /// The group state word, while the group is attached (exec_pool::attach); 0 otherwise. Bits:
  static constexpr std::uint32_t scheduled = 1u; ///< in a ready queue, or being pumped
  static constexpr std::uint32_t notified = 2u;  ///< work arrived since the pump began
  static constexpr std::uint32_t pumping = 4u;   ///< a worker (or its attaching thread) pumps it
  static constexpr std::uint32_t detaching = 8u; ///< its detach or teardown has begun
  /// The transitions (S2a.0 froze them, amended from PL-1's model, tools/locks_model's
  /// state_word.py; the pool keeps three more facts per group under its ready-queue mutex Q,
  /// outside the word: `queued` (in a ready queue, a worker's next slot or its attaching thread's
  /// ready list), `host_held` (the host thread holding the token, by with_group or for a host
  /// body, or none) and `deferred` (popped while host_held)):
  /// - wake(g), the notifier, any thread: old = fetch_or(scheduled | notified). If old has
  ///   scheduled or detaching, done. Else, under Q: unless detaching is set now, queue g (the
  ///   ready queue, the waking worker's next slot, or its attaching thread's ready list when g is
  ///   pumped by that thread only) and set queued; then, outside Q, wake one parked worker (or
  ///   that thread).
  /// - pop, a worker, under Q: take g, clear queued. detaching: drop it. host_held: set
  ///   notified and deferred, and take the next. Else set pumping. Pop and pumping are one step.
  /// - pump, no lock: clear notified, take the token (which nothing else holds now), pump on the
  ///   pool's budget, release the token.
  /// - release, under Q: clear pumping. detaching: done (the teardown waits for this). A failed
  ///   pump: see failure. Else, when a host waits to hold g now (a with_group linked on g as
  ///   waiting, else its attaching thread inside pump_host or wait_for_work with host entries for
  ///   g, and not running an entry or pumping a group of its own then), set host_held to that host
  ///   on its behalf: the hold is handed over, and the pop that follows leaves g notified and
  ///   deferred (whichever way the release then goes, the idling CAS included); a host that is not
  ///   waiting gets nothing, and g goes on being pumped. Then pump_result::runnable, or its
  ///   next_deadline due: queue g again. Else CAS the word from exactly `scheduled` to 0, and only
  ///   if that succeeds file next_deadline (if any) in the pool's timer heap; if it fails (a post
  ///   set notified), queue g again. A worker's pump that threw without failing g (an inline
  ///   callback's exception, or its token held outside the pool) leaves one entry on g's attaching
  ///   thread's host queue that rethrows it there (one per group at a time: a later one while it is
  ///   pending is logged and dropped), and the release goes on as for a pump with no work; the
  ///   entry's hold, at its end, wakes g again.
  /// - give-back: an attaching thread that leaves pump_host or wait_for_work with a hold handed
  ///   to it and not taken up gives it back under Q (host_held cleared, its waiters notified, and
  ///   g queued again if a pop deferred it), so a host that stops waiting freezes nothing.
  /// - a due timer, under Q: unless g is detaching or no longer attached, as wake(g).
  /// - with_group, or a non-waiting host body, on a host thread: under Q (each time it looks): a
  ///   hold a release handed this thread is taken up; else if detaching is set or g is no longer
  ///   attached, set nothing and take the token as for an unattached group once the detach is
  ///   over (at once on the detaching thread); else wait, linked on g as waiting to hold it, while
  ///   pumping is set or another thread holds host_held (servicing this thread's host queue
  ///   meanwhile), then set host_held to this thread; take the token, run, release it; under Q
  ///   clear host_held, and if deferred, clear it and queue g again, else as wake(g) (what ran may
  ///   have submitted, killed or resumed under the token, which posts nothing). If what ran
  ///   detached g, the release leaves the pool's record alone. A teardown of g inside it, on the
  ///   thread holding host_held, aborts in every build (as one inside g's own pump). A waiting
  ///   body (run_on_host_waiting) runs under its blocked worker's token instead, taking nothing
  ///   (the worker holds pumping and the token).
  /// - failure (a C++ exception escaped the pump): the pumping thread kills the group's
  ///   processes with "internal error" holding the token; under Q it clears pumping, sets
  ///   detaching and lists g on its attaching thread's failed list; that thread finishes the
  ///   detach in take_failed() (or the group's teardown does).
  /// - detach and teardown (S2-Q4): (1) under Q set detaching, and take back a hold handed over
  ///   and not yet taken up (host_held and deferred cleared, its host notified); (2) wait for
  ///   pumping (and a host_held of another thread) to clear, servicing the calling thread's host
  ///   queue; (3) take the token, and the teardown closes the lock port; (4) under Q leave the
  ///   ready queue, the next slots, the ready list, the failed list and the timer heap, and take
  ///   the group's host-queue entries off its attaching thread's queue (no waiting body is among
  ///   them: step 2 waited for pumping); then, outside Q, clear the notifier (which waits for a
  ///   wake in progress), and only then drop the attachment and store 0 in the word (a wake
  ///   between would queue a detached group); (5) the teardown drops those entries unrun (the
  ///   kills settle their calls), kills, shuts the host down, purges and reaps; detach runs them
  ///   instead and releases the token.
  std::atomic<std::uint32_t> state{0};
  /// The pool's record of the group while it is attached (exec_pool.cpp's), else null: set by
  /// attach, cleared by detach (step 4). A group attached is in no pump_all (refused there).
  std::atomic<void *> attached{nullptr};
};
/// The groups alive that were built with `app` (~app asserts in debug builds that none is): a
/// count the app keeps, as it does each group's creation order.
std::size_t live_groups(cvc::app &app) noexcept;

/// For tests only (S3-Q15): what the verify pump hook did on a group so far: the movable
/// processes it walked (every 1000th pump, while its scheduler verifies or in a TSan build), and
/// the walks that found one not isolated. Read where nothing pumps the group.
struct verify_walk_counts_result {
  std::uint64_t walks = 0;
  std::uint64_t refusals = 0;
};
verify_walk_counts_result verify_walk_counts(const exec_group &group) noexcept;
} // namespace detail

/// Where a group may be pumped: `any` thread of the pool, or only the `host` thread (the caller
/// of pump_all), as a group whose natives or subscribers need it is.
enum class group_affinity { any, host };

/// What one pump may spend: at most `steps` steps (0: none, so the pump only drains and wakes)
/// and `seconds` of the group's own time (a time_budget, td 4.10; infinity: no limit). The pool
/// gives a group the smaller of `seconds` and what its frame has left.
struct pump_budget {
  std::uint64_t steps;
  double seconds;
  /// Whether the pump starts a frame: it readies the processes waiting for the next one
  /// (yield_frame). Not for a pump between two frames.
  bool frame = true;
};

/// What one pump did: the steps it took, the processes wake_awaiting() woke, whether a C++
/// exception escaped it (the pool then fails the group, S1.6), and whether a process was still
/// runnable when it ended (a budget ended it, not a lack of work: the pool's short-changed rule).
/// Stage 2 (S2a, S2-Q4): what the pump left, read under the token from its run loop's end
/// (async_scheduler::run_report), so a worker's release reads only this and the state word, never
/// the scheduler. Unset when failed. `runnable` is read from the scheduler itself, so it is current
/// in every pump; while the group's scheduler has no wake notifier installed the report is not
/// recomputed, so the fields after it repeat the last one computed (nothing reads them then).
struct pump_result {
  std::uint64_t steps = 0;
  int woken = 0;
  bool failed = false;
  /// A process was ready when the pump ended (its budget ran out first): pump it again.
  bool runnable = false;
  /// The earliest time the group has work of its own that no post announces (its timers, its
  /// calls' timeouts and charge beats, its collection falling due, now + 1 ms while a process
  /// waits for the next frame); time_point::max(): none (run_report::next_deadline).
  std::chrono::steady_clock::time_point next_deadline =
      std::chrono::steady_clock::time_point::max();
  /// next_deadline is a sleeper's or a timed wait's, to be waited for precisely (S2-Q3).
  bool deadline_precise = false;
  /// The best effective priority among the ready processes then (process_table::best_runnable).
  std::optional<int> best_runnable;
  /// A process waits for the next frame (yield_frame): next_deadline holds its coarse 1 ms beat,
  /// which deterministic mode replaces with the host's next pump_host pass.
  bool awaiting_frame = false;
};

class exec_group {
public:
  struct options {
    std::string name; ///< for logs and stats; seeds the random stream in deterministic mode
    /// The owner tag of what it runs (an Ariadne Runtime's): execute() submits with it when the
    /// execute_options give none, so kill_owner(owner) reaches the group's own submissions.
    std::string owner;
    group_affinity affinity = group_affinity::any;
    cvc::app *app = nullptr;          ///< its settings, lock manager, pid source and kernel pool
    cvc::state *watch_root = nullptr; ///< null: the app's root
    /// The scope its global env extends; null: frozen_builtins(*app), or with no app a frozen
    /// default environment of the group's own. A program's set binds in its
    /// own run env, never in the base, so a base is only read; but a native or host that writes
    /// an unfrozen base shared by several groups writes it from whichever thread pumps each, so a
    /// shared base should be frozen. An unfrozen base one group owns is fine (the bench's
    /// driver=group base=own), so it is not refused. (The env a host passes as
    /// execute_options::env is the program's, and two groups must never share one.)
    environment_ptr base;
    std::optional<std::uint64_t> seed; ///< math.random's seed; unset: random_device words
    /// Stage S: the steps a pick may run of its process, and the time a run may take
    /// (async_scheduler::set_slice_steps and set_slice_seconds, each called alone); each one
    /// unset: the tree's state_exec.slice_steps or state_exec.slice_seconds, else the default
    /// (CVC_EXEC_SLICE_STEPS, else 1 step; 1 ms).
    std::optional<std::uint64_t> slice_steps;
    std::optional<double> slice_seconds;
    /// Declared for L4 and Stage 2; ignored in Stage 1.
    cvc::thread_class thread_class = cvc::thread_class::normal;
    /// Stage 2 (S2b, S2-Q10): the resolved key prefixes this group is the home of, registered with
    /// its app's router by the constructor (exec_router::register_prefix), unregistered by its
    /// teardown: Ariadne gives a document group its document prefix, a pooled Exec its chroot. A
    /// key no group's prefix covers is homed at group 0. Ignored without an app.
    std::vector<std::string> channel_prefixes;
    /// Stage 3 (S3d.0, S3-Q16): with no channel_prefixes, whether the group is an island
    /// (exec_router.h, "Islands"): true (the default) keeps every key no other group's prefix
    /// covers in its own scheduler, as a Stage 1 host's group does. False: such a key is homed at
    /// group 0, as for a group with a prefix, so a `/`-global key reaches group 0 and its waiters
    /// there; the group homes no key itself, and it turns the router on while it is registered.
    /// Ariadne's action groups (and Stage 3's spawn groups) set it false. Ignored with a prefix (a
    /// group with one is never an island) and without an app.
    bool island = true;
    /// Stage 3 (S3d): groups given the same non-null token are one host family. In a threaded
    /// pump_all (fork-join, with workers, not deterministic), a host_proxied body of one runs only
    /// while no group of the family is being stepped (its pump over, or its worker blocked on a
    /// body it queued), and no group of the family starts a pump while one runs: a body never runs
    /// beside a step of its family, as td 4.9 has it for its own group. A body called from a step
    /// the pump_all's caller runs is queued too, so its process parks as on a worker; where it
    /// cannot park, the call waits on the caller for the family to stop stepping, runs the bodies
    /// its group queued earlier, then itself (a host_proxied call inside those runs inline).
    /// Ariadne gives one token to a document's group and its action groups, whose programs write
    /// one subtree. Null (the default): the group's own rule only. Ignored by an attached group.
    std::shared_ptr<const void> host_family;
    /// Stage 3 (S3b.0, S3-Q3): a spawn group's set, every group of it in creation order, this one
    /// included, as their handles (route()). The spawn set fills the vector once all its groups
    /// are made, before any is pumped, and never changes it after, so S3c's forced-move trigger
    /// reads it on any thread without the set. Null: not a spawn group.
    std::shared_ptr<const std::vector<group_ref>> spawn_peers;
    /// DSL coverage (coverage.h): the registry the scripts it is given to parse register in, and
    /// its coverage shard merges into, at its teardown and at merge_coverage(). The group's
    /// scheduler binds the shard (async_scheduler::set_coverage): one per group, so the group's
    /// pump token gives it its one writer. The host keeps the registry alive past the group. Null
    /// (the default): no coverage, nothing counted.
    coverage_registry *coverage = nullptr;
    /// Tests: called inside each pump, holding the token (GR-12 throws from it).
    std::function<void(exec_group &)> pump_hook_for_test;
    /// Tests: called in the teardown between closing the lock port and the kills (GL-2).
    std::function<void(exec_group &)> teardown_hook_for_test;
  };

  /// Build the group's scheduler as app::exec_scheduler() builds the app's: the policy from the
  /// tree, the watch root, the host parser and data defaults, the base env, the pool's pid source,
  /// its own registry and random stream, and the app's lock manager (S1.5). That makes the
  /// manager when nothing has yet, in the mode the tree says: a host that wants workers gives
  /// app::exec_pool(opts) first (S1-Q1), else a single manager keeps this group, and every group
  /// of the app, on the caller of pump_all (logged once). Its registration (a prefix, or a group
  /// that is not an island) may turn the router on: then it tries group 0's pump token for a
  /// moment on this thread (exec_router::register_prefix, F-E), as pycvc's run_all and
  /// kill_owner's drain do. A frame trying it in that moment skips group 0 once, and a debug or
  /// CVC_EXEC_VERIFY host calling group 0 without owning its pump in that moment fails
  /// verification, as with those.
  explicit exec_group(options opts);
  /// The teardown (td 4.2, S1.5), in order, each step catching and logging what it throws: take
  /// the token (waiting for a pump in progress), close the lock port, kill every process, shut the
  /// host down (waiting for its kernels), purge the group's host-call queue entries, reap every
  /// process. Then the host, the scheduler and its envs go, and last the registry, collected and
  /// freed. Never while a pump_all holds the group (from that call's host bodies or callbacks,
  /// or from another thread) nor from inside the group's own pump (an inline native or callback
  /// of it): each aborts, in every build, since the call or the run loop would go on using it.
  /// Stage 2 (S2-Q4): an attached group first leaves its pool, in the order group_pool_link's
  /// transitions give (detaching set, its pump waited for, the token, the lock port closed, then
  /// off the pool's queues with its notifier cleared, and only then the kills), so no worker or
  /// wake touches it after; destroyed inside its own with_group, host body or waiting body
  /// (exec_pool's detail::host_held_here) it aborts too.
  ~exec_group();
  exec_group(const exec_group &) = delete;
  exec_group &operator=(const exec_group &) = delete;

  /// The group's scheduler. A host that submits through it directly (sched().execute, restore)
  /// gets none of execute()'s handling: an on_complete given there runs where the group is pumped,
  /// on a pool worker included, inside the pump; the AST is not copied; no owner is defaulted.
  async_scheduler &sched();
  /// The group's async host, async_host(sched(), app), built on first use.
  async_host &host();

  /// One pump: take the token and set the group in its scheduler's context (current(ctx); the
  /// scheduler's context has the group's registry and stream), then drain_ingress(),
  /// wake_awaiting() and sync_run_steps(budget), then release both.
  pump_result pump(const pump_budget &budget);
  /// Whether a pump has work: a runnable process, a process waiting for the next frame (the pump's
  /// wake_awaiting readies it), a pending ingress, or a timer due.
  bool wants_pump() const;

  /// Submit to the group's scheduler, with the group's owner when `opts` names none. The value
  /// form always copies the AST's lists and dicts (td B12), so neither another group nor the host
  /// shares its quoted literals. An on_complete runs on the pump_all caller after the join when a
  /// threaded pump_all pumps the group (on a worker or on the caller), inline otherwise (threads 0,
  /// deterministic mode, no pump_all), as exec_pool::pump_all says. Stage 2: on an attached group,
  /// from a thread that neither pumps nor holds it (a host outside with_group), it runs under
  /// exec_pool::with_group, so it waits for a pump in progress and the group is woken after; an
  /// on_complete then runs on the attaching thread's host queue when a worker pumps the group.
  /// From inside a pump of the pool the group is attached to (on one of its workers, or in a
  /// group's pump on a thread pumping it: a native or an inline callback of another group) it is
  /// refused (std::logic_error): that wait could wait for a pump that waits for this one (two
  /// groups submitting to each other). A group reaches another by message; S2b's router carries
  /// cross-group work.
  int execute(const std::string &script, const execute_options &opts = {});
  int execute(const value_t &expr, const execute_options &opts = {});

  /// Bind a host native `name` into `env` (one of this group's envs) by its kind (td 4.9, S1.8):
  /// in a host-affinity group every kind is bound as it is; in an `any` group a `host_only`
  /// native is not bound (a call is a NameError), and a `host_proxied` one is bound as a wrapper
  /// that runs `fn` on the pump_all caller's thread through the host-call queue (inline when the
  /// calling thread is that caller), parking its process until the result comes back.
  /// "The host thread" here is the caller of the pump_all pumping the group: two pump_all callers
  /// (S1-Q11) run their groups' bodies at once, each on its own thread, so a provider whose state
  /// only one thread may touch serializes its bodies itself.
  void install(const environment_ptr &env, const std::string &name, native_fn fn,
               provider_affinity kind);

  /// Whether a pump failed the group (a C++ exception escaped it).
  bool failed() const;
  /// The group's cycle registry, which its scheduler binds.
  cycle_registry *registry() const;
  /// Merge what its coverage shard counted so far into options::coverage (nothing without one),
  /// as its teardown does: taking the group's token, so between pumps (a fork-join round's end) or
  /// inside the caller's own with_group (continuous mode). Another thread pumping it throws.
  void merge_coverage();
  /// The group whose pump runs the work `ctx` is the context of (a native's
  /// call_args::context()), or null (null `ctx`, or no group's pump).
  static exec_group *current(const exec_context *ctx);
  /// Whether the calling thread is pumping this group now (inside its pump: a native or callback
  /// of it).
  bool pumping_here() const;
  const options &opts() const;
  /// Stage 2 (S2b): the handle the app's router and directory name this group by (its scheduler's
  /// route_self()); empty for a group with no app. Its teardown closes it (S2-Q10's rehoming),
  /// right after the lock port's close and before the kills.
  const group_ref &route() const noexcept;

private:
  struct impl;
  std::unique_ptr<impl> impl_;
  friend detail::verify_walk_counts_result detail::verify_walk_counts(const exec_group &) noexcept;

public:
  /// The pools' record of this group (exec_pool.cpp); not for hosts.
  detail::group_pool_link &pool_link() noexcept;
};

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_EXEC_GROUP_H
