// pycvc_exec_pool.h — run many DSL programs at once on an app's exec_pool
// (docs/STATE_EXEC_THREADED.md 4.12; S1-Q5).
//
// ExecPool is a HANDLE bound to an explicit app, like Exec: it owns `size` pooled Execs, each its
// own execution group, and runs a batch of programs across them on the app's pool, fork-join (the
// default) or continuous (mode="continuous", S2-Q6's follow-up).
#pragma once

#include <memory>
#include <string>
#ifndef SWIG
#include <cvc/state/state_exec/scheduler_base.h> // published_process
#include <optional>
#endif

namespace cvc {
class app;
} // namespace cvc

// Forward-declare PyObject so this SWIG-visible header needs no <Python.h>.
struct _object;
typedef _object PyObject;

namespace pycvc {

class ExecPool {
public:
  // Python takes keywords: ExecPool(app, threads=None, size=None, prefix="exec_pool",
  // fresh_env=False, idle_timeout=60.0, spawn_groups=0, mode=None).
  //
  // The app has one pool (app::exec_pool()): the first caller that builds it sets its size, from
  // `threads` (an int, 0 or more), else the tree's state_exec.threads. A later different request
  // keeps the built size and logs a warning; `threads` reports the real one. `size` (an int, 1 or
  // more) is the number of pooled Execs, the real `threads` by default, at least 1. Pooled Exec i
  // is chrooted at "<prefix>.<i>", so its programs' state keys resolve under it. Top-level
  // definitions persist per pooled Exec, unless `fresh_env` gives each program a fresh env. A
  // program parked for `idle_timeout` seconds with nothing pending is killed, as in Exec.run.
  // Anything else, or a negative or NaN idle_timeout, raises ValueError (std::invalid_argument).
  //
  // One prefix per live pool of the app (its chroots are its groups' channel prefixes): the default
  // "exec_pool" takes the first free of exec_pool, exec_pool_2, exec_pool_3, ... (`prefix` reports
  // it), and any other prefix a live pool of the app already uses raises ValueError. A closed
  // pool's prefix is free again.
  //
  // Pooled Exec i's programs run with owner "pycvc:<prefix>.<i>" (S2-Q7), which their spawned and
  // forked children keep: a program of one pooled Exec cannot kill, pause or resume another's
  // processes ((kill pid) gives #f). Its group is the home of the channels under its chroot (S2b),
  // so they stay local; a key outside it ("/k") is homed at the app's exec scheduler (group 0),
  // which run_all drains while it has posts (the first such key builds it).
  //
  // `spawn_groups` (None or an int, 0 or more; None is 0) gives each pooled Exec a spawn set of
  // that many groups for its owner tag (docs/STATE_EXEC_THREADED.md 4.15; S3-Q13), so n pooled
  // Execs make n x spawn_groups groups, made now and destroyed by close(). A program's
  // (spawn-isolated script ...) children run in its pooled Exec's spawn groups (the one with the
  // fewest live processes first), each with a fresh context and env over the frozen builtins: the
  // intrinsics and the functions registered on the pool, not its parent's definitions. They are
  // pumped with their pooled Exec's group while it runs a program, and reach their parent by
  // message (their channels resolve under its chroot, homed at its group). A program waiting while
  // they are busy is not idle. With 0, and in a plain Exec, spawn-isolated's children run in the
  // caller's own scheduler (S3-Q4's fallback).
  //
  // `mode` (None, "fork_join" or "continuous"; None is "fork_join") is how its batches pump the
  // pooled groups, fixed for the pool's life (run_all, below). Anything else raises ValueError.
  //
  // The pooled Execs are not exposed: no Python thread reaches a pooled scheduler.
  explicit ExecPool(const std::shared_ptr<cvc::app> &app, PyObject *threads = nullptr,
                    PyObject *size = nullptr, const std::string &prefix = "exec_pool",
                    bool fresh_env = false, double idle_timeout = 60.0,
                    PyObject *spawn_groups = nullptr, PyObject *mode = nullptr);
  ~ExecPool();

