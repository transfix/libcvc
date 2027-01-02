// Long-running native calls (docs/STATE_EXEC_EXCEPTIONS.md section 3): async_call, async_host and
// register_async_fn. See async_call.h and async_host.h.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cvc/core/app.h>
#include <cvc/core/async_lane.h>
#include <cvc/core/thread_pool.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h> // resolve_channel_key
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/process_table.h> // detail::time_after, first_time_passed
#include <cvc/state/state_exec/scheduler_base.h>
#include <optional>
#include <random>
#include <stdexcept>
#include <utility>

namespace cvc::state_exec {

namespace {

using clock = async_call::clock;

int64_t steady_ns(clock::time_point t) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
}

int64_t to_ns(double seconds) { return static_cast<int64_t>(std::llround(seconds * 1e9)); }

constexpr const char *kFutureKey = "__future__";
constexpr const char *kCallKey = "__async_call__";

// The `function` field of an async function's errors. Built only on the way to a throw: a call
// that succeeds makes no vector.
std::vector<std::pair<std::string, value_t>> function_fields(const std::string &name) {
  return {{"function", value_t(name)}};
}

// A host's tag for its reply channels: 64 random bits, in hex.
std::string new_channel_tag() {
  std::random_device rd;
  const unsigned long long r = (static_cast<unsigned long long>(rd()) << 32) ^ rd();
  char tag[17];
  std::snprintf(tag, sizeof tag, "%016llx", r);
  return tag;
}

// The handle a future holds, if it is an async call's: its second entry.
const value_t *future_handle(const value_t &v) {
  const dict_ptr *dp = std::get_if<dict_ptr>(&v.v);
  if (!dp || !*dp || (*dp)->size() != 2)
    return nullptr;
  const auto &entries = **dp;
  if (entries[0].first != kFutureKey || entries[1].first != kCallKey)
    return nullptr;
  return &entries[1].second;
}

} // namespace

// ---------------------------------------------------------------------------
// async_call
// ---------------------------------------------------------------------------

async_call::async_call(std::string name, int pid) : name_(std::move(name)), pid_(pid) {
  chunks_.call = this;
}

async_call::~async_call() = default;

bool async_call::cancelled() {
  if (std::this_thread::get_id() == kernel_thread_) {
    meter();
    if (inline_proc_ && !cancel_requested() && over_budget_inline())
      cancel(); // the scheduler kills the process once the step is over
  }
  if (cancel_requested())
    return true;
  if (timeout_ && past_timeout(clock::now())) {
    cancel();
    return true;
  }
  return false;
}

void async_call::post(const value_t &progress) {
  if (!has_progress_)
    return; // no process to post to (a bare evaluator)
  std::call_once(progress_once_, [this] {
    progress_channel_ = resolve_channel_key(progress_root_, name_ + ".progress");
  });
  if (async_sched_) {
    async_sched_->post_message(progress_channel_, progress);
    return;
  }
  // Inline: the kernel runs in its process's step, on the scheduler's thread, and the delivery is
  // the host's, not the kernel's.
  if (sched_ && std::this_thread::get_id() == kernel_thread_) {
    const scheduler_base::kernel_thread_scope host(sched_, false);
    sched_->deliver_to_receivers(progress_channel_, progress);
  }
}

void async_call::add_wait(double seconds) {
  if (seconds > 0.0)
    wait_ns_.fetch_add(to_ns(seconds), std::memory_order_acq_rel);
}

void async_call::begin_wait() {
  wait_from_ns_.store(steady_ns(clock::now()), std::memory_order_release);
}

void async_call::end_wait() {
  const int64_t from = wait_from_ns_.load(std::memory_order_relaxed);
  if (from == 0)
    return;
  meter(); // the time since the last one is the wait's: not CPU time still to be recorded
  // The wait is counted among those that are over before it stops being under way. A charge made
  // in between leaves it out twice: too little run time, which charge_async_call passes over and
  // the next charge makes up for. The other way round, it would charge the whole wait, and a
  // charge isn't taken back.
  wait_ns_.fetch_add(std::max<int64_t>(0, steady_ns(clock::now()) - from),
                     std::memory_order_acq_rel);
  wait_from_ns_.store(0, std::memory_order_release);
}

void async_call::alloc_check(std::size_t bytes, const char *who) {
  // eval_alloc_check's refusal, under the call's limit.
  exec_context ctx;
  eval_alloc_guard limit(ctx, alloc_limit_);
  eval_alloc_check(&ctx, bytes, who);
  alloc_note(bytes);
}

void async_call::alloc_note(std::size_t bytes) {
  alloc_bytes_.fetch_add(bytes, std::memory_order_acq_rel);
}

void async_call::on_cancel(std::function<void()> stop) {
  {
    std::lock_guard<std::mutex> lk(cancel_m_);
    if (!cancel_requested()) {
      cancel_hook_ = std::move(stop);
      return;
    }
  }
  // Cancelled already: cancel() found no hook to run, or ran the one this replaces.
  if (stop)
    stop();
}

void async_call::run_cancel_hook() {
  std::function<void()> stop;
  {
    std::lock_guard<std::mutex> lk(cancel_m_);
    stop.swap(cancel_hook_);
  }
  if (stop)
    stop();
}

