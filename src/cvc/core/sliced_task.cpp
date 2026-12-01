/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::schedule_sliced_job: a sliced_job driven by a state_exec process on the app's scheduler. See
// cvc/core/sliced_task.h for the program, the two modes and the contract.
//
// Ownership. A task is a task_record: the job (in a job_box, shared with a pool chunk while one
// runs), the options, the progress clock and the process's intrinsics context. The process's
// environment owns it -- the two natives close over a task_anchor holding the record -- so it
// cannot outlive the scheduler, and when the process ends for ANY reason (finished, cancelled,
// kill_owner, the scheduler destroyed with its app) the anchor's destructor lets go of the job at
// once. A per-app registry (pid -> record, for cancel_sliced_job / sliced_job_running / reaping)
// lives in the app's own data map, like the app's state root, so it is created and destroyed with
// the app and a later app at the same address never sees it.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/core/sliced_task.h>
#include <cvc/core/thread_support.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cvc {

namespace {

namespace se = cvc::state_exec;
using steady = std::chrono::steady_clock;

// The task's program (sliced_task.h). `#f` reads as nil and `=` is the DSL's equality.
const char kProgram[] = "(let ((r (job-step)))\n"
                        "  (while (not (= r #t))\n"
                        "    (await r)\n"
                        "    (set r (job-step))))\n"
                        "(job-finish)\n";

// The app data key (and app mutex name) of the per-app registry.
const char kRegistryKey[] = "__sliced_tasks";

constexpr double kProgressPeriodMs = 100.0; // progress notes at most ~10 Hz
constexpr std::size_t kFirstChunk = 256;    // units; costs differ by phase, so it starts small
constexpr std::size_t kMinChunk = 16;
constexpr std::size_t kMaxChunk = std::size_t(1) << 24;
// The dearest unit there is, in microseconds, with headroom: no call asks for more units than the
// slice's remaining time pays for at this cost. A job's units are sized so none costs more (a
// vertex swept in a contour tree's join or split tree, ~0.3-0.6 us, is the dearest the overlay
// jobs have).
constexpr double kWorstUnitUs = 1.0;
// Threaded mode: the longest a call aims at. No frame waits on a pool chunk, so its calls are long
// enough that a job's per-call costs vanish and its batches are big enough to run in parallel
// (sdf_stepper's SDF_IGL in 2 ms calls asks for ~100 nodes at a time, which libigl queries on one
// core: 6x slower than one whole-grid query), and short enough that a job which looks for a cancel
// only between calls stops within about this long.
constexpr double kThreadedCallMs = 50.0;

// CVC_SLICED_THREADING=cooperative in the environment: `automatic` tasks run cooperatively, so a
// native build runs its jobs the way a single-threaded wasm page does. Read as each task is
// scheduled (not a hot path), so nothing of it is kept.
bool automatic_is_cooperative() {
  const char *v = std::getenv("CVC_SLICED_THREADING");
  return v != nullptr && std::string(v) == "cooperative";
}

double ms_between(steady::time_point a, steady::time_point b) {
  return std::chrono::duration<double, std::milli>(b - a).count();
}

// Sizes job.step() budgets against the clock. A unit's cost differs by up to ~500x between phases
// and by ~30x within one, so the size restarts small at every phase change, adapts (at most
// doubling per call) to about `target` ms a call, and is capped by the time left.
struct pacer {
  std::size_t chunk = kFirstChunk;
  const char *phase = nullptr;
};

// Step `job` until about `ms` of wall time (steady_clock) has passed; true once it is done.
// Cooperative (a frame's slice): each call aims at an eighth of `ms` (50 us .. 2 ms) and never
// asks for more units than the time left pays for at kWorstUnitUs, so the slice overruns its
// budget by at most ~one call's estimate even when the cost jumps mid-phase, and a cancel lands
// within one call. Threaded (a pool chunk): each call aims at a quarter of `ms` (50 us ..
// kThreadedCallMs), less only as the chunk runs out, with no kWorstUnitUs cap -- under it a job
// whose units cost a nanosecond (a factorization's multiply-adds) would get calls of a quarter
// of a millisecond. A cost that jumps mid-phase makes that call run long, which delays only the
// chunk's reply and a cancel.
bool run_for(sliced_job &job, double ms, pacer &p, bool threaded) {
  const steady::time_point start = steady::now();
  const double target =
      threaded ? std::clamp(ms / 4.0, 0.05, kThreadedCallMs) : std::clamp(ms / 8.0, 0.05, 2.0);
  for (;;) {
    const char *ph = job.phase();
    if (ph != p.phase) {
      p.phase = ph;
      p.chunk = kFirstChunk;
    }
    const steady::time_point t0 = steady::now();
    const double left_ms = std::max(0.0, ms - ms_between(start, t0));
    const double cap = threaded ? static_cast<double>(p.chunk) * left_ms / target
                                : std::min(left_ms * 1000.0 / kWorstUnitUs, 1e9);
    const std::size_t n =
        std::min(p.chunk, std::max(kMinChunk, static_cast<std::size_t>(std::min(cap, 1e9))));
    if (job.step(n))
      return true;
    const steady::time_point t1 = steady::now();
    if (job.phase() == ph) { // a call that crossed a phase timed a mix of costs: learn nothing
      const double took = ms_between(t0, t1);
      const double ideal =
          took > 0.0 ? static_cast<double>(n) * target / took : 2.0 * static_cast<double>(p.chunk);
      const double next = std::clamp(ideal, 0.25 * static_cast<double>(p.chunk),
                                     2.0 * static_cast<double>(p.chunk));
      p.chunk = static_cast<std::size_t>(
          std::clamp(next, static_cast<double>(kMinChunk), static_cast<double>(kMaxChunk)));
    }
    if (ms_between(start, t1) >= ms)
      return false;
  }
}

// The job and its pacing state: shared with the pool chunk running it (threaded mode), so a
// cancelled task's chunk keeps them alive until it stops.
struct job_box {
  explicit job_box(std::shared_ptr<sliced_job> j) : job(std::move(j)) {}
  std::shared_ptr<sliced_job> job;
  pacer pace;
};

// A pool chunk's reply (threaded mode), shared by the chunk and its task. The chunk posts it only
// while the task still waits for it, and the task, when it stops, learns under the same lock
// whether it was posted: a chunk stopped before it posts never leaves a message behind, and one
// that had posted is the only kind the registry has to collect.
struct chunk_reply {
  std::mutex mu;
  bool abandoned = false; // the task let go of the chunk (release_job)
  bool posted = false;    // the chunk posted its reply to `channel`
  // The pool dropped the chunk unrun, its queue left with no worker (app::kPoolNoWorker): the
  // reply posted says so, and the task carries on cooperatively.
  bool no_worker = false;
  std::string channel;
};

struct task_registry;

struct task_record {
  cvc::app *app = nullptr;
  se::async_scheduler *sched = nullptr;
  sliced_task_options opt;
  bool threaded = false;
  int pid = -1;
  std::shared_ptr<job_box> box; // let go of once finished, cancelled, or the process ends
  // The job, for stop_sliced_job: set once before the record is registered and never changed, so it
  // may be read under the registry's lock from any thread (box is the scheduler thread's).
  std::weak_ptr<sliced_job> job_ref;
  std::shared_ptr<chunk_reply> chunk; // the chunk in flight (threaded), until the process steps on
  bool progress_written = false;
  steady::time_point last_progress;
  std::weak_ptr<task_registry> registry;
  // The process's intrinsics context ((await ...) is an intrinsic): it must outlive every
  // evaluation in the environment, which the record does (the environment owns the record).
  se::memory_tracker tracker;
  se::intrinsics_context ictx;
};

struct task_registry {
  std::mutex mu;
  std::unordered_map<int, std::shared_ptr<task_record>> tasks;
  // Reply channels of pool chunks that had posted their reply when their task was stopped. Each
  // reply is then in the scheduler's ingress, in its pending queue (the process no longer waits
  // for it), or already taken by the process; the next sweep drains the ingress, pops what is
  // queued and forgets the channel either way.
  std::vector<std::string> orphans;
};

std::shared_ptr<task_registry> registry_of(cvc::app &app, bool create) {
  // The app's own named mutex guards check-then-create, as for the app's state root.
  const cvc::mutex_ptr guard = app.mutex(kRegistryKey);
  boost::mutex::scoped_lock lock(*guard);
  std::shared_ptr<task_registry> reg;
  try {
    reg = app.data<std::shared_ptr<task_registry>>(kRegistryKey);
  } catch (const std::exception &) {
    // not yet present
  }
  if (!reg && create) {
    reg = std::make_shared<task_registry>();
    app.data(kRegistryKey, reg);
  }
  return reg;
}

// Let go of the job (cancelling it, which stops a chunk that runs it on the pool), of the chunk's
// reply and of the hooks. Touches no scheduler: it also runs from the anchor's destructor, inside
// the scheduler (kill_owner, reap, its destructor).
void release_job(task_record &rec) {
  if (rec.box) {
    rec.box->job->cancel(); // a chunk on the pool stops at its next check
    rec.box.reset();
  }
  if (rec.chunk) {
    bool posted = false;
    {
      std::lock_guard<std::mutex> lk(rec.chunk->mu);
      rec.chunk->abandoned = true; // from now on the chunk posts nothing
      posted = rec.chunk->posted;
    }
    if (posted)
      if (std::shared_ptr<task_registry> reg = rec.registry.lock()) {
        std::lock_guard<std::mutex> lk(reg->mu);
        reg->orphans.push_back(rec.chunk->channel);
      }
    rec.chunk.reset();
  }
  rec.opt.on_progress = nullptr;
  rec.opt.on_done = nullptr;
  rec.opt.on_cancelled = nullptr;
}

// What the natives close over: when the environment lets go of it, the process has ended.
struct task_anchor {
  std::shared_ptr<task_record> rec;
  ~task_anchor() {
    try {
      if (rec)
        release_job(*rec);
    } catch (...) {
    }
  }
};

void report_progress(task_record &rec) {
  if (!rec.opt.on_progress || !rec.box)
    return;
  const steady::time_point now = steady::now();
  if (rec.progress_written && ms_between(rec.last_progress, now) < kProgressPeriodMs)
    return;
  rec.progress_written = true;
  rec.last_progress = now;
  rec.opt.on_progress(*rec.box->job);
}

// Threaded mode: run the next ~chunk_ms of the job on a background worker (app::compute_async, an
// app background-pool task as cvc::future_pool_task's is) and return the future the process parks
// on. The chunk touches only the job_box and its chunk_reply -- never state or the record -- and
// reaches the scheduler only through post_message, the thread-safe ingress. Its reply is posted
// only while the task still waits for it (chunk_reply). It holds the box only while it runs: the
// closure lives from the launch until its pool task ends, and a chunk may wait in the pool's queue
// behind other jobs first, so a strong capture would keep a stopped task's job alive until its
// chunk got a worker and ran. A chunk queued and then left with no worker is dropped unrun:
// compute_async's on_error hears of it, and the reply it posts sends the task on cooperatively,
// as when compute_async throws.
// The numbers of an app's chunk reply channels: unique on its scheduler, the one they post to.
struct chunk_channels {
  static constexpr const char *app_slot = "cvc.core.sliced_task.chunk_channels";
  std::atomic<std::uint64_t> next{0};
};

se::value_t launch_chunk(task_record &rec) {
  std::atomic<std::uint64_t> &seq = rec.app->slot<chunk_channels>().next;
  auto reply = std::make_shared<chunk_reply>();
  // A unique '#' channel, as cvc::launch_pool_task makes one (policy-exempt, kept verbatim).
  reply->channel = se::resolve_channel_key(
      std::string(), "sliced#" + std::to_string(seq.fetch_add(1, std::memory_order_relaxed)));
  const std::weak_ptr<job_box> weak = rec.box;
  const double ms = rec.opt.chunk_ms;
  se::async_scheduler *const sched = rec.sched;
  rec.app->compute_async(
      1, [](int) {},
      [weak, ms, reply, sched] {
        bool ok = true;
        try {
          if (const std::shared_ptr<job_box> box = weak.lock()) // gone: the task was stopped
            run_for(*box->job, ms, box->pace, true);
        } catch (...) {
          ok = false; // the next step finds the job as this left it
        }
        std::lock_guard<std::mutex> lk(reply->mu);
        if (!reply->abandoned) {
          sched->post_message(reply->channel, se::value_t(ok));
          reply->posted = true;
        }
      },
      [reply, sched](const std::string &why) {
        // Only a chunk left with no worker: one dropped as ~app stops the pool, or interrupted by
        // wait() or ~app, posts nothing.
        if (why != cvc::app::kPoolNoWorker)
          return;
        std::lock_guard<std::mutex> lk(reply->mu);
        if (!reply->abandoned) {
          reply->no_worker = true;
          sched->post_message(reply->channel, se::value_t(false));
          reply->posted = true;
        }
      });
  rec.chunk = reply;
  return se::make_future(reply->channel);
}

// (job-step): #t once the job is done (or cancelled) -- the call after the one that finished it;
// else #f after a cooperative slice, or the future of the pool chunk just launched.
se::value_t task_step(task_record &rec) {
  // The process calls again only once the last chunk's reply was delivered to it: that chunk is
  // over, and its reply taken. One the pool dropped for want of a worker sends the task on
  // cooperatively.
  if (rec.chunk) {
    std::lock_guard<std::mutex> lk(rec.chunk->mu);
    if (rec.chunk->no_worker)
      rec.threaded = false;
  }
  rec.chunk.reset();
  if (!rec.box || rec.box->job->done())
    return se::value_t(true);
  if (rec.threaded) {
    report_progress(rec);
    try {
      return launch_chunk(rec);
    } catch (const std::exception &) {
      // No worker could be started (compute_async throws when the background pool has none and
      // can't create one; a pool with a worker queues the chunk instead): carry on cooperatively.
      rec.threaded = false;
    }
  }
  bool finished = false;
  try {
    finished = run_for(*rec.box->job, rec.opt.slice_ms, rec.box->pace, false);
  } catch (...) {
    // A throwing step: the job reports it through status() and done() (sliced_job's contract);
    // a job that does not end here gets the next frame's slice as usual.
  }
  if (!finished)
    report_progress(rec);
  // Yield the frame even when this slice finished the job: the next call returns #t at once, so
  // finishing gets a frame of its own.
  return se::value_t(false);
}

// (job-finish): hand the job to on_done (or, when it was cancelled, to on_cancelled) and let go of
// it.
se::value_t task_finish(task_record &rec) {
  if (!rec.box || rec.box->job->cancelled()) {
    std::shared_ptr<sliced_job> job = rec.box ? rec.box->job : nullptr;
    std::function<void(sliced_job &)> cancelled = std::move(rec.opt.on_cancelled);
    release_job(rec);
    if (cancelled && job)
      cancelled(*job);
    return se::value_t(false);
  }
  std::shared_ptr<sliced_job> job = rec.box->job;
  rec.box.reset();
  std::function<void(sliced_job &)> done = std::move(rec.opt.on_done);
  rec.opt.on_done = nullptr;
  rec.opt.on_progress = nullptr;
  rec.opt.on_cancelled = nullptr;
  if (done)
    done(*job);
  return se::value_t(true);
}

// Reap the registry's finished processes, then collect orphaned chunk replies. Never holds the
// registry's lock while calling the scheduler: reaping a process destroys its anchor, which may
// take the lock (and record an orphan, which is why the orphans are read after the reaping).
void sweep(se::async_scheduler &sched, task_registry &reg) {
  std::vector<int> pids;
  {
    std::lock_guard<std::mutex> lk(reg.mu);
    if (reg.tasks.empty() && reg.orphans.empty())
      return;
    pids.reserve(reg.tasks.size());
    for (const auto &kv : reg.tasks)
      pids.push_back(kv.first);
  }
  std::vector<int> gone;
  for (const int pid : pids) {
    const std::optional<se::process_info> info = sched.get_process_info(pid);
    if (!info || se::is_finished(info->status)) {
      sched.reap(pid);
      gone.push_back(pid);
    }
  }
  std::vector<std::string> orphans;
  {
    std::lock_guard<std::mutex> lk(reg.mu);
    orphans = reg.orphans;
  }
  if (!orphans.empty()) {
    // Each orphan's reply was posted before its task stopped waiting for it, so once the ingress is
    // drained it is in the pending queue (popped here) or was delivered to the process before it
    // ended: either way nothing more of it is to come.
    sched.drain_ingress();
    for (const std::string &ch : orphans)
      sched.pop_pending_message(ch);
  }
  std::vector<std::shared_ptr<task_record>> dead; // destroyed once the lock is let go
  std::lock_guard<std::mutex> lk(reg.mu);
  for (const int pid : gone) {
    auto it = reg.tasks.find(pid);
    if (it != reg.tasks.end()) {
      dead.push_back(std::move(it->second));
      reg.tasks.erase(it);
    }
  }
  for (const std::string &ch : orphans) {
    auto it = std::find(reg.orphans.begin(), reg.orphans.end(), ch);
    if (it != reg.orphans.end())
      reg.orphans.erase(it);
  }
}

double positive_or(double v, double fallback, double floor) {
  return std::isfinite(v) && v > 0.0 ? std::max(v, floor) : fallback;
}

} // namespace