  // Run each program of `programs` (a list of str) on a pooled Exec, all at once on the app's
  // pool, with the GIL released for the whole batch, until every program has ended or passed its
  // idle limit. Returns a list of their results in program order, each rendered as Exec.run
  // renders it. A program that fails makes run_all raise its error, as Exec.run would, once every
  // program has ended (the first failing program's, in program order).
  //
  // Program i runs on pooled Exec i % size; each pooled Exec runs its programs one at a time, in
  // order, so the programs sharing its top-level definitions never interleave. A run_all, run or
  // register_* call while another is in progress (on another thread, or from a function the
  // batch calls) raises RuntimeError.
  //
  // The modes give the same results, errors and calls; they differ in how the groups are pumped:
  // - "fork_join": rounds. Each round pumps every pooled group with a program once (pump_all, on
  //   the pool's workers and this thread) and joins; between rounds this thread starts the next
  //   programs, reads the ended ones and applies the idle rule, and with nothing to pump waits once
  //   for the batch (S2-Q6). A program's (await) frame is a round.
  // - "continuous": no rounds. This thread attaches the pooled groups and their spawn sets' groups
  //   to the app's pool for the batch (exec_pool::attach), and the workers pump each group
  //   whenever it has work (at threads=0 this thread pumps them); a pooled Exec whose program ends
  //   starts its next one at once, without waiting for the other groups. This thread services
  //   their host queue (host bodies run on it, as at fork-join's join), and starts, reads, kills
  //   and reaps a program under its group's token. Every program's end wakes it; the idle rule
  //   looks at each running program at least every idle_timeout / 4 (at most 1 s apart), so a
  //   parked program is killed at most that long after its limit. A frame waiter is due again
  //   after the pool's 1 ms beat. A spawn set's groups are pumped for the whole batch, not only
  //   while their Exec runs a program. Group 0 (keys outside the chroots) is drained each turn of
  //   the batch's loop, which no post there wakes: at most 50 ms apart, 1 ms while posts keep
  //   coming. The groups are detached on every way out, before run_all returns.
  PyObject *run_all(PyObject *programs);

  // Run `program` on pooled Exec 0, as run_all([program]) runs it (the GIL released, its spawn
  // set's groups pumped with its group), and return its result, or raise what run_all would
  // (S3-Q13: a pooled Exec's run, with its owner tag).
  std::string run(const std::string &program);

  // Register a Python callable as a DSL function in every pooled Exec, as Exec.register_fn does.
  // It takes the GIL for each call, so the calls serialize on it.
  void register_fn(const std::string &name, PyObject *callable);
  // Register a Python callable as an async DSL function in every pooled Exec, as
  // Exec.register_async_fn does.
  void register_async_fn(const std::string &name, PyObject *callable, bool with_call = false);

  // The app pool's worker count, the real one (in Python, the read-only property `threads`).
  unsigned threads() const;
  // The prefix its pooled Execs are chrooted under (in Python, the read-only property `prefix`):
  // the one given, or the default's pick.
  std::string prefix() const;
  // Its batches' mode, "fork_join" or "continuous" (in Python, the read-only property `mode`).
  std::string mode() const;

#ifndef SWIG
  // ExecPool.info(pid)'s row (pycvc.i makes the dict): the app pool's exec_pool::info, `pid`'s
  // row as its group last published it (S2-Q9), or nullopt. Any thread.
  std::optional<cvc::state_exec::published_process> published(int pid) const;
#endif

  // The pool's run_all counters since it was made, as a dict (S2a.8, S2-Q6): "batch_waits", the
  // times a fork-join batch with nothing to pump waited between rounds (once for all its pooled
  // Execs, until a post to one of them, close(), or the earliest of their deadlines), and
  // "batch_wait_timeouts", those of them that ran out with work posted meanwhile, whose wake never
  // came (0 while the batch wakeup works); "host_waits", the times a continuous batch waited for
  // work with nothing else to do (exec_pool::wait_for_work: until a program's end, a host body, a
  // group it pumps, close(), its next look or its beat). Any thread.
  PyObject *stats() const;

  // Kill what is still running, wait for its kernels and a batch in progress (with the GIL
  // released), and destroy the pooled Execs. Idempotent; afterwards run_all and register_* raise
  // RuntimeError. From inside its own batch (a function a program calls) it raises RuntimeError.
  // A batch on another thread is woken for it in both modes: a continuous one by a query posted to
  // each pooled group, whose pump queues a host entry for the batch's thread.
  void close();

private:
  struct ExecPoolImpl;
  std::shared_ptr<ExecPoolImpl> impl_;
};

} // namespace pycvc