bool async_call::wait(std::optional<double> seconds) {
  std::unique_lock<std::mutex> lk(m_);
  if (external_ && !settled_)
    // Its host settles it from the loop that drives the scheduler: blocking here would wait
    // forever.
    throw dsl_error("RuntimeError", name_ + ": can't wait for its result here", "async",
                    function_fields(name_));
  if (!seconds) {
    settled_cv_.wait(lk, [this] { return settled_; });
    return true;
  }
  return settled_cv_.wait_for(lk, std::chrono::duration<double>(std::max(0.0, *seconds)),
                              [this] { return settled_; });
}

value_t async_call::outcome() {
  // The rest of the call is charged before the program sees its outcome (3.8): a call no finish
  // or cancel has claimed yet is finished now (td 4.9, S0.9).
  if (async_sched_ && !closed_.load(std::memory_order_acquire))
    async_sched_->finish_async_call(shared_from_this());
  if (!finished() && cancel_requested())
    // Cancelled before it settled. The scheduler that cancels a call for its process's end settles
    // it with this same error (cancel_async_calls), so every await sees it; this is the backstop
    // for a call cancelled otherwise and read before it settles.
    throw dsl_error("RuntimeError", name_ + ": cancelled: the process that made the call ended",
                    "async", function_fields(name_));
  if (timed_out_) {
    std::string limit = "its timeout";
    if (timeout_) {
      char buf[32];
      std::snprintf(buf, sizeof buf, "%g", *timeout_);
      limit = std::string(buf) + " s";
    }
    throw dsl_error("TimeoutError", name_ + ": no result within " + limit, "async",
                    function_fields(name_));
  }
  if (!error_)
    return value_;
  if (!exception_) {
    // Mapped by the C++ type, as for a native function (exceptions.h), from where it came.
    value_t exc;
    try {
      std::rethrow_exception(error_);
    } catch (const std::exception &e) {
      exc = exception_from(e);
    } catch (...) {
      exc = make_exception(exception_class("NativeError"), name_ + ": unknown error", {}, "async");
    }
    // A built-in class dict raised as it is (a kernel's dsl_exception can hold one) is read-only
    // (td 5 item 1): it stays as it is, as the evaluators' raise leaves it.
    const dict_ptr *d = std::get_if<dict_ptr>(&exc.v);
    if (!d || !is_builtin_class_dict(d->get())) {
      set_field(exc, "origin", value_t(std::string("async")));
      set_field(exc, "function", value_t(name_));
    }
    exception_ = std::move(exc);
  }
  throw dsl_exception(*exception_, error_);
}

bool async_call::past_timeout(clock::time_point now) const {
  return timeout_ && detail::seconds_passed(created_, now, *timeout_);
}

std::optional<clock::time_point> async_call::timeout_point() const {
  // past_timeout's own test, searched for its first time point: a wait until it finds the call
  // timed out, and none earlier would.
  return timeout_ ? detail::first_time_passed(created_, *timeout_) : std::nullopt;
}

bool async_call::settle(value_t value, std::exception_ptr error) {
  {
    std::lock_guard<std::mutex> lk(m_);
    if (settled_)
      return false;
    settled_ = true;
    value_ = std::move(value);
    error_ = std::move(error);
  }
  finished_.store(true, std::memory_order_release);
  settled_cv_.notify_all();
  return true;
}

bool async_call::settle_timeout() {
  {
    std::lock_guard<std::mutex> lk(m_);
    if (settled_)
      return false;
    settled_ = true;
    timed_out_ = true;
  }
  finished_.store(true, std::memory_order_release);
  settled_cv_.notify_all();
  return true;
}

double async_call::run_seconds(clock::time_point now) const {
  const int64_t start = start_ns_.load(std::memory_order_acquire);
  if (start == 0 || io_)
    return 0.0;
  const int64_t end = end_ns_.load(std::memory_order_acquire);
  const int64_t until = end != 0 ? end : steady_ns(now);
  // The wait under way is read before the ones that are over (end_wait's order).
  const int64_t from = wait_from_ns_.load(std::memory_order_acquire);
  const int64_t waiting = from != 0 ? std::max<int64_t>(0, until - from) : 0;
  const int64_t ran = until - start - waiting - wait_ns_.load(std::memory_order_acquire);
  return ran > 0 ? 1e-9 * double(ran) : 0.0;
}

double async_call::cpu_seconds() const {
  if (io_)
    return 0.0;
  return 1e-9 * double(cpu_ns_.load(std::memory_order_acquire) +
                       fanout_cpu_ns_.load(std::memory_order_acquire));
}

double async_call::unmetered_seconds(clock::time_point now) const {
  if (io_ || start_ns_.load(std::memory_order_acquire) == 0 || kernel_ended())
    return 0.0;
  const int64_t from = wait_from_ns_.load(std::memory_order_acquire); // before metered_ns_
  const int64_t until = from != 0 ? std::min(from, steady_ns(now)) : steady_ns(now);
  const int64_t since = until - metered_ns_.load(std::memory_order_acquire);
  return since > 0 ? 1e-9 * double(since) : 0.0;
}

void async_call::chunk_context::run_chunks(const std::function<void()> &chunks) noexcept {
  const double cpu0 = thread_cpu_seconds();
  {
    // The worker is the kernel's while it runs them (3.7). The process's allocation limit holds
    // in them too (3.8): async_call::alloc_check.
    const scheduler_base::kernel_thread_scope kernel(call->sched_);
    chunks();
  }
  call->fanout_cpu_ns_.fetch_add(to_ns(thread_cpu_seconds() - cpu0), std::memory_order_acq_rel);
}