bool threads_available() {
#if defined(CVC_NO_THREADS)
  return false;
#else
  return true;
#endif
}

int schedule_sliced_job(cvc::app &app, std::shared_ptr<sliced_job> job,
                        const sliced_task_options &opt, std::string *why) {
  if (!job) {
    if (why)
      *why = "no job";
    return -1;
  }
  auto rec = std::make_shared<task_record>();
  try {
    se::async_scheduler &sched = app.exec_scheduler();
    std::shared_ptr<task_registry> reg = registry_of(app, true);
    sweep(sched, *reg);

    rec->app = &app;
    rec->sched = &sched;
    rec->opt = opt;
    rec->opt.slice_ms = positive_or(opt.slice_ms, 4.0, 0.05);
    rec->opt.chunk_ms = positive_or(opt.chunk_ms, 250.0, 0.05);
    rec->threaded =
        (opt.threading == sliced_threading::threaded ||
         (opt.threading == sliced_threading::automatic && !automatic_is_cooperative())) &&
        threads_available();
    rec->registry = reg;
    rec->job_ref = job;
    rec->box = std::make_shared<job_box>(std::move(job));

    cvc::state &root = cvc::state::instance(app);
    rec->ictx.sched = &sched;
    rec->ictx.root = &root;
    rec->ictx.tracker = &rec->tracker;
    rec->ictx.proc = se::make_process(); // a placeholder: intrinsics reach the running process
    rec->ictx.proc->status = se::process_status::ready; // through sched.current_process()
    se::environment_ptr base = se::builtins::make_default_environment();
    se::register_intrinsics(base, &rec->ictx);
    // The task's private scope: the two natives, closing over the anchor (so over the record).
    se::environment_ptr env = se::environment::extend(base);
    {
      auto anchor = std::make_shared<task_anchor>();
      anchor->rec = rec;
      se::builtins::register_fn(env, "job-step",
                                [anchor](std::span<const se::value_t>) -> se::value_t {
                                  return task_step(*anchor->rec);
                                });
      se::builtins::register_fn(env, "job-finish",
                                [anchor](std::span<const se::value_t>) -> se::value_t {
                                  return task_finish(*anchor->rec);
                                });
    }

    se::execute_options eo;
    eo.name = opt.kind + "/" + (rec->threaded ? "threaded" : "cooperative") +
              (opt.subject.empty() ? std::string() : " " + opt.subject);
    eo.owner = opt.owner;
    eo.env = env;
    // A task runs for seconds and thousands of frames, so no step or time limit: each frame's work
    // is bounded by slice_ms (cooperative) or costs the scheduler nothing (threaded), and the
    // pump's own per-drain budget bounds the rest. The job's memory is C++-side, not DSL heap
    // (the DSL side is one variable), so no memory budget either.
    eo.max_steps = 0;
    eo.max_time = 0.0;
    eo.max_step_time = 0.0;
    eo.max_memory = 0;
    const int pid = sched.execute(std::string(kProgram), eo);
    rec->pid = pid;
    {
      std::lock_guard<std::mutex> lk(reg->mu);
      reg->tasks[pid] = rec;
    }
    return pid;
  } catch (const std::exception &e) {
    if (why)
      *why = e.what();
  } catch (...) {
    if (why)
      *why = "an unknown error";
  }
  release_job(*rec);
  return -1;
}

