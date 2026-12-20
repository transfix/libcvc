#ifndef CVC_CORE_EXEC_POOL_H
#define CVC_CORE_EXEC_POOL_H

// The pool that pumps execution groups (docs/STATE_EXEC_THREADED.md 4.1, 4.4, 4.10, 4.14, 4.17).
// app::exec_pool() owns one per app. The pool owns no group (exec_group.h). Two modes:
// - Fork-join (Stage 1): a pump_all() pumps each group it is given once, on persistent workers and
//   on the calling thread, and returns when all are done: outside a pump_all no worker touches
//   any group, so host code (sweeps, get_process_info, reap, kill_owner) runs between them as it
//   does today.
// - Continuous (Stage 2, S2a): an attach()ed group is pumped whenever it has work (and its host
//   does not hold it), without a frame barrier; its host touches it under its token (with_group),
//   and services its host queue in pump_host and wait_for_work. With nothing attached, the pool is
//   Stage 1's.

#include <chrono>
#include <cstdint>
#include <cvc/core/cpu_placement.h>
#include <cvc/core/thread_class.h>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace cvc {

class app;
class exec_pool;

namespace state_exec {
class exec_group;
struct pump_budget;
struct control_cmd;       // scheduler_base.h
struct published_process; // scheduler_base.h
struct value_tag;         // types.h
using value_t = value_tag;
} // namespace state_exec

namespace detail {
bool in_pool_callback(const cvc::app *app) noexcept; // below
} // namespace detail

// Only app::exec_pool() reads the tree's keys into these (state_exec.threads, cpu_set,
// deterministic, worker_class and groups.priority_weights, td 4.13): a pool built with options
// given (app::exec_pool(opts), pycvc's ExecPool(threads=N)) takes them as given, with none of the
// tree's merged in.
struct pool_options {
  // threads: auto.
  static constexpr unsigned auto_threads = static_cast<unsigned>(-1);
  // Persistent workers besides the calling thread. 0: every pump runs on the calling thread, as
  // today, and the only mode in a build without threads. auto_threads: the CPUs in the highest
  // efficiency class minus one with cpu_set::performance, hardware_concurrency() - 1 with
  // cpu_set::all. Any count is clamped to hardware_concurrency() - 1 and the affinity mask, and
  // to 0 in a build without threads (state_exec::threads_compiled_in); each clamp is noted once
  // (take_notes), and stats() reports the result. S1-Q1: a group attached to a single-mode lock
  // manager is pumped on the caller only, by any pool, logged once (and asserted in debug builds
  // when a pool with workers is given one); app::exec_pool(opts) builds an inline pool for an app
  // whose manager is single, which an exec_group built before it makes so in a C++ host without
  // state_exec.threads (logged once). A single manager means one thread drives that app: every
  // pump_all of its groups, group 0's drivers and any direct pump come from one host thread, which
  // no pool can check for the host.
  unsigned threads = 0;
  // Deterministic mode (td 4.14): every group pumped on the caller in creation order, slices fixed
  // in steps, the deadline and the seconds budgets ignored, random streams seeded from the groups'
  // names.
  bool deterministic = false;
  // The adaptive helper wake (td 4.4): when the groups' last pumps total less than this many
  // seconds, the caller pumps them all and wakes no worker.
  double inline_below = 100e-6;
  cpu_set placement = cpu_set::performance;
  // The workers' thread class (S2c.4; the locks track's L4): each worker applies it once at
  // start, after the process class (detail::apply_process_class_here), so it is the class the
  // workers run at. The tree's state_exec.worker_class (pool_options_from_state); normal changes
  // nothing. The calling thread keeps its own: the pool never changes a host's class. Per-group
  // classes wait (S2-Q13).
  cvc::thread_class worker_class = cvc::thread_class::normal;
  // Stage 2 (S2a; S2-Q12, S2-Q17): one continuous pump's budget, as a pump_budget: at most
  // pump_steps steps and pump_seconds of the group's own time (deterministic mode: steps only).
  std::uint64_t pump_steps = 20000;
  double pump_seconds = 2e-3;
  // Virtual time weighted by each group's best_runnable (td 4.4, S2-Q13; S2c.3): under a priority
  // policy a group's weight is detail::weight_of(its best_runnable), round-robin groups keep 1024,
  // and a pump's seconds advance its virtual time by seconds * 1024 / weight; a threaded
  // pump_all's order breaks its ties by best_runnable (not at threads 0 or in deterministic mode,
  // where the caller pumps every group in creation order). Off by default (the tree's
  // state_exec.groups.priority_weights): a one-line change turns it on once prio.groups_weighted
  // passes in a quiet window.
  bool priority_weights = false;
  // Give each pump to a thread other than the one that pumped the group last, as
  // CVC_EXEC_FORCE_MOVE=1 does (either turns it on), in both modes: the bench's mt.groups.move
  // compares the two in one rep. Groups only: processes stay in their groups.
  bool force_move = false;
  // Stage 3 (S3c; S3-Q9, td 4.13): forced process moves, as CVC_EXEC_FORCE_PROCESS_MOVE=1 does
  // (either turns them on). Apart from force_move: either half runs without the other. Every 10
  // pumps of a spawn group of a set of two or more groups (exec_group::options::spawn_peers), on
  // any thread and in every mode (deterministic mode and threads 0 included), the thread that
  // pumped it posts the group, right after that pump, a move control for pid -1 to its next peer,
  // round robin over its peers in creation order, itself skipped, with the walk's cap at 1 << 16
  // nodes (move_order::max_nodes): at the group's next drain each movable ready process moves on
  // (td 4.15). A set of one group makes none.
  bool force_process_move = false;
};