void async_call::begin_kernel() {
  kernel_thread_ = std::this_thread::get_id();
  cpu0_ = thread_cpu_seconds();
  const int64_t now = steady_ns(clock::now());
  metered_ns_.store(now, std::memory_order_release);
  start_ns_.store(now, std::memory_order_release);
}

void async_call::end_kernel() {
  end_wait(); // a kernel that threw while it waited
  meter();
  end_ns_.store(steady_ns(clock::now()), std::memory_order_release);
}

void async_call::meter() {
  cpu_ns_.store(to_ns(thread_cpu_seconds() - cpu0_), std::memory_order_release);
  metered_ns_.store(steady_ns(clock::now()), std::memory_order_release);
}

// An inline call runs in its process's step, which the scheduler can't charge until it ends, so
// cancelled() checks what the call would be charged now against the process's budget.
bool async_call::over_budget_inline() {
  const process &p = *inline_proc_;
  const double run = run_seconds(clock::now());
  const double cpu = cpu_seconds();
  if (p.max_steps > 0) {
    // The step rate, read once per call and only for a step budget (it is a state-tree read
    // where the process doesn't set it). This runs on the stepping thread: the kernel's.
    if (!inline_rate_)
      inline_rate_ = sched_->async_steps_per_cpu_ms(p);
    if (p.step_count() + static_cast<uint64_t>(cpu * 1000.0 * *inline_rate_) >= p.max_steps)
      return true;
  }
  if (p.max_time > 0.0) {
    const double half = 0.5 * p.max_time;
    // Where the process was when the call began: its time so far (the step's slice, which
    // holds this call), less this call's run so far.
    const double before = p.elapsed_time() - run;
    const double past = std::min(run, std::max(0.0, before + run - half));
    const double cpu_part = run > 0.0 ? cpu * past / run : 0.0;
    if (before + run >= half && p.cpu_time_charged + cpu_part >= half)
      return true;
  }
  return false;
}

// ---------------------------------------------------------------------------
// Charging (3.8)
// ---------------------------------------------------------------------------

void detail::charge_async_call(process &proc, async_call &call, double rate, bool final,
                               async_call::clock::time_point now, bool inline_step) {
  async_call::charges &ch = call.charged;
  if (ch.closed)
    return;
  // Never below what is charged already, which a wait reported late (add_wait) or just over
  // (end_wait) can make it: the CPU time's share below is of the run past_half was counted in.
  const double run = std::max(ch.run, call.run_seconds(now));
  const double cpu = call.cpu_seconds();
  // While the kernel runs, the time since it last recorded its CPU time counts as CPU time, so a
  // kernel that never checks cancelled() is stopped by its run time; its true CPU time replaces
  // that once it ends.
  const double est_cpu = final ? cpu : cpu + call.unmetered_seconds(now);

  // Run time: the first half of max_time (accumulated_time). The part of it spent while the
  // process was past the halfway point decides how much of the CPU time is the second half's.
  const double dr = run - ch.run;
  if (dr > 0.0) {
    if (proc.max_time > 0.0) {
      // An inline call's run time is inside the step's slice, which elapsed_time() counts and
      // the step adds to accumulated_time.
      const double before = proc.elapsed_time() - (inline_step ? run : 0.0);
      const double half = 0.5 * proc.max_time;
      ch.past_half += before >= half ? dr : std::max(0.0, before + dr - half);
    }
    if (inline_step)
      proc.step_async_wall += dr;
    else
      proc.accumulated_time += dr;
    proc.async_time += dr;
    ch.run = run;
  }

  // CPU time: charged in full (no per-step cap), as the share of the run past halfway.
  const double to_time = run > 0.0 ? est_cpu * std::min(1.0, ch.past_half / run) : 0.0;
  proc.cpu_time_charged += to_time - ch.cpu_to_time;
  ch.cpu_to_time = to_time;
  proc.async_cpu_time += cpu - ch.cpu_reported;
  ch.cpu_reported = cpu;

  // Steps: the CPU time recorded since the last charge, at the rate in force now.
  if (cpu > ch.cpu_stepped) {
    ch.step_fraction += (cpu - ch.cpu_stepped) * 1000.0 * std::max(0.0, rate);
    ch.cpu_stepped = cpu;
  }
  uint64_t steps = static_cast<uint64_t>(ch.step_fraction);
  ch.step_fraction -= static_cast<double>(steps);
  if (final && ch.steps + steps == 0)
    steps = 1; // every call counts at least one step
  if (steps > 0) {
    proc.state.stats.add_steps(step_kind::async, steps);
    proc.async_steps += steps;
    ch.steps += steps;
  }
  if (final)
    ch.closed = true;
}

// ---------------------------------------------------------------------------
// async_host
// ---------------------------------------------------------------------------

struct async_host::shared_state {
  mutable std::mutex m;
  std::condition_variable idle;
  std::size_t running = 0;          // kernels queued or running
  std::atomic<bool> stopped{false}; // written under m; read without it by check_open
  // The calls to cancel at shutdown: each call's host_slot_ is its index here. A threaded call
  // leaves when its kernel ends (end), an external one when its outcome is posted (forget).
  std::vector<std::weak_ptr<async_call>> calls;
  std::size_t prune_at = 64; // drop expired entries (calls that never left) at this size
  // The host's reply channels: its random tag, then its count, so that neither another host on
  // the same scheduler nor one made again (in this app or another) repeats one.
  const std::string channel_tag = new_channel_tag();
  std::atomic<std::uint64_t> channel_seq{0};
  // Each reply channel's random part (below), drawn under its own lock: std::random_device is not
  // safe to call from two threads at once.
  std::mutex nonce_m;
  std::random_device nonce_rd;