void cancel_sliced_job(cvc::app &app, int pid) {
  std::shared_ptr<task_registry> reg = registry_of(app, false);
  if (!reg)
    return;
  std::shared_ptr<task_record> rec;
  {
    std::lock_guard<std::mutex> lk(reg->mu);
    auto it = reg->tasks.find(pid);
    if (it == reg->tasks.end())
      return; // finished and reaped, or not a sliced task: leave it alone
    rec = it->second;
  }
  se::async_scheduler &sched = app.exec_scheduler();
  release_job(*rec); // nothing more runs or is handed over; a pool chunk stops at its next check
  sched.kill(pid);
  sched.reap(pid);
  {
    std::lock_guard<std::mutex> lk(reg->mu);
    reg->tasks.erase(pid);
  }
  rec.reset();
  sweep(sched, *reg);
}

bool sliced_job_running(cvc::app &app, int pid) {
  std::shared_ptr<task_registry> reg = registry_of(app, false);
  if (!reg)
    return false;
  sweep(app.exec_scheduler(), *reg);
  std::lock_guard<std::mutex> lk(reg->mu);
  return reg->tasks.count(pid) != 0;
}

std::size_t sliced_jobs_running(cvc::app &app) {
  std::shared_ptr<task_registry> reg = registry_of(app, false);
  if (!reg)
    return 0;
  sweep(app.exec_scheduler(), *reg);
  std::lock_guard<std::mutex> lk(reg->mu);
  return reg->tasks.size();
}