// A pool's counters since it was built.
struct pool_stats {
  std::uint64_t pumps = 0;        // group pumps, on any thread
  std::uint64_t helper_wakes = 0; // workers woken to help a pump_all
  std::uint64_t skipped = 0;      // groups a pump_all did not start before its deadline
  std::uint64_t worker_pumps = 0; // group pumps that ran on a worker
  unsigned effective_threads = 0; // the workers running: threads()
  std::uint64_t short_changed = 0; // pumps the deadline cut short (pump_all): first next call
  // Stage 2 (continuous mode, S2a):
  std::uint64_t wakes = 0;           // groups queued by wake(g) (its `scheduled` transition)
  std::uint64_t timer_wakes = 0;     // groups queued because the deadline they published came
  std::uint64_t requeues = 0;        // releases (of a pump or a hold) that queued a group again
  std::uint64_t parks = 0;           // times a worker parked on the eventcount
  std::uint64_t empty_wakes = 0;     // worker wakeups that found no group to pump (PL-4)
  std::uint64_t moves = 0;           // continuous pumps on another thread than the group's last
  std::uint64_t host_pumps = 0;      // continuous pumps on an attaching thread (pump_host)
  std::uint64_t long_host_waits = 0; // waits of a worker over 10 ms for a host body (S2-Q5)
  unsigned attached = 0;             // groups attached now
  unsigned active_workers = 0; // workers pumping now, less those blocked over 10 ms on a host body
  std::uint64_t fuzz_points = 0; // CVC_EXEC_FUZZ's pool points reached with a seed (S2-Q15)
  // Stage 3 (S3c, S3-Q9): move controls the forced-move trigger posted (force_process_move). Each
  // group's async_scheduler::move_counters() counts the processes they moved and refused.
  std::uint64_t forced_moves = 0;
};

class exec_pool {
public:
  explicit exec_pool(const pool_options &opts);
  // The pool of `app` (S2b): its messaging and control across groups (post_message, post_control,
  // kill_owner, info) use that app's router and directory (app::exec_router()). app::exec_pool()
  // builds its pool so; one built without an app finds nothing there (false, nullopt, no kills).
  exec_pool(const pool_options &opts, cvc::app *app);
  // Stops the workers after their current pumps. Every group's owner has destroyed it before.
  ~exec_pool();
  exec_pool(const exec_pool &) = delete;
  exec_pool &operator=(const exec_pool &) = delete;