  // A call's reply channel: '#' makes it the identity under channel scoping, and exempt from the
  // channel policy. The tag and the count keep it unique; the random part keeps a program from
  // naming another's: a program sees its own futures' channels, so without it the next count on
  // the same host would be another program's reply (docs/roadmap/ARIADNE_SHELL.md 4.12, SH12).
  std::string reply_channel(const std::string &name, const char *kind) {
    unsigned long long r;
    {
      std::lock_guard<std::mutex> lk(nonce_m);
      r = (static_cast<unsigned long long>(nonce_rd()) << 32) ^ nonce_rd();
    }
    char nonce[17];
    std::snprintf(nonce, sizeof nonce, "%016llx", r);
    return name + kind + channel_tag + "-" +
           std::to_string(channel_seq.fetch_add(1, std::memory_order_relaxed)) + "-" + nonce;
  }

  void add(const std::shared_ptr<async_call> &call, bool runs) {
    std::lock_guard<std::mutex> lk(m);
    if (runs)
      ++running;
    // Only a call that died without leaving can expire here: drop those in batches, when the
    // list has doubled since the last time (amortized O(1) per call).
    if (calls.size() >= prune_at) {
      calls.erase(std::remove_if(calls.begin(), calls.end(),
                                 [](const std::weak_ptr<async_call> &w) { return w.expired(); }),
                  calls.end());
      for (std::size_t i = 0; i < calls.size(); ++i)
        if (std::shared_ptr<async_call> c = calls[i].lock())
          c->host_slot_ = i;
      prune_at = std::max<std::size_t>(64, 2 * calls.size());
    }
    call->host_slot_ = calls.size();
    calls.push_back(call);
  }
  // Take `call` out of the list in O(1) (the last entry moves into its slot). m is held.
  void remove_locked(async_call &call) {
    const std::size_t slot = call.host_slot_;
    call.host_slot_ = async_call::kNoSlot;
    if (slot >= calls.size())
      return;
    if (slot + 1 != calls.size()) {
      calls[slot] = std::move(calls.back());
      if (std::shared_ptr<async_call> moved = calls[slot].lock())
        moved->host_slot_ = slot;
    }
    calls.pop_back();
  }
  void forget(async_call &call) {
    std::lock_guard<std::mutex> lk(m);
    remove_locked(call);
  }
  // A threaded call's kernel has ended (or never will run).
  void end(async_call &call) {
    {
      std::lock_guard<std::mutex> lk(m);
      remove_locked(call);
      --running;
    }
    idle.notify_all();
  }
};

async_host::async_host(scheduler_base *sched, cvc::thread_pool *fanout_pool)
    : state_(std::make_shared<shared_state>()), sched_(sched), fanout_pool_(fanout_pool) {}

cvc::thread_pool *async_host::fanout_pool() const {
  if (fanout_pool_)
    return fanout_pool_;
  return app_ ? &app_->computePool() : nullptr;
}

async_host::async_host(async_scheduler &sched, cvc::app *app)
    : state_(std::make_shared<shared_state>()), sched_(&sched), async_sched_(&sched), app_(app) {}

async_host::~async_host() { shutdown(); }

void async_host::add_lane(const std::string &name, cvc::async_lane &lane) { lanes_[name] = &lane; }

void async_host::shutdown() {
  // Stopped, and the live calls taken, under the lock; cancelled outside it. A call's on_cancel
  // hook may wait for its work's own thread, which may be in a finisher waiting for this lock: it
  // gets it, sees `stopped`, and posts nothing.
  std::vector<std::shared_ptr<async_call>> live;
  {
    std::lock_guard<std::mutex> lk(state_->m);
    state_->stopped.store(true, std::memory_order_release);
    live.reserve(state_->calls.size());
    for (const std::weak_ptr<async_call> &w : state_->calls)
      if (std::shared_ptr<async_call> call = w.lock())
        live.push_back(std::move(call));
  }
  for (const std::shared_ptr<async_call> &call : live)
    call->cancel();
  live.clear();
  std::unique_lock<std::mutex> lk(state_->m);
  state_->idle.wait(lk, [this] { return state_->running == 0; });
  state_->calls.clear();
}

void async_host::wait_idle() {
  std::unique_lock<std::mutex> lk(state_->m);
  state_->idle.wait(lk, [this] { return state_->running == 0; });
}

std::size_t async_host::in_flight() const {
  std::lock_guard<std::mutex> lk(state_->m);
  return state_->running;
}

void async_host::check_open(const std::string &name) const {
  if (state_->stopped.load(std::memory_order_acquire))
    throw dsl_error("RuntimeError", name + ": its host has shut down", "async",
                    function_fields(name));
}

bool async_host::runs_threaded(const async_options &opts) const {
  switch (opts.where.kind) {
  case executor_kind::background:
    return app_ != nullptr && cvc::async_lane_has_threads;
  case executor_kind::lane:
    return true;
  case executor_kind::inline_call:
    return false;
  }
  return false;
}

