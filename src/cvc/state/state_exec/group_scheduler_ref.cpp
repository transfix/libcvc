// group_scheduler_ref: a movable process's scheduler, forwarding to the group holding it (Stage 3,
// S3-Q5; group_scheduler_ref.h has the rules). S3b.0 writes the forwarding; S3b.3 (I) owns this
// file and builds make_movable.
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/group_scheduler_ref.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <stdexcept>

namespace cvc::state_exec {

namespace {
scheduler_base &bound(exec_group *g) { return g->sched(); }
const scheduler_base &bound_const(exec_group *g) { return g->sched(); }
} // namespace

scheduler_base &group_scheduler_ref::resolved() noexcept { return bound(group_); }

int group_scheduler_ref::execute(const std::string &script, const execute_options &opts) {
  return bound(group_).execute(script, opts);
}
int group_scheduler_ref::execute(const value_t &expr, const execute_options &opts) {
  return bound(group_).execute(expr, opts);
}
bool group_scheduler_ref::pause(int pid) { return bound(group_).pause(pid); }
bool group_scheduler_ref::resume(int pid) { return bound(group_).resume(pid); }
bool group_scheduler_ref::kill(int pid) { return bound(group_).kill(pid); }
int group_scheduler_ref::fork(int pid) { return bound(group_).fork(pid); }
bool group_scheduler_ref::sleep(int pid, double seconds) {
  return bound(group_).sleep(pid, seconds);
}
bool group_scheduler_ref::yield_frame(int pid) { return bound(group_).yield_frame(pid); }
bool group_scheduler_ref::receive_message(int pid, const std::string &path) {
  return bound(group_).receive_message(pid, path);
}
int group_scheduler_ref::deliver_to_receivers(const std::string &path, const value_t &msg) {
  return bound(group_).deliver_to_receivers(path, msg);
}
std::optional<value_t> group_scheduler_ref::pop_pending_message(const std::string &path) {
  return bound(group_).pop_pending_message(path);
}
std::size_t group_scheduler_ref::pending_message_count(const std::string &path) const {
  return bound_const(group_).pending_message_count(path);
}
std::vector<process_info> group_scheduler_ref::list_processes() const {
  return bound_const(group_).list_processes();
}
std::optional<process_info> group_scheduler_ref::get_process_info(int pid) const {
  return bound_const(group_).get_process_info(pid);
}
scheduler_stats group_scheduler_ref::get_stats() const { return bound_const(group_).get_stats(); }
int group_scheduler_ref::current_pid() const { return bound_const(group_).current_pid(); }
const process_ptr &group_scheduler_ref::current_process() const {
  return bound_const(group_).current_process();
}
void group_scheduler_ref::set_watch_root(cvc::state *root) { bound(group_).set_watch_root(root); }
void group_scheduler_ref::set_watch_root(cvc::state *root, boost::shared_ptr<cvc::state> pin) {
  bound(group_).set_watch_root(root, std::move(pin));
}
cvc::state *group_scheduler_ref::watch_root() const { return bound_const(group_).watch_root(); }
void group_scheduler_ref::register_watch_handler(int pid, int watch_id, value_t handler,
                                                 const std::string &path) {
  bound(group_).register_watch_handler(pid, watch_id, std::move(handler), path);
}
void group_scheduler_ref::register_watch_handler(int pid, int watch_id, value_t handler,
                                                 const std::string &path,
                                                 boost::shared_ptr<cvc::state> root) {
  bound(group_).register_watch_handler(pid, watch_id, std::move(handler), path, std::move(root));
}
void group_scheduler_ref::unregister_watch_handler(int pid, int watch_id) {
  bound(group_).unregister_watch_handler(pid, watch_id);
}
bool group_scheduler_ref::receive_message_until(int pid, const std::string &path, double seconds) {
  return bound(group_).receive_message_until(pid, path, seconds);
}
double group_scheduler_ref::async_steps_per_cpu_ms(const process &proc) {
  return bound(group_).async_steps_per_cpu_ms(proc);
}
detail::lock_home *group_scheduler_ref::locks() { return bound(group_).locks(); }
bool group_scheduler_ref::check_tables() const { return bound_const(group_).check_tables(); }
bool group_scheduler_ref::set_priority(int pid, int priority) {
  return bound(group_).set_priority(pid, priority);
}
std::optional<priority_info> group_scheduler_ref::get_priority(int pid) const {
  return bound_const(group_).get_priority(pid);
}
priority_change group_scheduler_ref::set_priority_checked(int caller_pid, int pid, int priority) {
  return bound(group_).set_priority_checked(caller_pid, pid, priority);
}
std::optional<priority_info> group_scheduler_ref::get_priority_as(int caller_pid, int pid) const {
  return bound_const(group_).get_priority_as(caller_pid, pid);
}
bool group_scheduler_ref::set_priority_floor(int pid, int floor) {
  return bound(group_).set_priority_floor(pid, floor);
}
scheduling_policy group_scheduler_ref::policy() const { return bound_const(group_).policy(); }
void group_scheduler_ref::note_priority_clamped() { bound(group_).note_priority_clamped(); }
bool group_scheduler_ref::control_as(const std::string &caller_owner, int pid,
                                     control_cmd::kind what) {
  return bound(group_).control_as(caller_owner, pid, what);
}
exec_router *group_scheduler_ref::app_router() const noexcept {
  return group_ ? bound_const(group_).app_router() : nullptr;
}

std::function<void(exec_group &)> make_movable(spawn_setup &, exec_group &) {
  throw std::logic_error("make_movable: not built yet (S3b.3)");
}

} // namespace cvc::state_exec