  // Pump each of `groups` once (exec_group::pump) and return when all are done (S1.6):
  // - The caller pumps the host-affinity groups (and those on a single lock manager) first, then
  //   helps with the rest. Workers and the caller take groups from one list, longest last pump
  //   first; at 0 threads in creation order.
  // - A group starts only while `deadline` has not passed, with the smaller of budget.seconds
  //   and the time left. A group not started counts in stats().skipped and goes first next call,
  //   the one skipped longest first. A group short-changed by the deadline (it started with less
  //   than half the time from the call's start to the deadline left, and the deadline ended its
  //   pump with work left and steps to spare) counts in stats().short_changed and goes first next
  //   call too: one queued behind a group that takes nearly the whole frame is never skipped, and
  //   would otherwise get only the frame's last sliver, every frame. host_first
  //   (exec_pump_frame's group 0) counts as skipped when it starts past the deadline, and is
  //   ordered with the caller's skipped groups: so of k caller-pumped units that each fill a
  //   frame, each starts at least once in k frames, and neither a busy group 0 nor busy frame
  //   groups starve the other.
  // - A group belongs to one pump_all at a time. Calls from several threads share the workers,
  //   each with its own list, host-call queue and accounting (S1-Q11).
  // - A C++ exception escaping a group's pump fails that group and kills its processes with
  //   "internal error"; the others finish. No exception leaves a worker. It returns the groups it
  //   failed (raw pointers, to compare with, not to use once their owners may have destroyed
  //   them); when it rethrows a host exception (below) they are failed() all the same.
  // - In a threaded pump_all (workers, not deterministic) every group's on_complete callbacks
  //   (exec_group::execute's) run on the caller after the join, whichever thread pumped it, in
  //   completion order per group, with the group's registry and stream bound; if any throws, the
  //   rest still run and the first throw is rethrown here. At 0 threads and in deterministic mode
  //   they run inline in the pump, as today. host_first's own callbacks run inline in it.
  // - It returns only with its host-call queue empty (run_on_host).
  // - Nothing of it is kept per thread: two pools (two apps') pumped by one thread, in turn or
  //   one inside a group of the other's, each see only their own calls and groups.
  // Not from a host_proxied body or an on_complete callback of one of this pool's calls (a debug
  // assertion).
  std::vector<state_exec::exec_group *> pump_all(std::span<state_exec::exec_group *const> groups,
                                                 const state_exec::pump_budget &budget,
                                                 std::chrono::steady_clock::time_point deadline);

  // The workers running, after the clamps (pool_options::threads). The caller pumps too.
  unsigned threads() const;
  pool_stats stats() const;

  // The host-call queue (S1.6, td 4.9): run `fn` on the thread that called the pump_all pumping
  // `group`, when the calling thread is the worker pumping it. It is queued on that call's queue,
  // which its caller runs while it waits at the join, or it runs inline here when the calling
  // thread is that caller or no pump_all of this pool is pumping the group on it (0 threads
  // included), so a caller never waits for itself. It returns
  // once `fn` is queued or has run; a host_proxied wrapper that cannot park (a generator body)
  // waits for `fn` itself. The rules:
  // - pump_all returns only with its queue empty;
  // - a group's teardown purges the group's entries without running them (its kills, before,
  //   have settled their calls as cancelled);
  // - `fn` must not call pump_all or destroy a group (a debug assertion);
  // - the host thread never blocks without servicing its queue;
  // - the caller runs a queued `fn` once no other thread pumps the group: the group's pump has
  //   ended, or its worker waits for a body it queued (run_on_host_waiting); `fn` runs with the
  //   group's registry and stream bound. A parked process so resumes at its group's next pump,
  //   or at its next step when the body runs while its group's pump is held (a blocked worker's
  //   earlier bodies; the caller's, below);
  // - Stage 3 (S3d): for a group of a host family (exec_group::options::host_family), "no other
  //   thread pumps the group" holds for every group of the family, and no group of the family
  //   starts a pump while one of its bodies runs; the caller pumping such a group queues its body
  //   too (its process parks as on a worker), and at a call that cannot park waits for the family
  //   to stop stepping, runs the bodies its group queued earlier, then this one (a host_proxied
  //   call inside those runs inline, the family held);
  // - one group's bodies run in the order they were queued; bodies of different groups run as
  //   they become runnable, not in queue order across groups;
  // - "the host thread" is the caller of that pump_all: two callers run their own queues at once.
  // Stage 2 (S2-Q5): for an attached group the queue is its attaching thread's, serviced in that
  // thread's pump_host, wait_for_work, with_group and detach; a body runs inline when the calling
  // thread is the attaching thread itself (pumping a caller-pumped group). A body queued by a
  // worker takes the group's token on the attaching thread (with_group's rule), so it never runs
  // beside a pump; a waiting one (run_on_host_waiting) runs under its blocked worker's token, at
  // once, so it may run before an earlier non-waiting body of its group (another process's).
  void run_on_host(state_exec::exec_group &group, std::function<void()> fn);