value_t async_host::call(exec_context *ctx, const std::string &name, async_kernel kernel,
                         const async_options &opts, bool future) {
  if (parking_forbidden(ctx))
    throw dsl_error("RuntimeError",
                    name + ": an async function can't be called here (this context can't wait "
                           "for it)",
                    "async", function_fields(name));
  check_open(name);
  if (opts.where.kind == executor_kind::lane && !lanes_.count(opts.where.lane))
    throw dsl_error("RuntimeError", name + ": its host has no lane named '" + opts.where.lane + "'",
                    "async", function_fields(name));

  process *proc = sched_ && sched_->current_process() ? sched_->current_process().get() : nullptr;
  auto call = std::make_shared<async_call>(name, proc ? proc->pid : -1);
  call->timeout_ = opts.timeout;
  call->io_ = opts.io;
  call->alloc_limit_ = eval_alloc_limit(ctx); // the calling step's
  call->sched_ = sched_;
  if (proc) {
    call->has_progress_ = true;
    call->progress_root_ = proc->root_path;
  }

  // On an executor only where the process can be charged and resumed: a step of the parking
  // scheduler, and, for a transparent call, at a point that can park.
  const bool threaded = proc && async_sched_ && async_sched_->current_pid() == proc->pid &&
                        runs_threaded(opts) && (future || can_await(ctx));
  // The reply channel: what a parked process waits on, and a future's identity. A transparent
  // inline call has neither.
  if (threaded || future)
    call->channel_ = state_->reply_channel(name, ".async#");
  if (!threaded)
    return run_inline(ctx, call, kernel, proc, future);

  call->async_sched_ = async_sched_;
  ++proc->async_calls;
  async_sched_->track_async_call(call);
  submit(call, std::move(kernel), opts);
  if (future)
    return make_async_future(call);
  if (!async_sched_->receive_message(proc->pid, call->channel_)) {
    call->cancel();
    throw dsl_error("RuntimeError", name + ": can't park process " + std::to_string(proc->pid),
                    "async", function_fields(name));
  }
  request_await(ctx, {call->channel_, name, detail::make_awaitable_handle(call)});
  return nil_value();
}

value_t async_host::run_inline(exec_context *ctx, const std::shared_ptr<async_call> &call,
                               const async_kernel &kernel, process *proc, bool future) {
  if (proc) {
    ++proc->async_calls;
    call->inline_proc_ = proc;
    // The step rate is read when it is needed: by cancelled() for a step budget, and for the
    // charge below (a change made meanwhile applies to that charge).
  }
  value_t value;
  std::exception_ptr error;
  call->begin_kernel();
  {
    // The kernel and its fan-out chunks (on the app's compute pool, under the call's context)
    // report what they allocate to the call (async_call::alloc_check, under the step's limit).
    // The thread is its scheduler's kernel's while it runs, and the step's context a kernel's
    // (3.7).
    std::optional<cvc::fanout_context_scope> fanout;
    if (cvc::thread_pool *pool = fanout_pool())
      fanout.emplace(*pool, &call->chunks_);
    const scheduler_base::kernel_thread_scope marked(sched_);
    std::optional<detail::async_kernel_scope> in_kernel;
    if (ctx)
      in_kernel.emplace(*ctx, true);
    try {
      value = kernel(*call);
    } catch (...) {
      error = std::current_exception();
    }
  }
  call->end_kernel();
  call->inline_proc_ = nullptr;
  const clock::time_point now = clock::now();
  if (call->past_timeout(now))
    call->settle_timeout();
  else
    call->settle(std::move(value), std::move(error));

  if (proc) {
    // Charged as a call, not as part of the step (3.8): the step's own charge leaves it out.
    proc->step_async_cpu += 1e-9 * double(call->cpu_ns_.load(std::memory_order_acquire));
    detail::charge_async_call(*proc, *call, sched_->async_steps_per_cpu_ms(*proc), true, now, true);
    if (proc->max_memory > 0) // the kernel's reports, and its chunks'
      proc->heap_alloc_bytes += call->alloc_bytes();
    // A call that used up the budget: the scheduler kills the process when the step is over
    // (2.5), so its outcome, a value or an exception the program could catch, is dropped.
    if ((proc->max_steps > 0 && proc->step_count() >= proc->max_steps) || proc->over_time_limit())
      return nil_value();
  } else if (detail::data_step_scope *data = ctx ? ctx->data : nullptr) {
    // A bare evaluator: its steps are all there is to charge.
    const double steps = call->cpu_seconds() * 1000.0 * kDefaultAsyncStepsPerCpuMs;
    data->stats().add_steps(step_kind::async, std::max<uint64_t>(1, static_cast<uint64_t>(steps)));
  }
  if (future)
    return make_async_future(call);
  return call->outcome();
}

void async_host::run_kernel(cvc::thread_pool *pool, const std::shared_ptr<async_call> &call,
                            async_kernel &kernel, shared_state &state) noexcept {
  {
    value_t value;
    std::exception_ptr error;
    if (call->cancel_requested()) {
      error = std::make_exception_ptr(dsl_error(
          "RuntimeError", call->function_name() + ": cancelled before it started", "async"));
    } else {
      call->begin_kernel();
      {
        // Its fan-out chunks on the host's pool run under the call's context. Its thread is its
        // scheduler's kernel's while it runs (3.7); it reports what it allocates to the call
        // (async_call::alloc_check).
        std::optional<cvc::fanout_context_scope> fanout;
        if (pool)
          fanout.emplace(*pool, &call->chunks_);
        const scheduler_base::kernel_thread_scope marked(call->sched_);
        try {
          value = kernel(*call);
        } catch (...) {
          error = std::current_exception();
        }
      }
      call->end_kernel();
    }
    // Past its timeout when it ended, the call raises TimeoutError whatever the kernel did once it
    // saw cancelled(), as when the scheduler times it out first. Settled before the kernel is
    // freed: freeing what it captured (a large buffer, a Python callable) is not the call's time.
    const bool settled = call->past_timeout(clock::now())
                             ? call->settle_timeout()
                             : call->settle(std::move(value), std::move(error));
    if (settled)
      call->async_sched_->post_async_completion(call);
    // The kernel and what it captured go here, on its thread, before the host's count goes down
    // (a host waiting for its calls to end may then free what they referenced).
    kernel = nullptr;
  }
  state.end(*call);
}

