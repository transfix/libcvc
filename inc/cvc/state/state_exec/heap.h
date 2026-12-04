/**
 * @file heap.h
 * @brief A process's live DSL heap: its share for max_memory, and collecting reference cycles.
 *
 * Values are reference counted and may be shared between processes: a broadcast message is one
 * dict held by every receiver, and a forked child shares its parent's lists. A process is charged
 * its share of each node it can reach, size x (its references / the node's owner count), and a
 * node passes its share on to the nodes under it. A node's shares over all its holders add up to
 * its size, so a value held by k processes costs each of them about 1/k of it.
 *
 * Reference counting cannot free a cycle: a closure bound in the environment it captured (every
 * defun), or a list appended to itself. The collector here finds the cycles nothing outside them
 * holds, as CPython's does: it counts the references the tracked objects make to each other, and
 * whatever has more owners than that is held from outside, as is everything it reaches. The rest
 * is garbage, and clearing it lets it free.
 */
#ifndef CVC_STATE_EXEC_HEAP_H
#define CVC_STATE_EXEC_HEAP_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/types.h>
#include <memory>
#include <optional>
#include <span>
#include <string>

namespace cvc {
class state;
}

namespace cvc::state_exec {

class data_job;
struct process;

// ---------------------------------------------------------------------------
// Measuring a process's heap
// ---------------------------------------------------------------------------

/// Heap settings. Hosts keep them on the state tree under `limits.*`, like
/// limits.max_alloc_bytes.
struct heap_options {
  /// Re-measure a process that has a memory budget at least every this many steps, besides the
  /// measurements its allocations call for (0 = only those). State-tree key:
  /// `limits.heap_check_steps`.
  std::size_t check_steps = 4096;
};

/// Resolve heap settings from a state tree, per key: `state_exec.schedulers.<id>.limits.<key>`,
/// then `state_exec.defaults.limits.<key>`, then `base`. A missing or malformed value is skipped.
heap_options heap_options_from_state(cvc::state &root, const std::string &scheduler_id = {},
                                     const heap_options &base = {});

/// A data job that measures `proc`'s heap share; its result is the share in bytes, as an int.
/// It holds what it measures, so the process (and others) may run between its slices.
std::unique_ptr<data_job> make_heap_share_job(const process &proc);

/// `proc`'s heap share in bytes, measured now in one go.
std::size_t measure_heap_share(const process &proc);

/// The bytes a re-measure waits for: natives' reported allocations since the last measurement
/// trigger one once they reach this (64 KiB, or half the last measurement if that is more).
std::size_t heap_remeasure_bytes(std::size_t last_measured);

/// The heap accounting a scheduler does after each step of `proc`: take a measurement that just
/// finished (proc.heap_bytes), add `allocated` (the step guard's eval_alloc_guard::allocated()),
/// and start the next measurement as the process's data work when one is due
/// (process::heap_measure_due), on top of any deep-data work in flight. The measurement counts
/// that work too, with what its jobs hold (data_job::held_values). `state_bytes` is the memory
/// tracker's count for the process. Nothing is measured for a process without a memory budget.
void heap_after_step(process &proc, std::size_t allocated, uint64_t state_bytes);

// ---------------------------------------------------------------------------
// Reference cycles
// ---------------------------------------------------------------------------

// Tracked objects live in a cycle registry: the one of the context the work that made them runs
// in (exec_context::registry). A scheduler's evaluator runs in a context whose registry is the
// scheduler's own, or the one a host gave it (set_cycle_registry), so whichever thread drives
// it, its objects go to its registry (docs/STATE_EXEC_THREADED.md 4.7). A bare evaluator's is its
// own. Nothing per thread: two schedulers or evaluators on one thread track into their own.

/// A registry of tracked objects, owned by a group (an exec_group, the app's scheduler, a pycvc
/// Exec), a scheduler or an evaluator, and set in the context its work runs in. Opaque.
struct cycle_registry;

/// Collects the registry, then frees it: what its objects still hold is garbage by then, since
/// its owner destroys it after its scheduler and environments. What a host still holds goes
/// untracked (a cycle among it then outlives the host's hold).
struct cycle_registry_deleter {
  void operator()(cycle_registry *r) const noexcept;
};
using cycle_registry_ptr = std::unique_ptr<cycle_registry, cycle_registry_deleter>;

/// A new, empty registry with an id of its own (cycle_registry_id).
cycle_registry_ptr make_cycle_registry();

/// `r`'s id: random (64 bits, never 0), so a later registry at the same address, or in another
/// app, draws its own.
std::uint64_t cycle_registry_id(const cycle_registry &r) noexcept;

/// The id of `ctx`'s registry, or 0 when it has none (null `ctx` too).
std::uint64_t cycle_registry_id(const exec_context *ctx) noexcept;

/// Track an environment that a closure, a generator or a class method captured: it may close a
/// cycle (the closure bound in it, or in something it holds). It is tracked in `ctx`'s registry
/// (null `ctx`, or none: not tracked).
void track_captured_env(exec_context *ctx, const environment_ptr &env);

/// Track a list or dict that was changed in place (append, set-nth, set-attr): only a change in
/// place can make a container hold itself. In `ctx`'s registry, as track_captured_env.
void track_mutated(exec_context *ctx, const list_ptr &list);
void track_mutated(exec_context *ctx, const dict_ptr &dict);

/// What a collection did.
struct cycle_stats {
  std::size_t candidates = 0; ///< tracked objects still alive when it started
  std::size_t examined = 0;   ///< objects reachable from them
  std::size_t freed = 0;      ///< objects found to be garbage and cleared
};

/// Find the reference cycles among the tracked objects of `r` that nothing outside them holds,
/// and clear them so they free. Call it between evaluator steps (the schedulers call it when one
/// is due): native code inside a step may hold raw pointers into the heap.
cycle_stats collect_cycles(cycle_registry &r);
/// The same for `ctx`'s registry; does nothing (and returns zeros) while an evaluator step runs
/// in `ctx`, or when it has no registry.
cycle_stats collect_cycles(exec_context &ctx);

/// Whether `r` has tracked enough since its last collection for one to be due: as many new
/// objects as survived the last one, at least an eighth of the objects it walked (so a walk costs
/// a bounded amount per newly tracked object), and at least 256.
bool cycle_collection_due(const cycle_registry &r);
/// When a collection of `r` falls due if nothing more is tracked (Stage 2, S2-Q4: a pump's next
/// deadline): time_point::min() when one is due by its growth already, a second after the last
/// collection when a process ended since and something was tracked (the exit rule), else nullopt.
std::optional<std::chrono::steady_clock::time_point>
cycle_collection_due_at(const cycle_registry &r);

/// Note that a process ended, in `r`: what it leaked is garbage now, so a collection is due as
/// soon as anything has been tracked since the last one (at most once a second). A scheduler names
/// its own registry, so a host's kill(pid) between pumps notes the group's.
void note_process_exit(cycle_registry &r);

/// Objects `r` tracks: those alive after its last collection plus those tracked since.
std::size_t tracked_objects(const cycle_registry &r);

/// Tests: whether a process exit is noted in `r` since its last collection.
bool exit_pending_for_test(const cycle_registry &r);
/// Objects newly tracked in `r` since its last collection (Stage 3: a move refused as `shared`
/// collects once, and walks again, only when this is not 0).
std::size_t tracked_since_collection(const cycle_registry &r);

// ---------------------------------------------------------------------------
// The isolation walk (Stage 3, S3-Q2; docs/STATE_EXEC_THREADED.md 4.3, 4.7, 4.15)
// ---------------------------------------------------------------------------

// Whether a set of processes, taken together, holds anything that something outside them holds
// too. A move between groups (async_scheduler's move control) asks it of one process in `counts`
// mode, and Stage M's family snapshot (MC.6) of a family in `reach` mode.
//
// The roots of a member: what process_edges walks (its state, inbox, exit code, signal handlers,
// saved stack and result, watch handlers), plus exit_exception, state.uncaught, state.converted,
// the forms of a script still being read, and the options' extra_roots. The walk follows the
// collector's edges (node_edges). It never enters a frozen env (env_edge), a built-in class dict
// (recognized by address) or an ordinary data_object (read-only by contract, its count racy across
// threads, so never compared).
//
// - counts: every non-frozen env, list, dict, closure and generator the members reach must have a
//   use_count() equal to its references from the members' roots, extra_roots and each other. More
//   owners: `shared` (held outside: by another process, the host, a pending message, a garbage
//   cycle not yet collected). Fewer: the graph changed under the walk; refused as `shared`, and a
//   CVC_EXEC_VERIFY build asserts.
// - reach: it marks what the members reach, then walks `outsiders` and `outsider_values`, and
//   reports the first node both reach (naming the outsider's pid). Holders that are not processes
//   (a host's env, an Ariadne ActionContext) don't refuse: the codec copies values.
//
// Refused outright, whatever the mode: a future whose call has an owner (refused_kind), a lock
// wait, an evaluator_method native, a lock form anything outside the members holds; data work, a
// non-empty release backlog, an on_complete, an inline call's future (its outcome is every
// holder's; opaque); in counts, with check_keep_alive, a keep_alive with more owners than the
// members holding it (opaque).
//
// Threads: it reads use counts without holding anything, so it is synchronous: on the thread that
// holds the members' group's token, between steps, with no member stepping (asserted). Under
// invariant G nothing else touches the counts. O(nodes + edges reachable), about 40-60 bytes a
// node, capped by max_nodes; the path is rebuilt by a second pass, only on a refusal.
//
// It cannot see a native's captures, nor what an opaque holder (an exception_ptr) holds: a false
// accept is possible only through those, which is why movability is a flag set at spawn
// (process::rebind) and checked before the walk. A leaked garbage cycle that points into the
// process refuses until it is collected (the safe side): a move collects once and walks again.

/// What check_isolated is asked (S3-Q2).
struct isolation_options {
  enum class mode : std::uint8_t {
    counts, ///< nothing outside the members holds what they reach: use_count == references
    reach   ///< no outsider process reaches what they reach (SH17: "held by a process outside it")
  };
  mode how = mode::counts;
  /// Refuse as too_large past this many nodes (0: no cap). Forced moves pass 1 << 16.
  std::size_t max_nodes = std::size_t{1} << 20;
  /// counts: a member's keep_alive must be held only by members.
  bool check_keep_alive = true;
  /// Values counted as the members' own roots: pending messages on the members' keys, host
  /// holders a restore rebuilds.
  std::span<const value_t> extra_roots;
  /// reach: the other processes to test against.
  std::span<const process *const> outsiders;
  /// reach: other holders (pending messages on other keys).
  std::span<const value_t> outsider_values;
};

/// What check_isolated found.
struct isolation_report {
  enum class verdict : std::uint8_t {
    isolated,     ///< nothing the members reach is held from outside them
    shared,       ///< a node held outside the members (counts), or reached by an outsider (reach)
    refused_kind, ///< a node that never changes group: a future with an owner, a lock wait, an
                  ///< evaluator_method native, a lock form held outside the members
    opaque,       ///< state the walk can't see into: data work, a release backlog, on_complete,
                  ///< an inline future, a keep_alive held outside the members (check_keep_alive)
    too_large     ///< more than max_nodes reachable
  };
  verdict what = verdict::isolated;
  /// "env", "list", "dict", "closure", "generator", "future", "lock wait", "data work", ...
  const char *kind = nullptr;
  int pid = -1;      ///< the member whose roots reach it
  int outsider = -1; ///< reach: the outsider process that reaches it, if one does
  /// Where the member holds it ("global_env.acc[3]"): rebuilt by a second pass, only on a refusal.
  std::string path;
  std::size_t nodes = 0; ///< nodes walked
  explicit operator bool() const noexcept { return what == verdict::isolated; }
  /// "move: pid 12 shares a list (global_env.acc[3])"; "" when isolated.
  std::string message() const;
};

class isolation_census;
class moved_tracking;

/// Whether `members` hold nothing anything outside them holds (counts) or reaches (reach), as
/// above. Members share one scheduler, whose token the caller holds, between steps. With `out`
/// given and an `isolated` verdict, `out` keeps the nodes walked (for take_tracking).
isolation_report check_isolated(std::span<const process *const> members,
                                const isolation_options &opts = {},
                                isolation_census *out = nullptr);

/// The nodes a check_isolated walked (opaque, movable): what take_tracking takes. It holds no
/// owner of them: use it before anything runs again on the members' group.
class isolation_census {
public:
  isolation_census();
  ~isolation_census();
  isolation_census(isolation_census &&) noexcept;
  isolation_census &operator=(isolation_census &&) noexcept;
  /// Nodes recorded (0 for an empty census).
  std::size_t size() const noexcept;
  struct impl;

private:
  std::unique_ptr<impl> impl_;
  friend isolation_report check_isolated(std::span<const process *const>, const isolation_options &,
                                         isolation_census *);
  friend moved_tracking take_tracking(cycle_registry &, const isolation_census &);
};

/// Registry entries taken out of one registry for another ({node kind, weak_ptr} each; opaque,
/// movable). An empty one (default) retracks nothing.
class moved_tracking {
public:
  moved_tracking();
  ~moved_tracking();
  moved_tracking(moved_tracking &&) noexcept;
  moved_tracking &operator=(moved_tracking &&) noexcept;
  /// Entries carried.
  std::size_t size() const noexcept;
  struct impl;

private:
  std::unique_ptr<impl> impl_;
  friend moved_tracking take_tracking(cycle_registry &, const isolation_census &);
  friend void retrack(cycle_registry &, moved_tracking &&);
};

/// On the source's thread (its token held), right after an isolated verdict: take the entries of
/// `from` whose objects the census walked, and clear the closure-body slots pointing at their
/// lists (closure_body.h's cache, not carried: a closure the source makes next must not share a
/// moved list), so the source's collect() never reaches the moved nodes.
moved_tracking take_tracking(cycle_registry &from, const isolation_census &census);
/// On the thread holding `to`'s group (the target's adopt; the source's, when a move is refused):
/// track what take_tracking took in `to`. Entries whose object has gone are dropped.
void retrack(cycle_registry &to, moved_tracking &&moved);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_HEAP_H