  // Whether the calling thread is inside one of this pool's pump_all calls: as its caller (where
  // its natives in group 0, host_proxied bodies and on_complete callbacks run) or as a worker
  // pumping one of its groups. Read from the pool's calls (their callers' and pumpers' thread
  // ids), not kept per thread: another pool's pump_all on this thread is not this one's.
  bool in_pump_all() const;

  // Tests (GR-9): take `seconds` as `group`'s last pump time, for the helper wake and the order.
  void set_last_pump_for_test(state_exec::exec_group &group, double seconds);

  // pump_all with `host_first` run on the caller before anything else, as a host-affinity group's
  // pump would be: app::exec_pump_frame() pumps group 0 (the app scheduler, which is no
  // exec_group) with it, overlapping the workers. Its throw is rethrown after the join, as an
  // on_complete callback's is.
  std::vector<state_exec::exec_group *> pump_all(std::span<state_exec::exec_group *const> groups,
                                                 const state_exec::pump_budget &budget,
                                                 std::chrono::steady_clock::time_point deadline,
                                                 const std::function<void()> &host_first);

  // --- Stage 2: continuous mode (S2a; td 4.4, 4.9, 4.12, 4.14; S2.md S2-Q2..S2-Q6) ---
  //
  // An attached group is pumped whenever it has work and its host does not hold it (a with_group,
  // or a hold a release handed to a host waiting to run its entries), with no frame barrier: a post
  // to it (a message, a completion, a control, a lock post) calls its scheduler's notifier,
  // wake(g), which queues it; a worker pops it, pumps it once on the pool's budget (pump_steps,
  // pump_seconds), queues it again while its pump says it has work, else files the deadline the
  // pump published in the pool's timer heap (group_pool_link in exec_group.h has the state word and
  // its frozen transitions). Workers take the ready queue by virtual time (pump time consumed; a
  // woken group's clamped to the queue's minimum less one pump, S2-Q13), spin briefly, then park on
  // the pool's eventcount until a wake or the earliest deadline (S2-Q3).
  //
  // The attaching thread (the one that called attach) is "the host thread" of what it attached
  // (S2-Q5). It alone pumps its caller-pumped groups: a host-affinity group, one on a single-mode
  // lock manager, and every group of a pool with no workers or in deterministic mode (td 4.14;
  // deterministic mode pumps them in creation order, on steps only, one pass per pump_host). It
  // runs their host-queue entries (host_proxied bodies, deferred on_complete callbacks) and
  // finishes their failures, in pump_host, wait_for_work, with_group and detach, and never blocks
  // without servicing that queue. An entry of a group a worker keeps busy needs the group's hold:
  // a release hands it only to a host waiting now, which is this thread inside wait_for_work (or
  // at pump_host's own service, not while it runs an entry or pumps a group of its own); in
  // with_group, detach or a pump_all join only waiting bodies run beside a busy group, the others
  // once it idles. So a frame loop calls wait_for_work when pump_host returns false (td 4.12),
  // rather than pump_host alone. It detaches what it attached before it exits (unchecked: nothing
  // is kept per thread), and ~exec_pool asserts that nothing is attached.