// A threaded call's executor task: the std::function's target itself, holding the call, kernel
// and host state by value, so the task costs one heap block on every standard library. (A
// shared_ptr capture costs a block of its own under libstdc++, which keeps only a trivially
// copyable callable in std::function's buffer.) The call ends exactly once: by run_kernel when
// the executor runs the task, or by drop() when the executor destroys it unrun. That is the case
// when the executor refuses it (a stopped lane, an app whose pool has stopped), and when the
// app's pool drops what is still queued as ~app stops it, or what it leaves queued with no worker
// (cvc::app::trySubmitPooled). A task the app's pool hands back (no worker could be started for
// it: submit) is dropped the same way. The call then raises RuntimeError, its kernel goes, and the
// host's count goes down, so the process isn't left parked and shutdown() doesn't wait for good.
struct async_host::kernel_task {
  cvc::app *app;          // the host's (null without one): its pool says why it drops a task
  cvc::thread_pool *pool; // the host's fanout_pool(): the kernel's fan-outs charged there
  std::shared_ptr<async_call> call;
  async_kernel kernel;
  std::shared_ptr<shared_state> state;
  // The lane's name (its key in the host's lanes_), or null for the app's kernel pools. A lane
  // runs every job it accepts (stop() drains its queue), so it destroys this task unrun only as
  // its submit() refuses it, inside async_host::submit, while the name is there.
  const std::string *lane;
  bool armed = true; // this object still owes the call its end; a move or a copy takes that over

  kernel_task(cvc::app *a, cvc::thread_pool *p, std::shared_ptr<async_call> c, async_kernel k,
              std::shared_ptr<shared_state> s, const std::string *l) noexcept
      : app(a), pool(p), call(std::move(c)), kernel(std::move(k)), state(std::move(s)), lane(l) {}
  kernel_task(kernel_task &&o) noexcept
      : app(o.app), pool(o.pool), call(std::move(o.call)), kernel(std::move(o.kernel)),
        state(std::move(o.state)), lane(o.lane), armed(std::exchange(o.armed, false)) {
    o.kernel = nullptr; // a moved-from std::function may keep a copy of a small callable
  }
  // std::function needs a copy constructor. No executor copies its task: they move or swap the
  // std::function, which hands over a target this large by pointer. A copy takes the task over
  // as a move does, so only one object can ever end the call.
  kernel_task(const kernel_task &o) noexcept
      : kernel_task(std::move(const_cast<kernel_task &>(o))) {}
  kernel_task &operator=(const kernel_task &) = delete;
  kernel_task &operator=(kernel_task &&) = delete;

  ~kernel_task() {
    if (!armed)
      return;
    // Not interruptible: this runs on the thread that submitted the call, the one destroying the
    // app, the one whose worker creation failed or a trySubmitPooled caller that was deciding
    // about its own task then, and an interrupt pending there stays pending (nothing in drop()
    // may take it).
    boost::this_thread::disable_interruption keep_interrupt_pending;
    drop(app ? app->poolDropReason() : cvc::app::kPoolStopped);
  }

  void operator()() noexcept {
    if (std::exchange(armed, false))
      run_kernel(pool, call, kernel, *state);
  }

  // Not run: the call raises RuntimeError, naming the lane that refused it, or why the app's
  // kernel pools didn't run it (`why`: cvc::app::kPoolStopped or kPoolNoWorker).
  void drop(const char *why) noexcept {
    armed = false;
    const std::string &name = call->function_name();
    std::exception_ptr error;
    try {
      if (lane)
        error =
            std::make_exception_ptr(std::runtime_error(name + ": lane '" + *lane + "' is stopped"));
      else
        error = std::make_exception_ptr(
            dsl_error("RuntimeError", name + ": " + why, "async", function_fields(name)));
    } catch (...) {
      error = std::current_exception();
    }
    kernel = nullptr; // what it captured goes before the host's count does
    if (call->settle({}, std::move(error)))
      call->async_sched_->post_async_completion(call);
    state->end(*call);
  }
};

void async_host::submit(const std::shared_ptr<async_call> &call, async_kernel kernel,
                        const async_options &opts) {
  cvc::async_lane *lane = nullptr;
  const std::string *lane_name = nullptr;
  if (opts.where.kind == executor_kind::lane) {
    const auto it = lanes_.find(opts.where.lane); // call() checked that it is there
    lane = it->second;
    lane_name = &it->first;
  }
  state_->add(call, true);
  try {
    // The executor runs, then destroys, this task; nothing else holds the kernel once it is
    // queued. Refused, it is destroyed unrun before submit() or trySubmitKernel() returns, and
    // ends the call itself (kernel_task).
    std::function<void()> task(
        kernel_task(app_, fanout_pool(), call, std::move(kernel), state_, lane_name));
    kernel = nullptr; // a moved-from std::function may keep a copy of a small callable
    if (lane) {
      lane->submit(std::move(task));
    } else if (app_->trySubmitKernel(task, opts.priority, opts.io) ==
               cvc::app::PoolSubmit::no_worker) {
      // An anonymous task on the app's kernel pools' persistent workers (no thread, no key):
      // background_cpu once the app's exec pool has workers, unless it is an io call's, else the
      // background pool (app::trySubmitKernel; td 4.9, S2-Q11). No worker could be started for it
      // and the pool has none (thread resources exhausted):
      // the call fails now, as it did when each kernel got a thread of its own and creating that
      // failed, rather than its kernel waiting for a later submission to start a worker (and
      // ~app's shutdown of this host waiting for it). Interruption is held off, as the pool
      // destroys every task.
      boost::this_thread::disable_interruption keep_interrupt_pending;
      if (kernel_task *handed_back = task.target<kernel_task>())
        handed_back->drop(cvc::app::kPoolNoWorker);
      task = nullptr;
    }
  } catch (...) {
    // Thrown as the task was built or handed over (out of memory, say): it was destroyed unrun on
    // the way here, which ended the call, or it is queued and will end it.
  }
}

