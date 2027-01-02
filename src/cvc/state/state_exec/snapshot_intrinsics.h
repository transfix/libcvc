// snapshot_intrinsics.h — (snapshot pid [end]) and (restore snap [name]): a program moves a process
// itself (private to the intrinsics; docs/STATE_EXEC_DEVELOPER_GUIDE.md section 9).
#ifndef CVC_STATE_EXEC_SNAPSHOT_INTRINSICS_H
#define CVC_STATE_EXEC_SNAPSHOT_INTRINSICS_H

#include <cvc/state/state.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/scheduler_base.h>
#include <span>
#include <string>

namespace cvc {
class app;
} // namespace cvc

namespace cvc::state_exec::detail {

/// A node of its own at the app's root, for the codec to write a snapshot (or a function spawn's
/// copy, function_spawn.cpp) in or read one from, taken out of the tree when it goes. Its name is
/// random: two groups' calls at once each have their own. Any thread.
class scratch_node {
public:
  explicit scratch_node(cvc::app &app);
  ~scratch_node();
  scratch_node(const scratch_node &) = delete;
  scratch_node &operator=(const scratch_node &) = delete;
  cvc::state &operator*() const { return *node_; }

private:
  cvc::state &top_;
  std::string name_;
  cvc::state::state_ptr node_;
};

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