  // Attach `group`: the calling thread becomes its attaching thread, its scheduler's notifier is
  // installed, and it is woken once, so work posted before is seen. Refused (std::logic_error)
  // when it is attached already, to any pool, a pump_all holds it, or its scheduler has a wake
  // notifier installed already (ExecPool.run_all's batch, say). pump_all refuses it from
  // then on (an assertion; std::logic_error in release builds) until it is detached. Its host
  // touches it only under with_group from then on (a submission, a read, a kill, a reap), since a
  // worker may pump it at any time; its own natives and callbacks run where the rules below say.
  // It may be destroyed attached, on its attaching thread: its teardown detaches it first
  // (S2-Q4).
  void attach(state_exec::exec_group &group);
  // Detach `group` (S2-Q4's order, without the kills): no worker pumps it once this returns, its
  // notifier is cleared, its queued host bodies and callbacks have run on this thread, and it is
  // an unattached group again, which pump_all takes. Waits for a pump in progress, servicing this
  // thread's host queue. On its attaching thread (a debug assertion). Nothing for a group that is
  // not attached to this pool. Refused (std::logic_error) from inside the group's own pump (an
  // inline native or callback on the thread pumping it) or its own waiting body, either of which
  // the wait would wait for. A failed group is detached by take_failed (or its teardown).
  void detach(state_exec::exec_group &group);
  // On an attaching thread: run its host-queue entries, then pump its queued caller-pumped
  // groups, each once on the pool's budget as a worker would, until none is queued or
  // `max_seconds` passed (infinity: no limit; the entries run whatever it is). In deterministic
  // mode it is one pass: each group queued when it began is pumped at most once, in creation
  // order, and one whose pump left a process waiting for the next frame is due at the next call
  // (frames are the host's calls, not the clock: td 4.4's reproducible schedule). True when it ran
  // an entry or pumped a group. The first exception an entry or an inline on_complete threw is
  // rethrown once it is done, as pump_all's are. Never from a host body, a callback or a pump.
  bool pump_host(double max_seconds);
  // On an attaching thread: block until it has work for pump_host (a caller-pumped group queued
  // or falling due, a host-queue entry, a failed group to take) or `seconds` passed (infinity: no
  // limit), running its host-queue entries meanwhile. True when there is work (an entry it ran
  // counts; a failed group counts once, until it is taken); false when the time passed with none.
  // An entry's exception is rethrown as pump_host's are.
  bool wait_for_work(double seconds);
  // Run `fn` on this thread under `group`'s token (S2-Q4). For an attached group: wait for a pump
  // in progress, or another thread's with_group or host body (servicing this thread's host
  // queue), keep workers off it while `fn` runs (one that pops it meanwhile leaves it notified),
  // and wake it afterwards, since `fn` may have submitted, killed or resumed, which posts nothing.
  // For a group not attached: take the token as async_scheduler::pump_owner_scope does (throwing
  // when another thread holds it); one being detached: the same once the detach is over (at once
  // on the detaching thread; a failed group's detach ends at take_failed). For touching the
  // group's scheduler (submit, read, kill, reap), not for pumping it. `fn` may detach the group;
  // destroying it inside `fn` aborts. Refused (std::logic_error) inside the group's own waiting
  // body, whose worker holds the token and waits for the body. An exception from `fn` propagates
  // once the token is released; it wins over an entry's.
  void with_group(state_exec::exec_group &group, const std::function<void()> &fn);
  // On an attaching thread: its attached groups whose pump failed (a C++ exception escaped it;
  // their processes were killed with "internal error"), each returned once, in the order they
  // failed, detached by this call. Logged through their apps, as pump_all logs a failure.
  std::vector<state_exec::exec_group *> take_failed();
  // Whether `group` is attached to this pool (any thread; a snapshot).
  bool attached(const state_exec::exec_group &group) const;

  // --- Stage 2: messaging and process control across groups (S2b; td 4.5, 4.6, 4.12;
  // S2-Q8..S2-Q10; state_exec/exec_router.h has the rules) ---

  // Post `value` on `channel`, a resolved key (absolute: no chroot is applied), to its home group
  // (group 0 while the router is off), as a host's async_scheduler::post_message: it counts against
  // the home's ingress cap. False when the home refused it (its cap), or the pool has no app. Any
  // thread.
  bool post_message(const std::string &channel, state_exec::value_t value);
  // Post `cmd` (kill, pause, resume, signal or set_priority, unchecked: a host's) to the group the
  // app's directory has `pid` in. True when that group took it (its done, if set, is then called
  // once, on the thread that applies it); false for a pid not in the directory or a group being
  // torn down, and then done is never called. Never blocks. Any thread.
  bool post_control(int pid, state_exec::control_cmd cmd);
  // Kill every process of `owner` in every group of the app, group 0 included, and return once each
  // group has applied it (S2-Q8; td 4.5): a kill_owner command to each group the directory has a
  // process of `owner` in, then the wait. A group no thread pumps (fork-join: no pump_all holds it;
  // group 0 with no pump owner) has its ingress drained inline by this thread under its token; an
  // attached group is waited for (its done), this thread servicing its host queue meanwhile; a
  // group pumped elsewhere is waited for. A group torn down meanwhile counts as applied (its
  // destructor refuses the command: KO-3). Before the contexts of `owner`'s processes are freed
  // (Ariadne's, in Stage 3). On the thread that drives the fork-join groups and group 0 (their host
  // thread, as pump_all's caller), as the other host calls on those groups are: their host touches
  // them between pumps without their token, so a drain from another thread would race it (S2b R2a
  // C-M1). Not from inside a pump, a host body or a callback of this pool, nor from a done or
  // on_end that the wait of a kill_owner or move runs in its drain of an unattached group
  // (std::logic_error, refused before anything is posted).
  // Stage 3 (S3-Q10): the call closes `owner`'s gate (exec_router::owner_gate) before it reads the
  // directory and reopens it on every way out, a throw included (two calls for one owner nest).
  // After the commands it waits until nothing the gate counts is in flight, even with no group
  // listed: each spawn entry or adopt of the owner posted across groups is refused or killed where
  // it lands, its target read from the directory again each round and drained as above where this
  // thread may. So no child is made, and no process adopted, after it returns, unless that wait
  // gave up: once the count has not fallen for 10 s (a target no thread drives), the call logs it
  // through the app and returns.
  void kill_owner(const std::string &owner);
  // `pid`'s published row (S2-Q9), as its group last published it; nullopt for a pid not in the
  // directory, or not published since its creation (its group publishes at its next run loop's
  // end). Any thread.
  std::optional<state_exec::published_process> info(int pid);