value_t async_host::call(exec_context *ctx, const std::string &name, async_work work,
                         const async_options &opts, bool future) {
  if (!work.kernel && !work.start)
    throw dsl_error("TypeError", name + ": its marshal step returned no work", "async",
                    function_fields(name));
  if (parking_forbidden(ctx))
    throw dsl_error("RuntimeError",
                    name + ": an async function can't be called here (this context can't wait "
                           "for it)",
                    "async", function_fields(name));
  check_open(name);
  process *proc = sched_ && sched_->current_process() ? sched_->current_process().get() : nullptr;
  // Started only where a threaded call would be: a step of the parking scheduler, and, for a
  // transparent call, at a point that can park. Elsewhere the kernel runs as any kernel does.
  const bool starts = work.start && proc && async_sched_ &&
                      async_sched_->current_pid() == proc->pid && (future || can_await(ctx));
  if (!starts) {
    if (!work.kernel)
      throw dsl_error("RuntimeError", name + ": can't wait for its result here", "async",
                      function_fields(name));
    return call(ctx, name, std::move(work.kernel), opts, future);
  }

  // An external call (begin_external) with the registration's timeout and charging: nothing runs
  // it here, the work posts its outcome itself (finish).
  auto call = std::make_shared<async_call>(name, proc->pid);
  call->timeout_ = opts.timeout;
  call->io_ = opts.io;
  call->channel_ = state_->reply_channel(name, ".async#");
  call->sched_ = sched_;
  call->async_sched_ = async_sched_;
  call->external_ = true;
  call->has_progress_ = true;
  call->progress_root_ = proc->root_path;
  ++proc->async_calls;
  state_->add(call, false);
  async_sched_->track_async_call(call);
  value_t result = nil_value();
  if (future) {
    result = make_async_future(call);
  } else {
    if (!async_sched_->receive_message(proc->pid, call->channel_)) {
      call->cancel();
      throw dsl_error("RuntimeError", name + ": can't park process " + std::to_string(proc->pid),
                      "async", function_fields(name));
    }
    request_await(ctx, {call->channel_, name, detail::make_awaitable_handle(call)});
  }
  // Started once the process waits for it: an outcome posted at once (a transport that answers
  // in place) is taken by the next drain like any other. The call names this host meanwhile
  // (async_call::starting_host).
  try {
    struct starting_scope {
      async_call &c;
      starting_scope(async_call &call, async_host *h) : c(call) { c.starting_host_ = h; }
      ~starting_scope() { c.starting_host_ = nullptr; }
    } scope(*call, this);
    work.start(call);
  } catch (...) {
    if (call->settle({}, std::current_exception()))
      finish(call);
  }
  return result;
}

std::shared_ptr<async_call> async_host::begin_external(exec_context *ctx, const std::string &name,
                                                       bool future, value_t &result) {
  if (parking_forbidden(ctx))
    throw dsl_error("RuntimeError",
                    name + ": an async function can't be called here (this context can't wait "
                           "for it)",
                    "async", function_fields(name));
  check_open(name);
  process *proc = sched_ && sched_->current_process() ? sched_->current_process().get() : nullptr;
  if (!proc || !async_sched_ || async_sched_->current_pid() != proc->pid ||
      (!future && !can_await(ctx)))
    throw dsl_error("RuntimeError", name + ": can't wait for its result here", "async",
                    function_fields(name));
  auto call = std::make_shared<async_call>(name, proc->pid);
  call->channel_ = state_->reply_channel(name, ".external#");
  call->sched_ = sched_;
  call->async_sched_ = async_sched_;
  call->external_ = true;
  call->has_progress_ = true;
  call->progress_root_ = proc->root_path;
  ++proc->async_calls;
  state_->add(call, false);
  async_sched_->track_async_call(call);
  if (future) {
    result = make_async_future(call);
  } else {
    if (!async_sched_->receive_message(proc->pid, call->channel_))
      throw dsl_error("RuntimeError", name + ": can't park process " + std::to_string(proc->pid),
                      "async", function_fields(name));
    request_await(ctx, {call->channel_, name, detail::make_awaitable_handle(call)});
    result = nil_value();
  }
  return call;
}

void async_host::finish(const std::shared_ptr<async_call> &call) {
  if (!call)
    return;
  if (call->external_)
    state_->forget(*call); // settled: nothing to cancel any more
  if (call->async_sched_)
    call->async_sched_->post_async_completion(call);
}

bool async_host::finisher::finish(const std::shared_ptr<async_call> &call) const {
  return call && state_ && finish_unless_stopped(*state_, call);
}