bool wait_sliced_job(cvc::app &app, int pid, double timeout_s) {
  se::async_scheduler &sched = app.exec_scheduler();
  const steady::time_point start = steady::now();
  for (;;) {
    if (!sliced_job_running(app, pid))
      return true;
    if (ms_between(start, steady::now()) >= timeout_s * 1000.0)
      return false;
    // One frame, as an Ariadne Runtime pumps it. sync_step also wakes due sleepers (step() does,
    // sync_run alone does not while nothing is runnable); it steps nothing when everything waits.
    sched.drain_ingress();
    sched.wake_awaiting();
    const int stepped = sched.sync_step();
    sched.sync_run(200000, 0.1);
    if (stepped == 0)
      std::this_thread::sleep_for(std::chrono::milliseconds(1)); // e.g. a pool chunk is running
  }
}

bool stop_sliced_job(cvc::app &app, int pid) {
  std::shared_ptr<task_registry> reg = registry_of(app, false);
  if (!reg)
    return false;
  std::shared_ptr<sliced_job> job;
  {
    std::lock_guard<std::mutex> lk(reg->mu);
    auto it = reg->tasks.find(pid);
    if (it == reg->tasks.end())
      return false;
    job = it->second->job_ref.lock();
  }
  if (!job)
    return false;
  job->cancel(); // the one thread-safe member (sliced_job's contract); a no-op once it is done
  return true;
}

std::size_t sliced_job_orphaned_replies(cvc::app &app) {
  std::shared_ptr<task_registry> reg = registry_of(app, false);
  if (!reg)
    return 0;
  std::lock_guard<std::mutex> lk(reg->mu);
  return reg->orphans.size();
}

} // namespace cvc