  // --- Stage 3: moves between groups (S3c; S3-Q9; td 4.15; the move core's rules are the comment
  // above class async_scheduler in state_exec/async_scheduler.h) ---

  // Move `pid` to `to` and return the verdict: true once its adopt is posted to `to` (the move
  // control's done(true); `to` may have applied it already, or killed it there: its owner's gate
  // closing), false when nothing moved. It checks the target rule, posts a move control for `pid`
  // to the group the app's directory has it in (move_order: `to`, its handle, the walk's default
  // cap), and waits for the control's done. False, nothing posted, when:
  // - the pool has no app, or the directory has no group for `pid`, or has it in group 0;
  // - the target rule refuses (S3-Q9): `to` must be a group of the source's spawn set
  //   (exec_group::options::spawn_peers holds `to`'s handle) other than the source, so the
  //   process's owner, its key homes and its teardown stay the set's.
  // Then false when the source refuses the move (async_scheduler::can_move's refusals, the walk,
  // the target closed: counted in the source's move_counters().moves_refused, the process left as
  // it was) or is torn down first (its destructor's done(false)).
  // While it waits it gets the source pumped, as kill_owner does: an unattached source (a
  // fork-join or frame group no pump_all holds) is drained here when its token is free, one
  // attached to this thread (or held by it) under with_group, and one attached elsewhere or pumped
  // by another thread is waited for, this thread servicing its host queue; the group the directory
  // names for `pid` at each try is drained too (a control for a pid that moved on meanwhile is
  // forwarded there). So it returns for every drive of a spawn set (frame, listed, attached) and
  // at threads 0. The wait is kill_owner's for its commands: it ends when that drain applies the
  // control or the source is torn down, so a source attached to a thread that never pumps or
  // services it again keeps it waiting. On the thread that drives the fork-join groups (their host
  // thread), as kill_owner is. Not from inside a pump, a host body or a callback of this pool, nor
  // from a done or on_end that the wait of a kill_owner or move runs in its drain of an
  // unattached group (std::logic_error, refused before anything is posted). The wait ends with
  // false at a failed attached group (its pump threw; exec_pool::take_failed) that the directory
  // names for `pid`, or once the source has failed and the directory names no group; a pid that
  // went on from a failed source to a live group took the control with it, so the wait goes on
  // with that group.
  bool move(int pid, state_exec::exec_group &to);
  // The same move control, posted without waiting: true when the source took it, and then `done`
  // (if set) is called once with the verdict, on the thread that applies or refuses it: the
  // source's drain, or the drain of the group its moved-to map forwards it to; or with false from
  // a destructor. False, `done` never called, for what move() refuses before posting, and for a
  // post refused on the way (the source, or a group the pid went on to, torn down: the handle's
  // forward walk, group_ref::post_control). It never blocks, and may be called from any thread,
  // inside pool work too (the forced-move trigger posts the same control right after a pump).
  bool post_move(int pid, state_exec::exec_group &to, std::function<void(bool)> done = {});

  // The options the pool was built with, before its clamps (threads() is what they came to).
  const pool_options &options() const;
  // Whether the pool runs in deterministic mode: its options' flag, or CVC_EXEC_DETERMINISTIC=1
  // when it was built.
  bool deterministic() const;
  // What building the pool clamped, and the workers that failed to start, one line each, for its
  // owner to log once (app::exec_pool() does); taken, so the next call returns none.
  std::vector<std::string> take_notes();

private:
  friend bool detail::in_pool_callback(const cvc::app *app) noexcept;

