/**
 * @file async_host.h
 * @brief Registering long-running native calls (docs/STATE_EXEC_EXCEPTIONS.md section 3).
 *
 * An async_host is what a host provides for async functions: the executors kernels run on
 * (the app's background task pool, named lanes, or inline), the scheduler whose processes park
 * while they run, and the calls in flight, so that teardown cancels them and waits for their
 * kernels. app::exec_async_host() is the one for the app's exec scheduler (Ariadne); pycvc's
 * Exec builds one for its private scheduler.
 *
 *   se::register_async_fn(env, app.exec_async_host(), "volume-blur",
 *     [](std::span<const se::value_t> args) -> se::async_kernel {
 *       auto in = marshal_in(args); // the arguments are private copies already
 *       return [in](se::async_call &call) {
 *         return marshal_out(run_blur(in, [&] { return call.cancelled(); }));
 *       };
 *     });
 *
 * (volume-blur v 3) then parks the calling process and resumes it with the kernel's value, or
 * raises the kernel's exception at the call; (volume-blur-async v 3) returns a future for
 * (await f [seconds]) or (await-all (list f ...)).
 *
 * Work that runs by itself (a browser's fetch, which its event loop completes) returns an
 * async_work instead, whose start begins it and whose completion settles the call
 * (docs/STATE_EXEC_EXCEPTIONS.md 3.12) and finishes it through the host's finisher
 * (make_finisher), which stays safe to use after the host is gone.
 */
#ifndef CVC_STATE_EXEC_ASYNC_HOST_H
#define CVC_STATE_EXEC_ASYNC_HOST_H

#include <cstddef>
#include <cvc/state/state_exec/async_call.h>
#include <cvc/state/state_exec/types.h>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>

namespace cvc {
class app;
class thread_pool;
class async_lane;
} // namespace cvc

namespace cvc::state_exec {

class async_scheduler;
class scheduler_base;
struct intrinsics_context; // intrinsics.h (Stage 3's per-call register_async_fn)

/// The executors, scheduler and in-flight calls of a host's async functions.
class async_host {
  // What the host's calls, kernels and finishers share with it, and outlive it holding (private).
  struct shared_state;

public:
  /// A host whose kernels run inline, in the step that calls them, charged to the process
  /// `sched` is stepping, if any (with none, a bare evaluator's: its steps only). A kernel's
  /// fan-outs on `fanout_pool` (if any) are charged to its call too; a host with an app charges
  /// those on the app's compute pool.
  explicit async_host(scheduler_base *sched = nullptr, cvc::thread_pool *fanout_pool = nullptr);
  /// A host for `sched`, whose calls park their process while the kernel runs on `app`'s
  /// background task pool or on a lane (add_lane). Without an app (null), background kernels
  /// run inline.
  async_host(async_scheduler &sched, cvc::app *app);
  /// shutdown(). Destroy the host before the scheduler it posts to.
  ~async_host();

  async_host(const async_host &) = delete;
  async_host &operator=(const async_host &) = delete;

  /// Make `lane` the executor of functions registered with executor::on_lane(name). It must
  /// outlive the host's calls.
  void add_lane(const std::string &name, cvc::async_lane &lane);

  /// Cancel every call in flight and wait until its kernel has ended (a queued one ends at
  /// once). Calls made afterwards raise RuntimeError. Idempotent. The calls' on_cancel hooks run
  /// outside the host's lock, so a hook may wait for a thread that finishes the call through a
  /// finisher (which then posts nothing).
  void shutdown();
  /// Wait, without cancelling anything, until no kernel is queued or running.
  void wait_idle();
  /// Kernels queued or running.
  std::size_t in_flight() const;

  /// The scheduler whose processes the calls are charged to (null: none).
  scheduler_base *scheduler() const { return sched_; }
  /// The scheduler calls park on (null: kernels run inline).
  async_scheduler *parking_scheduler() const { return async_sched_; }

  /// Call `kernel` as `name`, from the native function the evaluator is applying. Transparent
  /// (`future` false): park the calling process until the kernel is done and resume it with
  /// the value, or raise the kernel's exception at the call. Future: return a future at once.
  /// Where the process can't park, or the executor is inline, the kernel runs here, now.
  /// Raises RuntimeError where parking is forbidden (park_forbidden_scope).
  /// `ctx` is the context of the native call making it (call_args::context()): where it can park,
  /// and the allocation limit the kernel runs under, are its.
  value_t call(exec_context *ctx, const std::string &name, async_kernel kernel,
               const async_options &opts, bool future);
  /// Call `work` as `name` (docs/STATE_EXEC_EXCEPTIONS.md 3.12): where a threaded call could park
  /// (or return a future), start it, with the call parked on it (or its future returned), and
  /// charged and timed out as `opts` say; the work posts its outcome itself (finish). Elsewhere
  /// run work.kernel as call(name, kernel, ...) does, or raise RuntimeError when it has none.
  value_t call(exec_context *ctx, const std::string &name, async_work work,
               const async_options &opts, bool future);