bool async_host::finish_unless_stopped(shared_state &state,
                                       const std::shared_ptr<async_call> &call) {
  // Under the lock shutdown() sets `stopped` under, so either this post ends before the shutdown
  // goes on (and the host and its scheduler outlive it), or it sees `stopped` and touches neither:
  // after the shutdown the call is cancelled, and the host and the scheduler may be gone.
  std::lock_guard<std::mutex> lk(state.m);
  if (state.stopped.load(std::memory_order_relaxed))
    return false;
  if (call->external_)
    state.remove_locked(*call); // settled: nothing to cancel any more
  if (call->async_sched_)
    call->async_sched_->post_async_completion(call);
  return true;
}

// ---------------------------------------------------------------------------
// register_async_fn and futures
// ---------------------------------------------------------------------------

namespace {

// Register `name` (and `<name>-async`) as natives that copy their arguments (3.7) and hand the
// copies to `call(args, future)`, which marshals them and makes the call (in the context of the
// native call: the copy finishes in a step in the same context).
using make_call_fn = std::function<value_t(call_args args, bool future)>;

void register_async_natives(const environment_ptr &env, const std::string &name,
                            std::shared_ptr<const make_call_fn> call, bool future_variant) {
  const auto make = [call](bool future) -> native_fn {
    return [call, future](call_args args) -> value_t {
      exec_context *const ctx = args.context();
      auto start = [call, future, ctx](value_t copied) -> value_t {
        const std::vector<value_t> &argv = *std::get<list_ptr>(copied.v);
        return (*call)(call_args(argv, ctx), future);
      };
      value_t argv = make_list(std::vector<value_t>(args.begin(), args.end()));
      if (std::none_of(args.begin(), args.end(), [](const value_t &a) { return is_compound(a); }))
        return start(std::move(argv));
      // The program may change a list or dict it passed while the kernel runs: the kernel gets
      // copies, made as deep-data work, counted against the process's budget.
      return run_data_job(args.context(),
                          make_copy_job(std::move(argv), copy_mode::share, "async arguments"),
                          std::move(start));
    };
  };
  builtins::register_fn(env, name, make(false));
  if (future_variant)
    builtins::register_fn(env, name + "-async", make(true));
}

} // namespace

void register_async_fn(environment_ptr env, async_host &host, const std::string &name,
                       async_marshal marshal, async_options opts) {
  auto call = std::make_shared<const make_call_fn>(
      [&host, name, marshal = std::move(marshal), opts](call_args args, bool future) -> value_t {
        async_kernel kernel = marshal(args);
        if (!kernel)
          throw dsl_error("TypeError", name + ": its marshal step returned no kernel", "async",
                          {{"function", value_t(name)}});
        return host.call(args.context(), name, std::move(kernel), opts, future);
      });
  register_async_natives(env, name, std::move(call), opts.future_variant);
}

void register_async_fn(environment_ptr env, async_host &host, const std::string &name,
                       async_work_marshal marshal, async_options opts) {
  auto call = std::make_shared<const make_call_fn>(
      [&host, name, marshal = std::move(marshal), opts](call_args args, bool future) -> value_t {
        return host.call(args.context(), name, marshal(args), opts, future);
      });
  register_async_natives(env, name, std::move(call), opts.future_variant);
}

namespace {

// Stage 3 (S3-Q5): the context's host now, as the call is made: a movable child's rebind repoints
// it at the group holding the child.
async_host &host_now(const intrinsics_context *ctx, const std::string &name) {
  if (!ctx->host)
    throw dsl_error("RuntimeError", name + ": no async host to run it", "async",
                    {{"function", value_t(name)}});
  return *ctx->host;
}

} // namespace

void register_async_fn(environment_ptr env, intrinsics_context *ctx, std::string name,
                       async_marshal marshal, async_options opts) {
  const bool future_variant = opts.future_variant;
  auto call = std::make_shared<const make_call_fn>(
      [ctx, name, marshal = std::move(marshal), opts](call_args args, bool future) -> value_t {
        async_host &host = host_now(ctx, name);
        async_kernel kernel = marshal(args);
        if (!kernel)
          throw dsl_error("TypeError", name + ": its marshal step returned no kernel", "async",
                          {{"function", value_t(name)}});
        return host.call(args.context(), name, std::move(kernel), opts, future);
      });
  register_async_natives(env, name, std::move(call), future_variant);
}

void register_async_fn(environment_ptr env, intrinsics_context *ctx, std::string name,
                       async_work_marshal marshal, async_options opts) {
  const bool future_variant = opts.future_variant;
  auto call = std::make_shared<const make_call_fn>(
      [ctx, name, marshal = std::move(marshal), opts](call_args args, bool future) -> value_t {
        async_host &host = host_now(ctx, name);
        return host.call(args.context(), name, marshal(args), opts, future);
      });
  register_async_natives(env, name, std::move(call), future_variant);
}

value_t make_async_future(const std::shared_ptr<async_call> &call) {
  return make_dict(
      {{kFutureKey, value_t(call->channel())}, {kCallKey, detail::make_awaitable_handle(call)}});
}

std::shared_ptr<detail::awaitable> async_call_of_future(const value_t &future) {
  const value_t *handle = future_handle(future);
  return handle ? detail::awaitable_of(*handle) : nullptr;
}

bool is_async_future(const value_t &v) { return future_handle(v) != nullptr; }

} // namespace cvc::state_exec
