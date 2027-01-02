/**
 * @file host_handles.h
 * @brief A host's live resources that a process started (IO-9b, docs/roadmap/ARIADNE_STDIO.md
 *        5.10).
 *
 * A process may have started something its host runs for it: an OS program (proc-spawn's `proc:3`),
 * whose streams are channels homed on the scheduler. Such a resource can't travel. So its host
 * holds a handle on the scheduler the channels are homed on, from the moment it is live until it
 * is over and its channels are closed and released (scheduler_base::hold_handle, drop_handle).
 * While it is held:
 *
 * - (ps) and (inspect pid) list its name in the `os` field of the process that started it;
 * - a move of that process to another group, and a snapshot of it, are refused
 *   (move_refusal::os_process);
 * - so are a snapshot of a family that one of its channels belongs to, and the coordinator's
 *   migrate of a process whose chroot holds one, whether or not the process that started it is
 *   still there: a program often outlives the handler that started it, and it is its channels
 *   that a move would leave behind.
 *
 * A handle is the scheduler's record alone: fork does not copy it, a snapshot does not carry it,
 * and dropping it stops nothing. The scheduler knows no more of the resource than its name.
 */
#ifndef CVC_STATE_EXEC_HOST_HANDLES_H
#define CVC_STATE_EXEC_HOST_HANDLES_H

#include <string>
#include <string_view>
#include <vector>

namespace cvc::state_exec {

struct host_handle {
  std::string name;              ///< as its program names it ("proc:3"): one of a scheduler's
  int pid = -1;                  ///< the process that started it
  std::vector<std::string> keys; ///< the scheduler keys of its channels
};

namespace detail {

/// A scheduler's handles, in the order they were held: a few at most, so a list. Scheduler-thread
/// only, like its scheduler.
class handle_table {
public:
  bool empty() const noexcept { return handles_.empty(); }
  /// False, and nothing is added, for no name or one held already.
  bool hold(host_handle h);
  /// False when no handle has that name.
  bool drop(std::string_view name);
  /// The names of those `pid` started.
  std::vector<std::string> of(int pid) const;
  /// The first one `pid` started, or null.
  const host_handle *started_by(int pid) const noexcept;
  /// The first one with a channel key equal to `root` or under it (`root` + '.' + more), any one
  /// with a key when `root` is empty, or null.
  const host_handle *under(std::string_view root) const noexcept;

private:
  std::vector<host_handle> handles_;
};

} // namespace detail
} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_HOST_HANDLES_H