  /// A call whose outcome another part of the host supplies, by settle() and finish()
  /// (pycvc's coroutines, run by the Exec's own event loop): park the calling process on it
  /// (or, `future`, return a future). Its run time isn't charged (it runs on no executor
  /// thread of the host's). Throws RuntimeError where the process can't park.
  /// `ctx` is the context of the native call making it (call_args::context()).
  std::shared_ptr<async_call> begin_external(exec_context *ctx, const std::string &name,
                                             bool future, value_t &result);
  /// Post the outcome of an external call that has been settled; thread-safe. Through the host the
  /// call was made on: another host would forget the call by a slot of this host's list.
  void finish(const std::shared_ptr<async_call> &call);

  /// What finishes this host's calls from work that answers on a thread of its own and may do so
  /// after the host is gone (an async_work's start: a transport's callback). Take it while the
  /// host is up (make_finisher) and keep it with the work instead of the host. Its finish() posts
  /// a settled call's outcome as finish() does, but under the host's lock and only while the host
  /// has not begun to shut down: the host's shutdown waits for a post under way, and a call
  /// answered from then on touches neither the host nor the scheduler it posts to (shutdown
  /// cancelled the call; its outcome is dropped). Copyable; thread-safe, from any thread, a thread
  /// a call's on_cancel hook waits for or the hook itself included (no hook runs under the host's
  /// lock). A work still checks cancel_requested() before it settles, so a cancelled call keeps
  /// the outcome its cancel gave it.
  class finisher {
  public:
    finisher() = default;
    /// Post `call`'s outcome, settled already; false (nothing posted) once the host stopped.
    bool finish(const std::shared_ptr<async_call> &call) const;

  private:
    friend class async_host;
    explicit finisher(std::shared_ptr<shared_state> state) : state_(std::move(state)) {}
    std::shared_ptr<shared_state> state_;
  };
  finisher make_finisher() const { return finisher(state_); }

private:
  // A finisher's finish(): the post, under the state's lock, unless the host stopped.
  static bool finish_unless_stopped(shared_state &state, const std::shared_ptr<async_call> &call);
  // What an executor runs for a threaded call (run_kernel), and what ends the call if the
  // executor destroys it unrun instead.
  struct kernel_task;

  value_t run_inline(exec_context *ctx, const std::shared_ptr<async_call> &call,
                     const async_kernel &kernel, process *proc, bool future);
  // On the executor thread: run the kernel, destroy it, settle the call, post its completion. Its
  // fan-outs on `pool` (if any) run their chunks under the call's context.
  static void run_kernel(cvc::thread_pool *pool, const std::shared_ptr<async_call> &call,
                         async_kernel &kernel, shared_state &state) noexcept;
  // The pool whose fan-outs a kernel's chunks are charged on: the one given, else the app's
  // compute pool, else none.
  cvc::thread_pool *fanout_pool() const;
  void submit(const std::shared_ptr<async_call> &call, async_kernel kernel,
              const async_options &opts);
  bool runs_threaded(const async_options &opts) const;
  void check_open(const std::string &name) const;

  std::shared_ptr<shared_state> state_;
  scheduler_base *sched_ = nullptr;
  async_scheduler *async_sched_ = nullptr;
  cvc::app *app_ = nullptr;
  cvc::thread_pool *fanout_pool_ = nullptr;
  std::unordered_map<std::string, cvc::async_lane *> lanes_;
};

/// Register `name` in `env` as an async function (docs/STATE_EXEC_EXCEPTIONS.md 3.2):
/// (name args...) copies its arguments' DSL lists and dicts (as deep-data work, counted against
/// the process's budget), runs `marshal` on them on the scheduler thread, and calls the kernel
/// it returns through `host` (async_host::call). With opts.future_variant, `<name>-async` too,
/// which returns a future. A kernel that throws raises at the call site: the exception mapped
/// by its C++ type, with origin "async" and `function` set; a timeout raises TimeoutError.
/// `host` must outlive every call of the functions.
void register_async_fn(environment_ptr env, async_host &host, const std::string &name,
                       async_marshal marshal, async_options opts = {});

/// The same for a function whose work may run by itself (async_work, docs/STATE_EXEC_EXCEPTIONS.md
/// 3.12): its marshal step returns the work's start and its blocking kernel, and the call is made
/// with async_host::call(name, work, ...).
void register_async_fn(environment_ptr env, async_host &host, const std::string &name,
                       async_work_marshal marshal, async_options opts = {});

/// Stage 3 (S3-Q5): the same, with the host read from `ctx` (its `host`) at each call rather than
/// bound now, so a movable child's async functions are served by the group holding it after a move
/// (execute_options::rebind repoints ctx->host). `ctx` must outlive every call of the functions (a
/// child's context, which its process keeps alive); a call while ctx->host is null raises
/// RuntimeError. Its async_options are kept as given.
void register_async_fn(environment_ptr env, intrinsics_context *ctx, std::string name,
                       async_marshal marshal, async_options opts = {});
void register_async_fn(environment_ptr env, intrinsics_context *ctx, std::string name,
                       async_work_marshal marshal, async_options opts = {});

/// A future of `call`: {"__future__": its channel, "__async_call__": a handle to it}, which
/// (await f) reads directly.
value_t make_async_future(const std::shared_ptr<async_call> &call);

/// The async call a future holds, or null (not an async call's future, or one decoded from a
/// snapshot: its call can't resume).
std::shared_ptr<detail::awaitable> async_call_of_future(const value_t &future);

/// Whether `v` is a future that held an async call (its "__async_call__" key), live or not.
bool is_async_future(const value_t &v);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_ASYNC_HOST_H
