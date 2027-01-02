/**
 * @file group_scheduler_ref.h
 * @brief A movable process's scheduler: forwards to the group that holds it (Stage 3, S3-Q5, B31).
 *
 * A movable child (a spawn-isolated child whose spawn context says spawn_setup::movable, placed in
 * a spawn set) has a group_scheduler_ref as its intrinsics_context's `sched`, owned by its context,
 * which its process keeps alive (execute_options::keep_alive). It holds the process's exec_group,
 * which execute_options::rebind sets in the adopt, on the adopting group's thread, ordered after
 * the source's last use by the token handoff (async_scheduler.h's rules). So the child's
 * intrinsics, which read ctx->sched per call, are served by the group that holds it now, and no
 * thread-local is used (types.h: state is never kept per thread).
 *
 * The rules (frozen by S3b.0):
 * - Every virtual of scheduler_base is forwarded to the bound group's scheduler: execution,
 *   control, messaging, watches, locks(), control_as, the priority virtuals (L4) and app_router().
 *   resolved() is the bound scheduler, so check_future_owner (intrinsics.cpp) compares a future's
 *   owner with it, and make_spawn_context copies it: a plain spawn from a movable parent gets the
 *   concrete scheduler, never this forwarder, which would dangle once the parent is reaped and
 *   point at the wrong thread after a move.
 * - Its own non-virtual members (serial(), verifies_pump_owner(), kernel_runs_here(),
 *   check_not_in_kernel(), kernel_thread_scope) are this object's, not the group's: a caller that
 *   needs the group's goes through resolved().
 * - Read only on the thread holding the bound group's token (a step of its process, or the host
 *   calling between pumps as it does for the group); bind() only from rebind (the adopting
 *   group's drain) and once at the child's creation, before it runs.
 * - Never null once bound; the group outlives every call (a group's teardown kills and reaps its
 *   processes before it goes, and a process's context goes with the process).
 */
#ifndef CVC_STATE_EXEC_GROUP_SCHEDULER_REF_H
#define CVC_STATE_EXEC_GROUP_SCHEDULER_REF_H

#include <cvc/state/state_exec/scheduler_base.h>
#include <functional>

namespace cvc::state_exec {

class exec_group;
struct spawn_setup; // intrinsics.h

class group_scheduler_ref final : public scheduler_base {
public:
  group_scheduler_ref() = default;
  explicit group_scheduler_ref(exec_group &group) noexcept : group_(&group) {}
  group_scheduler_ref(const group_scheduler_ref &) = delete;
  group_scheduler_ref &operator=(const group_scheduler_ref &) = delete;

  /// Follow `group` from now on (the rules above: the creation, or rebind in an adopt).
  void bind(exec_group &group) noexcept { group_ = &group; }
  /// The group it forwards to (null until bound).
  exec_group *group() const noexcept { return group_; }

  scheduler_base &resolved() noexcept override;

  int execute(const std::string &script, const execute_options &opts) override;
  int execute(const value_t &expr, const execute_options &opts) override;
  bool pause(int pid) override;
  bool resume(int pid) override;
  bool kill(int pid) override;
  int fork(int pid) override;
  bool sleep(int pid, double seconds) override;
  bool yield_frame(int pid) override;
  bool receive_message(int pid, const std::string &path) override;
  int deliver_to_receivers(const std::string &path, const value_t &msg) override;
  std::optional<value_t> pop_pending_message(const std::string &path) override;
  std::size_t pending_message_count(const std::string &path) const override;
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
  std::vector<process_info> list_processes() const override;
  std::optional<process_info> get_process_info(int pid) const override;
  scheduler_stats get_stats() const override;
  int current_pid() const override;
  const process_ptr &current_process() const override;
  void set_watch_root(cvc::state *root) override;
  void set_watch_root(cvc::state *root, boost::shared_ptr<cvc::state> pin) override;
  cvc::state *watch_root() const override;
  void register_watch_handler(int pid, int watch_id, value_t handler,
                              const std::string &path) override;
  void register_watch_handler(int pid, int watch_id, value_t handler, const std::string &path,
                              boost::shared_ptr<cvc::state> root) override;
  void unregister_watch_handler(int pid, int watch_id) override;
  bool receive_message_until(int pid, const std::string &path, double seconds) override;
  double async_steps_per_cpu_ms(const process &proc) override;
  detail::lock_home *locks() override;
  bool check_tables() const override;
  bool set_priority(int pid, int priority) override;
  std::optional<priority_info> get_priority(int pid) const override;
  priority_change set_priority_checked(int caller_pid, int pid, int priority) override;
  std::optional<priority_info> get_priority_as(int caller_pid, int pid) const override;
  bool set_priority_floor(int pid, int floor) override;
  scheduling_policy policy() const override;
  void note_priority_clamped() override;
  bool control_as(const std::string &caller_owner, int pid, control_cmd::kind what) override;
  exec_router *app_router() const noexcept override;

private:
  exec_group *group_ = nullptr;
};

/// Make a spawn context's result movable in `group` (S3-Q5): `setup.movable` must be set, and
/// `setup.context` must hold the child's intrinsics_context, as make_spawn_context's does (a host
/// that sets movable in a spawn context of its own promises the same). Wraps `setup.context` in a
/// holder that owns it and a group_scheduler_ref bound to `group`, points the context's sched at
/// the forwarder and its host and tracker at the group's, and returns the rebind for
/// execute_options::rebind: it binds the forwarder to the adopting group and repoints host and
/// tracker. The rebind captures no owning reference (the walk counts the holder's owners: only the
/// process may hold it) and never throws (a throwing rebind fails a pool-pumped target).
std::function<void(exec_group &)> make_movable(spawn_setup &setup, exec_group &group);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_GROUP_SCHEDULER_REF_H
