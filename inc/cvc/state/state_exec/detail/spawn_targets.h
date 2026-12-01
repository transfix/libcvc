/**
 * @file spawn_targets.h
 * @brief What spawn-isolated places an owner's children through (Stage 3, S3-Q3, S3-Q4).
 *
 * A host that opts in makes a spawn set for its owner (core's spawn_set, S3b), which registers
 * under that owner in the app's router (exec_router::register_spawn_targets). spawn-isolated finds
 * its caller's owner's set there (exec_router::spawn_targets_of, through
 * scheduler_base::app_router()) and places the child through it. state_exec only stores and hands
 * out this interface, so exec_router.h names no core class. S3a (the move core) declares it; S3b.0
 * completes the entry points the intrinsic calls, in this header.
 */
#ifndef CVC_STATE_EXEC_DETAIL_SPAWN_TARGETS_H
#define CVC_STATE_EXEC_DETAIL_SPAWN_TARGETS_H

#include <string>

namespace cvc::state_exec::detail {

/// A host's spawn set for one owner, as state_exec sees it. Any thread holding a reference from
/// spawn_targets_of may call it; the set's teardown waits for those calls (S3-Q3).
struct spawn_targets {
  virtual ~spawn_targets() = default;
  /// The owner it is registered under (never "").
  virtual const std::string &owner() const noexcept = 0;
};

} // namespace cvc::state_exec::detail

#endif // CVC_STATE_EXEC_DETAIL_SPAWN_TARGETS_H