  struct impl;
  std::unique_ptr<impl> impl_;
};

// What an exec_group uses of the pool it is pumped by (exec_group.cpp); not for hosts. Each takes
// the group (or the app) it is about: a pump_all holding a group points the group at its own
// entry (pool_link().call), so nothing is kept per thread.
namespace detail {
// The pool whose worker the calling thread is, while it pumps `group` for a pump_all or as an
// attached group (Stage 2); else null. A host_proxied native of `group` queues its body there
// (run_on_host), and runs it inline anywhere else. Stage 3 (S3d): also the pool of a pump_all with
// workers whose caller pumps `group`, a group of a host family (exec_group::options::host_family),
// so its bodies wait for the family as a worker's do.
exec_pool *worker_pool(state_exec::exec_group &group) noexcept;
// While a threaded pump_all pumps `group` on the calling thread (a worker, or its caller): queue
// `callback` (an on_complete call of the group's) for that call's caller, which runs it after the
// join, and return true. While a worker pumps `group` attached (Stage 2, S2-Q5): queue it on the
// group's attaching thread's host queue, and return true. Anywhere else (threads 0,
// deterministic mode, no pump_all, the attaching thread pumping it, another thread) return false:
// run it inline.
bool defer_on_complete(state_exec::exec_group &group, std::function<void()> callback);
// Whether the calling thread runs a queued host_proxied body or a deferred on_complete callback
// of a pump_all of `app`'s pool (app::exec_pool(), if built), where destroying a group is refused
// (a debug assertion). False for a null app.
bool in_pool_callback(const cvc::app *app) noexcept;
// A group's teardown (S1.5): drop the group's entries from the host-call queue of the pump_all it
// belongs to, unrun, waiting for one its caller is running now. Nothing when it belongs to none
// (always, in practice: ~exec_group aborts while a pump_all holds its group). Stage 2: an attached
// group's entries are dropped by detach_end instead.
void purge_host_calls(state_exec::exec_group &group) noexcept;
// Stage 2 (S2a): an attached group's teardown (S2-Q4; ~exec_group), steps 1 and 2: set detaching,
// then wait for a pump in progress (and a host_held of another thread) to end, servicing the
// calling thread's host queue meanwhile. False, doing nothing, when the group is not attached.
bool detach_begin(state_exec::exec_group &group) noexcept;
// Step 4, once the teardown holds the token and has closed the lock port: the group leaves the
// ready queue, the next slots, its attaching thread's ready and failed lists and the timer heap,
// its notifier is cleared (waiting for a wake in progress) and its attachment dropped. Its
// host-queue entries are dropped unrun (once the attachment is gone nothing leads from the group
// to them; the kills that follow settle their calls as cancelled). Nothing when it is not attached.
void detach_end(state_exec::exec_group &group) noexcept;
// Whether the calling thread holds `group`'s host_held now (inside with_group, or running a host
// body or callback of it under the token), or runs a waiting body of it under its worker's token:
// a teardown there aborts (the amended transitions; a waiting body's would wait for its worker).
bool host_held_here(state_exec::exec_group &group) noexcept;
// run_on_host for a worker pumping `group` that then waits for `fn` to have run (a host_proxied
// call that cannot park): the caller runs it as soon as it services the queue, while the worker
// is blocked.
void run_on_host_waiting(exec_pool &pool, state_exec::exec_group &group, std::function<void()> fn);
// Stage 2 (S2a): a worker blocked over 10 ms on a waiting body of attached `group` (its
// run_on_host_waiting's rendezvous): counted in long_host_waits and logged, once a group a minute,
// while it waits (S2-Q5). Nothing for a group not attached.
void long_host_wait(state_exec::exec_group &group, double seconds) noexcept;
// Stage 2 (S2a): when `group` is attached and the calling thread neither pumps nor holds it (nor
// runs its waiting body), run `fn` under that pool's with_group and return true; else return
// false, running nothing (exec_group::execute from a host, exec_group.h). Refused
// (std::logic_error) when the calling thread is inside a pump of that pool (one of its workers, or
// a thread pumping another group: pump_host's caller-pumped pump, a pump_all's), whose with_group
// could wait for a pump that waits for this one (K-2: two groups submitting to each other).
bool with_attached(state_exec::exec_group &group, const std::function<void()> &fn);
} // namespace detail

} // namespace cvc

#endif // CVC_CORE_EXEC_POOL_H
