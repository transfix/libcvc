// snapshot_intrinsics.h — (snapshot pid [end]) and (restore snap [name]): a program moves a process
// itself (private to the intrinsics; docs/STATE_EXEC_DEVELOPER_GUIDE.md section 9).
#ifndef CVC_STATE_EXEC_SNAPSHOT_INTRINSICS_H
#define CVC_STATE_EXEC_SNAPSHOT_INTRINSICS_H

#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/scheduler_base.h>
#include <span>

namespace cvc::state_exec::detail {

/// Bind snapshot and restore in `env`, for `ctx` (register_intrinsics).
void register_snapshot_intrinsics(environment_ptr env, intrinsics_context *ctx);

/// What spawn gives a child of the running process (intrinsics.cpp's child_options): its name
/// (args[1]) and its priority (args[2]) clamped as a spawn's is, and from the parent its uid,
/// owner, owner root, pid as the parent, floor and frame account. `clamped` says whether the
/// priority was clamped. The restore verb gives a restored process these.
execute_options restore_options(intrinsics_context *ctx, std::span<const value_t> args,
                                bool &clamped);

} // namespace cvc::state_exec::detail

#endif // CVC_STATE_EXEC_SNAPSHOT_INTRINSICS_H
