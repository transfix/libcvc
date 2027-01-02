/**
 * @file spawn_targets.h
 * @brief What spawn-isolated places an owner's children through (Stage 3, S3-Q3, S3-Q4).
 *
 * A host that opts in makes a spawn set for its owner (core's spawn_set, S3b), which registers
 * under that owner in the app's router (exec_router::register_spawn_targets). spawn-isolated finds
 * its caller's owner's set there (exec_router::spawn_targets_of, through
 * scheduler_base::app_router()) and places the child through it. state_exec only stores and hands
 * out this interface, so exec_router.h names no core class. S3a (the move core) declared it; S3b.0
 * completes the entry points the intrinsic calls, in this header.
 *
 * The split (S3b.0): the intrinsic does what a plain spawn does (the child's name, priority,
 * owner, uid, parent and floor, from the caller), the isolating copy of `args` (the caller's data
 * work), the fallback when there is no set (the caller's own scheduler) and `inspect`. The set
 * does the placement (S3-Q4 steps 1-5): the group with the fewest live processes, the owner's
 * gate, the child's context on a view of the parent's, the pid drawn from the app's source, the
 * directory written, the spawn entry posted, the next group when one refuses.
 */
#ifndef CVC_STATE_EXEC_DETAIL_SPAWN_TARGETS_H
#define CVC_STATE_EXEC_DETAIL_SPAWN_TARGETS_H

#include <cvc/state/state_exec/scheduler_base.h> // execute_options, published_process
#include <cvc/state/state_exec/types.h>          // value_t
#include <optional>
#include <string>

namespace cvc::state_exec {

struct intrinsics_context;

namespace detail {

/// One spawn-isolated child, as the intrinsic (or the set's own host call) hands it to a set.
struct spawn_request {
  std::string script;
  /// The child's options as a plain spawn gives them: name, priority (clamped), uid, owner (the
  /// set's), owner_root, parent_pid, priority floor. The set fills the rest: env and keep_alive
  /// (the child's context), root_path (the parent's), account (none: each isolated child has its
  /// own, S3-Q4), rebind (a movable child, S3-Q5) and on_end (the set's ended ring). A
  /// max_steps/max_time the caller gives is kept.
  execute_options opts;
  /// The copied args (copy_mode::isolate, done before the request is made, so a closure at any
  /// depth refused it before anything was drawn), bound as `args` in the child's env; nullopt: no
  /// args were given, and `args` is not bound.
  std::optional<value_t> args;
  /// The parent's context, for the view the child's context is made on (S3-Q4): read during
  /// place() only, on the parent's thread. Null for a host's call (spawn_set::spawn): the view is
  /// a fresh context over the app's root.
  const intrinsics_context *parent = nullptr;
  /// A function's child (docs/ARIADNE_SPEC.md "Processes"): its call as the spawn verb copied it
  /// (function_spawn.h's encode_function_call), decoded by the group that runs it, whose registry
  /// tracks its closures, for the env the set gives it; `script` and `args` are then unused. Empty:
  /// `script` is the program.
  std::string call;
};

/// A host's spawn set for one owner, as state_exec sees it. Any thread holding a reference from
/// spawn_targets_of may call it; the set's teardown waits for those calls (S3-Q3).
struct spawn_targets {
  virtual ~spawn_targets() = default;
  /// The owner it is registered under (never "").
  virtual const std::string &owner() const noexcept = 0;
  /// Place `req`'s child in one of the set's groups and return its pid (S3-Q4): the group with the
  /// fewest live processes (async_scheduler::live_processes, ties by creation order), the owner's
  /// gate entered, the pid drawn from the app's source, the directory written, the spawn entry
  /// posted; the target creates the child at its next drain with that pid. A target that refuses
  /// the post (closing) is skipped for the next. Any thread, from a parent's step in any group;
  /// it never blocks on another group. Throws dsl_error RuntimeError when the set is closed (its
  /// teardown began), the owner's gate is closing (pool.kill_owner) or no group took the child;
  /// nothing is then left written or posted (a pid drawn for a child no group took is skipped).
  virtual int place(spawn_request &&req) = 0;
  /// `inspect` of a child that has ended: its row (status, name, owner, parent, steps), from the
  /// set's ring of its last 1024 ended children; nullopt for a pid it does not hold. Any thread.
  virtual std::optional<published_process> ended(int pid) const = 0;
};

} // namespace detail
} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_DETAIL_SPAWN_TARGETS_H
