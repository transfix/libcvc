// group_scheduler_ref: a movable process's scheduler, forwarding to the group holding it (Stage 3,
// S3-Q5; group_scheduler_ref.h has the rules), and make_movable, which makes a spawn context's
// child movable in a spawn set's group (S3b.3).
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/group_scheduler_ref.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <memory>
#include <stdexcept>

namespace cvc::state_exec {

namespace {
scheduler_base &bound(exec_group *g) { return g->sched(); }
const scheduler_base &bound_const(exec_group *g) { return g->sched(); }
} // namespace

// Unbound (never so once make_movable made it): itself, so an identity check sees no group's.
scheduler_base &group_scheduler_ref::resolved() noexcept {
  return group_ ? bound(group_) : static_cast<scheduler_base &>(*this);
}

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
bool group_scheduler_ref::declare_channel(const std::string &key,
                                          const channel_flow_policy &policy) {
  return bound(group_).declare_channel(key, policy);
}
send_gate group_scheduler_ref::check_send(const std::string &key, std::size_t bytes) {
  return bound(group_).check_send(key, bytes);
}
bool group_scheduler_ref::park_sender(int pid, const std::string &key, value_t msg, value_t reply,
                                      std::optional<double> seconds, send_admit_fn admit) {
  return bound(group_).park_sender(pid, key, std::move(msg), std::move(reply), seconds,
                                   std::move(admit));
}
int group_scheduler_ref::close_channel(const std::string &key, const std::string &code,
                                       const std::string &reason) {
  return bound(group_).close_channel(key, code, reason);
}
std::size_t group_scheduler_ref::release_channels(const std::string &prefix) {
  return bound(group_).release_channels(prefix);
}
bool group_scheduler_ref::release_channel(const std::string &key) {
  return bound(group_).release_channel(key);
}
int group_scheduler_ref::deliver_past_capacity(const std::string &key, const value_t &msg) {
  return bound(group_).deliver_past_capacity(key, msg);
}
host_send_result group_scheduler_ref::host_send(const std::string &key, value_t msg,
                                                host_sent_fn done) {
  return bound(group_).host_send(key, std::move(msg), std::move(done));
}
host_send_result group_scheduler_ref::host_send_copy(const std::string &key, value_t msg,
                                                     host_sent_fn done) {
  return bound(group_).host_send_copy(key, std::move(msg), std::move(done));
}
bool group_scheduler_ref::cancel_host_send(const std::string &key, std::uint64_t ticket) {
  return bound(group_).cancel_host_send(key, ticket);
}
bool group_scheduler_ref::admit_host_send(const std::string &key, std::uint64_t ticket) {
  return bound(group_).admit_host_send(key, ticket);
}
host_receive_result group_scheduler_ref::host_receive(const std::string &key, host_take_fn take) {
  return bound(group_).host_receive(key, std::move(take));
}
bool group_scheduler_ref::cancel_host_receive(const std::string &key, std::uint64_t ticket) {
  return bound(group_).cancel_host_receive(key, ticket);
}
bool group_scheduler_ref::post_call(std::function<void(scheduler_base &)> fn) {
  return bound(group_).post_call(std::move(fn));
}
const channel_end *group_scheduler_ref::channel_closed(const std::string &key) const {
  return bound_const(group_).channel_closed(key);
}
bool group_scheduler_ref::channel_declared(const std::string &key) const {
  return bound_const(group_).channel_declared(key);
}
channel_stats group_scheduler_ref::get_channel_stats(const std::string &key) const {
  return bound_const(group_).get_channel_stats(key);
}
bool group_scheduler_ref::reserve_channels(const std::string &prefix) {
  return bound(group_).reserve_channels(prefix);
}
bool group_scheduler_ref::channel_reserved(const std::string &key) const {
  return bound_const(group_).channel_reserved(key);
}
bool group_scheduler_ref::channel_host_sends(const std::string &key) const {
  return bound_const(group_).channel_host_sends(key);
}
bool group_scheduler_ref::hold_handle(host_handle h) {
  return bound(group_).hold_handle(std::move(h));
}
bool group_scheduler_ref::drop_handle(const std::string &name) {
  return bound(group_).drop_handle(name);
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

namespace {

// What a movable child's process keeps alive (execute_options::keep_alive): its spawn context's
// context, which holds its intrinsics_context, and the forwarder that context's sched points at.
// Only the process owns it (the walk's check_keep_alive); the rebind holds raw pointers into it.
struct movable_context {
  group_scheduler_ref sched;     // declared first, so it goes after the context that points at it
  std::shared_ptr<void> context; // the spawn_setup's: an intrinsics_context (spawn_setup::movable)
};

memory_tracker *tracker_of(exec_group &g) {
  // Intrinsics only read it (memory-usage), on the group's thread.
  return const_cast<memory_tracker *>(&g.sched().mem_tracker());
}

// The group's async host: made at its first use (exec_group::host, under its once flag),
// which can only fail for want of memory; then none, and the per-call async functions raise
// RuntimeError (register_async_fn's per-call form) rather than the rebind throwing.
async_host *host_of(exec_group &g) noexcept {
  try {
    return &g.host();
  } catch (...) {
    return nullptr;
  }
}

} // namespace

std::function<void(exec_group &)> make_movable(spawn_setup &setup, exec_group &group) {
  if (!setup.movable || !setup.context)
    throw std::logic_error("make_movable: the spawn context's result is not movable");
  // What can throw comes first, so a throw leaves `setup` as it was.
  async_host &host = group.host();
  auto holder = std::make_shared<movable_context>();
  holder->context = std::move(setup.context);
  auto *const ctx = static_cast<intrinsics_context *>(holder->context.get());
  group_scheduler_ref *const fwd = &holder->sched;
  fwd->bind(group);
  ctx->sched = fwd;
  ctx->host = &host;
  ctx->tracker = tracker_of(group);
  setup.context = std::move(holder);
  // Called by the adopt, on the adopting group's thread under its token (async_scheduler.h's
  // rules), after the source's last use of the child: it follows the group from then on.
  return [fwd, ctx](exec_group &to) noexcept {
    fwd->bind(to);
    ctx->host = host_of(to);
    ctx->tracker = tracker_of(to);
  };
}

} // namespace cvc::state_exec
