# state_exec: running programs on several threads

Status: design, adopted 2026-10-26 with the decisions in section 9.2. Stage 0, the process-global
hazard fixes (section 7), is built. Stage 1 is built, in two parts (S1-Q12): Stage 1a, the
execution groups, the fork-join pool and pycvc's `ExecPool`; and Stage 1b, Ariadne's half (one
pump per frame, isolated documents, providers and posts on the caller's group, the init lane's
own host, the teardown reap, the subscriber audit). Stage S, runs of several steps a pick, is built
(`perf/threaded-ss`). Stage 2 ships in three parts (`threaded-impl/S2.md`, S2-Q1): S2a, the
continuous pool (attached groups pumped whenever they have work, the split kernel pools and the
long-step monitor), is on master (transfix/libcvc#1404); S2b, the router and process control
across groups (channel homes, one ordered ingress, the pid directory, published info, the owner
rule and `pool.kill_owner`), is on master (#1524); S2c (priority across groups, merged `ps` and
`inspect`, the home's `msg-pending` count, the weights, the workers' class and the coordinator on
the pool) is built in `perf/threaded-s2c`, and 4.4's weights, 4.5's priority and reads across
groups, 4.12's coordinator, 4.13's two keys and 4.19's Stage 2 describe it as built, naming
functions. Section 9.2 records the S2 decisions. Stage 3
ships in four parts (`threaded-impl/S3.md`, S3-Q1, which records its decisions S3-Q1 to S3-Q16):
S3a, the move core (the isolation walk, a live process's detach and its insert at its pid's place,
posted processes, the `move` control and the owner gate), is on master (transfix/libcvc#1679), and
4.3's debug enforcement, 4.7's moves, 4.15's move and 4.17's Stage 3 rows describe it as built,
naming functions; S3d, Ariadne's parallel actions, is on master (#1671); S3b, isolated spawns
(spawn sets, `spawn-isolated`, movable processes, `pool.kill_owner`'s owner gate, Ariadne's and
pycvc's spawn sets), is built in `perf/threaded-s3b`, and 4.2's spawn-group row, 4.5's
`kill_owner`, 4.12's spawn sets and 4.15's `spawn-isolated` describe it as built; S3c, moves
between groups (`pool.move`, `post_move`, forced process moves and lock holders' moves), is built
in `perf/threaded-s3c`, and 4.12's `exec_pool::move`, 4.13's `CVC_EXEC_FORCE_PROCESS_MOVE`,
4.15's moves and 4.19's Stage 3 describe it as built. Stages 4 and M are not.
Tracked in the
`state-exec-perf` workstream, as its third track. The first two are the benchmark suite
(transfix/libcvc#834) and the single-thread optimizations (branches `perf/sched`, `perf/async` and
`perf/eval`).

Locks on the state tree and process priority changes are designed in
[`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md). Section 4.19 says how they behave across groups,
and section 4.20 adds Stage M, moving programs between hosts, scheduled last.

Today every state_exec scheduler steps its processes on one thread. This document designs how
programs run in parallel when several native threads are available. The user asked for two families
of models to be explored: one executor scheduling across N native threads, and one executor per
native thread with handoff between them. Five proposals were written up. Three independent judges
scored all five against the code. Section 3 records the scores and the decision. The rest of the
document is the chosen design, with the strongest ideas of the other four folded in.

This revision replaces a first draft that compared only three of the five proposals, because one
input had been truncated. With all five judged, the decision changed (section 3.3).

**Sources.**

- **File:line references** are to master at 09fa876c. For the runtime sources (`src/cvc/state`,
  `inc/cvc/state`, `src/cvc/ariadne`, `src/cvc/core`, `bindings/pycvc`) this is identical to the
  `feat/state-exec-bench` branch the audit read.
  - The `perf/sched` and `perf/async` branches rewrite parts of `async_scheduler.cpp`,
    `scheduler.cpp`, `process.*`, `app.cpp` and `async_host.cpp`. References into those files are
    to master before them.
  - Section 2.4 says what those branches already change.
- **Stage 0's text** (4.3, 4.5, 4.8, 4.9, 4.11, 4.12, 5 items 1-5, 7 and 8.1) describes the code
  as built, and names functions rather than lines. Its plan, with the six decisions the user
  approved on 2026-11-01 (S0-Q1 to S0-Q6, listed in 9.2), is `threaded-impl/S0.md` in the
  `state-exec-perf` workstream.
- **Stage 1a's text** (4.1, 4.2, 4.4's Stage 1 and deterministic mode, 4.5, 4.7, 4.9's async
  host, foreign-future check, host-thread natives, host-call queue and `on_complete`, 4.10's
  budgets and `math.random`, 4.12's `exec_group`, `exec_pool`, app and pycvc parts, 4.13, 4.14,
  4.17, 5 items 7-9, 6.3, 7's Stage 1 entry and 8's Stage 1 cases) also describes the code as
  built, naming functions. Its plan, with the twelve decisions the user approved on 2026-11-07
  (S1-Q1 to S1-Q12, listed in 9.2), is `threaded-impl/S1.md`. Stage 1b's Ariadne text (4.6's
  Stage 1, 4.8, 4.9's providers and posts, 4.11 item 7, 4.12's Ariadne part, 4.15's spawn
  context in Ariadne, 4.17's Runtime teardown, 5 items 10 and 11, 7's Stage 1b entry and 8's
  Stage 1b cases) describes the code as built too, naming functions.
- **The benchmark suite** and its documentation are `src/cvc/tests/state_exec_bench.cpp` and
  `docs/STATE_EXEC_BENCH.md`, on master since #834 (bc4761bf); this design was first written
  against the `feat/state-exec-bench` branch.
- **The measured numbers** are the first full run of that suite on the development machine:
  - The machine is a Core Ultra 9 185H with 6 P-cores, 8 E-cores and 2 low-power E-cores (22 logical
    CPUs), running Windows. The build is MSVC 14.44 Release.
  - Each point is one rep (`full5.jsonl`; `full6.jsonl` where marked). One-thread repeats read
    1.17-1.20 of themselves (a cold reference run), so treat about +-15% as noise.

## 1. Goal and non-goals

### 1.1 Goal

1. **Parallel groups.** Processes that share no mutable data run at the same time on different
   native threads.
   - The unit is an *execution group*: one `async_scheduler`, with its own async host, cycle
     registry and random stream, stepped by one thread at a time.
   - Groups run in parallel on a shared pool of worker threads.
2. **Inside a group nothing observable changes.** Its round robin, step counts, budgets and message
   order are today's. A group's results on the pool must equal its results run alone (section 8,
   GR-1).
3. **Opt-in and staged.** With the default `state_exec.threads = 0` the runtime behaves as today,
   apart from the fixes of Stage 0 (section 5). Each stage ships on its own and is verified by the
   benchmark suite and by a race detector.
4. **No cost on the step path.** A group's step costs what a standalone scheduler's step costs. The
   pool adds work per pump (a few thread-local stores), never per step.
5. **Hosts first, then programs.** Hosts with independent work gain first, in Stage 1: several
   pycvc `Exec`s, `ExecPool` batches, several Ariadne documents, `exec_coordinator` jobs. DSL
   programs ask for parallelism explicitly with `spawn-isolated`, in Stage 3.
6. **Each host has a defined way in.** Ariadne, pycvc's `Exec` and `exec_coordinator` each have one.
7. **Locks and priorities hold across groups.** A DSL lock (`with-lock`,
   [`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md)) excludes the same way on one thread, across
   `Exec`s and across groups. A process's priority acts inside its group and weights its group in
   the pool (4.19).
8. **Programs can move between hosts, last.** Stage M (4.20) moves a running program to another
   host, a server or a client. It is scheduled last, and needs only Stage 0 and the locks track's
   single-machine phases (L1-L3), hardened.

### 1.2 Non-goals

- **Parallelism inside one process.** A process is a sequence of steps, so one long `fib` gets one
  core.
- **Shared mutable values between groups.** There are no per-list, per-dict or per-environment
  locks (section 3.1, option F). Processes that share mutable values keep sharing them, inside one
  group.
- **Several threads inside one group.** This is the audit's model (a). It is Stage 4, designed in
  section 4.16 and built only if Stages 2 and 3 show single groups that are DSL-bound and cannot be
  split.
- **The recursive evaluator and `async_evaluator`.** No scheduler uses them (`scheduler.h:251`,
  `async_scheduler.h:270`), and they cannot change threads. Their state lives on the C++ stack or in
  coroutine frames, and `evaluate()` holds a recursive_mutex for the whole call
  (`evaluator.cpp:28`, `async_evaluator.cpp:67`). They stay one instance per thread.
- **The sync `scheduler`.** It stays the CLI's scheduler and the deterministic reference. It gets
  Stage 0's control queue and atomic stop flag, and the locks track's lock waits, lock posts,
  wakeup-based `idle_wait` and priority overrides ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md)
  8.7). It gets no groups or workers.
- **Cross-node distribution.** `exec_coordinator` keeps its own design. Section 4.12 says what it
  gains, and Stage M (4.20) what moving one program between hosts needs. Cross-host locks are
  the locks design's phase L7.
- **A concurrent state tree.** This design makes the DSL's use of the tree safe (pinned lookups, no
  tree-wide sweeps). It does not redesign the tree's locking.
- **The single-thread optimization tracks.** This design assumes `perf/sched` (run queue, timer
  heap, one drain and no coroutine frames a step, `wait_for_work`), `perf/async` (persistent
  background pool, concurrent fan-outs) and `perf/eval` (cheaper steps) land first (section 2.4).

## 2. Today

### 2.1 What runs where

- **Schedulers.** Two schedulers step a `stackless_evaluator`, one step at a time:
  - the sync `scheduler` (the CLI, tests, `exec_coordinator`, and Ariadne's `init:` lane, which
    runs each script to completion on a private one);
  - the `async_scheduler`. Ariadne uses the app-wide one (`app::exec_scheduler()`,
    `app.cpp:1024-1038`). pycvc's `Exec` builds its own (`pycvc_exec.cpp:410-423`).
- **The step loop.** Each step selects a process, sets the scheduler's current process, arms the
  deadline and allocation guards, steps, and accounts (`async_scheduler.cpp:152-300`,
  `310-322`).
- **Async calls.** An async call marshals on the scheduler thread, then runs its kernel on the
  app's background pool or a lane. Its completion comes back through the scheduler's ingress, the
  only thread-safe entry (`async_scheduler.cpp:516-556`;
  [`docs/STATE_EXEC_EXCEPTIONS.md`](STATE_EXEC_EXCEPTIONS.md) 3.1).
- **Ariadne.** It pumps the app scheduler from every `Runtime::drain` (`ariadne.cpp:2021-2023` ->
  `1688-1706`). The sequence is `drain_ingress`, then `wake_awaiting`, then
  `sync_run(200000, 0.1)`, then the sweep. Every document shares that one scheduler, one pid space
  and one async host (`app.cpp:1041-1047`).
- **pycvc.** `Exec.run` pumps the `Exec`'s private scheduler.
  - It releases the GIL around each slice (`pycvc_exec.cpp:594`).
  - When its program is parked it sleeps 1 ms (`pycvc_exec.cpp:648`), which is about 15.6 ms on
    Windows. (Since the scheduler track, #842, it waits on the scheduler's wakeup instead,
    `wait_for_work`, which an ingress post or the next timer ends; since the locks track's L3, a
    lock post too.)
  - Several `Exec`s on several Python threads therefore already step DSL in parallel today. The
    docs recommend exactly that ("a separate `Exec` per thread", `docs/ARIADNE.md:1151-1152`).
    That usage is exposed to the process-global hazards below (B7, B10, B14, B23).

### 2.2 What already makes threads possible

- **Every step boundary is a safe point.** All per-step thread-locals are set and cleared by RAII
  objects inside one step:
  - the deadline, allocation, release-queue, backlog and kernel guards (`types.cpp:171`, `260`,
    `263`, `317`, `353`);
  - the data step scope and native nesting depth (`data_job.cpp:560`, `621`);
  - the step depth, the park-forbidden flag and the await slot (`stackless_evaluator.cpp:378`,
    `379`, `402`).
- **No coroutine spans a step.** The async evaluator suspends only after `inner_.step()` returns
  (`async_stackless_evaluator.cpp:40-44`), and `sync_wait` consumes the suspension on the same
  thread (`async_scheduler.cpp:229`). `perf/sched` removes even that frame.
  - So between steps a process holds no pointer tied to a thread, and neither does a whole
    scheduler between pumps. A scheduler can be pumped by thread A in one frame and by thread B
    in the next, provided the handoff has a release/acquire edge.
- **Refcounts are already atomic.** Every heap value is a `std::shared_ptr`
  (`types.h:34-35, 50-51, 59-60`). Copying or dropping a value on any thread is memory-safe, and
  `drop_owner`'s `use_count()==1` test is a heuristic that tolerates races (`types.h:88-96`).
- **The stdlib scope is frozen and shared** (`stdlib.cpp:1427-1439`). `set` throws on a frozen
  scope (`types.cpp:431-433`), and the cycle collector skips frozen scopes (`heap.cpp:35-38`).
- **Isolation already exists in embryo.** An `Exec` owns a private scheduler, env, intrinsics
  context and async host (`pycvc_exec.cpp:369-424`). Ariadne builds a fresh default env and
  intrinsics context per action (`ariadne.cpp:1646-1676`). An execution group is that pattern made
  first-class.

### 2.3 The blockers

These come from the thread-safety audit of the code map, plus three the judges found (B30-B32).
Each has an ID; section 4.18 says where the design resolves each one. The last column says when the
chosen design needs the fix. "Stage 4 only" means a group is stepped by one thread at a time, so the
blocker cannot occur until several threads step one group. Stage 0 has fixed B7, B10, B13, B14,
B17, B18 and B26's `print` half (section 7); their rows describe the code before it. B31's and
B32's citations were taken again for Stage 3, at S3a (`threaded-impl/S3.md` section 0, row 23).

| ID | Blocker | Where | Needed at |
|---|---|---|---|
| B1 | One current process per scheduler, read by intrinsics and `async_host` | `scheduler.h:248-249`; `async_scheduler.h:263-265`; set at `async_scheduler.cpp:159-168`; read at `intrinsics.cpp:443, 479, 511-521, 583, 769, 979-980, 1035-1040` and `async_host.cpp:399, 412, 550-551` | Stage 4 only |
| B2 | Unsynchronized scheduler maps: `processes_`, `pending_messages_`, `next_pid_`, `rr_index_`, `async_calls_` | `async_scheduler.h:257-288` | Stage 4 only (hosts touch them between pumps) |
| B3 | Intrinsics write into other processes: kill, pause and resume; delivery writes into each waiter's frame; `release_if_idle` frees any process but "the current one" | `async_scheduler.cpp:858-929`, `465-489`, `875-880`; `scheduler.cpp:736-741` | Stage 4 only |
| B4 | `msg-recv` checks the pending queue, then parks: harmless on one thread, a lost message on two | `intrinsics.cpp:1167-1191` | Stage 4 only |
| B5 | The cycle collector's registry is `thread_local`; a registry is lost when its thread exits | `heap.cpp:408-411`, `564-646`, `437-467` | Stage 1 (a group changes threads) |
| B6 | Heap-share measurement walks nodes shared with other processes, between slices | `heap.cpp:263-380`, `516-554` | never (invariant G, 4.3) |
| B7 | The 13 built-in exception class dicts are process-global and mutable through `set-attr`/`del-attr` | `exceptions.cpp:55-79`, `125-131`, `158`; `builtins.cpp:585-613` | Stage 0 (races today) |
| B8 | `fork` shares the parent's frame environments, the global env's values included | `async_scheduler.cpp:957-990`; `scheduler.cpp:950-959` | Stage 4 only |
| B9 | One envelope dict is given to every receiver a `msg-send` wakes | `intrinsics.cpp:1005-1011`; `async_scheduler.cpp:468-477` | Stage 4 only |
| B10 | `state-data-set` stores the live value and refuses a callable only at top level. `make_copy_job` copies lists and dicts and shares everything else, so a closure, native, generator or future inside a list crosses through the tree | `intrinsics.cpp:231-249`; `data_job.h:113-115` | Stage 0 (races today) |
| B11 | A host's `opts.env` becomes the process's global env without `extend()`; the `intrinsics_context` behind it holds a mutable `watches` map and `proc` | `stackless_evaluator.cpp:52-53, 66`; `intrinsics.cpp:379, 396`; `intrinsics.h:139-159` | Stage 4 only (Stage 3 checks it before a move) |
| B12 | Quoted literals alias the program's AST; generators are shared values that own an evaluator | `stackless_evaluator.cpp:975-979`; `generator.h:30-45` | Stage 1 (an AST handed to another group) |
| B13 | `state-watch` points the whole scheduler's `watch_root_` at the caller's chroot, from inside a step; settings, charging and watch polling read it | `intrinsics.cpp:384`; `async_scheduler.cpp:44-57, 641-647` | Stage 0 (a bug today) |
| B14 | The state tree hands out raw node pointers; `state-delete` sweeps the whole root | `state.cpp:1334-1354`; `intrinsics.cpp:183-194`; `state.h:153-159` | Stage 0 (races today) |
| B15 | signals2 subscribers run on the writing thread | `state.h:308-331` | Stage 1 (a group off the host thread) |
| B16 | The scheduler's base builtins env is unfrozen | `async_scheduler.cpp:17-18`; `builtins.cpp:855` | Stage 1 (lightweight groups share it) |
| B17 | Non-atomic stop flags; `exec_coordinator` calls `pause`/`resume`/`kill`/`send_signal` from bus threads | `async_scheduler.h:260`; `scheduler.cpp:462, 475`; `exec_coordinator.cpp:1045-1071` | Stage 0 (races today) |
| B18 | `async_call::outcome()` changes the scheduler, so two awaiters on two threads race | `async_host.cpp:109-113` -> `async_scheduler.cpp:569-588` | Stage 0 (a future cannot leave its group) |
| B19 | Completions wake no one; hosts poll | `async_scheduler.cpp:516-556`; `pycvc_exec.cpp:648` | fixed by `perf/sched`; Stage 2 extends it |
| B20 | `park_forbidden_scope` is per thread, so it would not follow a step onto a worker | `stackless_evaluator.cpp:379, 463-467` | Stage 4 only |
| B21 | A step can block its thread: an inline kernel, or `call->wait` where the process can't park | `intrinsics.cpp:537-542`; `async_host.cpp:432-480` | Stage 2 (a blocked worker) |
| B22 | Host natives that expect the host thread: Ariadne's action intrinsic providers, cvcGL media and stream verbs | `ariadne.cpp:1660-1662`; `src/cvcGL/ariadne/media_verbs.cpp`, `stream_verbs.cpp` | Stage 1 |
| B23 | The app background pool starts a thread per task, probes keys in O(K), never erases entries, and stalls then hangs past its size | `app.cpp:594-623`, `742-753`, `780-788`, `1075-1095` | fixed by `perf/async` |
| B24 | `computePool().parallel_for` runs one fan-out at a time | `thread_pool.cpp:170` | fixed by `perf/async` |
| B25 | Refcount traffic on shared read-only objects (a shared AST, the global class dicts) bounces cache lines | `stackless_evaluator.cpp:912`; `exceptions.cpp:158` | Stage 1 (measured) |
| B26 | `math.random` is `thread_local`; `print` lines from several threads interleave | `stdlib.cpp:1279`; `builtins.cpp:688-707` | Stage 1 |
| B27 | Spawned children get the bare base env, with no intrinsics, no chroot and no owner, so they cannot `msg-send`, touch the tree or report a result | `intrinsics.cpp:420-431` -> `stackless_evaluator.cpp:53, 66`; `builtins.cpp:855-938`; intrinsics come only from `register_intrinsics` (`intrinsics.cpp:1062`) | Stage 1; its single-scheduler part landed with the locks track's L1b |
| B28 | `(fork)` forks `ctx->pid`, which hosts leave at -1 or 0, not the running process; a forked child does not inherit `owner` | `intrinsics.cpp:437`; `ariadne.cpp:1645-1660`; `pycvc_exec.cpp:416`; `async_scheduler.cpp:957-976` | Stage 0, or the locks track's L1 if that lands first (a bug today) |
| B29 | With several documents Ariadne pumps the shared scheduler once per document per frame, so `wake_awaiting` runs D times a frame and "an await crosses exactly one frame" does not hold | `ariadne.cpp:2021-2023`, `1694-1697` | Stage 1. The `wake_awaiting` half is fixed: it now runs once per app frame however many documents pump (`Runtime::Impl::starts_frame`) |
| B30 | Host posting and async-function sites are bound to the app scheduler and host, not to the scheduler that runs the program | `app_runtime.cpp:96-101`; `net_intrinsics.cpp:268-276`; `stream/stream.cpp:132-148, 238`; `ariadne.cpp:1843, 1967` | Stage 1 |
| B31 | Envs capture a concrete scheduler and host: `ictx->sched` is a raw pointer (`intrinsics_context::sched`, `intrinsics.h:180`), and `register_async_fn`'s natives capture `&host` (`async_host.cpp:966-985`). A process moved to another scheduler would call the old one from another thread | as listed | Stage 3 (moving a process) |
| B32 | Pids are per scheduler (`next_pid_`, `async_scheduler.h:794`), so several schedulers reuse pids; `restore(process_ptr)` re-pids a process and clears its receive state | `async_scheduler::restore`, `async_scheduler.cpp:2049-2087` | Stage 1 (pids), Stage 3 (moves) |

B27 to B29 are not threading bugs, but every model needs them fixed. Without B27, a DSL program
cannot start useful parallel work in any model, because a spawned child can neither message nor
report. Today the only parallelism a host can get is from programs it submits itself.

The table shows why groups are cheaper than one scheduler on N threads. Eight of the 32 blockers
(B1-B4, B8, B9, B11, B20) are "Stage 4 only": they cannot occur while one thread at a time steps a
scheduler. They are also the ones whose fixes would put new concurrent code in the step path.

### 2.4 What the single-thread tracks already change

These branches, and the locks track, are in progress. The stages below build on them and do not
repeat their work.

| Branch | What it does | Blockers it settles |
|---|---|---|
| `perf/sched` | A process table with a run queue, a timer heap and waiter indexes, in both schedulers. One clock reading a step. One ingress drain a step, an atomic flag when empty. The evaluator step called directly, with no coroutine frames. `wait_for_work(deadline)`, woken by posts, completions and timers. Watch polling only when the tree changed (an atomic counter fed by the root's change signals). pycvc's `Exec` waits for work instead of sleeping 1 ms | B19; the O(P log P) selection; the per-step ingress mutex |
| `perf/async` | Persistent background-pool workers, with anonymous tasks and no thread per task. A fix for the stall and hang. Concurrent `parallel_for` fan-outs side by side. Less per-call work in `async_host` | B23, B24 |
| `perf/eval` | Cheaper steps: special forms by switch, a closure body built once, call scopes recycled per thread, one hash per lookup | none; a faster step makes per-pump costs relatively larger |
| locks track ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) L0-L3, built, on `perf/sched`, `perf/eval` and `perf/async`) | Atomic single-node natives. `with-lock` on tree paths, a lock home per scheduler, lock waits as a process-table wait kind. The spawn context on one scheduler (B27's first part, L1b). `set-priority`, `get-priority`, the policy from `state_exec.policy`, priority inheritance. One app lock manager, under one mutex in shared mode (`state_exec.locks.threading`), shared by every scheduler and thread (L3): several homes, each with a lock port whose posts end its scheduler's `wait_for_work` or `idle_wait`; pycvc's `Exec`s and Ariadne's `init:` lane on the app's manager | B28 (L1); B27's single-scheduler part (L1b). Stage 1 extends L1b's spawn context to groups and gives each group a lock home over the app's manager (4.19) |

`perf/eval` recycles call scopes in a per-thread cache. A scope is returned to the cache of the
thread that drops it, and is reused only by that thread. Under groups, a scope is dropped only by
the thread pumping its group, so a group that changes threads just fills a different thread's cache.
Nothing is shared.

### 2.5 Measured costs

| Measure | Value | Scenario |
|---|---|---|
| A bare stackless step | 86 ns (`arith_loop`), 104 ns (`fib`) | `eval.*` stackless |
| A scheduled step, sync | 249 ns (`arith_loop`), 263 ns (`fib`) | `sched.single.*` |
| A scheduled step, async | 456 ns (`arith_loop`), 470 ns (`fib`) | `sched.single.*` |
| Step cost against processes held | sync 234 ns at p=1, 21.8 us at p=1000; async 420 ns, 24.0 us | `sched.scaling` |
| Message round trip, no bystanders | sync 85 us, async 95 us (`full5`); 23-64 us (`full6`) | `msg.pingpong` |
| Message round trip, 1000 parked bystanders | sync 1.94 ms, async 1.99 ms | `msg.pingpong` |
| Thread-safe ingress | about 46k messages/s from 1 posting thread, 61k from 4 | `msg.ingress` |
| An unrelated step with 8 calls in flight | about 25 us with the tree read of the rate, about 1 us without | `async.inflight_tax` |

- **Profile.** The first sampled profile of a sync step shows about 20% of the time in clock reads
  and about 21% in `malloc`.
- **Scheduler overhead.** The scheduler costs 2.5x (sync) to 4.5x (async) a bare step. `perf/sched`
  removes most of the async excess: the per-step selection, the per-step ingress mutex, the two
  coroutine frames and two of the clock reads. Its own measurements will replace these anchors.

**Independent schedulers, one per thread** (`mt.independent`). Each thread has one stackless
evaluator and default env, and nothing is shared. This is the shape of the chosen design, and the
ceiling for any design on this machine.

| Threads | fib, AST per thread | fib, one shared AST | raise/catch, per thread | raise/catch, shared |
|---|---|---|---|---|
| 2 | 1.39x | 1.42x | 1.91x | 1.80x |
| 4 | 2.64x | 2.63x | 3.16x | 2.67x |
| 8 | 4.45x | 3.76x | 4.46x | 5.13x |

- **Per-thread slowdown.** At 8 threads one fib thread ran at 3857 ns/iter against 2379 alone, 1.62x
  slower. The causes are E-cores (two of the eight threads ended on a lower efficiency class), the
  lower all-core clock, and the allocator (16.5 allocations per fib iteration).
- **A shared AST costs about 15%** at 8 threads, because its control blocks' refcounts ping-pong
  between cores. That is why groups parse per process.
- **The raise/catch rows** show no class-dict contention signal: shared is 5.13x against private
  4.46x. But the single-thread reference for that program ranged from 16.9 to 48.0 us/iter within
  the run, so one rep cannot rule contention in or out.

So about 4.5x at 8 threads is this machine's ceiling, whatever the scheduler does. A homogeneous
many-core server should do better.

## 3. The options and the decision

### 3.1 The options

Five proposals were written, each from one angle. Two more options frame them.

**A. One scheduler, N workers, over heap domains** (`proposal-shared-scheduler.md`).
- **Structure:**
  - One `async_scheduler` with N worker threads; the host thread is worker 0.
  - The unit of scheduling is a *heap domain*: the processes allowed to share mutable values (a
    fork family, the processes of one host env). By default each spawned or submitted process is
    its own domain.
  - A worker claims a domain with a CAS and runs a slice of it. Cross-domain kill, pause, signal and
    delivery become requests on the target domain's MPSC inbox. Pid, channel and timer tables are
    sharded.
  - The collector runs per domain at the owner's slice boundary, so there is no stop-the-world.
- **For:**
  - It has one pid space, one channel table and one host API, and balances dynamically.
  - Its race handling is the most explicit of the five: seq-numbered waiters with a re-send rule, an
    atomic pop-or-register receive, a kill flag checked every step, release only by the owner.
  - It is the only proposal that noticed spawned children have no intrinsics (B27).
- **Against:**
  - About 2-3k lines of new concurrent engine sit at the core, with a high-risk phase; MSVC has no
    TSan.
  - Its release path ("CAS running -> idle, or -> queued if the inbox is non-empty") can lose a
    wakeup without a post-release re-check.
  - By default it gives Ariadne and pycvc 1.0x, and two scheduler code paths live side by side.
- **Judges' corrections:**
  - `state-data-set` refuses only a top-level callable (B10), so generators do not "stay in a
    domain".
  - Its `msg.pingpong` figures came from `full6`, not `full5`.
  - The root-mutex claim holds only for unchrooted contexts: `apply_chroot` points Ariadne walks
    at the chroot node (`intrinsics.cpp:1134`).

**B. Sharded executors: one `async_scheduler` per thread, with handoff**
(`proposal-per-thread-schedulers.md`).
- **Structure:**
  - N unchanged schedulers, one per pinned thread.
  - Groups (a document, a fork family, an env family, a spawned process) are placed on a shard.
  - Every cross-shard effect is a command through the ingress.
  - A `shard_router : scheduler_base` resolves the current shard through a thread-local, so envs do
    not capture a concrete scheduler.
  - Pids encode their origin shard. Channels have home shards, with a subscribe, deliver and
    requeue protocol.
  - Group migration and stealing of ready singleton processes come late.
- **For:**
  - N=1 is exactly today, and the step path takes no lock.
  - It found two real defects: with several documents every `Runtime::drain` pumps the shared
    scheduler (B29), and `state-watch` redirects the scheduler's watch root (B13).
  - It is the only proposal that spells out thread-local resolution of the scheduler and host
    (B31).
- **Against:**
  - The whole cross-shard protocol must land before any host benefits: 5-7 weeks at high risk.
  - Shards are pinned until a late phase.
  - Its idle loop publishes idle and then waits without re-checking, which can lose a wakeup.
  - A migrated parked process keeps its remote subscription at the old shard, so it hangs until its
    timeout.
- **Judges' corrections:** spawned children "safe to place anywhere" cannot message (B27), and
  `make_copy_job` does not refuse nested closures (B10).

**C. BEAM-style SMP: per-worker run queues, isolated per-process heaps** (`proposal-beam-style.md`).
- **Structure:**
  - One logical scheduler with per-worker run queues, stealing and wake-on-waker.
  - Slices of K steps play the part of BEAM's reductions.
  - Every mutable object is reachable from one process only. fork deep-copies the reachable heap,
    and `state-data-set` copies closures with their environments.
  - Cross-process operations are signals, and each process has its own cycle registry.
- **For:**
  - It has the finest balancing and the largest single-thread win: slices with one clock read per
    16 steps.
  - It contributes good mechanisms: adaptive helper wake, separate dirty CPU and I/O pools, a
    long-schedule monitor, and `on_complete` on the host thread.
  - It is the only proposal whose copy walk closes the nested-callable hole (B10).
- **Against:**
  - Its isolation changes are always on, even at one worker: fork becomes an O(heap) deep copy, and
    shared host envs are refused at submit.
  - That buys little, because fork already fails in both real hosts (B28).
  - Forked children made by `clone_state` still share one `intrinsics_context`, whose `watches` map
    and `next_watch_id` they mutate (`intrinsics.cpp:379, 396`), so the isolation is incomplete.
  - Its receive is not specified as atomic, and nothing prevents a process being enqueued twice.
  - It has the largest new core of the five.
- **Judges' corrections:** "workers=1 is exactly today" contradicts its own always-on changes, and
  intrinsic natives are not immutable (`msg-send` updates `ctx->proc->message_count`,
  `intrinsics.cpp:986-989`).

**D. Share-nothing isolates ("places")** (`proposal-isolates.md`).
- **Structure:**
  - Several complete runtimes, one per worker. Each isolate has a scheduler, env, async host,
    registry, RNG and control ingress.
  - Isolate 0 is today's scheduler, driven as today.
  - Work moves to a worker isolate only when asked: `spawn-isolate`, `execute_options.isolate`, or
    an auto-spawn setting.
  - Values crossing isolates are structured-cloned: closures, natives and generators are refused.
  - A group facade gives global pids and routes control and channels: a home isolate per channel,
    remote subscriptions, a bounce when a waiter is gone.
  - M:N isolates with stealing come late.
- **For:**
  - It has the strongest default compatibility: nothing moves unless asked.
  - It is the only proposal that states the wake protocol (set the flag, signal, re-check before
    waiting) and bounds the ingress with a sender-visible error.
  - Host natives are default-deny on workers (a NameError, never a race).
  - `kill_owner` is broadcast and acknowledged before Ariadne frees the contexts the intrinsics
    point at.
  - A deterministic mode runs every isolate on one thread with seeded RNGs.
- **Against:**
  - Nothing parallelizes by default.
  - Balancing is per isolate only; a process moves only by a codec transfer, and the codec omits the
    inbox, watches and pending signals (`state_value_codec.h:66-71`).
  - The cross-isolate channel protocol is new distributed code.
- **Judges' corrections:**
  - Pids `(isolate << 22) | local` collide: `next_pid_` is unbounded, so isolate 0 reaches isolate
    1's range after 4,194,303 processes, about 19 hours at one Ariadne action per frame at 60 fps.
  - Plain `spawn` is "the natural unit to place" only once spawned children have intrinsics (B27).
  - Its 1-2 us in-isolate message estimate contradicts the measured 23-95 us round trip, so a
    cross-isolate hop is a small fraction of today's cost, not a multiple of it.

**E. Groups first: isolated schedulers on a shared worker pool, grown in stages**
(`proposal-incremental.md`).
- **Structure:**
  - The unit is an *execution group*: one `async_scheduler` with its own async host, env and cycle
    registry, stepped by one thread at a time under a pump token. It belongs to one document, one
    `Exec`, one coordinator job or one isolated spawn.
  - Groups run on a shared pool in stages:
    - Stage 0 fixes the shared hazards, which also makes today's multi-`Exec` use safe.
    - Stage 1 is a fork-join pool pumping groups once per frame or batch, with the cycle registry
      moved from the thread to the scheduler.
    - Stage 2 is continuous pumping with wakeups, plus a router for cross-group messages.
    - Stage 3 adds isolated spawns and process moves between groups.
    - Stage 4, maybe never, is option A inside one group.
- **For:**
  - It adds the fewest new concurrent protocols. The current-process, map, kill, deliver and
    `release_if_idle` blockers are avoided by construction rather than rewritten.
  - It has the strongest test oracle: each group must match its solo run bit for bit.
  - Its first stage fixes races that exist today.
  - Its scaling estimate is the best supported, because `mt.independent` measured exactly this
    shape.
  - Every stage ships alone, with default behaviour unchanged.
- **Against:**
  - The user's goal of programs scheduled in one DSL scheduler running in parallel arrives late
    (Stage 3).
  - Its Stage 3 move keeps envs whose intrinsics and async natives point at the old group (B31),
    and `restore` re-pids the process (B32).
  - Its router forwards only when there is no local receiver, which weakens broadcast. A channel
    with no registered owner stays local, so a send to an app-global channel can miss its receiver.
  - Programs lose cross-document `ps` and `kill`.
- **Judges' corrections:**
  - Its isolated spawn "talks to the parent by channel", but a default env has no `msg-send` (B27).
  - Its `state-data-set` copy does not enforce its own invariant G (B10).

**F. Shared mutable values with per-object locks** (CPython's PEP 703 route). Not written up as a
proposal.
- Every list, dict and environment would get a lock or a lock-free read path, and the collector a
  stop-the-world safepoint.
- PEP 703 measured 5-6% single-thread overhead after years of engineering. Here a step is
  86-104 ns and touches environments on every symbol lookup, so the overhead would be larger. That
  fails goal 4.
- It also keeps every existing race between programs.

**G. Independent schedulers only** (the status quo plus fixes).
- Hosts that want parallelism run one scheduler per thread, as pycvc already allows.
- This is `mt.independent`, and it needs only Stage 0.
- It gives Ariadne documents and DSL programs nothing.
- Under the chosen design it stays available, and Stage 0 makes it safe.

### 3.2 Scores

Each judge scored all five proposals 1-10 on five axes and checked their claims against the source.
The axes are correctness and safety, performance and scaling, cost and risk (higher is cheaper and
safer), compatibility, and testability. Each cell gives the total, then the five axis scores in
that order.

| Proposal | Judge 1 | Judge 2 | Judge 3 | Sum | Ranked first by |
|---|---|---|---|---|---|
| E. groups first (incremental) | 39 (8/6/8/8/9) | 39 (8/6/8/8/9) | 41 (8/6/9/9/9) | **119** | all three |
| D. isolates | 35 (7/6/6/8/8) | 35 (8/5/6/8/8) | 37 (8/6/7/8/8) | 107 | none |
| B. sharded per-thread schedulers | 32 (6/7/5/6/8) | 35 (7/7/5/8/8) | 33 (7/7/5/6/8) | 100 | none |
| A. shared scheduler over heap domains | 33 (7/8/4/7/7) | 32 (6/8/4/7/7) | 30 (6/7/4/6/7) | 95 | none |
| C. BEAM-style isolation | 28 (5/9/3/4/7) | 27 (5/8/3/4/7) | 28 (6/8/3/4/7) | 83 | none |

Judge 3's list of ideas to graft was cut short in the copy this synthesis received, after its first
item. Its scores, strengths, weaknesses and factual errors for all five arrived complete. Its first
graft agrees with judges 1 and 2: a structured clone at every crossing.

### 3.3 The decision: E, groups first

The verdict is unanimous: all three judges ranked E first. For every judge it scored highest, or
tied for highest, on every axis except performance.

**Why E.**
1. **It avoids the hardest blockers instead of rewriting them.** A group is today's scheduler,
   stepped by one thread at a time. B1-B4, B8, B9, B11 and B20 cannot occur. The only new
   concurrent code before Stage 4 is:
   - a pump token and a group state word (section 4.4);
   - a fork-join pool and, later, a ready queue of groups;
   - a router that posts into the existing thread-safe ingress.
2. **Its scaling claim rests on a measurement, not a model.** `mt.independent` is groups with
   nothing between them, and it reached 4.45x at 8 threads.
3. **The realistic gains are host-level anyway.**
   - Spawned children cannot message or report in any model until B27 is fixed.
   - An `Exec`'s programs share `impl_->env` (`pycvc_exec.cpp:565`), so one `Exec` is one domain
     in every model.
   - Every model defaults Ariadne to host affinity.
   - What parallelizes soonest is independent host-submitted work: several `Exec`s, batches,
     several documents, coordinator jobs. E delivers that in Stage 1, after about 5-6 weeks
     including Stage 0. Option A needs about 8-11 weeks of high-risk engine work first.
4. **It has the best oracle.** Each group must match its solo single-thread run (results, step
   counts, exit status, tracked objects), at any worker count and under forced worker changes. No
   other model can state its correctness that simply.
5. **The finer models stay reachable.** The proposals converge on one structure: a domain of
   processes that share data, never touched by two threads at once.
   - E's Stage 2 pool of groups is A's slice-claimed domains, with the domain promoted to a full
     scheduler.
   - B in deterministic mode is E with fixed placement.
   - D's M:N phase is E's Stage 2 with explicit placement.
   - The real differences are whether a domain is a full scheduler or a lightweight sub-scheduler,
     and how messages cross. E answers "a full scheduler, through the existing ingress" first, and
     keeps A's design in reserve as Stage 4 (section 4.16) for single groups that turn out to be
     DSL-bound.

**What E gives up, and how this design narrows it.**
- **DSL programs get parallelism in Stage 3.** It comes through `spawn-isolated`, not through plain
  `spawn` or `fork` inside one scheduler. Stage 1 already fixes B27, so in-group spawned children
  are useful, and Stage 3 places them on other groups.
- **One document or one `Exec` program gets 1.0x** until it uses `spawn-isolated`, or Ariadne's
  opt-in parallel actions (Stage 3), or Stage 4. The same is true of every option by default.
- **Cross-group messages pay an ingress hop.** It costs about 0.5-1 us plus a wake when the target
  is idle, against today's measured 23-95 us in-scheduler round trip. Chatty processes belong in
  one group.

**Why the first draft chose A, and why that no longer holds.** The first draft compared A, B and C
only, where A and B tied. With D and E judged, every judge placed A fourth or lower, below two
models that avoid A's new engine.
- The single-thread work in `perf/sched` also removes much of what made A attractive. A's per-step
  savings were no coroutine frames, no per-step ingress lock, no per-step scans and fewer clock
  reads, and `perf/sched` delivers them to every scheduler.
- What A uniquely adds is parallelism inside one group, at the cost of a new concurrent core. That
  is Stage 4.

### 3.4 Grafts from the other proposals

| From | Idea | Where |
|---|---|---|
| A (and all judges) | Decide the spawn environment now: a spawned child gets an intrinsics context and the parent's chroot, owner and channel policy, through a host callback | Stage 1, 4.15 |
| C (all judges) | An isolating copy at every crossing between groups. Lists and dicts are copied; closures, natives, generators, environments and futures are refused at any depth (D's structured clone) rather than deep-copied (C's choice; Q3) | Stage 0 for `state-data-set`; Stage 1-3 for posts and arguments; 4.3 |
| B | The current group resolved through a thread-local, not through captured pointers: `intrinsics_context::sched` may point at a group-relative forwarder, and async natives resolve their host the same way | Stage 3, 4.15 |
| B | One pump per frame across every Runtime: `drain_begin`, one app pump, `drain_end` | Stage 1, 4.12 |
| B | A per-watch root instead of `set_watch_root` from a step | Stage 0, 4.8 |
| B | Lightweight groups: one process-wide frozen builtins scope that each group extends, instead of a default env of about 150 allocations per group | Stage 1, 4.2 |
| D | Default-deny host natives in groups pumped off the host thread: a NameError, never a silent race | Stage 1, 4.9 |
| D | The wake protocol stated explicitly (set the flag, signal, re-check before waiting); bounded cross-group ingress with a sender-visible error | Stage 2, 4.4, 4.6 |
| D | `kill_owner` acknowledged by every group before Ariadne frees the contexts its intrinsics point at | Stage 2, 4.5 |
| D | Deterministic mode: every group on one thread in a fixed rotation, with seeded random streams per group | Stage 1, 4.4 |
| D | A pinned handle for the chroot node in the intrinsics context | Stage 0, 4.8 |
| A | Seq-numbered remote waiters, and a re-send to the channel's home when a delivery finds its waiter gone | Stage 2, 4.6 |
| A | `finish_async_call` idempotent (an atomic `closed`); `exec_coordinator`'s control through a queue | Stage 0, 4.9 |
| A | Stage 4's design, should it ever be built: step context, domain inboxes, kill flag, per-domain registries collected at the owner's slice boundary with no stop-the-world, and the notified bit on release that fixes A's lost wakeup | 4.16 |
| C | Slices: guards, thread-local setup and a timestamp once per run of K steps, a clock read every 16 steps. Built single-threaded, as its own stage, after `perf/sched` | Stage S, 4.4 |
| C | Adaptive helper wake: small frames pump inline on the host thread and never pay a cross-thread wake | Stage 1, 4.4 |
| C | Separate CPU and blocking kernel pools, sized together with the group workers; a long-step monitor | Stage 2, 4.9 |
| C | `on_complete` callbacks of groups pumped off the host thread run on the host thread after the join | Stage 1, 4.9 |
| C | An explicit 8 MiB stack for worker threads; line-atomic `print` | Stage 1, 4.1, 4.11 |
| new | One pid source per pool, so pids stay unique across groups and a moved process keeps its pid (fixes D's pid collision and E's remap table) | Stage 1, 4.5 |
| new | A per-frame wall deadline across all groups, so a frame stays bounded when there are more groups than threads | Stage 1, 4.10 |

**Considered and not taken.**
- **C's always-on deep-copying fork and env-owner refusal.** Under groups, fork families and shared
  envs stay inside one group and need no change. `(fork)` is fixed as a bug instead (B28).
- **D's pid encoding.** It collides (section 3.1); one pid source per pool replaces it.
- **B's hash-homed app-global channels.** Hashing makes every app-global channel a remote one for
  most groups. This design homes them at the pool's group 0 instead (section 4.6).
- **C's deferred notification sink**, which queues signals2 emissions from workers and replays them
  on the host thread:
  - It delays a group's own watch events by a pump, which breaks the per-group oracle.
  - It changes `cvc::state` core.
  - It reorders notifications against host writes.
  - Host affinity plus an audit of subscribers is used instead (4.8). The sink is reconsidered only
    if the audit leaves most documents on the host thread (Q7).
- **Per-receiver envelopes and fork deep copies always on** (A, C, D). Within a group today's
  sharing is legal, so these wait for Stage 4, where several threads step one group.

## 4. The design

### 4.1 Threading model

```
host thread    pumps group 0 (the app scheduler, or an Exec's) and every host-affinity group;
               takes part in each fork-join pump as worker 0
worker 1..N    persistent threads of app::exec_pool(); each pumps one group at a time
kernel pools   the app's background pool and lanes (perf/async), shared by every group
```

**An execution group** (`exec_group`, `exec_group.h`; Stage 1a) is:
- one `async_scheduler`, whose global env extends a base env (4.2);
- its own async host, built on first use (`exec_group::host()`);
- its own cycle registry and `math.random` stream, which its scheduler binds (4.7, 4.10);
- its options (`exec_group::options`): a name, an owner tag, an affinity (`any` or `host`), the
  app, a watch root, the base env and an optional `math.random` seed.

**The pump token.** A group is pumped by at most one thread at a time.
- `exec_group::pump(budget)` is the driver sequence `Exec` runs: `drain_ingress`, `wake_awaiting`,
  then `sync_run_steps(budget.steps, budget.seconds)`. A `pump_budget` holds the steps and the
  seconds (infinity: no time limit). The `pump_result` gives the steps the pump took, the processes
  `wake_awaiting` woke, and whether a C++ exception escaped it (the pool then fails the group,
  4.17).
- The token is the group's scheduler's pump owner: an atomic thread id on the scheduler, held
  through `async_scheduler::pump_owner_scope` (S1-Q4). `pump()` takes it by a compare-and-swap from
  unset, with acquire, and releases it with a release store. That handoff is the release/acquire
  edge a scheduler needs when it changes threads (the audit's model (c)). A pump that finds the
  token held by another thread is a bug of the pool or the host: a debug build asserts, and the
  pump throws the pump-owner error below.
- The owner's rule is "no owner, or me". A `pump_owner_scope` takes an unset owner, nests inside a
  scope of the same thread, and restores what it found. Against another thread's owner its
  constructor throws `std::runtime_error` "scheduler: another thread is pumping it"
  (`kPumpedElsewhereError`, `scheduler.h`). The sync `scheduler` has the same owner. Each driver
  holds one while it drives: a group's pump (the pool takes the token per pump), pycvc's
  `Exec::run` until it returns, and pycvc's raw pump calls, per call (4.12). `pumped_elsewhere()`
  tells any thread, in one relaxed load, whether another thread holds it.
- Debug builds, and release builds run with `CVC_EXEC_VERIFY=1`, check the rule in both
  schedulers' public mutators (`execute`, `kill`, the async `kill_owner`, `pause`, `resume`,
  `send_signal`, `fork`, `set_priority`, `set_priority_checked`, `set_priority_floor`, `reap`,
  `restore`, `register_watch_handler`, `set_watch_root`): a call while another thread holds the
  owner prints the error and aborts, since it is a host's race. `post_message`, `post_control`,
  `stop` and `is_running` are thread-safe and unchecked.

**The pump scope.** Nothing is kept per thread: what a group's work has in force is in its
scheduler's evaluation context (`evaluation_context()`, an `exec_context`), which its steps run in
and its natives get (`call_args::context()`). A pump sets the group there
(`exec_group::current(ctx)`), and marks itself as the group's pumping thread
(`exec_group::pumping_here()`). The group's cycle registry (4.7) and random stream (4.10) are in
it too: a scheduler given a registry or a stream (`set_cycle_registry`, `set_random_stream`) puts
what it was given in its evaluation context once, so whoever drives a group's scheduler tracks
into its registry: the pool, `cvc::pump_exec_frame`, `wait_sliced_job`, `Exec::run` or pycvc's raw
calls. A scheduler given neither tracks into its evaluator's own registry and draws from the stdlib
registry's own stream. Two groups (two apps' too) pumped on one thread, in turn or one inside a
native of the other's, each see only their own.

**The pool** (`exec_pool`, `exec_pool.h`; one per app, `app::exec_pool()`, built at its first call
like `exec_scheduler()`, 4.12):
- **Size.** `pool_options::threads` persistent workers besides the calling thread.
  - 0 (the default) means every pump runs inline on the calling thread, which is today's
    behaviour and the only mode in single-threaded wasm.
  - `auto` (`pool_options::auto_threads`) means the logical CPUs in the highest efficiency class
    minus one with `cpu_set::performance` (Q8), and `hardware_concurrency() - 1` with
    `cpu_set::all`. Every count is clamped (4.14), and `threads()` and `stats()` report the
    workers running.
  - Workers pump only over a shared lock manager (S1-Q1, 4.13).
- **Workers** are `boost::thread`s created with an explicit 8 MiB stack
  (`boost::thread::attributes::set_stack_size`; a `std::thread` cannot be given one). The
  native-stack guard computes its bound per thread (`native_stack.cpp`), and deep natives need the
  room `kNativeStackReserve` assumes (`data_job.h`). Each worker applies the process's thread class
  at its start (`detail::apply_process_class_here`, as the background pool's workers do) and opts
  in to the collection of its own cycle registry at its exit (4.7). That registry should stay
  empty, since a group's objects go to the group's registry: a debug build asserts it at the
  worker's exit.
- **Placement** (`cpu_placement.h`, shared with the bench's `--pin`). Worker i goes on CPU i of
  `placement_cpus(placement)`, and a worker beyond the list floats: CPU sets on Windows (resolved
  at run time; processor group 0), `sched_setaffinity` on Linux (efficiency classes from
  `cpu_capacity`, or the hybrid `cpu_core` list), nothing on macOS or Emscripten. The list puts the
  faster class first; within each class, the first logical CPU of every physical core, then their
  SMT siblings, so the first workers never share a core, with the core logical CPU 0 is on (where
  most interrupts land) after the others; last of all comes the driver's CPU, a performance core
  off CPU 0's, which `pin_current_thread(-1)` (the bench's `--pin auto`) takes, so a pool with
  fewer workers than CPUs never uses it. `cpu_set::performance` takes the highest efficiency class
  only; with `cpu_set::all`, P-core workers take groups from the front of the LPT list and E-core
  workers from the back (4.4).
- **Thread class** (`pool_options::worker_class`, built in S2c; `exec_group::options::thread_class`
  is declared for the locks track's L4 and still not applied, S2-Q13). `pool_options::worker_class`
  (`background`, `utility` or `normal`; default `normal`, never above; the tree's
  `state_exec.worker_class`, 4.13) sets each worker's OS priority through
  `set_current_thread_class` ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 7.6), once, as the
  worker starts and after the process class (`detail::apply_process_class_here`), so it is the
  class the workers run at. The calling thread keeps its own: the pool never changes a host's
  class. It is best effort: the constructor waits for every worker to report, then notes once (in
  `take_notes`, which `app::exec_pool` logs) that the workers run at the class, or on how many of
  them the OS refused it; `normal` changes and notes nothing. Per-group classes are not built
  (S2-Q13): a group's `thread_class` would apply while that group is pumped, and a worker would
  switch only when the class changes. On Linux an unprivileged thread cannot raise its nice value
  back, so a shared worker would be demoted for a group only when raising back is known to work
  (`CAP_SYS_NICE`, or `RLIMIT_NICE` allowing 0); otherwise per-group classes would apply only to
  dedicated workers, and groups with a lower class would be pinned to workers already at that
  class. On macOS, `utility` and `background` steer workers to E-cores, against Q8. No DSL
  intrinsic reaches it.
- **Lifetime.** Workers never start or stop per task. `~exec_pool` stops them after their current
  pumps; the pool owns no group (4.17).

**Two pool modes.**
- **Fork-join** (Stage 1; Ariadne's mode and `ExecPool`'s):
  - `pump_all(groups, budget, deadline)` pumps each group once, in parallel. The caller pumps the
    host-affinity groups itself and helps with the rest. It returns when all are done (4.4).
  - Outside a `pump_all` no worker touches any group, and no token is held. Host code (sweeps,
    `get_process_info`, `reap`, `kill_owner`) runs as today, between pumps.
  - Render never overlaps a pump, so it stays a pure reader ([`docs/ARIADNE.md`](ARIADNE.md)
    section 3).
- **Continuous** (Stage 2, built in S2a; C++ embedders, then Stage 3's spawn groups and the
  coordinator's job groups, S2-Q6):
  - Attached groups are pumped whenever they have work, a pump on the pool's budget at a time
    (section 4.4).
  - A host call that touches a group's scheduler takes the token (`with_group`), or goes through a
    thread-safe post (`post_message`, `post_control`).

### 4.2 Groups

**Who makes a group.**

| Group | Made by | Affinity |
|---|---|---|
| Group 0 | `app::exec_scheduler()` itself; for pycvc, each plain `Exec`'s private scheduler. Neither is an `exec_group`: each has its own registry and random stream, which its scheduler binds (the app's in `app::exec_group0_state`, declared before the scheduler and its async host so it goes after both; an `Exec`'s in its `ExecImpl`, before its scheduler and envs), and `app::exec_pump_frame()` pumps the app's as a host-affinity group (4.12) | host |
| A host's group | a C++ host: `exec_group(options)`, pumped by `app.exec_pool().pump_all(...)`, or registered as a frame group (`app::register_frame_group`) for `exec_pump_frame` (Stage 1a), or attached (`exec_pool::attach`, S2a) | as its options say |
| An `ExecPool` group | `pycvc.ExecPool` (Stage 1a): one per pooled `Exec`, owned by it | `any` |
| A document group | an Ariadne `Runtime` whose document `ariadne.exec.isolate_documents` isolates (Stage 1b, 4.12), registered as a frame group | `host` when the document's env holds a `host_only` native or its host declared a thread-affine prefix at, above or under its prefix (4.8); else `any` |
| A job group | an `exec_coordinator` with a pool attached (`attach_pool`; Stage 2, built in S2c; 4.12): k shared job groups in a spawn set (`drive::attached`) under the owner `coordinator:<node_id>`, made at the attach, and a group of its own for a job submitted with `job_group::own`, destroyed once the job ended and was reaped | `any` |
| A spawn group | a host's spawn set (`cvc::spawn_set`, `inc/cvc/core/spawn_set.h`; Stage 3, built in S3b, S3-Q3; 4.12), where its owner's `spawn-isolated` children run: all its groups made at once when the host opts in (Ariadne's `ariadne.exec.spawn_groups: k` for an isolated `any` document, pycvc's `ExecPool(spawn_groups=k)` per pooled `Exec`, a C++ embedder's own set; `groups` 0 is the pool's threads, at least 1), each named `<owner>.spawn.<i>`, with the owner's tag, no prefix and `island` false (4.6), driven as the host drives its own groups (`frame`, `listed` or `attached`), and destroyed by the set; the pool owns none | `any` |
| An action group | an Ariadne `Runtime` whose isolated `any` document has `ariadne.exec.parallel_actions: k` (Stage 3, built in S3d; 4.12): k of them, made beside the document group in `ensure_placement` and retired with it, each with the Runtime's owner, no prefix and `island` false (4.6), registered as a frame group | `any` |

**What a group shares with other groups.** Only frozen or immutable data:
- the frozen stdlib scope;
- the process-wide frozen builtins scope (below);
- the 19 built-in exception class dicts, read-only since Stage 0 (5 item 1);
- strings, numbers and bytes, which the variant holds by value (`types.h:154-155`);
- read-only `data_object` payloads ([`docs/STATE_EXEC_EXCEPTIONS.md`](STATE_EXEC_EXCEPTIONS.md)
  3.7);
- the state tree, through its own locks (section 4.8);
- the app's lock manager (`app::lock_manager()`), synchronized internally by one mutex in shared
  mode (4.19);
- the app's pid source (4.5);
- the kernel pools.

**Lightweight groups** (B16, built in Stage 1a). A scheduler built the old way makes its own
`make_default_environment()`, about 150 allocations (`flood.small env=own`).
- `frozen_builtins(app)` (`builtins.h`) builds that default environment once per app, in an app
  slot, and freezes it (`environment::frozen`, so a `set` on it throws). It keeps a stdlib scope of
  its own as its outer. Its natives are safe on any thread: `print` takes stdout's own lock,
  `generator`, `next` and `collect` reach the bound registry and the step's data scope,
  `math.random` the bound stream (4.10), and `random-token` the OS generator.
- A group's scheduler is built with `async_scheduler(policy, base)`, whose global env is
  `environment::extend(base)`: `options::base` when the host gives one, else
  `frozen_builtins(app)` (a group with no app freezes a default environment of its own).
  A program's `set` binds in its process's own run env, so nothing a program writes reaches the
  base. A base several groups share must be frozen, as `frozen_builtins(app)` is: a `set` of a name
  bound in an unfrozen base writes it there, from whichever thread pumps the group. An unfrozen
  base that one group owns is allowed (the bench's `driver=group base=own` passes one), so nothing
  refuses it; the rule is documented, not checked.
- Hosts keep registering their own natives into envs of their own over the base, as pycvc's
  pooled `Exec`s do (`natives` is `extend(frozen_builtins(app))`).
- Only `exec_group`s and pooled `Exec`s use the frozen base. The app scheduler, a plain `Exec`,
  Ariadne's action envs and every bare scheduler keep their own default environments, so no
  existing host changes.

**Teardown.** `~exec_group`, in this order, each step catching and logging what it throws (the
destructor never throws):
1. takes the token, waiting for a pump in progress (no pool holds a group's token outside a
   `pump_all`), then closes its lock port (`async_scheduler::close_lock_port`, which closes the
   home's port only if it has one), so no lock post lands from here on, and none calls `wake(g)`
   on a dying group in Stage 2 (4.19; [`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 9.2). A
   test hook runs here (`options::teardown_hook_for_test`, GL-2);
2. kills every process that has not finished, which settles its async calls as cancelled;
3. shuts its async host down, if it built one, waiting for kernels in flight, as `~Exec` does;
4. purges the group's entries from the host-call queue of the `pump_all` it belongs to, unrun,
   waiting for one its caller is running (4.9);
5. reaps every process.

Then its members go in reverse order: the async host, the scheduler and its envs, and last the
registry, whose deleter collects it under its own binding and frees it (4.7). A group is not
destroyed inside a `pump_all` that holds it, nor from a `host_proxied` body or a deferred
`on_complete` callback (debug assertions; a body destroying its own group stays undefined in a
release build). Destroying a group from inside its own pump, from a native or an inline callback
of its own process (`pumping_here()` is true), aborts in every build, since the
teardown would free the scheduler under its run loop (`ExecGroupDeathTest`).
An app's groups are destroyed by their owners before the app: `~app` asserts that none is left
(`detail::live_groups`), then stops the pool, before its async host shuts down and its background
pool, on which the groups' kernels ran, closes (4.17).

### 4.3 Ownership and values

**Invariant G.** A list, dict, unfrozen environment, closure, generator, async-call future or
deep-data job's held value is reachable from the processes of one group only.
- Anything reachable from two groups is frozen, immutable by type, or a read-only `data_object`.
- Inside a group, sharing is exactly today's: fork's shared frames, the aliased broadcast
  envelope, a host env used as the global env, generators. One thread at a time steps the group,
  so this is safe.

**The isolating copy.** `make_copy_job`'s default mode (`copy_mode::share`) is not an isolation
boundary: it copies lists and dicts and shares everything else. Stage 0 added an isolating mode,
`make_copy_job(v, copy_mode::isolate, who)` (`data_job.cpp`, `copy_walk`). It is D's structured
clone:
- strings, bytes, numbers, symbols and nil are values, so they are copied as values;
- lists and dicts are deep-copied, keeping their sharing and cycles, as the share mode's copy
  does;
- an ordinary `data_object` is shared, under its read-only contract. A volume or a mesh, which a
  program can write to (`v[x, y, z] <- 1`, volume_value.h; `m["points"][i] <- p`, mesh_value.h),
  gets an object of its own that shares the payload; whichever side writes first copies the payload
  (of a mesh, the array it writes) before it does (`own_object`). A view of a mesh's array
  (`m["points"]`) goes with the copy's mesh, so the two stay one;
- a built-in exception class dict is shared, in both modes: it is read-only (5 item 1). So a
  built-in exception's instance is copied and keeps its class. A restored exception's built-in
  class is the built-in dict again (the codec relinks it), so it is shared too;
- anything that runs code or holds a process's state raises `runtime_error`, at any depth,
  naming the crossing and the kind: "`who`: cannot store a `kind`" ("an" before a vowel), plus
  " (nested in a list)" or " (nested in a dict)" below the root, for example "state-data-set:
  cannot store a closure (nested in a list)". The kinds are `closure`, `native function`,
  `generator`, `future` (a future's dict or its `async_call` handle), `lock form` (`with-lock`'s
  form, which holds its context's raw pointer), `lock wait` (a lock wait's handle), and `object
  instance` (S0-Q4) in this mode. An object instance is known by its shape, the one `defclass`
  and `make_exception` build: a dict whose first key is `__class__`, holding a dict whose first
  key is `__name__` and which is not a built-in class. Any other dict is data, a `__class__` key
  or not. An environment is reachable only through a closure or generator, so it needs no kind of
  its own. This replaced `state-data-set`'s check of a top-level callable.
- `state-data-set` copies in a mode of its own, `copy_mode::store` (DI-3): the isolating copy,
  except that an object instance is stored by its class's names. Its fields are copied, and its
  `__class__` becomes a class dict of names only (`{"__name__": "P", "__super__": {...}}` down
  the chain, ending at the root or at a shared built-in class), one per class per stored value;
  methods, natives and class-level fields are left behind. A class whose name is not a string,
  whose `__super__` is a dict that is not a class, or whose chain loops, is still refused as an
  object instance. `spawn-isolated`'s `args` keep
  `copy_mode::isolate`, which refuses instances (DI-7). `state-data-get` reads with
  `make_read_copy_job` (DI-1..DI-6): the share-mode copy, except that every instance it meets is
  rebuilt with the reader's class of its most-derived name, looked up from the frame that calls
  `state-data-get` (`exec_context::call_env`, which the stackless evaluator sets for each native
  call), if that class's chain of names is the stored one, and otherwise becomes a plain dict whose
  `__class__` is the chain of names as a list of strings. No constructor or `init` runs. The
  lookup runs in the reader's own steps, on its thread: a process with data work in flight cannot
  move (S3-Q7).
- The copy runs as a sliced data job, charged to the process that makes it, as async arguments
  are (3.7). A refusal in any slice throws before anything is written. The memo of the lists and
  dicts already copied holds each source until the copy ends, in both modes, so a list another
  process drops between two slices cannot be taken for a new one allocated at its address.

**Where values cross a group boundary, and what crosses.**

| Crossing | What happens | Stage |
|---|---|---|
| `state-data-set` | stores an isolating copy, an object instance by its class's names (DI-3); `state-data-get` keeps its copy on the way out (`intrinsic_state_data_get`, a share-mode copy that rebuilds each instance with the reader's class, DI-1..DI-6) | 0 (built); instances: the data-channel item (built) |
| A host `post_message` to another group | the host hands the value over (moved in); the router makes an isolating copy for each extra receiving group | 1-2 |
| A cross-group `msg-send` | the payload is a string, bytes, another immutable value, or a list or dict freshly decoded from the CBOR the send makes for the state bus (`intrinsic_msg_send`), which nothing else holds; a closure, native function, generator or host object is refused; each receiving group gets a fresh 4-entry envelope | 2 |
| `execute(value_t)` into a group | `exec_group::execute` copies the AST's lists and dicts, keeping their sharing, since `quote` returns the AST's own node; it copies always, as the caller's reference is always there (4.12). `async_scheduler::execute` is unchanged. Scripts are read inside their process already | 1a (built) |
| `ExecPool.run_all` inputs and results | strings in; results rendered as strings, as `Exec.run` renders them | 1a (built) |
| `spawn-isolated` arguments | isolating copy | 3 |
| Async arguments and results | already copied (3.7) | today |
| A process moved between groups | allowed only when the isolation walk (below) proves it shares nothing; the process itself is moved, not copied (4.15) | 3 (the walk and the move built in S3a; movable processes come with S3b's `spawn-isolated`) |

**Locks are not values.** A lock is named by a path string, and its holds live in the app's lock
manager, so no lock object crosses a boundary and invariant G is unaffected. The grant a
`with-lock` binds with `:as` is a plain dict in the holder's group.

**Why refusal and not copying closures.** C copies a closure with its environment. That copy has to
decide what to do with an environment chain that reaches the group's global env or a host env, and
with the natives inside, which capture an `intrinsics_context` (B11, B31).
- The old top-level refusal's reasoning applies at every depth: a stored callable can outlive what
  it captures, and it is an invocation channel around an allowlist (`intrinsic_state_data_set`'s
  comment).
- A nested closure in stored data was a hole, not a feature.
- Closures are refused, not copied (Q3).
- **Object instances** were refused for the same reason (S0-Q4): a user class's methods are
  closures over the environment `defclass` ran in, so an instance carries the writer's live
  environment inside its class dict. With two pycvc `Exec`s on one app, B could read A's stored
  instance and call its methods against A's environment, with no state write, emit or watch.
  Sharing a class dict needs a read-only dict whose methods hold nothing mutable, as the built-in
  classes are (5 item 1); a user class is neither. So no class dict crosses: since the
  data-channel roadmap item (DI-1..DI-7, 2026-12-06) `state-data-set` stores an instance as its
  fields and its class's chain of names, and `state-data-get` rebuilds it with the reader's own
  class of that name, so the methods that run are the reader's, in the reader's environment
  (`docs/STATE_EXEC_DEVELOPER_GUIDE.md`, "The data channel"). `spawn-isolated`'s `args` still
  refuse an instance.

**The isolation walk** (Stage 3, built in S3a, S3-Q2; `check_isolated`, under "The isolation
walk" in `heap.h`, whose comment is its contract). It asks whether a set of processes, taken
together, holds anything something outside them holds too. A move asks it of one process (4.15);
Stage M's family snapshot (MC.6) will ask it of a family.
- **Members** share one scheduler. The walk reads use counts without holding anything, so it runs
  synchronously, on the thread holding that scheduler's token, between steps, with no member
  stepping (asserted): under invariant G nothing else touches the counts. A member given twice
  counts once.
- **The roots** of a member are what `process_edges` walks (its evaluator state, inbox, exit code,
  signal handlers, saved stack and result, watch handlers), plus `exit_exception`,
  `state.uncaught`, `state.converted`, the forms of a script still being read, and the options'
  `extra_roots` (values counted as the members' own: pending messages on their keys, host holders a
  restore rebuilds). It follows the collector's edges (`node_edges`): bindings and outer scopes,
  closures' scopes and bodies, list elements, dict values, a generator's scope and state (with the
  same extra fields), and the class dicts the `defclass` natives capture.
- **Skipped:** frozen environments (`env_edge`), so a mutable value bound in a frozen scope goes
  unchecked (`Walk.WK10_FrozenScopesHoldNoMutables` checks that `make_default_environment()`'s and
  `frozen_builtins(app)`'s bindings hold no list or dict); the built-in class dicts, known by
  address (read-only, 5 item 1); and ordinary `data_object`s, read-only by contract, whose counts
  race across threads, so they are never compared. A volume or a mesh is not skipped: it is
  counted, and refused as `shared`, like a list.
- **`counts` mode** (a move's): every non-frozen env, list, dict, closure and generator the members
  reach must have a `use_count()` equal to its references from the members' roots, the extra roots
  and each other. More owners: `shared`, held outside (by another process, the host, a pending
  message, a garbage cycle not yet collected). Fewer: the heap changed under the walk, which its
  caller rules out; refused as `shared`, and with verification on (below) it prints the counts and
  aborts.
- **`reach` mode** (MC.6's): it marks what the members reach, then walks the `outsiders` (other
  processes) and `outsider_values`, and reports the first node both reach, naming the outsider's
  pid. Holders that are not processes (a host's env, an Ariadne `ActionContext`) don't refuse,
  since the codec copies values. The outsiders' walk is not capped: its cost is their heap.
- **Refused whatever the mode:** a future whose call has an owner, a lock wait, an
  `evaluator_method` native (it applies its method on the evaluator that made it), and a lock form
  something outside the members holds (counted like a node in both modes), as `refused_kind`; data
  work, a non-empty release backlog and an `on_complete`, as `opaque`, before anything is walked
  (a generator's own data work or backlog likewise, where it is met); an inline call's future,
  where it is met, as `opaque` "inline future": the call keeps its outcome and hands that same
  value to every await of any handle to it, so another process may hold the outcome with no handle
  the walk could count (a member that kept an outcome the call still holds is `shared` already);
  in `counts` with `check_keep_alive` (the default), a `keep_alive` with more owners than the
  members holding it, as `opaque` "keep_alive".
- **What it cannot see:** a native's captures (other than `defclass`'s), what an
  `exception_ptr` holds (`exit_original`, `converted_original`; an exception whose fields hold a
  value also reachable elsewhere over-counts it, a false refusal), and what `keep_alive` holds,
  which is checked by its count only. A false accept is possible only through these, which is why
  movability is a flag set when the process is made (`process::rebind`, 4.15) and checked before
  the walk.
- **The verdicts:** `isolated`, `shared`, `refused_kind`, `opaque`, and `too_large` when the members
  reach more than `max_nodes` (2^20 by default, 0 for no cap; kind "heap"). The report names the
  kind ("env", "list", "dict", "closure", "generator", "lock form", "future", "inline future",
  "lock wait", "evaluator method", "data work", ...), the member whose roots reach it (-1 when
  only the extra roots do), the outsider in `reach`, the nodes walked, and a path; `message()`
  reads "move: pid 12 shares a list (global_env.acc[3])". With a census asked for and an
  `isolated` verdict, the census keeps the nodes walked, holding no owner of them, for
  `take_tracking` (4.7); a refusal leaves it empty.
- **The path** is rebuilt by a second, breadth-first pass, only on a refusal: a root's name
  (`global_env`, `result`, `root_expr`, `frame 2 env`, `macro 'm'`, `inbox[0]`, `exit_code`,
  `signal handler 'x'`, `saved frame 0 ...`, `saved_result`, `watch handler 3`, `exit_exception`,
  `uncaught`, `converted`, `reading[i]`, `extra_roots[1]`), then one step per edge: `.name` for a
  binding or a dict key, `[i]` for a list element, `.(outer)`, a closure's `.(env)`, `.(body)[i]`
  and `.(body)`, a generator's `.(global_env)` and `.(state)` followed by a root's name. It is a
  shortest route; of equal ones, the first in the roots' order above, so a scope that is both the
  global env and frame 0's is named through `global_env`.
- **Its cost** is O(nodes + edges reachable), about 40-60 bytes a node, capped by `max_nodes`.

**Debug enforcement** (`CVC_EXEC_VERIFY=1`, and always in a debug build; Stage 1 builds the pump
owner's check, 4.1, and S3a the walk's):
- every move's detach walks the process first (4.15), with verification on or not; a walk that
  finds fewer owners than references aborts under verification;
- a spawn entry's movable child is walked as the target creates it (S3-Q15), and one that is not
  isolated prints the walk's message and aborts. S3b's spawn sets post the spawn entries (4.15); a
  process a host makes movable through `execute` is not walked there;
- the verify pump hook (built in S3b, S3b.3; S3-Q15; `exec_group::pump`): while the group's
  scheduler verifies (`verifies_pump_owner()`: a debug build, or `CVC_EXEC_VERIFY`) or in a TSan
  build, every 1000th pump walks each movable process of the group on its own (`counts` mode, no
  census), between steps under the token (`async_scheduler::movable_processes`, S3b's one edit to
  `async_scheduler.*`). The walk itself aborts on an impossible count under verification (fewer
  owners than references, above). Any other refusal is counted and the first one logged through
  the app, never asserted: two processes of one group may share a value legitimately (a
  broadcast's envelope, a value a host gave both, a fork's frames). In a TSan build the hook's use
  is TSan itself, whose reads race any thread that touches a movable process's values from
  another group. Off, it costs one test of a bool per pump. `detail::verify_walk_counts(group)`
  reads its counts, for tests (`Groups.S3bI_TheVerifyHookWalksMovableProcesses`);
- deferred (S3-Q15): tagging every compound value posted across a boundary with its source group,
  so that a second posting of the same object asserts. A whole group is never walked: it is
  `shared` by design (host holders, `keep_alive`, broadcast envelopes).

### 4.4 Scheduling and balancing

**Inside a group.** Today's policy, on `perf/sched`'s run queue. The round-robin and priority
orders are unchanged. The policy is chosen when the scheduler is built (`state_exec.policy`), the
run queue keys on a process's effective priority (its base, or a lock-inheritance boost), and
`set-priority` re-levels at once ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 6.2, 7.3).

**Stage S: slices** (built in `perf/threaded-ss`, `async_scheduler::set_slice`; the plan is
`threaded-impl/S2.md`, S2-Q12 and S2-Q17). Optional and single-threaded.
- A *run* is up to `slice_steps` consecutive steps of one process, BEAM's reductions: one pick
  (`step_once`'s drain, watch poll and pick), then that process's steps on one step's guards,
  clock reading and accounting.
- **Settings**, each winning over the next:
  - `async_scheduler::set_slice(steps, seconds)`, or either half alone, `set_slice_steps(steps)`
    and `set_slice_seconds(seconds)`, each winning over its tree setting from then on;
    `exec_group::options::slice_steps` and `slice_seconds` call the half they give, so the tree's
    other setting still applies; `slice_steps()` and `slice_seconds()` read the values in force;
  - the tree's `state_exec.slice_steps` and `state_exec.slice_seconds`, under the scheduler's watch
    root, read when a run loop starts if a setting under `state_exec` may have changed
    (`settings_changes`), each unless it was set on the scheduler. A value that is not a whole
    number above 0 (steps), or not a number read strictly (seconds: `"2ms"` is refused), leaves the
    one in force; seconds of 0 or less mean 1 ms; a key missing, deleted or empty gives the
    default below;
  - `CVC_EXEC_SLICE_STEPS`, read whenever a scheduler is made, with no process-wide copy, so a whole
    suite runs at 256 unchanged;
  - else 1. `slice_seconds` defaults to 1 ms, since a data step costs 0.05-0.4 ms; set infinite,
    runs end on steps alone.
  - They live on `async_scheduler`, not `scheduler_base`. The sync scheduler, which ignores
    `max_step_time` already, is unchanged.
- **`slice_steps = 1`**, the default (Q10), is today's loop exactly: `run_loop` takes `step_once`,
  untouched. Above 1 it takes `step_run`, whose run lives in `execute_process_step` behind
  `max_run > 1`, so the step body is shared. A run counts charged steps, `run_loop`'s rule since
  #1117 (an engine's `ScriptSlice` or an inline async call charges more than its one step), clipped
  to what is left of the run loop's step budget. `step()` and `sync_step()` stay one step.
- **What ends a run:**
  - at every step: a park or any other status change (the end, a self or slot kill, a pause);
    `max_steps` and the message limits, which stay exact; a post from another thread (the ingress flag, or the lock
    port's), so a posted kill lands within one step; a stop; a reap; a process made ready at a
    strictly better priority level, or the runner re-levelled to a worse one
    (`process_table::begin_run` and `preempted`, raised in the enqueue and in `update`), so under
    a priority policy the best level is run within one step (the lowest-pid tie-break within a
    level is not kept: a runner goes on while a lower pid at its own level becomes ready); a
    pending signal or watch event;
  - at one clock reading after the run's steps 2, 4, 8 and 16, then every 16th step (so a run of
    costly data steps is read early; "the 16-step readings" below): past `slice_seconds`, only
    when the run loop has a time budget, so a run on steps alone (deterministic mode, a steps-only
    pump) stays deterministic; the run loop's time budget, which holds the pump deadline, each
    reading charging it as the steps since its last check (`time_budget::spent(now, checks)`), as
    one step a pick would; the process's time; a due timer; a due charge of an async call in flight
    (`next_call_charge` from the run's pick: the call's timeout, or the 1 ms charge beat of a
    process with a step or time limit), not a call merely in flight.
- **Limits and accounting.**
  - The deadline guard is armed once per run, with the process's time left, and the alloc guard
    once per run. The guard is checked only inside a native's long loop (`eval_deadline_check`):
    `step_now` checks no deadline between steps, so the guard does not bound a run of plain steps.
    `max_time` ends a run at the 16-step readings instead, both halves of it: a process whose first
    half ran out since its run began ends the run (its CPU is charged from the next pick), and one
    charging CPU ends it once the run's CPU so far, capped as at its end, would reach the second
    half. The pump deadline is not in the guard either, since a guard that fires kills; the run
    loop's time budget is checked at the readings.
  - A process with `max_step_time` (Ariadne residents, `ariadne.cpp:1792`) keeps one step a pick,
    so its guard stays per step. So does one with `max_memory` (Ariadne actions): its heap is
    measured and charged step by step (`heap_after_step`), and a run would let a short action
    allocate past its budget before any measurement began
    (`AriadneHeap.AnActionsLiveValuesCountAgainstItsBudget`). A heap accounting per run, so
    actions gain too, is a follow-up.
  - CPU time is charged at the run's end, each step's cap (`max_time / 32`) scaled by the steps
    run.
  - The run's seconds are split over its steps' kinds (eval, read, data) by count.
  - Its steps count in the scheduler's total and toward the 64-step cycle check.
- A contended `with-lock` parks, which ends the run. An uncontended one does not, so a lock holder
  may run a whole run.
- **Against this design's first text** (S2.md section 0, rows 1-6):
  - The guards were already armed only when limits need them, and the registry and stream were
    bound per entry, not per step. So a run saves the clock read, `add_step_time`'s atomic, the
    drain, watch poll and pick, and bookkeeping, not guard arming or thread-local setup.
  - The pump deadline is not folded into the deadline guard, but checked at the 16-step readings.
  - CPU is charged at the run's end with a scaled cap, and read at the 16-step readings while the
    process charges it.
  - A run counts charged steps, not picks.
  - Runs also end on posts and on a better priority level.
  - The setting lives on `async_scheduler`, not `scheduler_base`, and the sync scheduler is
    unchanged.
- **The gain.** The spike (SS.0) measured 46% fewer ns/step at 256 than at 1 on `sched.single`: a
  geomean over 17 points, ratios 0.37-0.82, on a loaded machine (S2.md section 11). It is a
  single-thread gain for every group, independent of the pool.
- **Semantics** at `slice_steps > 1` are section 5's item 16: the interleaving changes, and each
  process's step count does not. `Groups.OC01` pins `slice_steps` 1, since it asserts round robin's
  completion order.

**Stage 1: fork-join across groups** (built in Stage 1a, `exec_pool::pump_all`).
- **Order.** `pump_all` orders groups longest-last-pump first (LPT), which approximates the
  shortest makespan; groups skipped by the last deadline go first, and ties go by creation order.
  With `priority_weights` on (S2c, S2-Q13), a tie in the last pump's time goes first to the group
  with the better `best_runnable` as it last published it (4.5), a group with none runnable last,
  and only then by creation order; with the weights off the order is Stage 1's. At threads 0, and
  in deterministic mode, every group is pumped on the caller in creation order (4.14).
- **Execution.** Workers and the caller take groups from one mutex-guarded list per `pump_all`
  call. The caller pumps the host-affinity groups first, in creation order, and the groups on a
  single-mode lock manager with them (4.13), then helps. The pool's mutex is the handoff edge. A
  group belongs to one `pump_all` at a time (asserted); calls from several threads share the
  workers, each with its own list, host-call queue and accounting (S1-Q11), a helper woken for a
  call serves that call, and each caller services only its own queue (4.9).
- **Skipped groups first.** A group the last deadline skipped goes first. One the caller pumps
  starts even before `host_first`, `exec_pump_frame`'s group 0 (4.12): at threads 0, a
  host-affinity one, and in the threaded path when no helper was woken; otherwise the helpers take
  it beside group 0. So a busy group 0 delays a frame group by one frame at most (4.10). A group
  the deadline short-changed counts as skipped too (4.10).
- **Each group keeps its own pump budget** (section 4.10). The frame's DSL time becomes the maximum
  over workers instead of the sum.
- **Adaptive helper wake** (C's graft). Helpers are woken only when they would pay for themselves:
  - Waking a parked thread costs about 5-20 us on Windows.
  - If the groups' last pumps took less than `inline_below` in total (default 100 us), the caller
    pumps them all inline and no helper is woken. A group never pumped counts as 0 s, so the first
    frame of a fresh set of groups wakes none.
  - Otherwise the caller wakes one helper per group beyond the one it takes, up to the pool size.
    Each woken helper wakes the next only if work remains. `stats().helper_wakes` counts a wake
    when it is made.
  - A typical Ariadne frame (one or two short actions and a few parked residents) therefore never
    wakes a helper.
- **`CVC_EXEC_FORCE_MOVE=1`** (read when a pool is built) gives each group to a thread other than
  the one that pumped it last, every pump, waking a helper per group up to the pool's size. A
  caller left with only groups it pumped last hands them to the workers and waits for them no
  longer than the call's deadline (in waits of at most a second, so a far deadline is never handed
  to the condition variable whole), then skips those no worker started; a worker that reaches the
  call past its deadline skips its groups and tells the caller. Before Stage 1b's fix that worker
  told no one, and under load a frame (`exec_pump_frame`, an isolated document's `drain()`) could
  wait for ever (`ExecPool.AForceMovedCallEndsAtItsDeadline`).

**Stage 2: continuous pumping** (S2a, built in `perf/threaded-s2a`; the plan is
`threaded-impl/S2.md`, S2-Q2 to S2-Q6, S2-Q13 and S2-Q15). A host `attach`es a group to the pool
(`exec_pool::attach`, 4.12), and from then on the group is pumped whenever it has work and its host
does not hold it, with no frame barrier. With nothing attached the pool is Stage 1's. This text
first said `wake(g)` after any post, a release reading `wants_pump()`, an eventcount over
`WaitOnAddress` or a futex, the pool reading each idle group's earliest timer, and weights on;
S2.md section 0 (rows 7-12) records why each was built otherwise, as below.
- **The notifier** (S2-Q2). Every post reaches `wake(g)` through a notifier inside the group's
  scheduler's `detail::wakeup` (`wakeup::set_notifier`, `async_scheduler::set_wake_notifier`),
  which `attach` installs and `detach` clears. While one is installed, `wakeup::notify()` calls it
  instead of signalling, under the wakeup's own small notifier lock, and `notify_work` calls
  `notify()` on every post (`post_message`, `post_async_completion`, `post_control`, under the
  ingress mutex), not only while a `wait_for_work` waits. The lock port shares the scheduler's
  wakeup and notifies under its `mu_` already, so lock posts (grants, relevels) reach the notifier
  with no change to `lock_home.*` or `lock_manager.*`; a lock home made lazily mid-pump gets it
  too. The lock order is the host's state, then an ingress mutex or a port's `mu_`, then the
  notifier lock, then the pool's ready-queue mutex Q, and the pool never posts, installs or clears
  a notifier while it holds Q. Clearing a notifier waits for a call in progress and none starts
  after, so no wake reaches a group after its detach. A scheduler with a notifier installed is
  never waited on through its own `wait_for_work` (asserted on its blocking path). With none
  installed, a post reads one atomic more than before.
- **The group state word** (`group_pool_link::state`, S2-Q4), the Akka and CAF mailbox pattern,
  has four bits:
  - `scheduled`: in a ready queue, or being pumped;
  - `notified`: work arrived since the pump began;
  - `pumping`: a worker, or the attaching thread, pumps it (a flag; the token says which thread);
  - `detaching`: its detach or teardown has begun.

  Beside it the pool keeps three facts per group under Q: `queued` (in the ready queue, a worker's
  `next` slot or its attaching thread's ready list), `host_held` (the host thread holding the
  token, for a `with_group` or a host body) and `deferred` (popped while held). With the four bits
  alone a host's release could not tell a group still queued from one a worker popped and left,
  and would queue it twice. The transitions are frozen in `exec_group.h`'s comment on
  `group_pool_link`, amended from PL-1's model (below); in short:
- **`wake(g)`**, the notifier, on the posting thread: `old = fetch_or(scheduled | notified)`. If
  `old` had `scheduled` or `detaching`, done. Else, under Q, unless `detaching` is set by now,
  queue `g`, then outside Q wake one parked worker (or the attaching thread, for a group only it
  pumps). Exactly one caller sees the transition, so a group is never queued twice.
- **A worker** pops `g` under Q and sets `pumping` in the same step. A `detaching` group is
  dropped; one a host holds is left `notified` and `deferred` (its host's release queues it again)
  while the worker takes the next. Then, with no lock: clear `notified`, take the token, which
  nothing else holds now, pump once on the pool's budget (`pool_options::pump_steps`, 20000, and
  `pump_seconds`, 2 ms of the group's own time: a `pump_budget`), release the token.
- **The release** reads the pump's `pump_result`, never the scheduler: `wants_pump()` reads state
  only the pump owner may read (S2.md section 0, row 8). The pump fills it under the token from its
  run loop's end (`async_scheduler::run_report`, computed only while a notifier is installed):
  `runnable` (its budget ran out with a process ready), `next_deadline` (the earliest work no post
  announces: a timer, a timed receive's or a lock wait's deadline, a call's timeout or charge beat,
  the collection falling due (4.7), the frame beat), `deadline_precise`, `best_runnable` and
  `awaiting_frame`. Under Q it clears `pumping`; a failed pump goes to 4.17; then, after the hold
  handoff (below), if `runnable` or the deadline is due it queues `g` again; else it CASes the word
  from exactly `scheduled` to 0, and only if that succeeds files `next_deadline` in the pool's
  timer heap. A failed CAS (a post set `notified` during the pump) queues `g` again, so a post that
  races the release is never lost: the re-check that A's release and B's idle loop lacked.
- **The ready queue** is one heap under Q, by virtual time (the pump time a group consumed), then
  creation order. A woken group's virtual time is clamped up to a monotone floor less one pump
  (S2-Q13): the floor is the virtual time of the last group popped (CFS's `min_vruntime`), the
  slack `pump_seconds` (2 ms when pumps have no time limit), so a long-idle group gets no credit
  with which to starve the busy ones, weights or not. Q is taken about once per pump per worker, so
  per-worker deques with stealing are not needed at group granularity; they stay a later option if
  `mt.groups.flood` shows contention.
- **Weights ship off** (S2-Q13; built in S2c). With `pool_options::priority_weights` (the tree's
  `state_exec.groups.priority_weights`, 4.13) a pump advances its group's virtual time by
  `seconds * 1024 / weight` instead of its seconds. The thread that pumped the group computes the
  weight right after the pump (`pump_weight`): under a priority policy, the CFS weight
  (`detail::weight_of`: 1024 at 0, about 1.25x per step) of that pump's own `best_runnable`
  (`process_table::best_runnable()`, the best effective priority among its ready processes, lock
  boosts included, as the run loop's end left it), so a group holding a -10 process gets about 9x
  the pump share of a nice-0 group and none starves. A round-robin group, a failed pump and a pump
  that left nothing runnable keep 1024. No weight is kept between pumps: the clamp at a wake and the
  queue's order are in virtual time alone. `priority_weights` is false by default, so a group's
  virtual time is its pump time, unweighted; turning it on is a one-line change, made once
  `prio.groups_weighted` passes in a quiet window (6.3).
- **Locality.** A group a worker's pump wakes (a cross-group message, a lock grant) goes into that
  worker's one-entry `next` slot, Go's `runnext`, so a request-and-reply pair of groups stays on
  one core while the waker is about to go idle. The slot is bypassed after 3 consecutive uses
  (Tokio's fairness valve). When no worker spins, the wake also wakes a parked worker, which takes
  the slot if the waker has not come back to it (Go's `wakep`), so a woken group never waits out
  its waker's whole pump while others park; a worker that blocks on a waiting host body hands its
  slot's group on.
- **Parking** (S2-Q3): an eventcount made of an atomic epoch and one `detail::wakeup` per worker,
  not `WaitOnAddress` or a futex (whose timeouts follow the system tick on Windows unless
  `timeBeginPeriod` is raised). An idle worker spins about 20 us watching the epoch, without Q,
  then prepares under Q (it lists itself as parked and notes the epoch), re-checks, and commits to
  its wakeup unless the epoch moved; a waker moves the epoch and notifies a listed worker, whose
  wakeup keeps the notification, so a wake between a worker's last look and its sleep is never
  lost (D's graft). A wake goes to no worker while one spins (the spinner sees the epoch, as
  Tokio's searching worker does), else to a parked one (a P-core first; under `force_move`, one
  that did not pump the group last). A worker that pops while more groups are queued wakes one
  more. With no group attached for them, workers wait on Stage 1's condition variable as before.
- **Timers.** A group publishes its next deadline at each pump (above), and the release files it
  only when the group goes idle: in the workers' timer heap, or, for a group its attaching thread
  pumps, in that thread's own heap, which its `wait_for_work` waits for. One parked worker, the
  timer keeper, waits for the workers' heap's earliest entry; the others park untimed, and a worker
  about to pump makes a parked one keeper when the heap has none. A wait is precise (the
  high-resolution timer, which spins up to 0.6 ms on Windows) only for a sleeper's or a timed
  wait's deadline (`deadline_precise`), as `wait_for_work`'s rule is; the call-charge beat, the
  collection and the frame beat are coarse, so workers do not spin 0.6 ms of every millisecond. A
  due entry wakes its group, unless it is detaching or detached. An entry a later wake made stale
  is skipped, and a heap is rebuilt without its stale entries once they outnumber its live ones.
- **Frame waiters** (`yield_frame`, `(await <value>)`) count as a coarse timer at now + 1 ms
  (S2-Q4), as `Exec.run` and `run_all` beat, so a frame-yielding process never spins a worker; the
  pump's `wake_awaiting` gives them their frame. Deterministic mode replaces the beat with the
  host's next `pump_host` (below).
- **Groups pumped by their attaching thread only** (S2-Q4): a host-affinity group, one on a
  single-mode lock manager (`caller_only`), and every attached group of a pool with no workers or
  in deterministic mode (4.14). Their wake goes to that thread's ready list and wakes the thread,
  never a worker, and it pumps them in `pump_host`, each once on the pool's budget as a worker
  would; `wait_for_work` waits for one to be queued or fall due.
- **`force_move`** (`pool_options::force_move`, or `CVC_EXEC_FORCE_MOVE=1`) works in continuous
  mode too: each pump goes to a worker other than the one that pumped the group last
  (`stats().moves` counts the continuous pumps on another thread than the group's last), a group
  waiting at most one pump for another worker while all the others are busy. The bench's
  `mt.groups.move` compares two pools that differ only in it.
- **The host thread** of an attached group is its attaching thread (S2-Q5; 4.9): it runs the
  group's host-queue entries (`host_proxied` bodies, deferred `on_complete` callbacks), finishes
  its failure (`take_failed`, 4.17), and touches the group only under its token (`with_group`,
  4.12), since a worker may pump it at any time. A worker that pops a group a host holds leaves it
  `notified` and `deferred`, and the host's release queues it again; when no pop was deferred the
  release takes `wake(g)`'s transition, since what ran under the token (a submit, a kill, a resume)
  posts nothing.
- **The hold handoff and its give-back.** A worker that queues its group again and pops it in the
  same critical section (the `next` slot) would keep a host waiting in `with_group` off a busy
  group for good (CT-3 took 359 s before the handoff). So a release, before it chooses between
  queueing and idling, hands `host_held` to a host waiting to hold the group now, on its behalf: a
  `with_group` linked on it as waiting, else its attaching thread inside `pump_host` or
  `wait_for_work` with host entries for it, and not running an entry or pumping a group of its own
  then. The pop that follows leaves the group deferred, and the host takes the hold up at its next
  look. A host that is not waiting gets nothing, and the group goes on being pumped: a busy host
  freezes no group. In practice the waiting host is one inside `wait_for_work`: `pump_host` holds
  the pool's mutex from its last look to its exit, and a thread blocked in `with_group`, `detach`
  or a `pump_all` join runs only waiting bodies beside a busy group, its other entries once the
  group idles. An attaching thread that leaves `pump_host`
  or `wait_for_work` with a hold handed to it and not taken up gives it back (`host_held` cleared,
  its waiters notified, and the group queued again if a pop deferred it), and a detach takes such a
  hold back at its first step.
- **Detach and teardown** (S2-Q4): (1) under Q set `detaching`, taking back a handed hold; (2) wait
  for `pumping`, and another thread's hold, to clear, servicing the calling thread's host queue;
  (3) take the token, and the teardown closes the lock port; (4) under Q leave the ready queue, the
  `next` slots, the ready and failed lists and the timer heap, and take the group's entries off its
  attaching thread's host queue; then, outside Q, clear the notifier (waiting for a wake in
  progress), and only then drop the attachment and store 0 in the word; (5) `detach` runs those
  entries and releases the token, while the teardown drops them unrun and then kills, shuts the
  host down, purges and reaps (4.2). So no worker or wake touches a group after its detach, and
  the kills come after it.
- **The model** (PL-1, S2-Q15). `tools/locks_model/state_word.py` checks the word exhaustively at
  bounded counts of posters (ingress and lock posts), workers, the timer, hosts and the attaching
  thread, with a teardown or a detach, for lost wakes, double queueing, a pump of a held group, a
  contended token, starvation (a fair-cycle liveness check) and anything touching the group after
  its detach ([`tools/locks_model/README.md`](../tools/locks_model/README.md), "The state-word
  model"). In S2a.0's first host row it found four bugs (a lost wake when a `with_group` submits,
  two host threads holding at once, `with_group` racing a detach, a detach inside `with_group`) and
  the order of step 4; in the pool's hold handoff, that handing the hold to an attaching thread
  busy outside the pool froze its group, and that handing it only to a waiting host still froze
  one without the give-back. The frozen rows carry every amendment, and with them it finds nothing.
  CTest runs its quick suite (`state_exec_state_word_model_test`), `locks-deep.yml` its deep one.
- **Group moves.** A group pumped by worker 1 now and by worker 3 next is a move. It costs only the
  cache misses of its state, and nothing has to be re-registered, because nothing in a group is tied
  to a thread (section 2.2). Groups move freely in Stage 2; processes move between groups only in
  Stage 3. With more runnable groups than workers a forced move costs that and the heap work; with
  as many workers as groups each forced pump hands the group to an idle worker, and a move then
  measures the OS's wake latency.

**Deterministic mode** (`pool_options::deterministic`, `state_exec.deterministic`, or
`CVC_EXEC_DETERMINISTIC=1`):
- every group is pumped on one thread in a fixed rotation by group creation order (as built:
  `pump_all` pumps them all on its caller, in creation order; attached, its attaching thread pumps
  them in `pump_host`);
- slices are fixed in steps, not time: the frame deadline and the seconds budgets are ignored;
- in continuous mode frames are the host's, not the clock's (S2a; R2b's S-M4): each `pump_host`
  call is one pass, in creation order, over the groups queued when it began, each pumped at most
  once, and a group whose pump left a process waiting for the next frame
  (`pump_result::awaiting_frame`) is due at the next call instead of at the 1 ms beat, as a
  fork-join frame is one `pump_all`. Sleepers and timed waits stay on the wall clock, in both
  modes;
- each group's random stream is seeded from the group's name (a hash), unless it has a seed or has
  drawn already; `exec_pump_frame` pumps group 0 with steps only and no deadline too, and seeds its
  stream from the name "group0";
- cross-group posts are applied in post order, lock wakes and priority relevels included;
- lock grants follow arrival order among conflicting requests, and a deadlock is found when the
  request that closes it blocks, so its victim is fixed by the arrival order
  ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 5.4, 6.1).

The whole multi-group schedule is then reproducible, with the same cross-group semantics as the
threaded modes. The parallel test suites run in this mode first (section 8).

**Hybrid CPUs.** Workers prefer P-cores.
- In fork-join mode the frame waits for its slowest worker, so the heaviest groups by last pump
  time go first, to P-core workers.
- Whether E-cores take part at all is a setting, `state_exec.cpu_set`: `performance` or `all`
  (Q8).

### 4.5 Cross-process operations

**Inside a group:** kill, pause, resume, signal, delivery, `ps`, `inspect` and fork work as
before, but for S2b's owner rule (below): a process with an owner sees and controls only its
owner's processes, in its own group too.

**Pids** (B32; built in Stage 1a). Each app has one pid source, a shared `std::atomic<int>`
(`app::exec_pid_source()`), made with group 0's state and counting from 1. The app scheduler and
every `exec_group` built with that app draw their pids from it from their first pid
(`async_scheduler::set_pid_source`), so the app scheduler's first pid is still 1 when no group
exists.
- Pids stay unique across the whole app, as they are today with one app scheduler, and increase
  within each scheduler in creation order (a group sees only its own). `ps` output and host logs
  keep meaning what they mean.
- Every pid a scheduler issues comes from its source when it has one: `execute`, `fork`, and
  `restore`, which gives the restored process a new pid as before.
- `set_pid_source` refuses a source whose next pid is not above every pid the scheduler has
  issued (`std::invalid_argument`), the rule `process_table::insert` needs (pids increase), and a
  debug build asserts that an insert never replaces a live pid.
- A plain pycvc `Exec`, a bare scheduler and Ariadne's init lane keep counters of their own, so
  their pids still repeat across schedulers.
- The cost is one atomic increment per process created.
- Pids stay `int` (Q11). Every group of an app now draws from one counter, so a long-lived host
  with heavy process churn reaches the wrap after 2^31 processes sooner than one scheduler did;
  that stays a known limit.
- A process moved in Stage 3 keeps its pid.

**The pid directory** (built in S2b, S2b.2; `exec_directory` in
`inc/cvc/state/state_exec/exec_router.h`, the app's at `app::exec_router().directory()`). It maps
each pid of the app to its group (a `group_ref`, the handle 4.6 posts through) and its owner: 64
shards by pid, each a mutex and a map, every read copied out, nothing posted under a shard's lock.
- **Written by the scheduler that issues the pid**, at `execute`, `fork` and `restore`. In Stage 3
  (S3a, 4.15) a spawn entry's is written by its poster, which draws the pid before it posts (a
  refused entry's is erased), and a moved process's is moved to the target
  (`exec_directory::move`, its owner kept) inside the detach's post, before the adopt is pushed: a
  lookup after the move finds the target, and a command posted there queues behind the adopt;
  `pool.info` meanwhile reads the row the detach handed the target (4.15). An entry is erased at
  its reap (a process that reaps itself in its own step, once the step is over; a scheduler's
  destructor erases what was never reaped), except one whose family moved away (Stage M, MC.8),
  which stays until the host forgets it. So a pid is found from its
  creation until its reap, before its group's first publish too, and an ended process not yet
  reaped is still in it. Only a scheduler in an app's routing writes it: group 0 and every
  `exec_group` built with an app (`async_scheduler::set_router`). A plain pycvc `Exec`, a bare
  scheduler and a group with no app write nothing, and their pids are in no directory.
- **Read by** `pool.post_control`, `pool.info`, `pool.kill_owner` (`groups_of(owner)`: the groups
  with a process of the owner, each once, in creation order, group 0 first) and the control
  intrinsics' cross-group half. Ariadne creates about one process per action, so the writes are
  negligible.

**From a host or another thread** (built in S2b, S2b.5). `pool.post_control(pid, cmd)`
(`exec_pool::post_control`, which the app's router serves) posts `cmd` to the group the directory
has `pid` in, through that group's handle.
- `cmd` is any of Stage 0's kinds (`kill`, `pause`, `resume`, `signal`, `set_priority`), each the
  direct call's host path, unchecked, as on one scheduler; the target applies it in its next drain,
  in post order with its messages and router entries (4.6, "The ordered ingress").
- It returns true when the group took it, and the command's `done`, if set, is then called once,
  on the thread that applies it. It returns false, and `done` is never called, for a pid not in the
  directory or a group being torn down (its handle closed), and for a pool built with no app.
- It never blocks, and a command never counts against the ingress cap.
- Stage 0 built the scheduler half: `post_control` on both schedulers (`control_cmd` in
  `scheduler_base.h`: `kill`, `pause`, `resume`, `signal`, `set_priority` and `query`, with an
  optional `done(bool)`), which `exec_coordinator`'s bus threads use (4.12). S2b adds the kind
  `kill_owner` (below), and S2c `set_priority_as`, a program's checked `set-priority` of a pid in
  another group (below): `control_cmd::caller`, a `caller_identity` (the caller's pid, owner, uid
  and floor), says whose change it is, and the target checks it again. The sync scheduler refuses
  it.

**The owner rule** (built in S2b; S2-Q7, S2-Q8; `scheduler_base::control_as`). It decides what a
program's `kill`, `pause`, `resume`, `ps` and `inspect` reach. The caller's owner is the owner of
the process the scheduler is stepping, else of the context's own process, else `""` (a host's
context).
- **Locally**, a caller with owner `""` (an unowned process, a host) sees and controls every
  process of its scheduler, as before. A caller with owner X reaches only X's: `kill`, `pause` and
  `resume` of another owner's pid give `#f`, `ps` lists only X's rows, and `inspect` gives `nil`,
  as for an unknown pid. This carries out Q5 for documents left in group 0, which shared the app
  scheduler's `ps` and `kill` before (S2.md section 0, row 20).
- **Across groups**, only a caller with a non-empty owner reaches anything: a pid the directory has
  in another group with the caller's owner gets the `kill`, `pause` or `resume` posted there (a
  command with no `done`), and the call returns `#t` for "requested", even where the direct call
  would say `#f` (a `pause` of a process that is waiting, say); it lands at the target's next
  drain. Anything else gives `#f`, as an unknown pid does: another owner's pid, any pid for owner
  `""` (which has no rights across groups: S2-Q7), and a group being torn down (its handle refuses
  the post).
- **What the owners are.** An Ariadne Runtime gives every process it starts its owner tag, the
  documents it loads included; a pooled pycvc `Exec` i runs its programs as `pycvc:<prefix>.<i>`
  (S2-Q7); a plain `Exec` and a C++ host's processes have `""` unless the host sets one. Forked and
  spawned children keep their parent's. So one document reaches its own sliced tasks in group 0
  from its isolated group, and one pooled `Exec` reaches none of another's processes.
- **`ps` and `inspect` across groups** (S2c; S3b for `inspect`). An owned caller's `ps` lists its
  own group's rows first, the owner's only, in pid order, then the owner's processes in other
  groups as each group last published them, in pid order (`exec_router::owner_rows`), with the same
  eight keys (`pid`, `name`, `status`, `priority` (the base), `uid`, `steps`, `scope`, `owner`).
  `owner_rows` reads each group of `groups_of(owner)` but the caller's, then the list again, and
  keeps one row per pid the directory still has: the row of the group the directory places it in,
  else the lowest group id's. So a process mid-move is listed once, a reaped one is gone at once, a
  moved-away one (Stage M) is not listed, and one moved twice during the call can be missed. A
  process the directory places in the caller's group that its table lacks yet (moving in) is
  listed from the group's arriving row. Each call walks the directory's shards twice (`groups_of`,
  once a pass), with one group too: a cost S2c's review noted (its N-7) and left for now. An
  unowned caller's `ps` stays local (S2-Q7). Since S3b (S3-Q4) an owned caller's `inspect` of a
  pid its table lacks gives the row another group published for a process of its owner, or an
  ended child's row from its owner's spawn set (4.15), with the fields a row has; S2c adds
  `elapsed_time` (the row's run seconds) and `memory` (the row's; an ended child's is its group's
  count at its end). Its rule is the owner alone, as `ps`'s is; the priority verbs' adds the uid
  (below).
- **Priority across groups** (S2c; S2-Q8; `async_scheduler::set_priority_checked` and
  `get_priority_as`, LG-4). A pid the caller's table lacks is looked up in the directory, never
  `home_of`, and is unknown (`#f` for `set-priority`, nil for `get-priority`) when it has no entry,
  its entry moved away (Stage M; 9.2's D6), its owner is not the caller's, or the caller's
  owner is `""`. Across groups a caller sees a live process of its own owner and its own uid
  (`detail::visible_to` on a `caller_identity`); descent by parent pid is followed only within one
  group's table (9.2's D3). `set-priority` checks the target's published row, when its group
  has published one: a row the caller does not see gives `#f`, and a raise past the worse of the
  target's floor and the caller's raises PermissionError at the caller
  ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 7.2). Otherwise it posts `set_priority_as`
  through the router and returns `#t` for "requested", as `kill` does. A pid with no row yet (made
  since its group's last publish) is posted unchecked here; one on its way into the caller's own
  group is checked against its arriving row, if any, and queues behind its arrival. The target
  checks the change again against its live table at its next drain; a refusal there is silent and
  counted in `ingress_stats::priority_refused` (4.17), as is one settled false for a pid that moved
  away meanwhile (the forwarder does not take the kind). `get-priority` gives `{base effective floor
  policy}` from the published row, as of its group's last publish, and nil before the first. A
  sandboxed Ariadne program's priority verbs follow its `kill`'s rule (4.12). `send-signal` gets no
  intrinsic (S2-Q8): hosts keep `post_control`'s `signal`.
- So documents stop seeing and killing each other's processes, in group 0 as in groups of their
  own. Within one document nothing is lost (Q5).

**Published info** (built in S2b, S2b.3; S2-Q9). Each scheduler in an app's routing publishes at
the end of every run loop, whichever driver ran it (a group's pump, `exec_pump_frame`'s group 0,
Ariadne's drain, `cvc::pump_exec_frame`):
- **A summary**, in atomics (`async_scheduler::published()`): whether a process is runnable, the
  next deadline and `best_runnable` (the run report's when a wake notifier is installed, else read
  from the table), the count of live processes (ended ones awaiting their reap left out), and how
  many run loops have published.
- **A row per process** (`published_process`, in `scheduler_base.h`; `published_rows()` in pid
  order, `published_info(pid)`): pid, name, owner, uid, scope, parent pid, status, base and
  effective priority (the base under `round_robin`, as `get-priority` reports it), floor, the
  absolute keys of its lock holds in the order it took them, what it waits on (`process_info`'s
  `waiting_on` text), steps, run seconds and memory. It holds no `value_t`, so a reader on another
  thread shares nothing with the group. It carries `scope` (`process_scope` of the chroot and the
  owner's root, computed when the row is rebuilt) and no chroot or owner root (Joe, 2026-11-23),
  and `name`, so that S2c's merged `ps` rows match a local `(ps)` row field for field. Ended
  processes not yet reaped have rows, as `ps` lists them. S2c appends the group's policy and
  `floor_explicit` (whether a host set the floor), which `get-priority` across groups reads, and
  `gid`, `peak_memory`, `max_memory`, `max_time`, `message_count` and `max_messages`, which a
  pool-attached coordinator's status broadcast gives its peers (4.12).
- **When the rows are rebuilt:** when the process table's generation moved (an insert, an erase, a
  status change other than ready and running, a priority change or relevel, a floor set by the
  host), or when a lock hold moved. An uncontended grant or a release changes no status, and the
  lock home's paths are frozen for the locks track's speed work, so the publisher compares each
  holder's holds with its row instead: one walk of the table per publish when nothing else moved.
  Otherwise steps, run seconds, memory, `peak_memory` and `message_count` are refreshed in place
  at most every 100 ms, so status and identity are as of the run loop's end and the counters may
  lag 100 ms; the gid and the limits are as of the row's last rebuild. A row set is built outside
  the rows' mutex and swapped in under it; one that cannot be built (no memory) leaves the old
  rows, and the next run loop rebuilds.
- **Pending counts** (S2c, MS-11; `async_scheduler::published_pending(key)`, any thread, under the
  rows' mutex). While the router is on, each change to a key's pending FIFO notes the key and its
  size (a `#` key never: it is not routed). At the run loop's end `publish_pending` writes the
  noted keys' counts, a zero erasing; it writes every key's instead when the last publish saw the
  router off, the router's epoch moved since, or a note found no memory. With the router off it
  records nothing and drops what it published. Group 0's FIFOs change unrecorded while the router
  is off, so the registration that turns it on posts group 0 a no-op (a `taken` of no broadcast)
  when group 0 holds a message or another thread holds its token: an idle group 0 is pumped by
  nothing else, and that pump's publish takes every key. `pool.kill_owner`'s drain of group 0
  ends with a run loop (`sync_run_steps(0)`), so it publishes too.
- **Readers:** `pool.info(pid)` (the directory's group, then that group's row, read under its
  handle; `nullopt` for a pid not in the directory, or not published since its creation), pycvc's
  `ExecPool.info(pid)`, and since S2c cross-group `ps`, `inspect`, `set-priority`'s check and
  `get-priority`, `msg-pending` of a key homed elsewhere (the counts), a pool-attached
  coordinator's `ps_all`, `cluster_stats` and broadcasts (4.12), and, with `priority_weights` on,
  `pump_all`'s tie-break (the summary's `best_runnable`). The weights read no published info: a
  pump's weight comes from its own `pump_result` (4.4).

**`kill_owner`** (D's graft). Stage 1a built the scheduler's half, which group teardowns and
Ariadne's rely on: `async_scheduler::kill_owner(owner)` takes the owner's live processes first and
then kills each by its pid, so a kill whose tree slots reap or submit processes cannot disturb the
loop (one submitted meanwhile is not killed). Every kill is tried, and the first that threw is
rethrown after the rest (KO-1, KO-2). `kill(pid, reason)` kills with a reason of the caller's as
the exit error (the pool's "internal error", 4.17). S2b built the pool's half,
`pool.kill_owner(owner)` (S2-Q8), in fork-join and continuous mode:
- **The commands.** A `kill_owner` command (`control_cmd::kind::kill_owner`, naming the owner,
  with a `done`) is posted to each group the directory has a process of the owner in, group 0
  included. A group whose handle is closed already counts as applied: its teardown's kills come
  next. A group torn down after the post refuses it in its destructor (`done(false)`, never
  dropped), which counts as applied too (KO-3).
- **The wait.** Each group the calling thread may pump is drained inline under its token, until its
  command is applied: group 0 when no other thread holds its pump owner; a group of the fork-join
  side that no `pump_all` holds, nobody pumps and no thread attached (its membership and token
  taken in a try, under its handle, so nothing pumps it during the drain and its teardown waits for
  it); and a group attached to, or held by, this thread, under `with_group`. A failed attached
  group counts as applied (its processes were killed when it failed). Every other group is waited
  for, by its `done`, the thread servicing its host queue meanwhile. An inline drain that throws
  drops the entry that threw (4.6's throw rule) and goes on; the first exception is rethrown once
  every group has applied its command.
- **Refused** (`std::logic_error`) where its wait could wait for the pump it is in: on a worker, on
  an attaching thread that is pumping or running a host entry or callback, on a `pump_all`'s caller
  (its group-0 frame, bodies and callbacks run there), inside a step of group 0, inside the pump of
  a group it would drain, and in a `done` or `on_end` that the wait of a `kill_owner` or `move`
  runs in its drain of an unattached group (that thread holds the group's membership and token
  while it drains, `pool_state::wait_drainers`, so a second wait would wait for a drain only it
  could make; a group attached to the thread nests in `with_group` instead). `pool.move` is
  refused in the same places (4.15).
- It had no in-tree caller before Stage 3 (S2.md section 0, row 29). Ariadne calls it before
  freeing the action contexts that intrinsics point at (`ictx.document`, `ictx.channels`, which
  `Runtime::Impl::make_action_context` points at the Runtime's document scope and channel policy),
  when action groups (S3d, 4.12) or a spawn set (S3b, 4.12) hold the document's processes: in
  `~Impl`, and with a spawn set in `move_out` too. Without the acknowledgement, a process in
  another group could still run against a freed context. Without them a document's processes all
  run in its own group or in group 0, and its own group is simply destroyed (section 4.2), after
  the Runtime's own kills and reaps (4.17, "Teardown of an Ariadne Runtime").
- **The owner's gate** (built in S3b, S3b.4, `core: kill_owner closes the owner's gate`; S3-Q10).
  A spawn entry or an adopt of the owner in flight between groups is in no group's table, so the
  rounds alone could miss it. The call closes `owner`'s gate (`exec_router::owner_gate`, 4.15)
  for its whole length and reopens it on every way out, a throw included; two calls for one owner
  nest (the gate reopens with the last). In order:
  1. **Refused before the close** (C-m5): the check inside a target's own pump runs on a
     `groups_of(owner)` read before the gate is closed, so a refused call never closes the gate
     and refuses no spawn or move of the owner meanwhile; it runs again on the read after the
     close, for a group listed since (a spawn's target).
  2. The gate closed, then `groups_of(owner)` read: a child that a spawn entry made before the
     close is listed, since its poster wrote the directory before it posted.
  3. The commands and the wait, as above.
  4. **The drain**: until nothing the gate counts is in flight, even with no group listed (a spawn
     in flight may be the owner's only process). Each round reads `groups_of(owner)` again, since
     a spawn's poster enters the gate before it writes the directory, and drains here each group
     this thread may drain (as above); every entry applied meanwhile is refused (a spawn) or
     killed (an adopt) where it lands. The wait backs off from 1 ms to 50 ms, servicing this
     thread's host queue, and never spins.
  5. **The bound**: once the in-flight count has not fallen for 10 s (a target no thread drives, a
     poster that entered the gate and never posted) the call logs it through the app at level 1,
     naming the count, and returns normally, with the gate open again: what is still in flight
     may then make or adopt a process. Otherwise no child is made, and no process adopted, after
     it returns (KO-4). A fallback spawn runs in its caller's own scheduler, inside its step, so it
     has no window.

  Ariadne calls it with its action groups or its spawn set (above); a spawn set's own teardown does
  not (S3b.0b, 4.12), so a host that needs every process of its owner gone calls it first.

### 4.6 Messaging between groups

**Inside a group:** unchanged. Delivery is immediate, broadcast reaches every waiter with one
shared envelope, and the pending FIFO keeps its cap of 1024
(`async_scheduler::max_pending_messages`); S2b counts the messages a full FIFO drops
(`pending_dropped`, 4.17). The one change inside a group is S2b's ordered ingress (below), which
every async scheduler has.

**Stage 1: no router** (built in Stage 1b; S2b lifted its channel rules, S2-Q16). A document got a
group of its own only if it used no app-global channel (S1-Q6): a `channels:` block enforced in
strict lint mode, with no `global: true` entry, and no program naming a `/` channel in a literal.
Since S2b a channel outside the document's prefix is homed at group 0, or at the group whose prefix
covers it, and routed (below), so those three rules are gone; the rest of S1-Q6's list stays (4.12).
What Stage 1 built and S2b keeps:
- The document's channels resolve under its prefix (`resolve_channel_key`), as its state keys do,
  and its group is the home of the keys under that prefix (its `channel_prefixes`).
- A `#` key is never scoped and never routed, so oidc's `"oidc#NAME"`, posted to group 0, would
  never reach the document's group: a document that uses oidc stays in group 0.
- The host posts it receives go to its group: the Runtime's tick, key, pointer and signal posts
  (`post_tick`, `deliver_input`, `post_signal`) go to the scheduler its programs run on, and its
  providers post to the calling program's group: async verbs' done channels, streams' events and
  net completions (4.9). A host post to group 0 on one of its channels is routed there too (S2b,
  "Host posts" below), one hop more.

**Stage 2: channel homes** (built in S2b; `inc/cvc/state/state_exec/exec_router.h`, whose header
comment holds the rules, `src/cvc/state/state_exec/exec_router.cpp`, and the async scheduler's
messaging; S2-Q10 as S2b.0a amended it from the router model, 9.2). The app has one router,
`app::exec_router()`, made with group 0's state beside the pid source and kept until the app goes.
Each group is named by a `group_ref`, a handle any thread may copy and post through: its group's
teardown closes it before the scheduler goes, and a post through a closed handle is refused,
never touching the scheduler (a post holds the handle's lock while it pushes, and the close waits
for it).
- **Homes.** A resolved channel key's home is the group that registered the longest prefix covering
  it (the key itself, or the prefix followed by `.`), else group 0. Group 0, the app scheduler,
  registers `""` when `app::exec_scheduler()` builds it; a key homed at an unbuilt group 0 builds
  it. Groups register at construction, from `exec_group::options::channel_prefixes`: an isolated
  Ariadne document's group its document prefix, a pooled pycvc `Exec` its chroot `<prefix>.<i>`
  (S2.md section 0, row 23); a group's teardown unregisters them. Of two equal prefixes the first
  registered is the home. A `#` key (runtime-internal: tick, key, pointer and future channels) is
  never routed: it stays in the group that resolves it. A hand-built future dict on a routed key
  follows its key; the futures code builds always contain `#`. Registering a prefix moves no waiter
  or message already parked on a key under it (a gap below).
- **Islands.** A group that registered no prefix (a Stage 1 host's own group;
  `exec_router::has_prefix` false) keeps every key no other group's prefix covers in its own
  scheduler, router on or off, as before: only a key under another group's prefix is routed from
  it, so a plain group's own messaging never changes home as the router turns on and off, and
  asking about one never builds group 0 (`exec_router::prefix_home_of`). Two plain groups exchange
  messages only on keys a group with a prefix homes: give one a prefix.

  The exception (Stage 3, built in S3d; S3-Q16): a group made with `exec_group::options::island`
  false and no prefix is not an island. Its constructor registers `""`, which the router counts
  (`has_prefix` true) but never makes a home (`home_of` never names it). So it homes no key itself,
  a key no prefix covers is homed at group 0 (a `/`-global key reaches group 0 and its waiters
  there), it turns the router on while it is registered, and its teardown forwards what it holds
  to the keys' homes, as a group with a prefix does. Ariadne's action groups set it (4.12), and so
  do S3b's spawn groups (4.15). With a prefix the option is ignored (RT-3).
- **When the router is on** (`exec_router::active()`, two atomic loads): while a group other than
  group 0 has a registered prefix (a group that is not an island counts), or a remote-waiter record
  (below) exists at some home. Group 0's `""` alone never turns it on. Off, no scheduler consults it
  (RT-1): messaging is the one-scheduler path, and `consulted()`, the count of lookups, does not
  move. So a host with one group, or with groups that have no prefix and are islands, never routes.
- **The cache.** Each scheduler caches its lookups of homes, on its own thread: at most 4096 keys
  (cleared when full, since computed keys are unbounded), dropped whenever the router's epoch moves
  (at every registration and unregistration). The router's lookup itself is uncached.
- **The ordered ingress** (S2b.1; every async scheduler, router or not, 5). `post_message`'s
  messages, `post_control`'s commands and router entries share one queue, applied in post order.
  In a drain the lock port's posts come before it and the settled async calls after it, so
  messages still come before completions, and commands moved from after the completions to their
  post place (before S2b each kind was its own FIFO, all messages applied before all commands).
  The drain's own deliveries take the local path, so routing never recurses. Stage 3 (S3a, 4.15)
  adds a fourth kind, the posted process: a spawn entry (a child to make at a pid its poster drew)
  or an adopt (a process another group detached), boxed so the queue's entries do not grow, never
  capped, never dropped. Before it applies a `move` command with entries behind it, a drain puts
  those back at the front of the queue and, after it, takes back what the detach left of them (not
  what was posted since, which waits for the next drain), so the detach can carry the moved pid's
  later commands behind its adopt.
- **The throw rule** (S0.7, S2-Q10). A drain that throws puts back what it had not applied, ahead
  of later posts. The entry that threw is not put back (it may have half happened) and is counted
  (`throw_dropped`): a command gets `done(false)` (one whose call had returned, a kill that killed
  before it threw, has had its `done` with that result), and a `deliver` that threw before it
  patched its frame is handled as a stale one (a `requeue` to its home, or dropped when
  `requeue_if_stale` is false), followed by a `subscribe` for its wait with the same `seq`, to the
  same home: the process still waits, and its record there was used.

**The protocol** (td's five entries, plus `taken` and `adopt`: `detail::route_entry`). Where it
branches: the async scheduler's overrides of `deliver_to_receivers`, `receive_message` and
`receive_message_until`, `pop_pending_message` and `pending_message_count`, each of which first
asks whether the key is homed elsewhere (never for a `#` key, never with the router off).
1. **`msg-send` in group S on a key homed at H != S** posts `send{key, envelope}` to H. H applies it
   as a local `msg-send`: each current waiter gets it, a local one at once, a remote one by a
   `deliver` to its group, with one envelope copy per receiving group (its lists and dicts copied,
   keeping their sharing and cycles, atoms shared); with no waiter it joins H's pending FIFO, under
   its cap. The state-tree half (`sendMessage`) is unchanged, on pinned lookups. With H == S it is
   the one-scheduler path, which also delivers to H's remote waiters.
2. **`msg-recv`** (or `await` on a channel) **in group R on a key homed at H != R** parks the
   process as before with a new `recv_seq` (one count per scheduler, moved at every park, so the
   lowest is the earliest wait), and posts `subscribe{key, R, pid, seq, deadline}` to H. H answers
   from its pending FIFO's front with a `deliver`, or records a remote waiter; a record past its
   deadline is skipped.
3. **R applies a `deliver{pid, seq, envelope}`** by pid and seq (`async_scheduler::deliver_to`): if
   the process still waits on that key with that seq, its frame is patched as a local delivery
   patches it.
4. **The re-send rule** (A's graft). A stale `deliver` (the process timed out, was killed or reaped,
   or waits again with a newer seq) goes back to H as `requeue{key, envelope}`. H gives a requeued
   message to the next waiter (the earliest local waiter, else the earliest record not past its
   deadline), else puts it at the front of its pending FIFO, past the cap. A `deliver` that the
   receiving group's closed handle refuses is stale at once: H applies it as that requeue.
5. **On a timeout, a kill or a reap** of a remote wait, R posts `unsubscribe{key, pid, seq}` to H,
   which drops its record if unused; a used one has a `deliver` in flight, which step 4 returns.
   A process that parks again ends its old wait the same way.
6. **`msg-pending`** on a key homed elsewhere gives the count the home last published (S2c, MS-11;
   4.5's pending counts), read through the home's handle (the scheduler's cache of homes): at most
   one run loop of the home stale, and 0 once that home is closed. `pop_pending_message` gives
   nothing: the FIFO is at the home, and a receive subscribes there.

**Broadcast tracking.** A send that a local waiter at H took sends its remote copies with
`requeue_if_stale` false: a stale one is dropped (`stale_dropped`). One that reached no local waiter
and one remote waiter is untracked (a stale copy is requeued). One that reached no local waiter and
k >= 2 remote waiters is tracked at H by an id unique in the app (`exec_router::new_broadcast_id`):
each copy answers `taken` or `requeue`; when every copy comes back stale H applies the message once
as a requeue, and a stale copy of one already taken is dropped. A copy a closed receiver refuses
counts as answered stale at once. A home torn down with copies outstanding forwards its tracker as
`adopt{key, envelope, id, outstanding, taken}`, which the new home takes over, so the copies' late
answers find it. A `requeue` or `taken` naming an id its home does not track is applied as
untracked. So nothing is lost and nothing is delivered twice.

**The cap** (D's graft; `state_exec.groups.ingress_cap`, default 65536, 0 for none, read from the
tree when a run loop starts after a change, unless `set_ingress_cap` set one). It counts the capped
entries a group's ingress holds undrained, a drain emptying the count: only `send` entries and a
host's `post_message`. Past it they are refused: `msg-send` returns `{status: "error", path,
reason: "ingress full"}` (`deliver_to_receivers` returns -1), `post_message` returns false, and the
home counts it (`ingress_refused`). Commands, `deliver`, `requeue`, `subscribe`, `unsubscribe`,
`taken`, `adopt`, uncapped sends (rehomed messages), completions and lock posts never count, so no
message a home accepted is lost to the cap (4.11). An uncapped send that finds no waiter joins the
pending FIFO past `max_pending_messages`.

**Teardown and rehoming.** A group's teardown, holding its token after the lock port's close and
the pool's detach and before the kills, calls `async_scheduler::leave_router()`:
1. It closes its handle. Its scheduler takes no post through it from then on. Until the handle is
   done (3), a router entry posted through it (any kind, any thread, no cap) goes into the handle's
   **late queue**, so no poster ever waits for a teardown (S2b.R3). A host's post or command
   through the handle (`group_ref::post_message`, `post_control`) is refused.
2. It sends what it holds on, in the order it took it: the pending messages of the keys it homed
   (uncapped sends, each key's in FIFO order), its remote-waiter records (subscribes with the same
   seq), its broadcast trackers (`adopt`), then its queued messages and router entries in queue
   order, then its late entries in arrival order, again until none are left. When a round's batch
   does not shrink, reaches the ingress cap, or a few rounds have gone (posters as fast as its
   forward), it **seals** the handle: only another teardown's forward still goes into the late
   queue, and any other poster waits (yielding, then sleeping briefly) until the handle is done. A
   teardown's forward never waits (its kills, once it is done, may wait on another sealed home),
   and a sealed one has only a finite forward left, so that wait is bounded and no cycle of waits
   can form.
   - A host post or `send` of a key it homed goes on as an uncapped send. A `deliver` goes as a
     stale one: a requeue to its home, or dropped. The rest go as they are.
   - The messages and sends of keys it did not home (a `#` key's, an island's own) die with it,
     counted (`destroy_dropped`). Its commands stay for the destructor, which refuses them
     (`done(false)`).
   - Each key's entries go to **one target** for the whole teardown: the key's home among the
     groups still open when its first entry goes (`exec_router::new_home_of`, which leaves out
     every closed group). A deliver's requeue goes to the home that sent it.
3. Then, under the handle's lock with the late queue empty, it unregisters its prefixes, keeps
   each key's target as the handle's **forwarding address**, and marks the handle done.
   - From then on a post through the handle is refused. Its poster goes on to
     the handle's forwarding address for the key, else to the key's home (else, for a closed group
     0, to the open group whose prefix covers the key, if any).
   - So an entry for a key always reaches that key's state after the state, across a home's
     teardown and any number of later ones.
   - Every target was open when it was chosen, so no forward comes back to a teardown that sent
     it (but a deliver's requeue, which goes to the home that sent the deliver and is made at most
     once per entry), and two teardowns at once (each holding entries for the other) both end.

The kills that follow post unsubscribes for its processes' remote waits. An island homes nothing for another group, so its teardown forwards
none of its own keys' messages, as a Stage 1 group's die with it. When a prefix's home goes, its
keys come home to group 0 for groups with prefixes and to each island itself. A group that was
only unregistered (Ariadne's move, when another thread held its token) forwards at its teardown the
messages of keys another group's prefix covers by then, to that group. `leave_router` may be called
twice (Ariadne's move, then the teardown): the second finds nothing to send. Group 0's teardown
(`~app`, after every group) drops what is still posted to it and counts it, refusing its commands.
With the router off a teardown asks the router nothing.

**Host posts** (S2.md section 0, row 21). `async_scheduler::post_message` on a key homed elsewhere,
with the router on, forwards the message to the home as a `send` (the home's cap applying); an
island forwards only a key another group's prefix covers. So a host that posts to
`app.exec_scheduler()` on an isolated document's channel reaches the document's group, one hop more
than a post to the program's parking scheduler, and a `#` key never moves. A post to a group whose
teardown has taken its queue goes through its own handle as a `send`: into the late queue, or on
by the forwarding address, after the forward. `pool.post_message(channel, value)` posts
to the key's home (group 0's `post_message` while the router is off, and for a `#` key); `channel`
is resolved already (no chroot is applied), and false means the home refused it (its cap), or the
pool has no app.

**Group 0 never stranded** (S2.md section 0, row 22). Group 0 may hold router entries with no
process of its own (an isolated document's send or wait on a `/` key), so its drivers pump it while
it has anything posted (`has_pending_ingress()`), not only while it has live processes:
`exec_pump_frame`, Ariadne's drain (`scheduler_to_pump`) and pycvc's `ExecPool.run_all`, which
drains it before each round. Each takes group 0's token in a try: while another thread holds it,
group 0 is skipped there, never a throw, and pumped at the next frame or round.

**The router's fuzz points** (S2-Q15). Under `CVC_EXEC_FUZZ` (4.13) each router post yields at the
seed's draw before it is pushed: the router's, for a host's `pool.post_message` (read when the
router is made), and each scheduler's for the entries it posts.

**What is kept and what is not across groups:**
- **Kept:**
  - FIFO per (sender group, channel), since a group's posts to one home go through one queue in
    order and the home applies them in that order, across the home's teardown too (its forward
    keeps the order, its late queue takes what is posted during it, and a refused poster follows
    its forwarding address after it); a host thread's posts likewise;
  - a broadcast reaches every process waiting at the home when the send is applied there, local
    and remote alike (a record past its deadline excepted), each receiving group with an envelope
    of its own;
  - no loss to an expiry, kill or reap race, nor to a home's teardown, and no duplicate: a message
    is received once or left pending once. The drops that remain are counted: a full pending FIFO
    (a fresh send, as inside a group), the messages of keys a torn-down group did not home, and
    what is posted to group 0 as the app goes;
  - the pending cap, applied at the home.
- **Not kept:**
  - order between messages from different groups;
  - the position of a requeued message: a requeued message is handed out after messages its
    sender sent later (documented; the router model's `gap-requeue-order`);
  - immediacy: a cross-group message reaches its home at the home's next drain, and a remote
    waiter at its own group's next drain after that;
  - islands' exchange once a prefix's home goes: the keys are then each island's own, so islands
    no longer exchange messages on them, and an island's waits recorded at the dying home are
    rehomed to group 0 and served there beside its later local ones (documented;
    `gap-island-rehomed`). Nothing is lost or duplicated, and an island's own messaging works;
  - a document moving into a group: registering its prefix moves nothing parked, so a message
    another group sent on one of its keys while the document ran in group 0, and not yet received,
    stays in group 0's FIFO, and another group's wait recorded at group 0 on one of its keys stays
    there, unserved by the document's new group (documented; the lead's decision).
- **Fork-join mode.** In fork-join mode "next drain" means the receiving group's next pump. For
  Ariadne that is the next frame, as for host posts, and a message between two isolated documents
  may take a frame per group it passes.

**Locks do not use the router.** A lock is not a channel, so it has no home group, and Q6 does not
apply to it.
- All lock state (holds, waiting requests, per-process records) lives in the app's lock manager
  under one mutex. An uncontended acquire from any group costs the same as a local one, with no
  round trip, and every grant, cancellation and deadlock check is decided there, on one
  consistent state.
- Only two kinds of post cross groups, both appended to the target group's lock port and
  followed by `wake(g)`: `wake{pid, seq}`, which readies a waiter still parked on that request,
  and `relevel{pid}`, which makes the holder's group re-read its inherited priority. Neither
  carries an outcome: the woken group reads the request's outcome from the manager, and a stale
  wake (the waiter timed out and adopted the grant, ended, or made a newer request) or a late
  relevel changes nothing. The port has its own mutex and queue, outside the ingress cap, and
  shares its scheduler's wakeup, whose notify is `wake(g)`, so a post never touches a scheduler
  member. A lock post is dropped only once the port is closed. A group's teardown closes its lock
  port right after it takes the group's token, before it kills the group's processes (4.2), and a
  post calls `wake(g)` inside the port's mutex only while the port is open, so no post reaches a
  dying group, and none is dropped while the group is pumped
  ([`docs/STATE_EXEC_LOCKS_PROTOCOL.md`](STATE_EXEC_LOCKS_PROTOCOL.md) 2.3, 5.7;
  [`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 9.2).
- **Nothing is passed on.** A grant is recorded in the manager as a hold of the waiter's process
  when it is made, so a waiter killed, reaped or ended with its wake in flight releases it through
  its end, like any other hold, and the next waiter is granted. A waiter whose timeout fires after
  the grant takes the grant instead. No grant is lost or released twice
  ([`docs/STATE_EXEC_LOCKS_PROTOCOL.md`](STATE_EXEC_LOCKS_PROTOCOL.md) I6, I10).
- A lock wait is not a `recv_path`, and no `#` channel is involved, so no `msg-send` can wake a lock
  waiter ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 3.4, 8.5).

**Cost.** One cross-group message costs:
- a mutex push into the target ingress, about 50-100 ns;
- a 4-entry envelope, about 5 allocations, plus the payload string copy;
- a wake of 5-20 us when the target group is idle and parked (0 when it is running).

Today's in-scheduler round trip is 23-95 us, mostly the tree-side `sendMessage`, so a cross-group
hop is a small fraction of it (judge 2's correction of D). It will matter more once messaging
itself gets faster, so placement keeps chatty pairs in one group.

### 4.7 Cycle collector and heap measurement

- **A registry per group** (B5; built in Stage 1a):
  - `cycle_registry` is an opaque type in `heap.h`. `make_cycle_registry()` makes one, with an id
    of its own that no later registry reuses (`cycle_registry_id`).
  - Tracking (`track_captured_env`, `track_mutated`) uses the registry of the context the work
    runs in (`exec_context::registry`); `collect_cycles`, `cycle_collection_due`,
    `note_process_exit` and `tracked_objects` take the registry. Bare evaluators and bare
    schedulers have a registry of their own, their evaluator's, made at its first use and
    collected and freed with it; nothing is kept per thread.
  - A scheduler given a registry (`set_cycle_registry`) puts it in its evaluation context (4.1),
    and names it for its every-64th-step due check (`execute_process_step`) and for its exit note
    (`release_if_idle`). So a host's `kill(pid)` between pumps notes the group's registry.
  - Who owns one: each `exec_group` (its first member, so it goes last), the app's group 0
    (`app::exec_group0_state`, declared before `exec_scheduler()` and its async host), a plain
    pycvc `Exec` (before its scheduler and envs) and a pooled `Exec` (its group's). Each owner
    frees its registry after its scheduler and environments are gone. `Exec.collect_cycles()`
    collects an `Exec`'s registry on demand, as its pump owner; a bare `stackless_evaluator`'s
    `collect_cycles()` its own.
  - The closure-body cache (`detail::shared_body_expr`, matching a lambda form by address) is
    the registry's own, so two groups taking turns on one worker never share a body list.
  - A debug build asserts that nothing tracks in a context an async kernel runs in.
- **No safepoint.** Collection runs inside the pump, at a step boundary, as today: `collect_cycles`
  still does nothing inside an evaluator step. Under invariant G every node the walk reaches is
  owned by the group or frozen.
  - Frozen environments are skipped.
  - The built-in class dicts and the stdlib scope are held from outside the group, so the census
    sees more owners than internal references and keeps them live.
  - No other thread mutates or refcounts anything in the walked graph.
- **Host references.** A host holding a group's value is an external owner, which keeps it live.
  Hosts read and drop such values only between pumps (fork-join) or under the token (continuous).
  A queued `host_proxied` body (4.9) runs on the caller while no thread pumps its group (in
  continuous mode, on the attaching thread under the group's token), in a context with the group's
  registry and random stream, so what it tracks goes to the group. A
  deferred `on_complete` callback gets the process's result alone, in no context.
- **Lifetime.** A group's registry dies with its owner, after one final collection: the deleter
  (`cycle_registry_deleter`) collects it (even inside another group's step, where
  `collect_cycles(ctx)` refuses, since no step of its own group can run any more) and frees it.
  What a host still holds then is no longer tracked: no registry is per thread to take it over, so
  a host keeping a function past its group breaks any cycle it is in itself. This also fixes a leak
  that existed before Stage 1: an `Exec` driven from short-lived Python threads lost the objects
  tracked on each thread when it ended (GR-5).
- **Idle groups.** A group's registry is collected only by its own steps: every 64th step, once
  enough was tracked (as many new objects as survived the last collection, at least an eighth of
  what it walked, at least 256), or once a process ended and something was tracked since, at most
  once a second. A thread's registry used to be collected by whichever scheduler stepped on that
  thread. So a run (`run_loop`) that leaves nothing runnable collects the scheduler's registry when
  that rule says one is due: since the pool pumps an idle group every frame, its garbage goes
  within about a second of a process ending (5 item 8). In continuous mode (S2a) nothing pumps an
  idle group every frame, so its pump publishes when a collection falls due
  (`cycle_collection_due_at`: at once when one is due by its growth, else a second after the last
  collection once a process ended and something was tracked since) as one of the deadlines in
  `pump_result::next_deadline`, and the pool's timer pumps the group then (4.4, S2-Q4).
- **No thread's own registry** (S1-Q3). A thread's own registry used to be dropped at thread exit
  with nothing collected, unless the thread opted in to a collection then. There is none any more:
  a bare scheduler's or evaluator's registry is its own, collected as it goes on whichever thread
  (RX-1).
- **Moves** (Stage 3, built in S3a; S3-Q2; 4.15). A registry is a plain vector and map with no
  lock, and the target may be pumping on another thread, so each side touches only its own:
  - The source's detach, on its thread, takes the moved process's entries out of its registry
    right after the walk (`take_tracking`, with the walk's census): the entries of the live objects
    the walk reached, so the source's next collection never reaches the moved nodes. It also clears
    the closure-body cache's slots that hold a moved `(begin ...)` list, which a closure the source
    makes next would otherwise share (the cache is the registry's own, above); the target makes
    its own. The survivors count drops by what was taken; what was tracked since the last
    collection stays counted.
  - The entries travel with the adopt, and the target re-tracks them into its registry on its own
    thread (`retrack`), deduplicated as any tracking is, dropping those whose object has gone.
  - Both allocate everything first: a `bad_alloc` leaves the registry as it was, and the entries
    with the caller (`take_tracking` takes nothing; `retrack` leaves them in `moved`).
  - A post the target refused retracks them into the source. An adopt killed before it reached the
    target's table (its target destroyed with it queued, 4.17) retracks them into the target's
    registry, whose deleter collects them.
  - On a `shared` verdict, the detach collects the source's registry once, only if something was
    tracked since its last collection (`tracked_since_collection`), and walks again: a leaked
    garbage cycle that points into the process refuses a move until it is collected.
- **Heap measurement** (`heap_share_job`, `heap.cpp:383-487`) runs as the process's own data steps.
  Under invariant G it reaches only group-owned and frozen nodes. For frozen ones it reads
  `use_count()` racily, but only for an estimate, so it needs no change (B6). A measurement in
  flight refuses a move (`data_work`, S3a.0a): it holds the nodes it found, and dropping it to
  measure again at the target would add data steps to the moved process, which a move never does.
  Its census code is now shared with the walk; the shares it gives are unchanged.

### 4.8 State tree

The tree is the one mutable structure all groups share. Stage 0 made the DSL's use of it safe.

- **Pinned lookups** (B14). The intrinsics walk the tree holding what they walk (`intrinsics.cpp`:
  `read_node`, `write_node`, `find_node`, `make_node`), so another thread's delete cannot free a
  node under them.
  - The read view walks through links with `state::findThroughLinksShared` and holds the node it
    returns. The write view walks with `childThroughLinksShared` and holds the chain below the
    root to the end of the call. On a link hop both add the link's `target_pins`.
  - The physical walks (`state-delete`, the expiry natives, `state-watch`, `msg-send` and the
    channel lookups) use `findDescendantShared(self, path, pins)` and `sharedChild(self, path,
    pins)`: overloads for a caller that already holds the start node, which take no reference on
    it, so a lookup does not touch the app root's or a chroot's count.
  - The sliced writers differ. `state-from-json` and `state-set-tree` hold the root's chain, their
    target's and any link's for their whole life, and write through what they hold (the JSON
    reader, `state_json.cpp`, walks each write from its held target and keeps that chain until
    the write's signals are done). `state-set` of a list and `state-data-set`'s copy hold only the
    root's chain while their data job runs, and walk to the target, holding its chain, when they
    write.
  - Chains are released leaf first, so a node held in one dies while its ancestors live (a
    dying node's `destroyed()` slot may walk `_parent`). The context's `root_pins`, the jobs'
    chains and a link resolution's `target_pins` are `cvc::pin_vector`s (`state.h`), which drop
    their pins from the back when they go, are cleared or are assigned over. Stage 1b made two
    more so (S1.9, S1.11; PIN-1): a stream's descriptor pins, and `uri_state.cpp`'s chains
    (`chain` in both lookups, and `effective::pins`, declared before `effective::node`, so the
    node goes first and then its chain, leaf first; a followed link's node and chain are released
    explicitly in that order). They are reachable without groups: `state_resolve` may run on a
    compute-pool worker. A hold on a single node does not keep that rule: a `state-get`'s
    read, `state-json`'s node or a watch entry's root can outlive an ancestor that another thread
    unlinked meanwhile.
  - `msg-send` holds its node and that node's chain across `sendMessage`, whose link path reads
    the pinned walk's path and whose non-link path reads `fullName()` up the held chain.
    `sendMessage` itself is unchanged.
  - `poll_watches` holds each watched node while it reads it, through the start-pinned lookup.
  - The schedulers' settings reads and publication hold what they walk: every `*_from_state`
    reader goes through `detail::setting_value`, the publication (`load_settings`, the published
    rate) through `detail::publish_setting`, and `settings_changes` holds the `state_exec` node it
    counts until it connects elsewhere (`clear()` lets go of it).
  - pycvc's tree accessors (`pycvc_state.cpp`) walk pinned too, so `Exec`s on several threads and
    Python threads reading the tree are safe together (4.12). A `state_observer` dropped while
    another thread's write is firing its slot is never called: the slot checks a liveness flag
    once it has the GIL. The pinned walks and `removeChild` themselves are not exposed to Python
    (`pycvc.i` ignores them): a returned pin would leak, and `removeChild`'s caller must hold the
    parent's chain.
  - Host code outside `intrinsics.cpp` still walks raw: Ariadne's settings reads and holes
    (`ariadne.cpp`), `doc_args.cpp`, `app.cpp`'s settings read, `state_value_codec.cpp`'s
    snapshot walks, the conference natives (`room_intrinsics.cpp`, `room_media_intrinsics.cpp`),
    `holon` replication and `oidc_host.cpp`. As built in Stage 1b, none of it runs on a worker:
    Ariadne reads its settings and plants its holes on the host thread (`drain_begin`, the
    submissions, render's reconcile), and the conference, oidc and `data-*` natives are
    `host_proxied`, so in an `any` group they run on the `pump_all`'s caller (4.9). A provider
    body a worker may run (a spawned child's, 4.15) walks pinned or not at all: AppRuntime's
    `data-*` provider checks its program's chroot through `findDescendantShared`. A stream's
    descriptor chain is a `cvc::pin_vector` (`stream::descriptor_pins_`), released leaf first.
- **A pinned chroot** (D's graft). The context holds its root and every ancestor up to the tree's
  root (`intrinsics_context::root_pins`, `back()` is `root`). `apply_chroot` pins them once; a
  host that assigns `ictx.root` directly is pinned on the context's first state intrinsic
  (`pinned_root`: one compare per call). Spawned children copy the pins. A chroot cannot be freed
  while a context uses it, and the held chain makes `fullName()` and a write's `childChanged` up
  the parents safe. A context keeps its chain for its life: a deleted chroot lives on, detached,
  until its contexts go.
- **`state-delete`** unlinks its one node from its parent (`state::removeChild`): `childChanged`
  once, never `expiring`. It no longer expires the node and sweeps the context's root.
  - One group can then no longer free nodes another group holds, beyond the one it deletes, which
    lives on until the last holder lets go.
  - For unchrooted contexts it also removes a whole-tree walk.
  - An empty path does nothing. Before, `state-delete ""` in a chroot expired the chroot node,
    which its own sweep could not remove, so a later sweep of an ancestor deleted the document.
  - pycvc's `state_remove` and `state-set-tree`'s stale children use `removeChild` too.
  - An expired node stays until a sweep (`state-sweep-expired`, the host's `sweepExpired()`).
- **A per-watch root** (B13). `state-watch` registers its context's root with the watch
  (`watch_handler_entry::root`, through the 5-argument `register_watch_handler`). The watch
  resolves under that root, and is polled only after a write under it: per-root gating, one change
  counter per distinct watch root (`detail::watch_roots`), shared by the entries with that root.
  - A chrooted context never calls `set_watch_root`. The scheduler's watch root stays the host's,
    for settings, the published settings and the async charge rate.
  - One case is kept: an unchrooted context on a scheduler that has no watch root
    (`scheduler_base::watch_root()` null) sets it, as before, and the scheduler then reads and
    publishes its settings there and gates its watches. A bare scheduler's programs rely on it.
    That call comes from a step, so it passes a pin: `set_watch_root(root, pin)`, where the pin
    holds the context's whole root chain. No host keeps such a root alive, so the scheduler keeps
    the pin for as long as that root is its watch root, and a later `set_watch_root`, of either
    form, replaces or drops it.
  - Otherwise `set_watch_root` is a host call, made between steps: the app
    (`app::exec_scheduler()`), pycvc's `Exec` and the CLI make it, with the one-argument form,
    and keep the root alive.
  - A `scheduler_base` subclass outside the tree gets defaults that ignore what it doesn't keep:
    the 5-argument `register_watch_handler` drops the watch's root (so a chrooted watch's path
    resolves under that scheduler's watch root), `watch_root()` returns null (so every unchrooted
    `state-watch` sets the root again), and the 2-argument `set_watch_root` drops the pin. Such a
    scheduler overrides all three. Both in-tree schedulers do.
  - `watch_polls()` counts the watch entries polled, one each time a watch is looked up (whether
    or not its node exists), so a test can see the gating.
- **Contention.**
  - A lookup takes each path segment's `boost::mutex` from where it starts (`state.cpp:1334-1354`),
    and a write emits up the parent chain.
  - Ariadne's lookups start at the chroot node, so documents writing disjoint subtrees share only
    the locks of the nodes above their prefixes, through write emission.
  - pycvc `Exec`s are unchrooted (`pycvc_exec.cpp:414`), so all their lookups start at the app
    root. `ExecPool` therefore gives each pooled `Exec` its own prefix by default.
  - `perf/sched` connects a counter slot to the watch root's change signals while a scheduler has
    watches or calls in flight. The slot's counter is atomic. With G groups watching the app root,
    every write calls G slots. Since Stage 0 each distinct watch root gets its own slot, so a
    chrooted watch's slot sits on its chroot, and a write calls only the slots on its ancestors.
- **signals2 subscribers** (B15) run on the writing thread (`state.h`'s signal members).
  - **How one runs.** A write emits on the thread that writes: `valueChanged`, then `childChanged`
    on the parent and every ancestor above it, with no node mutex held while the slots run. A
    `cvc::state_object<T>` connects its own node's `childChanged` in its constructor, so the
    thread that builds one connects it, and with instance threading off (every subscriber below
    that is a `state_object` turns it off) its `handleStateChanged` runs inline on the writing
    thread. So a group a worker pumps runs, on that worker, every subscriber connected at, under
    or above a node its programs write. In arigl the scene prefix is the document's prefix, so
    the camera, touch, lighting, HUD and settings subscribers sit under the document.
  - **Rule** (as built in Stage 1b, S1-Q6). An isolated document's group is `affinity::host`,
    pumped on the host thread, when its host declared a thread-affine subscriber at, above or
    under the document's prefix (a subscriber above it is called for each of its writes; R1b-mid
    S-M2), or when its env holds a `host_only` native (4.9). Otherwise it is `affinity::any`.
  - **Declarations.** `AppRuntime::declare_thread_affine_prefix(prefix)` (it forwards to
    `Runtime::declare_thread_affine_prefix`) records a prefix under which the host connected a
    subscriber that must run on the host thread; the Runtime reads its declarations whenever it
    decides where the document runs (4.12), so a host declares before `load()`, and a later
    declaration has the placement decided again. An empty prefix (the root) covers every document.
    `AriRuntime` declares its scene prefix before any load, so every arigl document's group is
    `host` (S1-Q6), until the subscribers below move out of the document's prefix or marshal.
  - **The audit** (S1-Q7, S1.11), every subscriber on a subtree a document group's programs can
    write:

| Subscriber | Connects | Kind (S1-Q7) | Verdict (S1.11) | Why |
|---|---|---|---|---|
| `state_sync_adapter` (replication) | each attached node, all seven signals | not thread-safe | confirmed not thread-safe; its header's "Thread-safe" is qualified, no code change | its slots re-walk from the root with raw, creating lookups (`state::instance(ctx)(path)`; so do `attach`, `attach_node` and `apply_remote`), and read `_attached`, which is written under `_mutex`, unlocked. In Stage 1 only host-thread writers reach the subtree it observes (`conf.*`: the room natives, which are `host_proxied`, and host code); arigl applies remote mutations in its frame's transport pump, on the host thread |
| cvcGL `SceneNode` family (`SceneNode`, `GeometryNode`, `GridNode`, `AxisNode`, `LightNode`, ...) | `state_object`, instance threading off | thread-safe (marshals) | thread-safe | each key's work goes through `runOnMainThread` (posted through the scene's locked event sink, or held for the node's own thread when it has no scene); `LightNode` marshals all of it |
| `GraphicsNode::handleStateChanged` | as above | reviewed in S1.11 | thread-safe after one fix | its echo checks run on the writing thread before it marshals; one was a race, now fixed (below) |
| `CameraController` | `state_object`, threading off | not thread-safe | not thread-safe; debug home-thread assert | `readAllFromState` and `applyToCamera` on a `vtkCamera`, into unlocked `Impl` fields the render loop's `update()` reads; its atomic self-write flag would drop a foreign write that lands during a self-write as an echo |
| `TouchGestures` | the same | not thread-safe | not thread-safe; assert | `readAllFromState` into unlocked `Impl` fields the event handlers read |
| `StageLighting` | the same | not thread-safe | not thread-safe; assert | `apply()` rebuilds light nodes; its re-entry flag is a plain `bool` |
| `FpsHud`, `ScreenTextHud` | the same | not thread-safe | not thread-safe; assert | `apply()` / `applyToActor` on a `vtkTextActor` |
| `ShadowSettings` (built by `SceneGraph::syncShadowState`) | the same | not thread-safe until reviewed | not thread-safe; assert | it writes its value, unlocked, on the writing thread while `get()`/`set()` use it on the owner thread (`SceneGraph`'s apply itself marshals); the "replicated peer, script thread" path its comment names now fails the debug assert, as S1-Q7 decided |
| `UiSettings` (built by `ImGuiOverlay`), `ViewportLayout` (built by `Viewport`) | the same | not thread-safe until reviewed | not thread-safe; assert | a plain re-entry `bool`; their apply callbacks write the overlay's fields, or call `vtkRenderer::SetViewport`/`SetLayer`/`SetDraw`, on the writing thread |
| volren `state_settings` (`VolRenNode`) | the same | not thread-safe until reviewed | kept "until reviewed"; nearly thread-safe; no assert (not in S1.11's files) | a snapshot under its own mutex, then `VolRenNode`'s apply takes its config mutex but calls `ownBoundsChanged()`, which reads two plain `bool`s (`m_showBBox`, `m_clipChildren`) before it marshals |
| volslice `state_settings` (`VolSliceNode`) | the same | not thread-safe until reviewed | not thread-safe; no assert | `VolSliceNode`'s apply increments a plain `m_settingsVersion` the render path reads |
| physics `world_binding` | the prefix node's `childChanged` | thread-safe | confirmed | a thread-local check of its own writes, then a store to an atomic flag held by `shared_ptr` |
| pycvc `state_observer` | the root's `childChanged` | thread-safe, with the GIL rule | confirmed | it takes the GIL on the writing thread and checks a liveness flag; so a Python host releases the GIL across `exec_pump_frame` and `run_all` (4.12) |

  - **Also checked** (S1.md section 0, item 17): `room_net.cpp`, `holon_sync.cpp`, `holon.cpp` and
    `uri_http_cache.cpp` connect no state signal. The library's other state-signal slots are the
    watch roots' change counters (atomic), xmlrpc's monitor on `__system.xmlrpc` (not a DSL
    subtree), `data.cpp`'s slot on the root's `destroyed`, and the generic `state::value(callback)`
    and `state_future`. No `state_object` subclass exists outside cvcGL and volren/volslice.
  - **The debug home-thread asserts** (S1.11). Each not-thread-safe cvcGL subscriber above
    (`CameraController`, `TouchGestures`, `StageLighting`, `FpsHud`, `ScreenTextHud`,
    `ShadowSettings`, `UiSettings`, `ViewportLayout`) records the thread that built it, so the
    thread that connected it, and asserts it on the first line of `handleStateChanged`, before any
    echo check: "`<Class>`: a state change off its render thread (STATE_EXEC_THREADED.md 4.8)". The
    member is unconditional (in the `Impl` of the five pimpl classes, in `Settings.h` for the
    three settings classes), so a Debug app and a Release library agree on the layout; only the
    assert depends on `NDEBUG`. Release builds compile them out; CI's Debug cvcGL jobs
    (`package-linux`, `package-macos`) check them. No existing test writes one of these subtrees
    from another thread.
  - **`GraphicsNode::handleStateChanged`** runs on the writing thread and, before it marshals,
    checks three things:
    - its own publisher's echo of `position`/`matrix`: `state_publisher::flushing()` is
      thread-local, so on a worker, which is in no flush, it is null and nothing more runs; in a
      flush, the scene outlives it (`~SceneGraph` joins its publisher's worker first). Safe;
    - its own scene-less pose write: a plain `bool` member, set by the node's thread around its
      write in `publishPoseMatrix` and read on whatever thread wrote, was a data race, and a
      foreign `matrix` write that read it `true` was dropped as the node's echo, leaving node and
      tree apart. Fixed: the mark names the writing thread (`std::atomic<std::thread::id>
      m_poseWriter`, claimed by compare-exchange in `publishPoseMatrix` and cleared after the
      write, checked as `m_poseWriter == this_thread::get_id()`), on the node rather than in a
      `thread_local` (no process-wide state, VOLROVER-LIBRARY-PORTS-ROADMAP.md 1.3); another
      thread's write goes to `runOnMainThread`. A second thread writing the same node's pose at
      once does not claim it, so its echo is heard as a change and redraws the same pose. Test:
      `cvcgl_unattached_node_thread`'s
      `test_another_threads_matrix_during_the_nodes_own_pose_write_is_not_its_echo`, which failed
      before;
    - its metadata mirror, which reads only its argument. Safe.
  - **Follow-ups** (recorded, not built): `state_sync_adapter` walks pinned in its slots and
    `apply_remote`, with an atomic `_attached`, before a worker-pumped group may write the subtree
    it observes; the settings classes and the five render-thread subscribers move out of the
    document's prefix (or marshal like the `SceneNode` family) before an arigl document can be
    `any`; the racy reads in volren's and volslice's settings above are fixed before those are
    called thread-safe; and `state_object`'s teardown against a slot running on another
    thread (signals2's disconnect does not wait for it), which also covers a narrow pre-existing
    read in `GraphicsNode`'s publisher check when two scenes mirror one prefix and one is
    destroyed on its owner thread while the other's publisher flushes a path the node mirrors.

### 4.9 Async host, ingress and host-thread natives

- **One async host per group** (built in Stage 1a): `exec_group::host()` builds
  `async_host(sched(), app)` on first use, under a `std::once_flag`, because most `ExecPool` groups
  never make an async call. The constructor binds the group's scheduler for the host's life.
  - Kernels run on the shared kernel pools and lanes (`perf/async`).
  - A completion is posted to `call->async_sched_`, the creating group, so it always returns to the
    right group.
- **`intrinsics_context` gains `async_host *host`** (B30). Stage 1a appended the field (the
  context stays an aggregate), `make_spawn_context` copies it to a child with `sched`, and pycvc's
  `Exec` sets it to its own host or its group's. Stage 1b sets it in every Ariadne context, so a
  provider registers its async functions on `*ictx.host`, never on `app.exec_async_host()`:
  - an action's and a resident's (`Runtime::Impl::make_action_context`): the document's group's
    host (`exec_group::host()`) when the document is isolated (4.12), else the app's; a child they
    spawn copies its parent's (`spawn_child`, 4.15);
  - the init lane's (`run_scoped_program`): an inline host of its own, `async_host
    init_host(&sched)` over the lane's private sync scheduler, declared after it so it goes first
    (S1-Q2). A provider's async functions run inline there, as before, but are now charged to
    init's own process, where nobody was charged before (FF-3's init case). The lane's
    scheduler also has a cycle registry of its own, which the run collects and frees when it ends
    (`AriadneInit.RunsAScriptThatLeavesCycles`);
  - the env the name probes build (`Runtime::Impl::probe_env`, for `has?`, `requires:` and the
    placement's `host_only` check): an inline host, never called.
- **Posts go to the calling program's group** (B30, S1.9). A provider posts where the calling
  program's host parks its calls, `ictx.host->parking_scheduler()`, read when the env is built: an
  isolated document's group, else group 0. An inline host parks nowhere (the init lane's), and
  then the post goes to group 0, `app.exec_scheduler()`. Nothing posts to `app.exec_scheduler()`
  on a program's behalf otherwise:
  - AppRuntime's done channels (`register_async_verb(name, done_channel, work)`,
    `register_async_function(name, marshal, done_channel)`): the kernel posts its value to the
    channel, resolved under the program's root when the env is built, on the calling program's
    group; from `init:`, on group 0, where a program waiting on it hears it
    (`AriadneHostVerbs.AnInitLanesAsyncVerbPostsItsDoneChannelToGroupZero`).
  - Streams: `stream-open` gives the stream its opener's group (`stream_params::scheduler`; null
    means group 0, `stream::open`), and the stream posts its seq and lifecycle events there, from
    its producer thread too, under a per-stream mutex. `room-subscribe`'s proxy stream opens on the
    caller's group; the host-side bridge and relay streams, and the public `room_subscribe`, stay
    on group 0. Every stream opened with a document's scheduler is owned by the document's stream
    table (`stream-open`'s, and the proxy through `own_document_stream`), so a document that moves
    takes the streams it owns along, whatever scope each was opened under, and no other owner's
    (`retarget_document_streams`, 4.12).
  - Net: a request's completion goes to its call's own scheduler, its host's; a started request
    (a transport that answers by itself) keeps its host's finisher, not the host (below).
  - The Runtime's own tick, key, pointer and signal posts go to the scheduler its programs run on
    (`post_tick`, `deliver_input`, `post_signal`).
  - oidc's flow end, `"oidc#NAME"`, still goes to group 0 (`Session::set_status`): a document that
    uses oidc is never isolated (S1-Q6).

  For a document in group 0 these are the same host and scheduler as before Stage 1b.
- **Futures cannot leave their group.**
  - Messages carry strings and bytes only.
  - The isolating copy refuses futures at any depth (4.3).
  - `async_call::outcome()` can therefore be reached from one group only.
  - Stage 0 made finishing a call idempotent, as a cheap backstop: the first `finish_async_call`
    or cancel claims it (`async_call::closed_`, an atomic exchange), so a call awaited twice, or
    by a fork child beside its parent, is charged once and gives one result. Every process
    waiting on the call is woken, including on the paths that used to wake nobody: a call no
    longer listed, and the calls `cancel_async_calls` drops. So a fork child awaiting its
    parent's future is woken when the parent is killed. `cancel_async_calls` settles each call
    it claims with `RuntimeError` "`name`: cancelled: the process that made the call ended",
    before it wakes the waiters, so every way the call is awaited raises it (`await`,
    `await-all`, an `await` made after the cancel, an await in a generator body), and the
    kernel's own late settling is ignored. Nothing waits for such a call for ever.
    `async_call::outcome()`'s check of the cancel stays as a backstop, for a call cancelled some
    other way and read before it settles.
  - A finish that throws still wakes the call's waiters: the final charge reads the step rate,
    which may publish it and run the tree's slots, and a kill at a limit can throw; the catch
    wakes and rethrows. A completion `requeue_ingress` cannot queue again (no memory) wakes its
    waiters instead, whose `outcome()` then finishes the call.
  - **The foreign-future check** (S0-Q6, S1-Q2; built in Stage 1a). A threaded future is finished
    by the scheduler its completion is posted to, its owner (`detail::awaitable::owner()`, which
    `async_call` answers with its `async_sched_`). `await` (and `msg-recv` on a future, which goes
    through it) and `await-all` compare a future's owner with the awaiting context's scheduler
    before they read, park on or wait for the call. Another owner raises `RuntimeError` "await: the
    future belongs to another scheduler" (`kForeignFutureError`, `stackless_evaluator.h`), origin
    `"async"`. `await-all` checks every future in its list before it waits on any, so a foreign
    future raises at once rather than after an earlier entry finishes.
    - The owners are compared by serial, not by address: every scheduler has a serial
      (`scheduler_base::serial()`), unique in the OS process and never reused, and a call keeps its
      owner's (`awaitable::owner_serial()`, set when the scheduler tracks the call). A host can keep
      a future after its scheduler is gone, and a later scheduler can sit at the freed address;
      that one's future is still foreign.
    - An inline future has no owner: it was settled before it returned (an inline executor's, or
      a call made where its host had no current process, which runs at once), so it is a plain
      value any scheduler may read (FF-2).
    - Ariadne's `init:` lane awaits the app host's futures on its private sync scheduler. During
      init the app scheduler has no current process, so each of those calls runs inline and comes
      back settled with no owner: the check passes it, and HZ-13 (whose provider registers on the
      app's host) keeps passing. Stage 1b gave the lane an inline host of its own as `ictx.host`,
      so a provider that registers on `*ictx.host` runs its calls inline there, charged to init's
      process (S1-Q2; FF-3's init case).
    - It closes a race reachable before Stage 1: a future carried through Python from one pycvc
      `Exec` to another and awaited there ran the first `Exec`'s `finish_async_call` on the
      second's thread, or waited to the idle limit. Now it raises at once (FF-1, FF-3).
- **The step rate** for charging is read again only when the tree changed (`perf/sched`).
- **Host-thread natives** (B22). A host registers each intrinsic provider with a kind,
  `provider_affinity` (`intrinsics.h`): `any`, `host_proxied` or `host_only`. Each provider's owner
  decides its kind; S1-Q7 records the decisions for Ariadne's providers, which Stage 1b registers
  (below). Stage 1a built the mechanism: `exec_group::install(env, name, fn, kind)` binds a native
  into one of the group's envs by its kind.

| Kind | In group 0 or a host-affinity group | In an `any` group |
|---|---|---|
| `any` | installed as it is | installed as it is; it runs on whatever thread pumps the group, so it touches only its own context, thread-safe tables and the tree through pinned lookups |
| `host_proxied` | installed as it is | installed as a wrapper. On the `pump_all`'s caller, at threads 0, or with no `pump_all` active, the body runs inline, as today (a host family's group in a threaded `pump_all` excepted: below). On a worker the process parks through `begin_external`, and the body goes onto the call's host-call queue with copies of its arguments (a share-mode copy, made as the process's deep-data work when one is compound); the caller runs it once the group's pump has ended, and the result comes back as a completion at the group's next pump. For an attached group (Stage 2) the queue is its attaching thread's, below |
| `host_only` (`register_action_intrinsics`'s kind when given none) | installed as it is | not installed: a call is a NameError at any thread count, never a race, and `has?` does not see it. A document whose env would hold one is `affinity::host` (4.12) |

**Host families** (Stage 3, built in S3d; `exec_group::options::host_family`). Groups given one
token are a family: in a threaded `pump_all` (workers, not deterministic), a body of one runs only
while no group of the family is being stepped (its pump over, or its worker blocked on a body it
queued), and no group of the family starts a pump while one runs, so a body never runs beside a
step of its family, as the rule above has it for its own group. The caller pumping a family's group
queues its bodies too (the process parks as on a worker), and at a call that cannot park waits for
the family to stop stepping, runs the bodies its group queued earlier, then this one (a
host_proxied call inside those runs inline, the family held). Ariadne gives one token to an isolated document's group and its
action groups (4.12), whose steps write one subtree while the bodies (raster mirrors, the `data-*`
and `app-*` verbs) walk it unpinned and use the document scope's raw pointers. No token: the rule
above alone. An attached group ignores it (`exec_pool.h`, `run_on_host`).

- **Ariadne's providers** (built in Stage 1b, S1-Q7, S1.9). `register_action_intrinsics(app,
  provider, affinity)` (`ariadne.h`) adds a provider of the program lanes' natives with its kind
  to the app's own list; the forms without a kind register it `host_only`.
  `Runtime::add_program_intrinsics(provider, affinity)` (master's #1305) adds one to that Runtime's
  own list, for its programs alone, with its kind the same way. Where an env is built,
  `install_providers` (`ariadne.cpp`) runs the app's providers in registration order, then the
  Runtime's own (`bind_own_intrinsics`), each list by the same rules:
  - in group 0, in a host-affinity group, in the init lane and in the name probes, each runs as it
    is, into the env;
  - in an `any` group, an `any` provider runs as it is and a `host_only` one does not run; a
    `host_proxied` one runs into a scratch scope over the env (`environment::extend`, so it reads
    the env's bindings as it would), and what it bound there is moved into the env: each native
    through `exec_group::install(..., host_proxied)`, anything else (a constant) as it is.

  As built, by provider:

| Provider | Natives | Kind | Why |
|---|---|---|---|
| AppRuntime (`AppRuntime::ensure_intrinsics`; seven providers of its Runtime's own (`add_program_intrinsics`, #1305: another document on the app never gets them), added in the order the one provider bound them before, so a name two of them bind resolves as it did, the later one winning: `AriadneHostVerbs.ANameTwoTablesBindResolvesInTheirOrder`) | 1. the host's verbs (`register_verb`) | `host_only` | arbitrary host code, run in the calling step |
| | 2. `(quit [code])` (`register_quit`) | `host_proxied` | it writes the AppRuntime's close request and exit code |
| | 3. the host's async verbs (`register_async_verb`) | `any` | libcvc's own marshal on `*ictx.host`; the work runs on the app's background pool; the done channel goes to the calling program's group |
| | 4. `data-load`, `data-reload`, `data-status`, `data-files`, `data-file` | `host_proxied` | they walk the tree raw (`data.cpp`); the body binds them only for a program of its own app, which it checks through a pinned walk |
| | 5. the host's functions (`register_function`) | `host_only` | the host's code, run in the calling step; pycvc's take the GIL |
| | 6. the host's async functions (`register_async_function`) | `host_only` | the host's marshal runs in the calling step (pycvc's takes the GIL; a C++ host's is unaudited), on `*ictx.host` |
| | 7. the host's async work functions (`register_async_work_function`; a script lane's `export_activation`, master's #1093) | `host_only` | the work's start runs in the calling step (an exported call starts its activation there, `Runtime::start_process`), on `*ictx.host`; it finishes the call through the host it was made on (`async_call::starting_host`); where that host can't park (init:'s, inline), the blocking form instead (master's #1094); where it parks, `(name ...)` is the sliced form, the calling program's own work (master's #1105) |
| net (`register_net_intrinsics`) | `http-get`, `http-request`, `fetch` (and their `-async` forms), `ws-*`, `net-allowed?`, `net-auth-*` | `any` | the kernels run on the app's background pool and complete on their call's scheduler; the WebSocket table and each connection's sends lock; the policy is immutable once the host made it; and the credential store locks: every `CredentialStore` member that reads or writes its entries, bindings or renewers holds its mutex, so `net-allowed?` and `net-auth-*` need no host thread (`net-auth-forget` and `-clear` do blocking file I/O on whatever thread pumps: a cost, not a race) |
| | `open-url` | `host_proxied` | it opens a tab in the user's browser |
| | `http-upload` (and `-async`; a provider of its own, master's #1190) | `any` | the plan is built where it is called, the app's picked files locking (`PickedFiles`); its progress path is under `ictx.root_path`, no tree walk; the blocking upload runs on the app's background pool, and a started one (a browser page) settles through its host's finisher, as a started request does |
| streams (`register_stream_intrinsics`) | `stream-open`, `stream-info`, `stream-close` | `any` | mutex-guarded tables; descriptors written through pinned walks; a stream posts to the group it was opened in |
| | `raster-*` (a provider of its own, master's #1236) | `host_proxied` | synchronous; `raster-open` and `raster-publish` write the raster's mirrors into the tree raw (`write_node`), and one thread paints and publishes a raster; a raster's stream posts to group 0 (it names no scheduler) |
| room (`register_room_intrinsics`) | `room-*` and `chat-*` | `host_proxied` | they write the app-global room tree raw, and use a room's chat client outside the room table's lock |
| | `room-call`, `room-call-opts`, `room-run`, `room-run-opts` (and their `-async` forms; `register_room_call_intrinsics`, which `register_room_intrinsics` calls; `room-run` is master's #1273) | `host_only` (registered without a kind; not yet audited) | their async functions are on the app's host, which outlives every group: a reply settles on the relay client's reader thread through `host.finish`, so moving them to `*ictx.host` needs a finisher, as net's started requests have |
| room-media (`register_room_media_intrinsics`) | `room-publish`, `room-subscribe` | `host_proxied` | they write the room tree raw and drive the bridge; a subscribed proxy posts to the caller's group |
| oidc (`enable_oidc`) | `oidc-*` | `host_proxied` | process-global sessions, stepped by `pump_oidc` on the host thread; a document that uses oidc stays in group 0 (S1-Q6) |
| e2ee (`enable_e2ee`, `register_e2ee_intrinsics`; master's #1191) | `e2ee-*` | `host_only` (registered without a kind; not yet audited) | the store locks; `e2ee-backup` and `e2ee-restore` are async functions on `*ictx.host`; in an app that installs them an isolated document is placed in a host-affinity group (`host_only_bindings`) |
| `nav_compute` (the example) | `nav-step` | `any` | its marshal touches nothing, and its kernel runs on the background pool |
| The backend's verbs (the Runtime's own, `Runtime::Impl::install_host_verbs`) | `clipboard-set` (where the backend has a clipboard), `fullscreen` | `host_proxied` | they call the backend, whose window and clipboard are the host thread's; `has?` sees them in an `any` group too (`AriadneIsolatedDocs.TheBackendsVerbsRunOnTheFramesThread`) |
| | `file-pick` (where there is a backend), `file-info`, `file-forget` (master's #1190) | bound as they are in every group | `file-info` and `file-forget` lock the app's `PickedFiles`; `file-pick` is async, so it is not proxied: it parks on the program's own host, claims the Runtime's picker hub under its lock where it is called, and opens the picker on the host thread (`exec_pool::run_on_host` for the group the verbs were bound for; inline when it is called there, or in group 0); the answer goes through the host's finisher |
| | `save-url` (where there is a backend, §5.29) | bound as it is in every group | async, so not proxied: it parks on the program's own host and hands the save to the Runtime's save hub under its lock, from wherever it is called; the drain starts it on the host thread, where the Save dialog is asked (`AriadneIsolatedDocs.SaveUrlAsksForAPathOnTheFramesThread`); the answer goes through the host's finisher |
| | `notify`, `notify-read`, `notify-clear`, `notify-read-all`, `notify-clear-all`, `notify-status`, `notify-list` (master's #1241) | `host_proxied` | the feed locks, but `cvc::notify` mirrors it into the app's `notify.*` subtree raw on the caller's thread (4.8). What they capture (the program's scope, the source the feed names for it and a copy of the mounts' names) is taken on the host thread when its context is made (`notify_scope`); a spawned child binds from its parent's copy, as `mount_names` is the host thread's |
| cvcGL media and stream verbs (`media_verbs.cpp`, `stream_verbs.cpp`) | `stream-capture-camera`, `stream-capture-audio`, `stream-play-audio`, `stream-set-muted`, `gl-bind-stream` | `host_only` (one-argument form) | SDL's camera and audio on their owner thread, GL on the render thread |
| contours and point classes (`install_contour_intrinsics`, `install_point_class_intrinsics`; master's #1156 and #1160) | `contours.info`, `point-classes.add`, `-remove`, `-points`, `-info`, and the param verbs `params.defaults` and `params.check` (`register_param_intrinsics`) | `any` | a stack or point-classes argument is a data object (shared under its read-only contract, 4.3) or a path read through `job_call::input_any`, which holds the node it reads (`findThroughLinksShared`, as `state-get` does; it walked raw before) and copies its data under the node's lock; an edit changes its own copy and returns a new data object; the param verbs read the app's parameter registry, locked (`param_dsl.cpp`), whose tables' `defaults` and `check` are pure. The body binds these natives and re-registers the two tables under the registry's locks; `install_*` made the registry, so on a worker that creates nothing and fires no app signal (`AriadneIsolatedDocs.ContoursAndPointClassesKeepAnAnyGroup`) |
| skeletons and segmentation (`add_skeleton_intrinsics`, master's #1171; `install_segmentation_intrinsics`, master's #1252) | the job ops `skeleton.compute`, `segment.seeded`, `segment.critical-points` and `segment.surfaces` (and their `-async` and `-start` forms), `job.cancel` and the param verbs (`register_job_op`, `register_job_intrinsics`) | `host_only` (audited, registered with the kind) | the three job forms start the job's sliced task from the calling step (`schedule_sliced_job`), which sweeps and `execute`s on group 0's scheduler (`app.exec_scheduler()`: `get_process_info`, `reap`, `drain_ingress`, `execute`), while `exec_pump_frame`'s caller may be pumping group 0 (`host_first`) beside the helpers: `execute` and `reap` keep the pump owner's rule (S1-Q4), an abort under `CVC_EXEC_VERIFY` and a race on group 0's tables otherwise. `-start` also writes its node keys through raw walks (`job_keys`: `childThroughLinks`), in the call and then from the task's steps in group 0 while the document's groups step, and a start it can't make posts to the feed (`cvc::notify`, a raw mirror). The rest would be `any`: the path inputs read through the held node (`job_call::input_any`); the task's `on_done` settles the call from group 0 under `call_link`'s mutex, which orders it with the call's cancel hook, through `async_host::finish`, which is thread-safe; `job.cancel` (`stop_sliced_job`) takes the task registry's lock and calls `sliced_job::cancel()`, thread-safe by its contract; the param verbs are the contours' row's. So in an app that installs either one an isolated document is placed in a host group (`host_only_bindings`; `AriadneIsolatedDocs.SkeletonAndSegmentationKeepAHostGroup`). `any` needs the task started off the worker: the two async forms hop to the host thread to schedule it, as `file-pick` opens its picker (`exec_pool::run_on_host`), `-start`, which returns the pid, goes to a `host_proxied` provider of its own, and `job_keys` writes through pinned walks; or the task runs in the calling program's own group, which changes where 4.12 says a document's sliced jobs run (a follow-up, 7) |

- **Provider rules.**
  - A provider's body runs where the env is built: on the host thread for an action, a resident,
    the init lane and the probes, but on the pumping thread for a spawned child (4.15), which is a
    worker in an `any` group. So a provider an `any` group runs (`any` or `host_proxied`) has a
    thread-safe body: every body above reads only its context, what it captured (immutable, atomic,
    weak or locked state) and AppRuntime's verb table, under that table's lock (4.12), and binds
    natives into the new env.
  - A `host_proxied` provider binds synchronous natives only: an async one, wrapped, would run its
    kernel inline on the caller, where its host has no running process, uncharged.
  - What a provider binds that is not a native goes into an `any` group's env as it is, so it is
    made fresh for each env, or is immutable: two groups' programs must never share a mutable value
    (invariant G, 4.3). No shipped provider binds one.
  - `has?` in an `any` group, which a worker may pump, answers from what `drain_begin` snapshotted
    on the host thread (the host's facts, and the names the providers bind there by kind), read
    under the Runtime's names lock; elsewhere it answers live.
  - A host has no way to give AppRuntime's own verbs and functions a kind other than the table's:
    one that wants an `any` verb registers its own provider with `register_action_intrinsics(...,
    any)`, as `nav_compute` does (a follow-up, 7).
  - A provider, or an AppRuntime verb or function, registered after a document's programs have
    started is bound in an isolated `any` group, if it is `host_only`, only once the placement is
    decided again: the first time nothing of the document runs, at the latest at its next restart
    (4.12, "Late registrations"); an `any` or `host_proxied` one binds in the next env built, since
    `install_providers` reads the registry each time.
- **A started call's finisher.** Work that answers by itself (an `async_work` whose `start` hands
  the call to a transport, which settles it from its own thread: net's started requests, a
  started `fetch`) keeps its host's finisher (`async_host::make_finisher()`), never the host.
  `finisher::finish` posts a settled call's outcome as `async_host::finish` does, but under the
  host's state lock and only while the host has not begun to shut down; the shutdown sets its
  stopped flag under that lock. So a transport answering as an isolated document's group goes
  touches neither the group's host nor its scheduler, and the shutdown has cancelled the call.
  The lock order is the host's state lock, then the scheduler's ingress lock. A work checks
  `cancel_requested()` before it settles, so a cancelled call keeps the outcome its cancel gave it
  (`AsyncCalls.AStartedCallsFinisherPostsOnlyWhileItsHostIsUp`).
  - The shutdown (`async_host::shutdown`) sets `stopped` and takes the live calls under that lock,
    releases it, cancels them, so their `on_cancel` hooks run outside it, then waits under the lock
    for the running kernels (R1b skeptic m6). A hook may therefore wait for a thread that is
    finishing the call through a finisher (an abort that joins its transport's thread): that thread
    gets the lock, sees `stopped` and posts nothing
    (`AsyncCalls.AShutdownsCancelHookMayWaitForAThreadInTheFinisher`).
- **A cancelled request stops its transfer** (R1b skeptic m1). `cvc::net::HttpRequest::cancelled`
  is a predicate asked before a request is made and about once a second while it is in flight
  (the curl backend's progress callback); once it returns true the transfer is aborted and the
  reply is a transport failure, "cvc::net: cancelled". Code that builds requests for its caller
  takes the predicate as an argument: `resolve(uri, base, cancelled)` hands it to the scheme's
  `UriHandler` (the http(s) handlers, cached or not, set it on their request), and
  `CredentialRenewer::renew(rejected, cancelled)` sets it on the refresh. Net's blocking
  kernels, `http_kernel` and `uri_fetch_kernel`, pass their call's `cancel_requested()`. (It
  began as `HttpCancelScope`, a `thread_local` over the kernel; that carried context past the
  functions' arguments, which the no-singletons rule forbids, so it went.) A kill
  (`cancel_async_calls`) and a host's shutdown both cancel the call, so either ends the transfer
  in about a second, not at the server's reply or the request's timeout (30 s by default): a
  teardown that waits for its group's kernels waits that long at most for a request. The
  browser's fetch ignores the predicate (`AriadneNetHost.ACancelledRequestStopsItsTransfer`,
  `NetCurlBackend.ACancelledRequestStopsItsTransfer`).
- **Whole WebSocket frames.** `ws-send` is `any`, so two documents on two workers may send on one
  connection at once (a handle is app-global). A connection sends one frame at a time, whole: its
  send lock is held across the frame (a close's too), while its handle lock is still taken per
  chunk so the reader goes on receiving between them; libcurl continues a partly sent frame with
  the next send's bytes, so messages used to interleave
  (`NetWsClient.TwoThreadsSendingOnOneConnectionSendWholeMessages`).

- **The host-call queue** (`exec_pool::run_on_host`):
  - A body queued on a worker goes onto the queue of the `pump_all` call pumping the worker's
    group. That call's caller runs the queue while it waits at the join, and `pump_all` returns
    only with its queue empty.
  - The caller runs a parked process's body once the group's pump has ended (the process resumes
    at the group's next pump anyway), so no thread pumps the group meanwhile, and the body runs
    with the group's registry and random stream bound.
  - At a point that cannot park (`can_await()` false: a generator body), a `host_proxied` call
    blocks its worker until the caller has run it (`detail::run_on_host_waiting`): the caller runs
    such a body as soon as it services its queue, while the worker waits.
  - When the calling thread is that `pump_all`'s caller, or no `pump_all` pumps its group, the body
    runs inline, so a caller never waits for itself, at threads 0 included.
  - A group's teardown purges the group's entries unrun (its kills have settled their calls as
    cancelled), waiting for one its caller is running now.
  - A body, like a deferred `on_complete` callback, must not call `pump_all` or destroy a group
    (debug assertions).
  - **Rule: the host thread never blocks without servicing the host-call queue.** In Stage 1 that
    is the fork-join join. S2a adds `wait_for_work`, `with_group`'s and `detach`'s waits, the
    teardown's wait for a pump (`detail::detach_begin`), `take_failed`, and `pump_host`, which
    never blocks; S2b adds `kill_owner`. A blocked worker therefore always makes progress. The
    exceptions, each found deadlock-free (R2b's S-m6), are the teardown after it has left the pool
    (the kills, and the host's shutdown waiting for its kernels: the group's own entries are gone
    by then, and a worker blocked on another group's waiting body for this thread waits that
    long), and the token's take in a detach or `take_failed` while a thread outside the
    pool holds it (`take_token`'s short sleeps: a host that took `pump_owner_scope` itself instead
    of `with_group`). A `pump_all` called by an attaching thread services its continuous queue in
    its join too, beside its call's queue.
  - Each `pump_all` call has its own queue, which only its caller services (S1-Q11), so a host
    thread never waits behind another caller's batch. So with two callers at once (an Ariadne
    frame beside an `ExecPool.run_all`, or two host threads), one provider's `host_proxied` bodies
    can run on two threads at once: "the host thread" is the caller of the body's `pump_all`, not
    one fixed thread, and a provider whose state only one thread may touch serializes its bodies
    itself.
  - **In continuous mode** (S2a, S2-Q5) no `pump_all` holds an attached group, so the queue is per
    attaching thread (the one that called `attach`), not per call, and "the host thread" of a
    group is its attaching thread:
    - A worker pumping an attached group queues a body there, and the thread runs it in its
      `pump_host`, `wait_for_work`, `with_group` and `detach` (and a teardown's `detach_begin`),
      taking the group's token as `with_group` does, so a body never runs beside a pump, with the
      group's registry and random stream bound. One group's bodies run in the order they were
      queued, except that a waiting body (`run_on_host_waiting`) runs at once, under its blocked
      worker's token, so it may run before an earlier non-waiting body of its group (another
      process's). On the attaching thread's own pumps (a group only it pumps) a body runs inline.
    - A worker-pumped group's `on_complete` callbacks go onto the same queue (below).
    - An exception an entry throws, or an inline `on_complete`'s, is rethrown from `pump_host` or
      `wait_for_work` once it is done, as `pump_all` rethrows; from `with_group`, `fn`'s wins.
    - `detach` runs the group's queued entries on the detaching thread; a teardown drops them
      unrun (its kills settle their calls as cancelled), as `purge_host_calls` does for a
      `pump_all`'s queue.
    - The calls that would wait for themselves refuse (`std::logic_error`): `detach` inside the
      group's own pump (an inline native or callback of a group its attaching thread pumps) or
      inside its own waiting body, and `with_group` inside its own waiting body (inside its own
      pump or hold, `with_group` nests). A teardown in any of those places aborts in every build,
      as inside the group's own pump (`detail::host_held_here`, 4.17).
    - A host that stops servicing blocks a worker waiting on one of its waiting bodies: the pool
      counts each such wait over 10 ms (`pool_stats::long_host_waits`), logs it once a group a
      minute while it waits, and leaves that worker out of `active_workers`. Only a waiting body
      blocks a worker; a busy host freezes no group (4.4's hold handoff).
  - libcvc's own builtins and stdlib are `any`. pycvc's Python natives are `any`, because
    `call_python` takes the GIL itself, so they serialize on the GIL.
- **`on_complete` callbacks** (5 item 9; built in Stage 1a). In a threaded `pump_all` (workers,
  not deterministic) a callback given through `exec_group::execute` is queued, whichever thread
  pumps its group, a worker or the caller, and the `pump_all`'s caller runs it after the join:
  group by group in the order their pumps ended, each group's in completion order, with the
  group's registry and random stream bound. So whether a callback is deferred does not depend on
  which thread took its group, and none runs while a worker pumps a group of the same call. If one
  throws, the rest still run, and `pump_all` rethrows the first. Before, a throw left the pump at
  once; the group's other processes now finish their pump first. The values a callback receives
  are group-owned, so a host drops them between pumps. At threads 0, in deterministic mode, and
  outside a `pump_all`, callbacks run inline, as today, and a throw ends the pump (rethrown from
  `pump_all` after the join); so do `host_first`'s. A callback given to the group's scheduler
  directly (`sched().execute`, which also copies no AST and defaults no owner) runs where the group
  is pumped, inside the pump, on a worker included. In continuous mode (S2a, S2-Q5) a
  worker-pumped attached group's callbacks are queued on its attaching thread's host queue and run
  there, in completion order, under the group's token with its registry and stream bound (in
  `pump_host`, `wait_for_work`, `with_group` or `detach`); on the attaching thread's own pumps they
  run inline. A failed group's are run by `take_failed` (4.17).
- **Kernel pools** (C's graft; Q9; built in S2a, S2-Q11). `perf/async` gives one persistent
  background pool, and until the app's exec pool has workers every kernel runs there, as before.
  - Once `app::exec_pool()` is built with workers, group workers compete with kernels for cores,
    and the pools split, for the app's life (`app::trySubmitKernel`, which the exec async host
    calls for `executor_kind::background`):
    - `background_cpu`: max(1, cores - exec workers) persistent workers of its own, started
      together when its first kernel comes, in priority order and FIFO within one, runs every
      kernel but an I/O call's;
    - `background_io` is the existing background pool, at its size (`setThreadPoolSize`'s,
      `hardware_concurrency()` by default) and with its other tasks: it runs I/O calls' kernels,
      picked by the existing `async_options::io` (set by the net and room calls), and
      `compute_async`'s blocking jobs.
  - As designed first, `background_io` was to be larger and picked by a new registration option;
    the existing pool's size and flag served (S2.md section 0, row 24). At threads 0, in a build
    without threads, and for a pool built apart from the app's (`std::make_unique<exec_pool>`)
    nothing splits. A kernel that finds no `background_cpu` worker can be started goes to the
    background pool. `wait_for_threads()` and `~app` interrupt and wait for `background_cpu`'s
    tasks as for the background pool's; `getActiveThreadCount()` and `getPendingThreadCount()`
    count `background_io`'s only, and `backgroundCpuPoolSize()` is the other's size;
    `kernelPoolHere()` says which pool the calling thread works for.
  - This reverses settled question 4 of
    [`docs/STATE_EXEC_EXCEPTIONS.md`](STATE_EXEC_EXCEPTIONS.md) ("There's no separate I/O pool";
    section 3.5) once the exec pool has workers, as the user decided (Q9); that document says so.
- **Blocking steps** (B21). An inline kernel or a `call->wait` at a point that cannot park
  (`intrinsics.cpp:1049, 1135`, `async_host.cpp:541-560` at a2e13d49) blocks only the worker
  pumping that group.
  - Other workers keep pumping other groups, which is better than today, where it stalls everything.
  - **The long-step monitor** (S2a.7, S2-Q11), as BEAM's `long_schedule`: a step that takes longer
    than its scheduler's threshold, one that throws included, is counted
    (`async_scheduler::long_steps()`) and reported to the scheduler's sink with the call-site name
    of the native it ended in, at most once per name per minute. The name is
    `evaluator_state::native_site`: the call's head symbol (`+`, `f` in `(f x)`), "native" for a
    function a deep-data job called, "with-lock" for a lock wait, "super", and "(no native)" when
    the step applied none. At `slice_steps` above 1 it times a run's windows between the run's
    clock readings (4.4, Stage S) and names a window's last step's native. The threshold is the
    tree's `state_exec.long_step_ms` when set (0: off; 4.13), else the scheduler's default
    (`set_long_step_default`): 1 ms for every group a pool with workers pumps, fork-join or
    continuous, given at its first pump there, else 0. An `exec_group` logs through its app at
    level 2, `long step: <native> took <ms> ms (group '<name>')`, and group 0 likewise with
    `(group 0)`. Off, it reads no clock. The window is wall time, so on a loaded machine the OS's
    preemption can make any step long at the 1 ms default; the line is rate-limited per name.
  - A worker blocked over 10 ms on a host body is left out of `pool_stats::active_workers`. The
    compensating worker (Go's syscall handoff) is deferred (S2-Q11): it follows only if
    `mt.groups.async` shows workers starved by inline kernels.

### 4.10 Budgets and time accounting

- **Per process: unchanged.** `max_steps`, `max_time`, `max_memory`, `max_alloc_bytes`,
  `max_step_time`, the message limits and async charges
  ([`docs/STATE_EXEC_EXCEPTIONS.md`](STATE_EXEC_EXCEPTIONS.md) 3.8) all have one writer, the
  group's pumping thread.
  - A step runs wholly on one thread, so `thread_cpu_seconds()` deltas stay valid
    (`process.h:182-186`; `types.h:322-324`).
  - With Stage S's runs (4.4), a run is on one thread too, and a group changes threads only
    between pumps. In a run, `max_steps` and the message limits are checked at every step, so they
    stay exact, and the
    process's time at the 16-step clock readings, both halves of `max_time` (the run's CPU so far
    is read there while it charges CPU). The deadline guard, armed once per run with the time left,
    cuts only a native's long loop: no deadline is checked between a run's plain steps, so it does
    not bound the run. CPU time is charged at the run's end, each step's cap (`max_time / 32`)
    scaled by the run's steps. A process with `max_step_time` or `max_memory` keeps one step a
    pick.
- **Lock waits** are parks and are not charged, like `msg-recv`. Ariadne actions, and the children
  they spawn, get a default lock timeout (`ariadne.exec.lock_timeout`, 1.0 s), since their
  budgets never end a park. Init scripts never wait: they run synchronously on the host thread,
  where no resident can release, so their context forbids lock waits (`lock_wait_allowed`
  false), as does the context of every child they spawn, and a contended init request fails at
  once, whatever its `:timeout`. Uncontended `with-lock` adds no step, so step budgets are
  unchanged ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 5.5, 8.8).
- **Per pump.** Each group gets its own pump budget (`pump_budget`): Ariadne's 200000 steps and
  0.1 s, which `app::exec_pump_frame()` gives too, or `Exec`'s slice (2000000 steps and 0.05 s,
  which `ExecPool.run_all` gives each pooled `Exec` per round). `time_budget` charges thread CPU
  past its half-way point, so a pump descheduled by oversubscription still completes its quick
  work (`types.cpp:94-110`; [`docs/ARIADNE.md`](ARIADNE.md) 2.2). With Stage S's runs, a run counts
  the steps it charged against the pump's step budget, clipped to what is left of it, and the
  pump's time budget is checked at the run's clock readings (steps 2, 4, 8, 16, then every 16th),
  each charged as the steps since the last check (`time_budget::spent(now, checks)`), so a run of
  costly steps stretches the budget no more than one step a pick does.
- **Per frame** (built in Stage 1a). `pump_all(groups, budget, deadline)` also takes a wall
  deadline: `exec_pump_frame` passes 0.1 s from its entry, `ExecPool.run_all` none.
  - A group starts only if the deadline has not passed, and its pump's time budget is the smaller
    of its own and the time left. A group not started counts in `stats().skipped`.
  - Groups that did not start are put first in the next frame's order.
  - So are groups the deadline short-changed, counted in `stats().short_changed`: a group that
    started with less than half the call left (from `pump_all`'s entry to the deadline), whose
    pump the deadline ended with a process still runnable and steps to spare. Without this, a
    group queued behind one that takes nearly the whole frame starts every frame just before the
    deadline, is never skipped, and gets only that sliver: `state_exec_bench`'s `mt.ariadne_docs`
    at docs 2, threads 0 on a Debug build, where one 96 ms tick left the other document 4 ms a
    frame, and it never finished a tick (`ExecPool.AGroupTheDeadlineCutsShortGoesFirstNextTime`).
    A group started with half the call or more is not short-changed, so k groups that each fill a
    frame still take turns, each starting at least once in k frames. The same mark applies in the
    threaded path, where it puts the group ahead of the LPT order.
  - With more groups than threads, the frame stays bounded by about 0.1 s plus one pump, not by
    ceil(G / threads) x 0.1 s.
  - Group 0's pump in `exec_pump_frame` (4.12) does not starve the frame groups: a frame group
    skipped in one frame starts first in the next, before group 0 whenever the caller pumps it
    (4.4), so a busy group 0 delays a frame group by one frame at most, at threads 0 and for
    host-affinity groups as well.
- **Ariadne's budget changes meaning only for hosts that opt in** (built in Stage 1b). With plain
  `drain()`, 200000 steps and 0.1 s cover every document in group 0 together, once per
  `Runtime::drain`; a host that calls `exec_pump_frame` gives group 0 one such pump a frame (5
  item 10); and an isolated document gets its own 200000 and 0.1 s per frame (5 item 11).
- **Hybrid CPUs.** A step on an E-core is about 1.6x slower, so `max_time` and Ariadne's 0.1 s
  action cap burn faster there. Step budgets are unaffected. P-core placement first (4.4).
- **`math.random`** (B26; built in Stage 1a). It draws from the `random_stream` (`stdlib.h`) bound
  on the calling thread, else from the thread's own engine, which bare evaluators and bare
  schedulers keep. A group's stream, like the app scheduler's and each pycvc `Exec`'s, is set on
  its scheduler (`set_random_stream`), which binds it with the registry (4.1), so it does not
  change when the pumping thread does. It is seeded on first use: from `exec_group::options::seed`
  when given, else from a hash of the group's name in deterministic mode, else from eight
  `std::random_device` words (the thread's engine takes one, which allows only 2^32 streams).
  `uniform_real_distribution` differs between standard libraries, so a seeded stream repeats on
  one platform, not across them.

### 4.11 Ordering guarantees

**Kept, at any thread count:**
1. **Inside a group, everything:** round robin, step counts, message order, broadcast and frame
   rules. A group's run equals its solo run, given the same inputs at the same pump boundaries.
   This is the oracle of section 8 (GR-1).
2. A process's steps never run concurrently, and keep program order.
3. FIFO per (sender group, channel) across groups, a host thread's posts likewise, across a home's
   teardown too (built in S2b: MS-7, MS-7b).
4. A broadcast reaches every waiter registered at the channel's home when the send is applied,
   local and remote (a record past its deadline excepted), each receiving group with an envelope
   of its own (MS-4).
5. No message is lost to an expiry, kill or reap race, inside or across groups, nor to a home's
   teardown, and none is delivered twice (MS-5, MS-6, MS-12, ST-1, ST-2). The drops left are
   counted (4.17): a full pending FIFO, the messages of keys a torn-down group did not home (a `#`
   key's, an island's own), and what is posted to group 0 as the app goes.
6. An `await` crosses exactly one frame. `wake_awaiting` runs once per group per pump, and a
   multi-document host pumps once per frame (B29).
7. A quick Ariadne action completes within its drain, and render never runs during a fork-join
   pump. That holds for a group the frame starts: with more groups than pumping threads and
   pumps that outlast the frame's deadline, a group not started by then is skipped (4.10), starts
   first next frame, and its action completes then. As built in Stage 1b, one more exception: in
   an isolated `any` document whose group a worker pumps, an action that calls a `host_proxied`
   verb (`quit`, the `data-*` verbs, `open-url`, the room and chat verbs; oidc's never run there,
   S1-Q6) parks at the call, and the frame's caller runs the verb after the group's pump, so the
   action resumes at the group's next pump: it completes a frame later. When the frame's thread
   pumps that group (a lone isolated document under `drain()`, usually, 4.12), the verb runs
   inline, as in group 0.
8. State-tree writes are atomic per node, as today.
9. `print` writes whole lines: it formats the line outside any lock (a list argument's in its
   data job), then writes it with its newline in one `std::cout.write` under one process-wide
   mutex, never held across a data job or DSL code (`builtin_print`, `write_print_line`; built in
   Stage 0). Its text and charging are unchanged.
10. Conflicting lock requests are granted in order of arrival, whichever groups their processes
    are in, and a grant is never lost or released twice in an expiry, kill, reap or move race: the
    waiter takes it, or its end releases it.

**Not kept between different groups:**
1. Interleaving and relative progress. Deterministic mode reproduces them.
2. The order of messages from different groups, and the position of a requeued message (handed out
   after messages its sender sent later). As built in S2b two more gaps are documented (4.6): once
   a prefix's home goes, islands no longer exchange messages on its keys; and a document that moves
   into a group leaves its keys' pending messages, and other groups' waits on them, at group 0.
3. The immediacy of cross-group kill, pause and resume (S2b), `signal` (a host's `post_control`)
   and `set-priority` (S2c), and of a lock grant to a waiter in another group. They land at the
   target's next drain, between its steps. A published row's status and identity are as of its
   group's last run loop, and its counters may lag 100 ms (S2b), so cross-group `ps` (S2c) can
   lag one slice.
4. Strict priority across groups: each group's policy holds inside it. Between groups, Stage 2
   weights a group's pump share by its best runnable priority (4.4), and a lock boost raises a
   holder inside its own group.
5. That a reader in one group sees all of another group's writes from one step at once, across
   nodes.

### 4.12 Host APIs and how the hosts use them

**`exec_group`** (`inc/cvc/state/state_exec/exec_group.h`,
`src/cvc/state/state_exec/exec_group.cpp`; built in Stage 1a):

```cpp
enum class group_affinity { any, host };
struct pump_budget { std::uint64_t steps; double seconds; };  // seconds: infinity = no limit
struct pump_result { std::uint64_t steps = 0; int woken = 0; bool failed = false;
                     bool runnable = false;  // a process still runnable at its end
                     // Stage 2 (S2a): what the pump left, from async_scheduler::run_report
                     clock::time_point next_deadline = clock::time_point::max();
                     bool deadline_precise = false; std::optional<int> best_runnable;
                     bool awaiting_frame = false; };
class exec_group {
 public:
  struct options {
    std::string name;                       // logs; the random seed in deterministic mode
    std::string owner;                      // the owner tag of what it runs
    group_affinity affinity = group_affinity::any;
    cvc::app *app = nullptr;                // settings, lock manager, pid source, kernel pool
    cvc::state *watch_root = nullptr;       // null: the app's root
    environment_ptr base;                   // the scope its global env extends; null: the builtins
    std::optional<std::uint64_t> seed;      // math.random's seed; unset: random_device words
    cvc::thread_class thread_class = cvc::thread_class::normal; // L4 and Stage 2; ignored
    std::vector<std::string> channel_prefixes;                  // S2b: the keys it is the home of
    std::function<void(exec_group &)> pump_hook_for_test;       // GR-12
    std::function<void(exec_group &)> teardown_hook_for_test;   // GL-2
  };
  explicit exec_group(options);
  ~exec_group();                            // the teardown of 4.2
  async_scheduler &sched();
  async_host &host();                       // built on first use
  pump_result pump(const pump_budget &);    // drain_ingress, wake_awaiting, sync_run_steps
  bool wants_pump() const;                  // runnable, a frame-waiter, ingress, a timer due
  int execute(const std::string &script, const execute_options & = {}); // the group's owner
  int execute(const value_t &expr, const execute_options & = {}); // copies the AST (B12)
  void install(const environment_ptr &env, const std::string &name, native_fn,
               provider_affinity);          // a native by its kind (4.9)
  bool failed() const;                      // a pump failed it (4.17)
  cycle_registry *registry() const;
  static exec_group *current(const exec_context *ctx); // the group whose pump runs ctx's work
  bool pumping_here() const;                // whether the calling thread pumps it now
  const options &opts() const;
  const group_ref &route() const;           // S2b: its handle in the app's router (4.6)
};
```

- **Construction** builds the group's scheduler as `app::exec_scheduler()` builds the app's: the
  policy from `state_exec.policy`, the watch root (`options::watch_root`, else the app's root), the
  host parser and data defaults, the base env (4.2), the app's pid source (4.5), its own registry
  and random stream (4.7, 4.10), and the app's lock manager in the manager's own mode (S1-Q1,
  4.13). With no app, it has no pid source and no lock manager. Since S2b it also joins the app's
  routing: it makes its handle (`route()`), gives it to its scheduler with the app's router
  (`set_router`), and registers its `channel_prefixes` there (4.6); with no app it has none.
  Its teardown leaves the router (`leave_router`) after the lock port's close and the pool's
  detach, before the kills (4.6, "Teardown and rehoming").
- **`execute(value_t)`** copies the AST's lists and dicts, keeping their sharing and cycles, and
  shares its atoms (B12). It copies always, not only when the value is shared, since the caller's
  reference is always there: so two groups, and the host's AST, never share a quoted literal or the
  closure-body cache's keys. A script is read inside its process already. Both forms submit with
  the group's `options::owner` when the `execute_options` give none, so a host's
  `kill_owner(group.opts().owner)` reaches what the group runs. A host that submits through
  `sched()` directly gets none of this: no copy, no owner, no deferred `on_complete` (4.9).
- **`wants_pump()`** is true when a pump has work: a runnable process, a process awaiting the next
  frame (`awaiting_frame_count()`, which the pump's `wake_awaiting` readies), or something
  `wait_for_work` would wake for, already due (pending ingress, a lock post, a timer due, a call to
  charge). It reads state only the pump owner may read, so continuous mode's release reads the
  pump's `pump_result` instead (4.4): `runnable`, `next_deadline` and `deadline_precise`,
  `best_runnable` and `awaiting_frame`, which the pump copies under the token from its run loop's
  report (`async_scheduler::last_run_report()`, computed only while a wake notifier is installed;
  section 5).
- A value a host posts to a group's scheduler (`post_message`) is handed over, moved in: the host
  keeps no reference to a compound value it posted, and never posts one value to two groups
  (invariant G, 4.3). Nothing checks it in Stage 1 (`CVC_EXEC_VERIFY`'s tagging is not built), so
  a value shared that way is a data race in a release build.
- On an attached group (S2a), `execute` from a thread that neither pumps nor holds the group (a
  host outside `with_group`) runs under the pool's `with_group`, so it waits for a pump in progress
  and the group is woken afterwards; its `on_complete` then runs on the attaching thread's host
  queue when a worker pumps the group (4.9). The host's other touches of an attached group's
  scheduler (reads, kills, reaps, `sched().execute`) go through `with_group` (below); a post
  (`post_message`, `post_control`) stays callable from any thread, and wakes the group.

**`exec_pool`** (`inc/cvc/core/exec_pool.h`, `src/cvc/core/exec_pool.cpp`; Stage 1a's fork-join
half; `app::exec_pool()`):

```cpp
struct pool_options {
  static constexpr unsigned auto_threads = unsigned(-1);
  unsigned threads = 0;                     // workers besides the caller; 0 = every pump inline
  bool deterministic = false;
  double inline_below = 100e-6;             // adaptive helper wake (4.4)
  cpu_set placement = cpu_set::performance;
  cvc::thread_class worker_class = cvc::thread_class::normal; // S2c: each worker, once (4.1)
  // Stage 2 (S2a; S2-Q12, S2-Q13, S2-Q17)
  std::uint64_t pump_steps = 20000;         // one continuous pump's budget (deterministic: steps)
  double pump_seconds = 2e-3;
  bool priority_weights = false;            // S2c: weighted virtual time, LPT's tie-break (4.4)
  bool force_move = false;                  // as CVC_EXEC_FORCE_MOVE=1, for this pool, both modes
  // Stage 3 (S3c): forced process moves, as CVC_EXEC_FORCE_PROCESS_MOVE=1 (4.13)
  bool force_process_move = false;
};
struct pool_stats { std::uint64_t pumps, helper_wakes, skipped, worker_pumps;
                    unsigned effective_threads; std::uint64_t short_changed;
                    // Stage 2 (S2a): continuous mode's counters
                    std::uint64_t wakes, timer_wakes, requeues, parks, empty_wakes, moves,
                                  host_pumps, long_host_waits;
                    unsigned attached, active_workers;
                    std::uint64_t fuzz_points; };
class exec_pool {
 public:
  explicit exec_pool(const pool_options &);
  exec_pool(const pool_options &, cvc::app *app); // S2b: its routing is the app's
  ~exec_pool();                             // stops the workers after their current pumps
  // Stage 1: fork-join
  // Each returns the groups it failed. Nothing is kept per thread: a group being pumped points at
  // its call's entry (pool_link().call), which says which thread pumps it.
  std::vector<exec_group *> pump_all(std::span<exec_group *const>, const pump_budget &,
                                     clock::time_point deadline);
  std::vector<exec_group *> pump_all(std::span<exec_group *const>, const pump_budget &,
                                     clock::time_point deadline,
                                     const std::function<void()> &host_first); // group 0
  unsigned threads() const;                 // the workers running, after the clamps
  pool_stats stats() const;
  void run_on_host(exec_group &, std::function<void()>); // the host-call queue (4.9)
  const pool_options &options() const;      // as given, before the clamps
  bool deterministic() const;               // its flag, or CVC_EXEC_DETERMINISTIC=1 at build
  std::vector<std::string> take_notes();    // the clamps and failed workers, for the owner to log
  void set_last_pump_for_test(exec_group &, double seconds); // GR-9
  // Stage 2a (built): continuous mode
  void attach(exec_group &);                // this thread becomes the group's attaching thread
  void detach(exec_group &);                // waits for a pump, servicing this thread's queue
  bool pump_host(double max_seconds);       // this thread's queue, then the groups only it pumps
  bool wait_for_work(double seconds);       // services this thread's host queue while it waits
  void with_group(exec_group &, const std::function<void()> &fn); // fn under the group's token
  std::vector<exec_group *> take_failed();  // this thread's attached groups that failed, detached
  bool attached(const exec_group &) const;  // any thread; a snapshot
  // Stage 2b (built): routing, control (4.5, 4.6)
  bool post_message(const std::string &channel, value_t value); // to its home; false: refused
  bool post_control(int pid, control_cmd cmd); // to its group; false: no such pid, a closed group
  void kill_owner(const std::string &owner); // returns once every group applied it
  std::optional<published_process> info(int pid); // its group's last published row
  // Stage 3 (S3c, built; S3b closes kill_owner's owner gate, 4.5). This text's
  // spawn_isolated is spawn_set::spawn (S3-Q3, below): the pool still owns no group.
  bool move(int pid, exec_group &to);       // waits for the verdict; refused inside pool work
  bool post_move(int pid, exec_group &to, std::function<void(bool)> done = {}); // no wait
};
// (A pool's worker pumps are its stats().worker_pumps; no process-wide total is kept.)
```

Stage 2's `pool_options` add `pump_steps` and `pump_seconds` (20000 steps, 2 ms: one continuous
pump's budget), `priority_weights` (false; 4.4) and `force_move`; this text first called the
budget `slice_steps` and `slice_seconds`, which name Stage S's runs now (S2.md section 0, row 4;
S2-Q17). S3c adds `force_process_move`, the forced process moves, apart from `force_move`'s group
moves (4.13). S2c applies `worker_class` and builds the weights, both off by default; only
`app::exec_pool()` reads their tree keys (4.13), and a pool built with options given
(`app::exec_pool(opts)`, pycvc's `ExecPool(threads=N)`) takes them as given, with none of the
tree's merged in. A later call whose options differ from the built pool's in `threads`,
`placement`, `deterministic`, `inline_below`, `priority_weights` or `worker_class` logs that they
were not applied. The pool owns no group: a group's owner destroys it before the pool goes (4.17). A
group whose lock home attached to a single-mode manager is marked caller-only
(`group_pool_link::caller_only`), and every pool pumps it on the caller of `pump_all` only, as a
host-affinity group, logging it once per pool (a debug build asserts when a pool with workers is
given one), so a pool built directly, or one app's pool pumping another app's groups, never steps
a single manager's homes on two threads (S1-Q1); attached, it is pumped by its attaching thread
only.

**Messaging and control across groups** (built in S2b; 4.5, 4.6; S2-Q8..S2-Q10). `app::exec_pool()`
builds its pool with the app (`exec_pool(opts, app)`), and the calls below use that app's router
and directory; a pool built with no app finds nothing (false, `nullopt`, no kills, no moves). Any
thread, unless said:
- `post_message(channel, value)`: `value` on `channel`, a resolved key (no chroot is applied), to
  the key's home, as a host's `async_scheduler::post_message` (it counts against the home's
  ingress cap; group 0's `post_message` while the router is off, and for a `#` key). False when the
  home refused it (its cap). The value is moved in, as any host post's (invariant G).
- `post_control(pid, cmd)`: `cmd` (a host's `kill`, `pause`, `resume`, `signal` or
  `set_priority`, unchecked) to the group the directory has `pid` in. True when that group took
  it, its `done` then called once, on the thread that applies it; false, `done` never called, for a
  pid not in the directory or a group being torn down. Never blocks.
- `kill_owner(owner)`: every process of `owner` in every group of the app, group 0 included, killed,
  returning once each group has applied it: the groups this thread may pump drained inline, the rest
  waited for while this thread services its host queue (4.5). Not from inside a pump, a host body or
  a callback of the pool, nor from a `done` or `on_end` that the wait of a `kill_owner` or `move`
  runs in its drain of an unattached group (`std::logic_error`). Since S3b it closes the owner's
  gate for its length and waits until no spawn entry or adopt of the owner is in flight, at most 10
  s without progress (4.5).
- `move(pid, to)` and `post_move(pid, to, done)` (built in S3c, S3c.1 `core: pool.move and forced
  process moves`; S3-Q9): `pid` moved to `to`, a group of its spawn set, through S3a's `move`
  control posted to the group the directory has it in (4.15, "Moving a process between groups").
  `move` waits for the verdict, getting the source pumped as `kill_owner` does (and the group the
  pid went on to, if it moved meanwhile), and is refused where `kill_owner` is; its wait ends with
  false when that group is a failed attached group, or the source has failed and the directory
  names none. `post_move` never
  waits, from any thread; its `done` is called by the group that applies or refuses the control,
  or with false by a destructor, and never for a post refused on the way.
- `info(pid)`: the row its group last published (`published_process`, S2-Q9; td said
  `std::optional<process_info>`, which carries a `value_t`), `nullopt` for a pid not in the
  directory or not published since its creation (its group publishes at its next run loop's end).

**Spawn sets** (`inc/cvc/core/spawn_set.h`, `src/cvc/core/spawn_set.cpp`; built in S3b, S3b.1
`core: spawn sets`, with S3b.0a-S3b.0d; S3-Q3). The groups an owner's `spawn-isolated` children
run in (4.15) belong to a host, not to the pool:

```cpp
class spawn_set {                           // namespace cvc
 public:
  enum class drive { frame, listed, attached };
  struct options {
    int groups = 0;                         // made now; 0: the pool's threads, at least 1
    drive how = drive::frame;
    // The child's context, made on the view (the target group's sched, host and tracker): when
    // set; else the parent's spawn_context on the view; else make_spawn_context()'s default.
    std::function<spawn_setup(const intrinsics_context &view)> context;
    std::shared_ptr<const void> host_family; // S3b.0c: each group's options::host_family (4.9)
  };
  spawn_set(cvc::app &, std::string owner, options); // the host thread; registers under owner
  ~spawn_set();                             // the host thread, outside a pump of its groups
  void retire();                            // S3b.0d: the teardown's steps 1-4 now
  int spawn(const std::string &script, execute_options, value_t args); // the host's own child
  std::vector<exec_group *> groups() const; // creation order, for a listed host's pump_all
  void service();                           // an attached host's thread: one pass
  std::optional<published_process> ended(int pid) const; // the last 1024 ended children
  const std::string &owner() const noexcept;
  bool closed() const noexcept;             // its teardown began
};
```

- **Made when the host opts in,** with all its groups at once (S3-Q3: a group can't be made inside
  a step, and lazy growth would pack a burst of spawns onto the first group): `groups` `exec_group`s
  named `<owner>.spawn.<i>`, with the owner's tag, `any` affinity, no channel prefix, `island`
  false (4.6) and `options::spawn_peers`, every group's handle, immutable once all are made (the
  target rule of `pool.move` and the peers of S3c's forced moves, 4.15). The set registers under
  its owner in the app's router (`exec_router::register_spawn_targets`, as a
  `detail::spawn_targets`, so `exec_router.h` names no core class), which is how the intrinsic
  finds it. A second set for one owner throws
  `std::logic_error`, and owner `""` `std::invalid_argument`. The set keeps its owner's gate (4.5).
  The hosts: Ariadne's `ariadne.exec.spawn_groups: k` (below), pycvc's `ExecPool(spawn_groups=k)`
  (below), and a C++ embedder that constructs one ([`docs/APP_API.md`](APP_API.md)).
- **Driven as the host drives its own groups,** so `host_proxied` bodies and deferred callbacks run
  on the host's thread (4.9): `frame` registers each group as a frame group (`exec_pump_frame`
  pumps it); `listed` leaves them to the host's own `pump_all` list (`groups()`); `attached`
  attaches them on the constructing thread, which services them (`service()`, or its own
  `pump_host` and `wait_for_work`). At threads 0 and in builds without threads every group is
  pumped on the host thread: `spawn-isolated` keeps its semantics (a copy of `args`, a fresh env,
  its own group) with no parallelism (SI-4). An idle group costs one check per pump.
- **`spawn(script, opts, args)`**, the design's host call: a child of the set's owner placed as
  the intrinsic places one (4.15), on a fresh context over the app's root chrooted at
  `opts.root_path`, with `args` (nil: none) copied as the intrinsic copies them.
- **The ended ring.** Each child's `on_end` records its row (pid, status, name, owner, uid, scope,
  parent, priority and floor, steps, run seconds) in a ring of the last 1024 ended children, which
  `ended(pid)` reads (`inspect` of an ended child, 4.15). The hooks hold only the ring, never the
  set or a group: they run on the thread that ends or refuses the child, possibly in a group's
  destructor after its host is gone, or after the set is gone.
- **Teardown** (`~spawn_set`, on the host thread, outside a pump of its groups): (1) close the set,
  so new spawns raise `RuntimeError`; (2) wait for the placements in flight, counted under the
  set's mutex; (3) unregister it from the router; (4) reset its frame handles or detach its
  attached groups; (5) destroy its groups, last made first, each teardown killing and reaping its
  processes and refusing its queued spawn entries (`placed(pid, false)`, the gate left). So every
  child of the set is gone when it returns, and `~app`'s assertion holds as long as the host
  destroys its set first. It kills only its own groups' processes, never `pool.kill_owner` (S3b.0b,
  the lead's departure from S3-Q3's step 4: a moved Ariadne document's retired set, destroyed at a
  later drain, would otherwise kill the document's processes in its new placement); a host that
  needs every process of its owner gone calls `pool.kill_owner` itself first, as Ariadne's `~Impl`
  does. `retire()` (S3b.0d) runs steps (1)-(4) now and leaves (5) to the destructor, so a host
  that moves its owner (Ariadne's `move_out`) makes a new set for the owner at once and destroys
  the old one once its groups' kernels have ended; it is idempotent.

**Continuous mode** (S2a; 4.4, 4.9; S2-Q4, S2-Q5). A C++ host attaches its groups and drives them
from its own thread:
- `attach(g)`: the calling thread becomes `g`'s attaching thread, the group's notifier is
  installed, and the group is woken once, so work posted before is seen. Refused
  (`std::logic_error`) when `g` is attached already, to any pool, a `pump_all` holds it, or its
  scheduler has a wake notifier installed already (`ExecPool.run_all`'s batch). From then on
  `pump_all` refuses `g` (an assertion; `std::logic_error` in release builds) until it is
  detached.
- `with_group(g, fn)`: run `fn` on this thread under `g`'s token, the way the host touches an
  attached group (a submission, a read, a kill, a reap), since a worker may pump it at any time.
  It waits for a pump in progress, or another thread's `with_group` or host body, servicing this
  thread's host queue; keeps workers off the group while `fn` runs (one that pops it leaves it
  `notified`); and wakes it afterwards, since what `fn` did posts nothing. It nests inside the
  group's own pump or hold; for a group not attached it takes the token as `pump_owner_scope` does
  (throwing while another thread holds it), and for one being detached, the same once the detach
  is over (at once on the detaching thread; a failed group's detach ends at `take_failed`). `fn`
  may detach the group; destroying it inside `fn` aborts. It refuses inside the group's own
  waiting body. `fn`'s exception propagates once the token is released, winning over an entry's.
- `pump_host(max_seconds)`: on an attaching thread, run its host-queue entries, then pump its
  queued groups that only it pumps (host-affinity, single-manager, and every group at threads 0 or
  in deterministic mode), each once on the pool's budget, until none is queued or `max_seconds`
  passed (in deterministic mode, one pass: 4.4). True when it ran an entry or pumped a group. It
  never blocks, and never runs from a host body, a callback or a pump.
- `wait_for_work(seconds)`: on an attaching thread, block until there is work for `pump_host` (a
  group of its queued or falling due, a host-queue entry, a failed group to take) or `seconds`
  passed, running its entries meanwhile. True when there is work; a failed group counts once,
  until it is taken, so a loop that calls `take_failed` does not spin.
- `take_failed()`: on an attaching thread, its attached groups whose pump failed, each once, in the
  order they failed, detached by this call and logged through their apps (4.17).
- `detach(g)`: S2-Q4's order without the kills (4.4): no worker pumps `g` once it returns, its
  notifier is cleared, its queued entries have run on this thread, and it is an unattached group
  again, which `pump_all` takes. On its attaching thread; nothing for a group not attached to this
  pool. It refuses inside the group's own pump or waiting body. A group may also be destroyed
  attached, on its attaching thread: its teardown leaves the pool first.
- `attached(g)`, from any thread, is a snapshot; `stats()` adds continuous mode's counters: `wakes`
  (groups queued by `wake(g)`), `timer_wakes` (queued by a deadline they published), `requeues`
  (releases of a pump or a hold that queued a group again), `parks`, `empty_wakes` (worker wakeups
  that found nothing to pump: PL-4's "no worker spins"), `moves` (continuous pumps on another
  thread than the group's last), `host_pumps` (pumps on an attaching thread), `long_host_waits`,
  `attached`, `active_workers` and `fuzz_points` (4.13).
- The host's loop: `pump_host` with a small budget, else `wait_for_work` until its next frame or
  event, and `take_failed` each turn. A loop of `pump_host` alone runs an entry (a callback, a
  body) of a group a worker keeps busy only once that group idles, since only a host waiting in
  `wait_for_work` is handed the hold. The attaching thread detaches what it attached before it
  exits; nothing checks it, since nothing is kept per thread (S2-Q5's debug assertion would need
  a `thread_local`), and `~exec_pool` asserts that nothing is attached.
- Which hosts (S2-Q6): Ariadne stays fork-join, since a render must never overlap a pump, and so
  does `ExecPool.run_all` by default (below); continuous mode serves C++ embedders now, and then
  Stage 3's spawn groups and S2c's job groups. A continuous `ExecPool` waited for evidence:
  `mt.groups` with `pump=continuous` beating fork-join by more than 10% on uneven groups (6.3).
  S2a's A/B recorded 10.3% (geomean, 18 pairs), so `ExecPool(..., mode="continuous")` is built
  (S2-Q6's follow-up, below), on this API alone: its batch's thread attaches the pooled groups,
  services them with `pump_host` and `wait_for_work`, and touches them under `with_group`.

**The app** (`inc/cvc/core/app.h`; Stage 1a; [`docs/APP_API.md`](APP_API.md)):
- `exec_pool()` builds the app's one pool at its first call, under its own mutex, from the tree
  (4.13); `exec_pool(const pool_options &)` builds it from the options given, which apply only to
  the call that builds it: a later call keeps the built pool and logs that its options were not
  applied. Asking for threads above 0 before anything has made the lock manager makes that manager
  shared, for this app only (S1-Q1). `exec_pool_probe()` returns the pool if it is built, and
  never builds it.
- `exec_pump_frame()` is one frame's pump of the app's groups: one `pump_all`, with a 0.1 s
  deadline from its entry and Ariadne's budget (200000 steps, 0.1 s), over every registered frame
  group, with group 0, `exec_scheduler()`, pumped first on the calling thread as a host-affinity
  group (`host_first`: its token taken, `drain_ingress`, `wake_awaiting`, `sync_run_steps`) once it
  is built and holds a live process or, since S2b, has anything posted (`has_pending_ingress()`: a
  router entry homed there, a command, a message); a frame group skipped last frame starts before
  it when the caller pumps it (4.4). Group 0's token is taken in a try, for the look and again for
  the pump: while another thread holds it (pycvc's `ExecPool.run_all` draining it, `pool.kill_owner`
  draining it inline) group 0 is skipped this frame, never a throw, and pumped next frame. In
  deterministic mode (the pool's, or with no pool the tree's and `CVC_EXEC_DETERMINISTIC`) group 0
  is pumped with steps only and its stream seeded from "group0". It builds no pool when no frame
  group is registered, and never builds group 0. Then
  `exec_pump_generation()` advances, which Stage 1b's `drain_end` reads.
  Host thread, outside a pump. `cvc::pump_exec_frame(sched, lanes)` (`async_lane.h`) is another
  driver of one scheduler, `exec_scheduler()` included, which pumps no group and does not advance
  the generation.
- `register_frame_group(group)` returns a `frame_group_handle` (movable, RAII): every
  `exec_pump_frame()` pumps the group until the handle is reset or destroyed, which the host does
  before the group goes, on the host thread, outside a pump.
- `exec_pid_source()` is the pid source group 0 and every `exec_group` of the app share (4.5).
- (S2b) `exec_router()` is the app's router and pid directory (`exec_router.h`; 4.5, 4.6), made
  with group 0's state, beside the pid source, at its first call, and kept until the app goes,
  after every scheduler that uses it. `exec_scheduler()` registers group 0 with it (`""`), and each
  `exec_group` built with the app its handle and channel prefixes. `exec_scheduler_probe()` returns
  group 0 if it is built, and never builds it: for a host that drains group 0 only once it exists,
  as pycvc's `ExecPool.run_all` does.
- (S2a) The kernel pools (4.9): `trySubmitKernel(task, priority, io)`, where the exec async host
  sends a kernel, split once the app's pool has workers; `kernelPoolHere()` and
  `backgroundCpuPoolSize()`. Group 0 logs its long steps through the app (4.9).

`async_scheduler` gains:
- `async_scheduler(scheduling_policy, environment_ptr base)`, the base-env constructor (4.2);
- `set_pid_source(std::shared_ptr<std::atomic<int>>)` (4.5);
- `set_cycle_registry`, `registry()` and `set_random_stream` (4.7, 4.10), which the sync
  `scheduler` has too;
- `pump_owner_scope` and `pumped_elsewhere()` (4.1), on both schedulers;
- `close_lock_port()` (4.2), on both schedulers;
- `kill(pid, reason)` (4.5);
- (S2a) `set_wake_notifier(fn, ctx)` and `has_wake_notifier()` (4.4); `run_report` and
  `last_run_report()`, what the last run loop left, computed only while a notifier is installed;
  and the long-step monitor's `set_long_step_sink`, `set_long_step_default` and `long_steps()`
  (4.9);
- (S2b, built) the ordered ingress, one queue for messages, commands and router entries (4.6);
  `set_router`, `router()` and `route_self()`, joining the app's routing; `leave_router()`, the
  teardown's step; `post_route(entry)` and `deliver_to(pid, seq, key, msg)`, the protocol's ends;
  `set_ingress_cap` and `ingress_cap()`; `ingress_counters()` (4.17); `has_pending_ingress()`, for
  group 0's drivers; `published()`, `published_info(pid)` and `published_rows()` (4.5);
  `post_message` returning `bool`; and `control_as`, the owner rule (4.5), which `scheduler_base`
  declares with the local half as its default, and the async scheduler extends with the
  directory's;
- (Stage 3, S3a) `post_process` (a spawn entry or an adopt, the ingress's fourth kind of entry),
  `live_processes()`, `can_move` and its single checks, the `move` control and `move_counters()`;
  the adopt is private, applied in the target's drain, keeping the pid and the process's state
  (4.15; this text's `adopt(process_ptr)`, like `restore`, was the design's). (S3b)
  `movable_processes(out)`, for the verify pump hook (4.3);
- a lock port for `wake` and `relevel` posts, with its own mutex, queue and pending flag and
  sharing the scheduler's wakeup, applied in `drain` (4.19; built by the locks track's L3).

The sync `scheduler` has `post_control` (a mutex-guarded queue applied between steps) and atomic
stop flags since Stage 0. The same queue carries `set_priority`. As built, on both schedulers:
- **`stop()`** may come from any thread: `running_` and `stop_requested_` are lock-free
  `std::atomic<bool>`s. A run clears `stop_requested_` before it publishes `running_`, so a
  `stop()` made once `is_running()` reads true is never lost, and one made with no run active is
  discarded by the next run. The sync `stop()` also notifies the idle wait, so it is no longer
  async-signal-safe (the notify takes a lock on POSIX). It takes its own reference to that
  wakeup before it stores the flag, so the scheduler may be destroyed as soon as `run()` returns,
  while `stop()` is still notifying. The run reads the flag with acquire, pairing with `stop()`'s
  release store, so that store happens before the destruction (a relaxed read left the two
  unordered, and clang-tsan reported the race). The async run loop never waits, so its `stop()` notifies
  nothing.
- **`post_control`'s kinds** are `kill` (reason `killed_by_user`), `pause`, `resume`, `signal`
  (`"SIGKILL"` kills) and `set_priority`, each the direct call's host path, unchecked, and
  `query`; S2b adds `kill_owner` (`async_scheduler::kill_owner` of the command's `owner`, its
  `done` given true; the pid is not read), which `pool.kill_owner` posts (4.5). An unknown pid is
  found, and refused, on the scheduler's thread.
- **`done(bool)`**, optional, is called once on the scheduler's thread with what the direct call
  returned, or with false from the scheduler's destructor for a command never applied. A query
  has none. It must not throw, block or take the GIL. It is moved out of the command before it is
  called, so a `done` that throws anyway is not called again. Each destructor refuses what is
  queued until nothing is left, so a command a `done(false)` posts during the destruction is
  refused too (`done(false)`), never dropped.
- **Order.** First in, first out, applied at the next step boundary: the sync scheduler at the
  top of `step()` and of each `run()` iteration, before its `has_runnable()` test (so a resume of
  the only process, or a kill of the last, takes effect in a run with nothing else to do); the
  async scheduler in its next drain, in the order they were posted with its messages and router
  entries, before the drain's settled calls (S2b's ordered ingress, 4.6; until S2b, after the
  drain's messages and completions, whatever the order they were all posted in). Commands are
  applied one at a time: one that throws (a kill releases locks and cancels calls, which can
  write the tree) gets `done(false)` (a kill that killed before it threw, `done(true)`), and the
  rest go back to the front of the queue, in order, before the exception propagates. The async
  drain puts back its unapplied messages, router entries and completions the same way.
- **Wakes.** A post ends the sync scheduler's idle `run()` wait (it notifies the idle wakeup, now
  made with the scheduler), as a post wakes the async scheduler's `wait_for_work()`.
  `has_pending_control()` is true from a post until the batch that took the command has been
  applied, refused or put back, and then for as long as anything is still queued: both
  schedulers set it from what is queued only once a batch is done with. It lets a loop that
  steps only for runnable processes step for a command too: the CLI's serve loop steps on
  `has_runnable() || has_pending_control()`. A step there that throws (a posted command that
  throws) is logged on stderr as `exec: <what>`, the server goes on serving, and the commands
  after it stay queued.

On the sync scheduler, lock wakes and relevels go to its lock port, which shares its wakeup
(made when the scheduler is built, no longer lazily in `idle_wait`): `idle_wait` also ends as
soon as a lock post is queued and returns so `run()` applies it. Otherwise a `run()` left with
only lock waiters behaves as with only message waiters
(`perf/sched`): one bounded by steps returns at once when no timer is set or its steps would run
out first, and otherwise it waits for a timer, a lock post or the end of its time budget, so a
`run(N)` frame pump still returns on time ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 6.1,
9.2).

**Ariadne** (built in Stage 1b; `ariadne.h`, `app_runtime.h`; [`docs/ARIADNE.md`](ARIADNE.md) 2.5
and 9.1).
- **The drain in two halves** (B29, S1.10). `Runtime::drain()` is `drain_begin()` followed by
  `drain_end()`:
  - `drain_begin()` is the frame's host work. It notes the app's pump generation
    (`app.exec_pump_generation()`), decides where the document runs if that is open (below),
    takes a step of a sign-in in progress (`pump_oidc`), runs the key bindings and the queued
    events (a program action is submitted, a bare event name runs the host's C++ handler), starts
    the tick resident and posts it the frame's tick, starts the input residents, and, for an `any`
    group, snapshots what `has?` answers from (4.9). It does not pump.
  - `drain_end()` is the pump half, then the sweep. It pumps (`Runtime::Impl::pump_frame`) unless
    `app.exec_pump_generation()` moved since this Runtime's `drain_begin()`, that is, unless the
    host called `app.exec_pump_frame()` in between; then it sweeps the finished actions, residents
    and children where the document's processes run. `drain_end()` alone runs `drain_begin()`
    first.
  - `drain()`'s pump is what it was, plus the document's group: group 0 a bounded slice
    (`drain_ingress`; `wake_awaiting` once per app frame however many Runtimes drain, through
    `starts_frame()` and the app's pump clock, which stay for this path; `sync_run(200000, 0.1)`)
    when this Runtime used group 0, any process lives on it or, since S2b, anything is posted to it
    (`scheduler_to_pump`), never building it otherwise, under its token, taken in a try (another
    thread holding it, pycvc's `ExecPool.run_all` say, skips group 0 for this drain); then
    the document's group, if it has one, through `app.exec_pool().pump_all` with the same budget
    and a 0.1 s deadline. So a host with one Runtime that opts in keeps calling `drain()`.
- **Hosts with several Runtimes** call `drain_begin()` on each, then `app.exec_pump_frame()` once,
  then `drain_end()` on each (`AppRuntime::drain_begin` and `drain_end` too, which do the scene
  work, the warnings and the frame hooks after `drain_end`). That one call is the frame's only
  pump: group 0 once, on the calling thread (its token, `drain_ingress`, `wake_awaiting`,
  `sync_run_steps` with 200000 steps and what is left of the 0.1 s), and every isolated document's
  group, which its Runtime registered as a frame group, in one `pump_all` ("The app", above).
  - Group 0 gets one `sync_run` a frame instead of one per Runtime: its budget is 200000 steps a
    frame, not N x 200000, and with several documents in it an await crosses exactly one frame
    (AR-2; 5 item 10).
  - A host does one or the other: `drain()` on one Runtime beside the split on another pumps a
    registered group twice a frame.
  - The shipped hosts (`ari`, `arigl`, `AriRuntime`) drive one Runtime each with `drain()`, which
    is exactly what it was for them.
- **Host-thread calls** (S1.10). What a Runtime does to its document's scheduler runs on the host
  thread, between pumps, never inside a `pump_all` of the app's pool (from a native, an
  `on_complete` callback or a `host_proxied` body): `drain_begin` and the sweep; render, which
  starts mount ticks, runs mount `init:`s and, in its reconcile, kills residents; `set_root` and
  `AppRuntime::load`; `set_tick/key/pointer/signal_program`; `post_input` and `post_signal`, which
  may start their residents, then post; the placement and its moves; and the destructors. The
  headers say so of each. `post_input` and `post_signal` used to be called thread-safe: a host that
  catches an OS signal on another thread hands it to the host thread. `run_program` is a host-thread
  call too, but it only queues the program for the next `drain_begin`, so it is safe inside a pump.
  - Debug builds assert it (`assert_outside_pump`: no `pump_all` of the app's pool on this thread,
    read through `exec_pool_probe()`, which never builds the pool) in render, `post_input`,
    `post_signal` and `set_*_program`, the calls that start or kill. Render's is AR-3's latch.
  - Tearing a Runtime down, and moving a document out of its group, are refused while a `pump_all`
    of the app's pool holds that group, from any thread, in every build (`refuse_if_held`: the
    group's `pool_link().call` is set from the `pump_all`'s entry until it returns; the refusal is
    printed on stderr and logged, then the process aborts, before anything is touched): their kills
    would race a worker on the group, and the group's destruction would abort anyway. A host verb
    that closes or reloads an isolated document, run in group 0 while the same `exec_pump_frame`
    pumps that document's group, is the case
    (`AriadneIsolatedDocsDeathTest.ATeardownInsideAPumpIsRefused`), and so is a teardown on another
    thread while the frame's pump holds the group
    (`ATeardownFromAnotherThreadWhileAPumpHoldsItsGroupIsRefused`). A group-0 document's teardown or
    move is never refused, nor one whose group no pump holds: a host group's native may tear down a
    group-0 document that never ran (`TearingDownAnUnpumpedDocumentInsideAPumpIsAllowed`).
- **Isolated documents** (`ariadne.exec.isolate_documents`, opt-in, S1-Q6). The setting is read
  from the app's tree (on for `1` or `true`, in any case) each time the placement is decided. With
  it on, the Runtime gives its document an `exec_group` of its own (name and owner the Runtime's
  owner tag, built on the app, with its document prefix as its channel prefix since S2b) and
  registers it as a frame group, when the document passes every rule, checked in this order
  (`Runtime::Impl::isolation_verdict`; S1-Q6's list as S2-Q16 leaves it):
  1. a non-empty prefix;
  2. no oidc: no literal `"oidc#..."` channel (read as the string-literal first argument of a
     `msg-send`, `msg-recv` or `msg-pending`) and no free `oidc-*` call (`free_heads`) in its
     programs, since oidc posts its flow's end to group 0 on a `#` key, which is never routed. The
     programs read are its lanes, its key bindings and functions, every widget's `on:`,
     `on_click`, `on_hover`, `on_drag`, `on_drag_start`, `on_drag_end` and `on_top`, each mount's
     `init:`, `on_tick:` and functions, and the `init:` and `tests:` that `AppRuntime::load` runs
     elsewhere and hands over (`set_document_programs`): more lanes than the loader's channel lint
     reads;
  3. no writable `link:` hole whose target, resolved against its mount's parent scope, leaves the
     prefix (a read-only hole, or one inside, is fine).

  Stage 1b's rules 2-4, an enforced channel policy (a `channels:` block in strict lint mode), no
  `global: true` channel and no static `/` reference, went in S2b (S2-Q16): a channel outside the
  prefix is homed at group 0 or at the document whose prefix covers it, and routed (4.6). So a
  document with no `channels:` block, a `global: true` channel or a `/` reference now gets a group.
  The channel policy still enforces what it declares at run time.

  A program that does not parse is skipped there (its error shows when it runs). A document that
  fails a rule stays in group 0, and the first rule it failed is its reason:
  `Runtime::isolation_reason()` returns it (`""` when isolated), and with the setting on the
  app's log shows it when it changes (so once while it stays the same, however many frames the
  document runs). A provider that throws in the probe keeps the document in group 0 too, and so
  does a group that could not be made.
- **The group's affinity.** `host`, so pumped on the frame's thread (the `pump_all`'s caller), when
  its host declared a thread-affine prefix at, under or above the document's prefix, the root's
  empty prefix included (4.8), when its programs run host code inline
  (`Runtime::require_host_thread`, below), or when a `host_only` provider binds anything in an
  action's env (`host_only_bindings`, which runs the providers in a probe env: an AppRuntime with a
  host verb or function, for one). Otherwise `any`, which the pool's workers may pump. In arigl
  every document is `host`: `AriRuntime` declares its scene prefix, the document's own.
- **Scripting engines** (master's script-engine interface, #1091, merged into Stage 1b). An
  engine's activation is one of the document's processes (`Runtime::start_process`), which runs in
  the document's group like its actions. Its natives (`LaneProcess::extend`) run a slice of the
  engine's language inline in the calling step: they charge the slice to `current_process()`, look
  up the document's functions in the process's env, and share a per-language frame budget across
  documents. So they stay on the host thread. `AppRuntime::use_script_engine` declares
  `Runtime::require_host_thread`, and the document gets a `host` group. `start_process` declares it
  too for a process with natives of its own. It refuses one (it throws, and a hook's delivery
  warns) while the document still runs in an `any` group, which happens only when the declaration
  came after its programs started. The declaration follows the late-registration rule below.
  `ScriptLane::stop` and `running` reach the document's group (`current_group()`), not group 0.
  - **Exported calls.** An exported call (`ScriptLane::export_activation`, #1093) is a host async
    work function: AppRuntime's seventh provider, `host_only`, on the calling program's own host.
  - **Its start runs in the calling step,** on the host thread. It starts the activation there, so
    `start_process` may run from inside a pump of the document's group 0 or host group, and has no
    `assert_outside_pump`.
  - **It finishes on the host it was made on** (`async_call::starting_host()`), through that host's
    finisher, which posts nothing once the host has shut down. Finishing through another host
    would forget the call by a slot of the wrong host's list.
  - **Covered by** `ScriptEngineTest.AnIsolatedDocumentsExportedCallFinishesOnItsGroup` and
    `AsyncCalls.AStartSeesTheHostItWasMadeOn`.
  - **Where the program parks, `(name ...)` is the sliced form** (master's #1105): the activation
    runs as the calling program's own data job, a slice per data step of its process. The parked
    form above is then `(name-async ...)`'s. The seventh provider binds the sliced form where
    `host.parking_scheduler()` is non-null, so for group 0's programs and an isolated document's.
    The sliced form finds the calling process on the group whose pump runs the call
    (`exec_group::current(ctx)`, from the call's context), else on group 0. Master looked only on group 0, where an isolated
    document's call found no process and raised RuntimeError. The same test covers both forms.
    The lookup is `calling_process` in `script_engine.cpp`, which `run_as_program_work` (master's
    #1283: a client's WebAssembly guest on a relay, run as its client's program) shares.
  - **An activation's lock** (master's #1126, `ActivationOptions::lock`) is a `with-lock` key that
    the activation's process holds, and that a sliced call takes in the calling process. The app's
    one lock manager serves every group (4.19), so the lock excludes across group 0 and isolated
    groups alike. Nothing here changes for it.
  - **A call where the program can't park** (master's #1094) gets the function's blocking form.
    That is `init:`, whose host runs its calls inline (S1-Q2). The seventh provider binds the
    blocking form where `host.parking_scheduler()` is null. It doesn't compare `ictx.sched` with
    group 0's scheduler, because an isolated document's actions and residents park on their
    group's host.
  - **The blocking form runs the activation to its end in the call** (`ScriptLane::run`), as a
    guest's `ari_init` does at load. `Runtime::pump` is `drain_end`'s pump and sweep: group 0 as
    `scheduler_to_pump` says, and the document's group through the app's pool. `run` refuses
    (RuntimeError) inside a step of either scheduler, or inside a frame's `pump_all`, which it
    would re-enter.
  - **When it runs:** at a first load, `init:` and `ari_init` run before the document is placed,
    so in group 0. At a reload they run in the document's group.
    `ScriptEngineTest.AnIsolatedDocumentsInitCallRunsInItsGroup` covers both.
  `ScriptEngineTest.AnIsolatedDocumentThatUsesAnEngineRunsOnTheHostThread` and
  `ScriptEngineTest.AProcessWithNativesIsRefusedInAWorkersGroup` (`ariadne_script_engine_test`)
  cover it.
- **What goes to the group.** Every process the Runtime starts runs in its group, and every post
  and kill goes there: its actions and residents (`make_action_context` gives them the group's
  scheduler and host), the children they spawn (4.15), its tick, key, pointer and signal posts,
  `stop_resident`, an application's Quit (`quit_app`, master's #1241: its actions under the
  application's scope are killed on `current_sched()`, its group's), and the teardown's kills. Its settings reads stay on the host thread. Its
  providers are installed by kind (4.9), so a `host_proxied` verb on a worker completes a frame
  later (4.11 item 7). Its programs see only the group: `ps`, `inspect` and `kill` reach only the
  document's own processes (5 item 11), and pids stay unique app-wide. Since S2b a document's
  programs in group 0 see only its own processes too (the owner rule, 4.5: every process a Runtime
  starts carries its owner tag, the documents it loads included), and a host's post to group 0 on
  an isolated document's channel is routed to its group (4.6, "Host posts").
- **When it is decided** (`ensure_placement`). At load (`AppRuntime::load` asks, through
  `isolated_group()`, once the document's programs, channel policy and tree, and its host's
  providers and declarations, are set), and again, before the next program starts, the next frame
  is drawn or the next `drain_begin` runs, after any of: `set_root`, a lane's program
  (`set_*_program`), `set_document_programs`, `set_channel_policy`, `set_key_bindings` or
  `declare_thread_affine_prefix`. A Runtime given no document decides when its first program
  starts. `isolated_group()` and `isolation_reason()` decide if that is open; `current_group()`
  returns what was last decided and decides nothing, and `AppRuntime::idle()` and `wait_idle()` use
  it, so a query never builds, moves or destroys the document's group.
- **Late registrations** (R1b skeptic m3). A host verb or provider registered after the placement
  makes it stale, by any of four paths: AppRuntime's `register_*` (through `refresh_program_names`),
  `register_action_intrinsics` (the providers' registry moves past the generation the placement
  read), `Runtime::add_program_intrinsics`, or `require_host_thread`. A stale placement is decided again, at the same points (each `drain_begin`, render and
  submission tries), the first time nothing of the document runs where it runs
  (`nothing_running`: no live action, started resident or mount tick, nor spawned child), so a
  move then kills nothing; at the latest it is decided at the document's next restart (a load,
  `set_root` or `set_*_program`, which kill and restart anyway). A registration between `load()`
  and the first frame, after an `init:` too, therefore still moves the document (to a `host`
  group, for a host verb) and binds the name (`AHostVerbRegisteredBeforeTheFirstFrameIsBound`), and
  so does one into a document with no resident, child or action left, at its next idle frame (a
  page of buttons, say). While something of it runs, a late `host_only` name is a NameError in the
  document's `any` group, and the app's log says once per placement that the document "started its
  programs before a host function or provider was registered: it binds once nothing of the
  document runs, or at its next load (until then a host_only one is a NameError in its isolated
  group)" (`AHostVerbRegisteredWhileItRunsBindsAtTheNextLoad`, whose document has a tick
  resident). In group 0 and in a `host` group every kind is installed as it is, so a late name
  binds in the next env built there.
- **A move** (a placement change). When the answer changes (group 0 against a group, or the group's
  affinity) the document moves, on the host thread (refused while a pump holds its group, above):
  1. its actions, the children they spawned or forked, its residents and its mount ticks are
     killed and reaped where they ran, and a `run_program` caller whose program had not ended is
     told "did not complete: the document moved to another group";
  2. the old group stops being a frame group, and a new group is made and registered if the
     document is eligible;
  3. the streams the document owns (its stream table) are re-pointed at the new scheduler
     (`retarget_document_streams`, under the table's lock, through each stream's
     `stream::retarget(from, to)`, under the stream's own lock, so no post to the old scheduler is
     in flight once it returns), whatever scope each was opened under, and no other owner's
     stream: a group-0 document nested under the moving one keeps its own
     (`AMoveLeavesANestedDocumentsStreamAlone`,
     `AStreamTheDocumentOwnsFollowsItsMoveWhateverItsScope`).
     If re-pointing throws, the document's streams are closed (`close_document_streams`, and if
     that throws too, its resources are dropped, `doc_scope_.clear()`): none is left naming the old
     place;
  4. the old group is retired, not destroyed: unregistered and unpumped, it keeps the contexts
     taken from it. Since S2b it leaves the router at once (`retire_from_router`: its
     `leave_router`, under its token, after the new group registered the prefix), so the new group
     is the home of the document's keys at once and what the old one held for the router goes
     there; if another thread holds its token (a host attached the group), only its prefixes are
     unregistered then, and it forwards at its teardown. A later `drain_begin` destroys it once
     its host has no kernel in flight
     (`host().in_flight()` 0), so a move never waits for the old group's calls
     (`AMoveDoesNotWaitForTheOldGroupsCalls`). Only its own kernels' completions can post to it
     then: its processes are gone, no stream names it, the Runtime posts to the new place, and its
     host-call queue is empty outside a pump. `AppRuntime::idle()` and `wait_idle()` count its
     kernels while they run (`Runtime::retired_calls_in_flight()` and `wait_retired_calls()`, which
     decide and destroy nothing; `IdleAndWaitIdleCountARetiredGroupsCalls`). `~Impl` destroys any
     retired group left, which may wait for its kernels, as a teardown does (4.17);
  5. the residents and mount ticks start again in the new place at the next drain.

  The contexts taken from group 0 stay with the Runtime until it goes, for a process a failed kill
  left there. In group 0 an action and its children survive a reload; a move kills them.
- **AppRuntime's registrations** (`register_verb`, `register_async_verb`, `register_function`,
  `register_async_function`, `register_quit`) are made on the host thread, outside a frame, and
  before `load()` or before the first frame: a `host_only` one (a verb or function) made once the
  document's programs run binds in an isolated `any` document the first time nothing of it runs,
  at the latest at its next load ("Late registrations", above), where in group 0 it binds at once.
  AppRuntime's verb table is read by its providers' bodies, which a spawned child in an `any`
  group runs on a worker, and written by the registrations, `load()` and the destructor, all under
  one process-wide lock; a body copies what it binds under the lock and binds unlocked, and no
  callable a host gave is destroyed under it (pycvc's take the GIL as they go).
- **One isolated document.** A host with one Runtime that opts in may keep calling `drain()`: its
  `drain_end` pumps the document's group through `pump_all` itself. A lone group with nothing else
  in the call is pumped by the caller (no helper is woken for it, 4.4), so one isolated document
  runs on the frame's thread as before, and gains a worker only beside other work in an
  `exec_pump_frame`; several isolated documents spread over the workers. `CVC_EXEC_FORCE_MOVE`
  puts even a lone group on a worker (IS-1b, AR-3b).
- **Teardown** destroys the group after the Runtime's own kills and reaps, then any group a move
  retired (4.17). With action groups (S3d) or a spawn set (S3b, below) one `pool.kill_owner` of
  the Runtime's owner comes first.
- **The reactive lane** runs its own evaluator on the render thread under `park_forbidden_scope`
  (`ReactiveEngine`). It never touches a group and is unchanged.
- **Parallel actions** (Stage 3, built in S3d; `ariadne.exec.parallel_actions: k`; S3-Q11).
  - **The setting** is read from the app tree as `isolate_documents` is, when the document is
    placed: a whole number from 1 to 64 (a larger one counts as 64); 0, the default, unset or
    anything else gives no action group, and behaviour is as before. A changed value takes effect
    at the next placement decision (a load, `set_root`, a lane's program), which moves the
    document, killing and restarting its programs, as any placement change does.
  - **Who gets them.** Only an isolated `any` document. `ensure_placement` makes k action groups
    beside its group: `any` `exec_group`s with the Runtime's owner, no prefix and `island` false
    (4.6), so the document group stays the home of its keys and a `/`-global key reaches group 0.
    Each is a frame group of the app, and `drain()`'s own pump (`pump_frame`) lists them with the
    document's group, so a host with one document gains workers too. A group-0 or `host` document
    gets none. Every arigl document is `host`, so arigl gets none until cvcGL's `host_only` stream
    and media verbs are reclassified.
  - **Placement** (`submit_action`, `place_action`). A fire-once action of a local scope (the
    document's own, a `load:`ed include) goes to the action group with the fewest live actions,
    the first on a tie. Actions already get their own env and context (`make_action_context`,
    which takes the group), so an action placed in another group needs no copy. These stay in the
    document's group:
    - actions under a `mounts:` entry: their frame account is charged as a plain load and store,
      and every scheduler resets the accounts it knows each frame;
    - a sandboxed principal's actions: the spawn cap, `ps` and the process verbs count its own
      scheduler;
    - residents (`on_tick`, `on_key`, `on_pointer`, `on_signal`), mount ticks and
      `Runtime::start_process`'s lanes.

    A child an action spawns or forks runs in the action's group (`spawn_child` finds it with
    `group_for`), and each group keeps its own record of spawned children, since two groups' steps
    run at once. A mount's processes never leave the document's group, so `close_mount` and
    `measure_mounts` are unchanged; `quit_app` kills each action where it runs. (S3b's
    `spawn-isolated` children are the exception: they run in the spawn set's groups, below.)
  - **Host verbs.** Stream verbs are `any` already, and a stream posts to the group it was opened
    in, so nothing is reclassified: a `host_proxied` verb an action calls in an action group runs on
    the host thread (AR-5), and a `host_only` one makes the document `host`, without action groups.
    The document's group and its action groups are one host family (4.9), so a body never runs
    beside a step of any of them (PA-9). The document's stream table holds its streams shared, so
    a `(stream-info)` in one group keeps its stream while a `(stream-close)` in another drops it
    (PA-10).
  - **Teardown** (`~Impl`), in order: `refuse_if_held` for the document's group and each action
    group; `doc_scope_.clear()`; with action groups, `pool.kill_owner(owner)` once (a
    `std::logic_error` inside a pump is logged, and the per-group kills do it); kills and reaps on
    each scheduler; the frame handles; the action groups; the document's group; retired groups.
    That `kill_owner` reaches group 0 as well: a process of the Runtime's owner there (a sliced job
    an action started) ends with the document when it has action groups, and runs on without them.
  - **A move** kills and reaps in every group, re-points the streams opened in action groups with
    the document's (or closes them), and retires the action groups with the document's group: they
    leave the router at once and are destroyed at a later `drain_begin` once their kernels end.
    `AppRuntime::idle()` and `wait_idle()` count the action groups, and `Runtime::action_groups()`
    lists them (it decides nothing).
  - **Costs:** actions from one frame may run at the same time, so their state writes within a
    frame are in no fixed order (5 item 15); a message an action sends to a document channel
    arrives at the document group's next drain, possibly a frame later, and one between two actions
    takes two hops; `(msg-pending)` of a document channel in an action group gives the count the
    document's group last published, at most one of its pumps stale (S2c, 4.5); `(ps)` in a
    resident lists the action groups' processes after its own group's, as they last published
    them (S2c's merged `ps`, `components/dev/processes.ari`), and `(set-priority)` and
    `(get-priority)` of a pid in another of the document's groups go by the owner and uid rule
    across groups (S2c, 4.5): `#t` means requested; an idle action group costs one check per frame
    pump.
  - **Always, whatever the setting** (S3d.2): a sandboxed program's `kill`, `pause` and `resume`
    answer `#f` for a pid its own scheduler does not have (they used to post it to the group the
    directory had it in for the Runtime's owner, which every action group shares), and since S2c
    its `set-priority` and `get-priority` of such a pid give `#f` and nil, by the same rule
    (`ProgramHost::confine`), unless a host's `foreign_pid` hook calls it another's; that one, and
    a pid its scheduler has that is not its own, raise PermissionError for all five; and a sandboxed
    principal's `spawn-isolated` is bound to a refusal (`PermissionError` "spawn-isolated: not
    allowed in a sandbox"), which `has?` does not see, before the intrinsic exists (S3b).
  - This is the first speedup for a single document.
- **A document's spawn set** (Stage 3, built in S3b, S3b.6 `ariadne: a document's spawn set`;
  `ariadne.exec.spawn_groups: k`; S3-Q12).
  - **The setting** is read as `parallel_actions` is: a whole number from 1 to 64 (a larger one
    counts as 64); 0, the default, unset or anything else gives none. A changed value takes effect
    at the next placement decision and moves the document.
  - **Who gets one.** Only an isolated `any` document: `ensure_placement` makes a
    `cvc::spawn_set` of k groups for the Runtime's owner after the action groups, in the same try
    (a failure fails the isolation as a whole, and the document runs in group 0), with drive
    `frame`, no `context` (a child's context is its parent's spawn context on the set's view,
    `spawn_child`), and the document's host family (4.9: its children write the document's
    subtree, so a `host_proxied` body of the document never runs beside their steps). A group-0 or
    `host` document gets none, and its `spawn-isolated` children run in its own group (the
    fallback, 4.15): 4.17 allows a group-0 document's teardown inside a pump, where
    `pool.kill_owner` is refused and destroying frame groups the pump holds aborts.
  - **Where children run.** A `spawn-isolated` child of the document's actions and residents (an
    action's in an action group, and a local mount's in the document's group, included) runs in
    the spawn group with the fewest live processes, chrooted where its parent is. Its context is
    `spawn_child`'s on the view, with a null `document` (the document scope is not shared across
    threads), so its `stream-open` and `raster-open` answer "no document scope" and a spawn group
    owns no stream (`S3bA_ASpawnChildHasNoDocumentScope`). The set calls the child's `spawned` on
    the spawn group's thread (S3b.0a), and `group_for` and `children_in` give each spawn group its
    own record of children, which only that group's thread writes. A plain `spawn` or `fork` in a
    spawn-group child runs in that spawn group. The sweep (`sweep_document`) reaps finished
    children on each spawn group's scheduler (`reap_spawned`), and `pump_frame`'s fallback lists
    the spawn groups, so a host that calls `drain()` alone pumps them too.
  - **Quit, close_mount and Restart.** `quit_app` (which `close_mount` and `restart_app` call)
    first applies each spawn group's queued ingress (its spawn entries among it), on the host
    thread under the group's token, between frames, so a child whose entry was still queued
    exists; then its kill by scope
    walks the spawn groups too. So an application's Quit, Restart, or closing its mount kills its
    spawn-isolated children there, a child still queued at Quit included (R3b F1: frame groups are
    pumped once a frame, so an entry posted after its group's pump waits for the next frame, and
    the gate cannot help, since every mount shares the Runtime's owner). `measure_mounts` does not
    count them: a mount's budget does not extend to its isolated children, which have accounts of
    their own (S3-Q4).
  - **A move** (`move_out`, a placement change): `pool.kill_owner(owner)` first (a
    `std::logic_error` inside a pump is logged, and the per-group kills do it), then kills and
    reaps on every scheduler, the spawn groups' included; the set is retired at once
    (`spawn_set::retire`), its groups leave the router and go with the retired document group at a
    later `drain_begin` once their kernels end, and a new set is made if the new placement is
    isolated `any`.
  - **Teardown** (`~Impl`), in order: `refuse_if_held` for the document's, action and spawn groups;
    `doc_scope_.clear()`; the sandboxes; with action groups or a spawn set, `pool.kill_owner(owner)`
    once; the set destroyed (closed, its placements waited for, unregistered, its frame handles
    reset, its groups destroyed, each killing and reaping what is left), then its records; kills
    and reaps on the document's and action groups' schedulers; the frame handles; the action
    groups; the document's group; retired groups. S3-Q12 closes the set before `kill_owner`; the
    code closes it after, with the same effect: `kill_owner` holds the owner's gate closed for its
    call and waits for every entry in flight, and nothing of the document steps during `~Impl`.
    The children go before their parents' groups: they point at the parents' shared parts (the
    channel policy, the records), never the other way.
  - `AppRuntime::idle()` counts the spawn groups' calls in flight, runnable processes and pending
    ingress, and with a spawn set the document group's and group 0's pending ingress (a child's
    message on its way to its parent); `wait_idle()` waits for the spawn groups' hosts; and
    `Runtime::spawn_groups()`, beside `action_groups()`, lists them (it decides nothing).
  - **Costs:** as action groups' (a message from a child to a document channel arrives at the
    document group's next drain; since S2c `(ps)` lists the spawn groups' processes of the
    document's owner after its own group's, as they last published them); k idle
    spawn groups are pumped every frame, one check each (`mt.ariadne_docs` with
    `CVC_BENCH_SPAWN_GROUPS`, recorded). A sandboxed principal's `spawn-isolated` still raises
    (S3d.2), whatever the setting.

**pycvc.**
- **`Exec`** keeps its private scheduler, which is its group 0.
  - Stage 1a gives it its own cycle registry and random stream, which its scheduler binds whoever
    drives it (4.7, 4.10), sets `ictx.host` to its async host, and enforces the pump-thread rule.
    `Exec.tracked_objects()` reads its registry, and `Exec.collect_cycles()` collects it (with the
    GIL released, as its pump owner). (No thread has a registry of its own any more: a bare
    `stackless_evaluator`'s `collect_cycles()` collects the evaluator's.)
  - Several `Exec`s on several Python threads run in parallel safely after Stage 0, with or without
    a pool.
  - **The pump owner** (S0-Q5, S1-Q4). The raw schedulers' calls (`Exec.scheduler()`'s, and
    `pycvc.scheduler`'s and `pycvc.async_scheduler`'s `execute`, `kill`, `pause`, `resume`,
    `send_signal`, `fork`, `list_processes`, `get_process_info` and the rest) are the pump
    thread's, and so are `Exec.set_parser_defaults`, `set_data_defaults`, `register_fn`,
    `register_async_fn` and `register_async_coro`, which change the scheduler or the natives its
    programs share, and `Exec.tracked_objects()` and `Exec.collect_cycles()`. Stage 1a enforces it
    through the scheduler's pump owner (4.1):
    - `Exec.run` holds the owner from its re-entrancy guard until it returns, through its quiesce
      (its program's last step and any kill), its wait for its kernels and its reap, and releases
      it last, under the `Exec`'s control mutex. So a raw call or a pump-thread `Exec` call from
      another thread raises during the quiesce as during the run.
    - The Python pump wrappers (`run`, `step`, `sync_run`, `sync_step`, `drain_ingress`,
      `wake_awaiting`, `wait_for_work`) hold it for their call; those that release the GIL hold
      it while the GIL is released.
    - The priority calls' direct path holds the control mutex. With no `run()` active it takes the
      owner too (and raises while another thread pumps the scheduler through a raw call); during a
      `run()`'s quiesce, which still holds the owner and touches the scheduler only under the
      mutex, it acts under the mutex alone; from `run()`'s own thread it acts directly.
    - Every other raw call checks it (a SWIG `%exception`), except `stop`, `is_running` and
      `post_message`, which any thread may call. While another thread holds the owner, a raw call,
      a pump call, `Exec.run` and the `Exec` calls above raise `RuntimeError` "scheduler: another
      thread is pumping it" instead of racing it; from the owner's own thread (a registered
      function) they work. `Exec.kill`, `pause`, `resume` and `send_signal`, posted the way
      `set_priority` is, wait for a request.
  - `run()` already waits with `wait_for_work` instead of sleeping (`perf/sched`).
  - `Exec(app, policy=None, idle_timeout=60.0)` (keyword arguments; `policy` `None` for
    `state_exec.policy`, a `scheduling_policy` member or its name), `Exec.set_priority`,
    `Exec.get_priority` and `Exec.lock_query` exist. Another Python thread may call them while
    `run()` pumps, so while one is active they go through `post_control` (a query waits for its
    answer with the GIL released, and never re-takes the GIL while it holds the `Exec`'s control
    mutex); with none active, or from the thread running `run()` (a registered function or
    callback), they act directly, and from a thread running another `Exec`'s `run()` a call that
    would wait raises `RuntimeError` instead. `lock_query` reads the app's lock manager directly and
    never waits. On every exit path, before it waits for its kernels (`wait_idle`), `run()` stops
    accepting queries (a new flag, not the re-entrancy guard) and answers or fails every pending
    query, so no caller, a kernel included, waits for ever. The re-entrancy guard stays set until
    `run()` returns, so a second `run()` of the same `Exec`, from any thread or a kernel, still
    raises `RuntimeError`. Every `Exec` uses the app's lock manager, so `Exec`s on several threads
    share one lock namespace. `run()` counts a lock wait as pending work for its idle limit (now the
    `Exec` option `idle_timeout`, 60 s by default) only while a process it ultimately waits for is
    on another `Exec` that has made progress within that limit (stepped, or awaited an async call).
    A wait behind an `Exec` nobody pumps or that has made no progress within the limit, or behind a
    holder on the same `Exec` with nothing else pending there, is killed at the limit, naming the
    key. The rule is per `Exec`: a holder parked for ever on another `Exec` that keeps stepping
    keeps the waiter alive, as a busy sibling does today.
- **`pycvc.ExecPool(app, threads=None, size=None, prefix="exec_pool", fresh_env=False,
  idle_timeout=60.0, spawn_groups=0, mode=None)`** (S1-Q5; built in Stage 1a; `spawn_groups` and
  `ExecPool.run` in S3b, below; `mode` in S2-Q6's follow-up, below; `bindings/pycvc/README.md`):
  - The app has one pool (`app::exec_pool()`). The first caller that builds it sets its size:
    `threads`, else the tree's `state_exec.threads`. A later different request keeps the built size
    and logs a warning, and `ExecPool.threads` reports the real count.
  - It holds `size` pooled `Exec`s (by default the pool's real thread count, which a request the
    pool did not apply does not change; at least 1). Each is an `Exec` in group mode: it owns an
    `exec_group` (its
    scheduler, async host, registry and random stream), its natives are
    `extend(frozen_builtins())`, it draws its pids from the app's source, and its context is
    chrooted at `<prefix>.<i>` (4.8: unchrooted `Exec`s all lock from the app root), so its
    programs' state keys, channels and lock keys resolve under it. The pooled `Exec`s are not
    exposed to Python, so no Python thread reaches a pooled scheduler.
  - `run_all(programs) -> list[str]` puts program i on pooled `Exec` i % `size`, each pooled
    `Exec`'s programs one at a time and in order, and pumps the groups together in fork-join rounds
    (one `pump_all` each, `Exec`'s slice per group, no deadline) with the GIL released for the
    whole batch, until every program has ended. With nothing to pump it waits once for the batch
    (S2a.8, S2-Q6): each pooled group's scheduler has a notifier for the batch, which sets a flag
    and signals one batch wakeup, so a post to any group, or `close()`, ends the wait at once;
    otherwise it lasts until the earliest of the groups' run-report deadlines (timers, call
    timeouts and charges, the 1 ms frame beat, collection) and idle limits, at most 50 ms. The 50
    ms cap is a backstop under S2-Q6's deadline, as `Exec.run`'s idle wait is (R2b's S-m12); a
    slot with a queued program starts at once. The notifiers are installed only for the batch and
    cleared on every path, and no scheduler's `wait_for_work` blocks with one installed. Before
    S2a it waited on one parked group's `wait_for_work` for at most 1 ms at a time, rotating.
    `ExecPool.stats()` returns the pool's counters since it was made, as a dict: `batch_waits`,
    and `batch_wait_timeouts`, the waits that ran out with work posted meanwhile (0 unless a
    post's wake was lost; RA-1). The results come back in program
    order, rendered as `Exec.run` renders them; a failing program does not stop the others, and
    once all have ended `run_all` raises the first failure in program order.
  - A program parked for `idle_timeout` with nothing pending is killed, as in `Exec.run`. Each
    round first drains the ingress and wakes the frame-waiters of every active group, from the
    caller, and only then tests `has_runnable()`, as `Exec.run` orders them, so a process that
    drain or wake readies counts as pending work: a program that yields frames
    (`(await <value>)`) keeps running under `ExecPool` as it does under `Exec.run`.
  - Top-level definitions persist per pooled `Exec`, as in `Exec`. `fresh_env=True` gives each
    program a fresh scope over the natives (Q12).
  - `register_fn` and `register_async_fn` register on every pooled `Exec`. Python natives retake
    the GIL, so pure-DSL programs scale and Python-calling programs serialize on it.
  - One call at a time: `run_all` or a registration while another is in progress raises
    `RuntimeError`. `close()` kills what a batch on another thread still runs, waits for it with
    the GIL released, and destroys the pooled `Exec`s; from inside its own batch it raises.
  - Without threads (the Emscripten pycvc) or at `threads=0`, every group is pumped on the calling
    thread, in creation order.
  - (S2b.7, S2-Q7) Pooled `Exec` i's group has the owner `pycvc:<prefix>.<i>`, which its programs
    and their children run as (run_all submits with it), and its chroot `<prefix>.<i>` as its
    channel prefix, so its programs' own channels stay in its group, a key under another pooled
    `Exec`'s chroot goes to that group, and any other key (`"/jobs"`) is homed at group 0. One
    pooled `Exec` controls none of another's processes (owners differ), and `Exec.lock_query`'s
    viewer is the tag. A plain `Exec` keeps `""`. Group 0, which no pooled pump drains, is drained
    by `run_all` before each round on its thread, under group 0's pump owner taken in a try (held
    elsewhere, the round leaves it to that thread), once it exists (`app::exec_scheduler_probe`),
    and never from inside one of group 0's own steps; its processes are not stepped there.
    `ExecPool.info(pid)` returns `pool.info(pid)`'s row as a dict.
  - An Ariadne host (`AriApp`) and `run_all` on one app run on one thread: both drive group 0,
    and the Runtime submits to and kills in group 0 between its pumps without its token, which a
    `run_all` drain on another thread would race (S1-Q4: one driver of a scheduler at a time).
    Nothing checks it (the lead's decision in S2b).
- **Continuous `ExecPool`** (S2-Q6's follow-up: S2a's A/B put continuous pumping 10.3% ahead of
  fork-join on uneven groups; `Exec::run_batch_continuous` in `pycvc_exec.cpp`). `mode` is `None`,
  `"fork_join"` or `"continuous"` (`None` is `"fork_join"`, the default; anything else raises
  `ValueError` before a group is made), fixed for the pool's life (`ExecPool.mode`). The two modes
  give `run_all` and `run` the same results, the same errors and the same call rules:
  - **Results and errors.** As fork-join's: program i on pooled `Exec` i % `size`, each pooled
    `Exec`'s programs one at a time and in order, results in program order, a failing program
    stopping none of the others, the first failure in program order raised once all have ended,
    with the same exception and text (`take_outcome` reads both modes' outcomes).
  - **Pumping.** No rounds. The batch's thread (`run_all`'s) attaches each pooled group and its
    spawn set's groups to the app's pool (`exec_pool::attach`; it is their attaching thread), so
    the workers pump each group whenever it has work, and a pooled `Exec` whose program ends
    starts its next at once. At `threads=0`, in deterministic mode and without threads, every group
    is caller-pumped: the batch's thread pumps them in `pump_host`. The batch never installs the
    fork-join batch notifier (`attach` refuses a scheduler that has one), and detaches every group
    on each way out, before the kernels are waited for and the spawn sets' ended children reaped.
  - **The batch's loop.** Each turn: start the idle pooled `Exec`s' next programs (under
    `with_group`), drain group 0, `pump_host` (host bodies, the end marks below, and the
    caller-pumped groups' pumps), `take_failed`, then look at each program that ended or is due a
    look; with nothing done, `wait_for_work` until the next look, group 0's wait or the beat (50
    ms). A program is started, read, killed and reaped only under its group's token.
  - **Ends.** Each program is submitted with an `on_end` (S3-Q7's hook, called on every end:
    terminate, fail, kill), which on a worker queues a host entry for the batch's thread
    (`run_on_host`), so every end wakes the batch, a failure or a kill included (an `on_complete`
    would miss those, S1.md section 0, item 13); where it runs inline (the batch's own pump or kill)
    it marks the end directly.
  - **The idle rule** is `Exec.run`'s, read under the tokens at each look instead of between rounds:
    running, or work pending (a kernel in flight, a runnable process, a frame waiter, a post or a
    lock post not applied, a busy child in its spawn set), or its groups' total steps moved since
    the last look, moves the deadline on; otherwise a program past its limit is killed with
    "parked with no pending work". A program is looked at at least every `idle_timeout / 4` (1 ms
    to 1 s), and every program at each wait that ran its whole beat. A process that steps between
    two looks moves its group's steps, so a program is never killed before its limit, and at most
    a look's gap after it. The lock rule (9.2) is unchanged.
  - **Frames.** A process waiting for the next frame is the pool's coarse 1 ms timer (S2-Q4), not
    a round, so `(await <value>)` loops run on.
  - **Group 0** is drained by the batch's thread each turn, under its pump owner taken in a try, as
    fork-join drains it before each round. No wake reaches the batch for a post there (group 0 gets
    no notifier, and `exec_pool` offers no host wake from another thread), so while group 0 exists
    the batch waits at most 1 ms after a turn that drained posts, doubling to the beat.
  - **close()** from another thread sets the batch's flag, then posts a `query` control to each
    pooled group; it runs in the group's next pump and queues a host entry, which wakes the batch
    (at `threads=0` the post queues the group for the batch's thread itself). The batch then kills
    what runs (`the pool was closed`), as fork-join does. From inside the batch it raises, as
    before.
  - **Spawn sets** are attached with their pooled group for the whole batch, so a child runs on
    between its parent's programs while the batch lasts; ended children are reaped at each look and
    as the batch ends.
  - `ExecPool.stats()` adds `host_waits` (the continuous batch's `wait_for_work` calls).
  - `CVC_PYCVC_TEST_POOL_BEAT_MS`, for `test_pycvc_exec_pool.py`'s cm cases only, sets the beat and
    the 1 s look cap when the pool is made: at an hour, a case that relies on a wake hangs if the
    wake is lost.
- **`ExecPool` or several `Exec`s.** Several `Exec`s, each `run()` on a Python thread of its own,
  already run in parallel (Stage 0): each is its own group 0, with its own pid counter and an
  unchrooted context. `ExecPool` is for a batch of independent programs: one call, the GIL
  released once for the batch, the app pool's workers instead of Python threads, and chrooted,
  reused pooled `Exec`s.
- **The GIL and `state_observer`** (S1-Q7). A `pycvc.state_observer`'s slot takes the GIL on the
  writing thread, which can be a pool worker. A Python host releases the GIL across
  `exec_pump_frame` and `run_all` (`run_all` does, and so does `AriApp.frame`), or the first worker
  write under an observer deadlocks.
- **Spawn sets for pooled `Exec`s** (Stage 3, built in S3b, S3b.5 `pycvc: spawn sets for pooled
  Execs`; S3-Q13).
  - `ExecPool(..., spawn_groups=k)` (`None` or an int, 0 or more; `None` is 0; anything else
    raises `ValueError`) gives each pooled `Exec` a spawn set of k groups for its owner tag
    `pycvc:<prefix>.<i>`, drive `listed`, made with the pool and destroyed by `close()`, so an
    `ExecPool` of n pooled `Exec`s makes n x k groups. A pooled program's `spawn-isolated`
    children run in its own `Exec`'s spawn groups.
  - **The child's context** (the set's `context`): a fresh `intrinsics_context` per child, with the
    target group's `sched`, `host` and `tracker` and the parent's root, chroot, identity, channels
    and lock fields; an env over `frozen_builtins(app)` with the intrinsics registered against it,
    then the functions registered on the pool in registration order (one registered after the pool
    was made reaches later children too): a sync one as its native (it takes the GIL per call and
    captures no scheduler), an async one through the per-call `register_async_fn`, so its kernel
    posts to the child's group's host. Not the parent's top-level definitions. Its own
    `spawn_context` is the same callback, so a plain `spawn` in a child gets a fresh context in
    the child's group. Never movable in Stage 3 (S3-Q5).
  - **`ExecPool.run(program)`** (new in S3b): one program on pooled `Exec` 0, through the batch
    machinery `run_all` uses, returning its result or raising what `run_all` would. S3-Q13 asks
    for "a pooled `Exec.run`", but a pooled `Exec`'s `run()` was never reachable from Python (the
    pooled `Exec`s are not exposed), so this is that call. Both it and `run_all` submit with the
    pooled `Exec`'s owner tag (`run_all` has since S2b); one `pump_all` a round covers the pooled
    groups and the sets' groups of the `Exec`s running a program, with the batch notifier
    installed on all of them, and the round drains and wakes each such spawn group first, as it
    does the pooled group.
  - **The idle rule counts busy children, not live ones:** a program parked with nothing pending
    is still killed at `idle_timeout`, but a child of its `Exec`'s set that is runnable (after the
    round's drain and wake), whose group has a post not yet applied (a spawn entry, a message, a
    result), or whose group's host has a kernel in flight, counts as pending work, the rule
    `run()` applies to siblings in one scheduler. S3-Q13 says "live": a child merely alive (parked
    on a `msg-recv` nobody answers, or sleeping) would keep its parent alive for ever, and a
    leftover child of an earlier program would turn the idle limit off for every later program of
    that `Exec`. A child sleeping longer than `idle_timeout` lets its parent be killed, as a
    sleeping sibling does in a plain `Exec`.
  - **Spawn groups are pumped only while their `Exec` runs a program** in the batch, as its own
    group is: a child still running when its parent's program ends waits, unpumped, until that
    `Exec` runs another program, or `close()` kills it, as a plain child left in the pooled group
    does. `run_batch` reaps the spawn groups' ended children between rounds, on the batch's
    thread, so a long-lived `ExecPool` keeps no ended child's env (R3a F4; the set reaps nothing
    itself, 4.15); `inspect` of one still reads the set's ring.
  - `close()`, from a function or async function a spawn group's child calls, raises, as from the
    batch's own functions (a child on a worker would otherwise wait for its own batch).
  - **A plain `Exec`** falls back (S3-Q4): its scheduler is outside the app's routing and its owner
    is `""`, so a `spawn-isolated` child runs in its own scheduler, with the same copy and a fresh
    env, and the fallback is noted once per scheduler on stderr; so does a pooled `Exec` at
    `spawn_groups=0`, noted once through the app's log.

**exec_coordinator.** Its `sched_` is the sync `scheduler`, or, with `attach_pool` (S2c, test-only
for now), the app's pool runs its jobs (Stage 2, below).
- **Stage 0 (built).** Every path by which a bus thread reached the scheduler posts instead
  (`scheduler::post_control`), which fixed a race the coordinator had (S0-Q2, S0-Q3):
  - `handle_control`'s pause, resume, kill, send_signal and set_priority
    ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 7.4), fire and forget;
  - a submission from another node (`handle_submit`): a posted `query` entry runs `submit_local`
    and answers the requesting node from there. One that doesn't parse is answered
    `accepted: false` and counted received and rejected (before, the bus swallowed the throw:
    no answer, no count); a local `submit()` of such a script still throws and counts nothing;
  - the migrate ingest (`handle_migrate`), in a posted entry. The coordinator's own
    migrate-request comes back to it on the bus (it subscribes to the whole prefix), so that
    ingest runs on the scheduler's thread too;
  - `migrate()`, now asynchronous: one posted entry pauses the process, serializes it, sends it
    and kills it on the scheduler's thread, and `migrate()` returns `{true, -1, target, ""}`,
    meaning "requested". The no-scheduler and self checks stay synchronous; any other failure
    shows in the stats after a step. A pid that is gone, or neither ready nor running, counts in
    `migrations_failed`; so does a serialize or send that fails, after which the process is
    resumed and runs on here, counted once. `migrations_initiated` counts only a migration sent.
    A kill of the source that throws after the send is tried once more; a process still alive
    then is left paused, never resumed, rather than run on both nodes, and counted in
    `migrations_kill_failed` (a field appended to `coordinator_stats`), for the host to
    `admin_kill` or resume;
  - the local `admin_pause`, `admin_resume` and `admin_kill`, which return true once posted (an
    unknown pid included), as `admin_set_priority` does.

  `policy_` is read under `remote_mu_`, since a bus thread may replace it. `submit()`, `ps_all()`,
  `cluster_stats()`, `emit_heartbeat()` and `emit_status_broadcast()` stay scheduler-thread calls,
  not posted: they are synchronous, and tests call `ps_all()` and `cluster_stats()` with no pump
  thread. Posted entries hold the coordinator through a weak token it resets in its destructor,
  never a bare `this`, so an entry still queued when the coordinator goes (applied later, or dropped
  by `~scheduler`) does nothing. The token does not wait for an entry already running on another
  thread, so a host destroys the coordinator on its scheduler's thread, or while nothing pumps the
  scheduler. Until Stage M, `migrate`'s kill of the source releases its locks like any kill; Stage M
  adds the refusal of lock holders (4.20). On a pool every one of these calls may come from any
  thread (Stage 2, below).
- **Stage 2** (built in S2c, S2c.5; S2-Q14, AR-7). `attach_pool(app, groups)` runs this node's jobs
  on the app's pool instead of a scheduler. It is test-only for now: the CLI keeps
  `attach_scheduler`, and the sync-scheduler path is unchanged (Q13).
  - **The job groups.** A `cvc::spawn_set` (`drive::attached`) of `groups` job groups (0: the
    pool's threads, at least 1) under the owner `coordinator:<node_id>`, attached on the calling
    thread, the attaching thread. `set_node_id` comes first, and `attach_pool` before `start()`,
    which takes a pool in place of a scheduler. It is exclusive with `attach_scheduler` and
    attached once (`std::logic_error` otherwise), and the app outlives the coordinator, or
    `detach_pool` comes first.
  - **Submissions** come from any thread, validated as `submit_local`'s are (the limits,
    `apply_priority_floor`, `max_processes`). Every job runs under the coordinator's owner,
    whatever `execute_options::owner` says; the sync path keeps the submitter's. `submit(script,
    opts, where)` takes a `job_group`: `shared`, the default, places the job in the job group with
    the fewest live processes (`spawn_set::spawn`); `own` makes a group for it, destroyed once the
    job ended and was reaped. An own job submitted off the attaching thread, or in pool work, is
    queued for the next `service_jobs` and answered `{-1, true, "", node}`, as a forwarded one is.
    A non-leader forwards as before, an own job's submission carrying `own_group`. `max_processes`
    counts the jobs live in the groups and the own jobs queued or being started; a job that ended
    and is not reaped yet no longer counts (the sync path counts it until its reap). An expression
    (`submit(value_t)`) is refused ("expression submission is not supported on a pool-attached
    coordinator"), counted received and rejected.
  - **Controls** (`admin_pause`, `admin_resume`, `admin_kill`, a local `admin_set_priority`, and
    `handle_control`'s commands) are routed through the app's router (`exec_router::post_control`)
    to the job's group, for a pid the directory gives the coordinator's owner. Any other pid, an
    Ariadne document's or group 0's included, gives false, where the sync path returns true once
    posted.
  - **Observation.** `ps_all`, `cluster_stats`, `emit_heartbeat` and `emit_status_broadcast` read
    the job groups' published rows (4.5) from any thread, keeping the coordinator's rows the
    directory still places in each group, by `owner_rows`' rule. A row gives the peers the job's
    gid and its limits, as of the row's last rebuild, and `peak_memory` and `message_count`,
    at most 100 ms stale;
    `total_steps` is cumulative, the reaped jobs' steps included, as the sync path's is.
  - **Migration** is refused by name until Stage M's PR E (SM2-Q10): `migrate()` fails with
    "migrate is not supported on a pool-attached coordinator", and an incoming `migrate-request`
    ingests nothing and is answered with a failed ack carrying that `error`; each counts in
    `migrations_failed`.
  - **`service_jobs()`**, on the attaching thread outside a pump of its groups: services the
    groups (`spawn_set::service`), attaches a failed job group again (counted in
    `coordinator_stats::job_groups_failed`, appended; what is placed in one whose attach threw is
    killed until it is attached), starts the queued own jobs, reaps the jobs that ended (under
    each group's token) and destroys the own groups left with no process. A job's callback that
    runs in pool work has its own-group submissions queued for the next call.
  - **`detach_pool()`**, on the attaching thread outside pool work (`service_jobs`, a pool
    callback, a pump of its groups; `std::logic_error` there, before anything is torn down): waits
    for the submissions, controls and reads in progress on other threads, kills the jobs, tears
    the job groups down and drops the queued own jobs. Later calls get "no scheduler attached",
    false, or nothing listed, so a bus thread needs no `stop()` first. The destructor, on the
    attaching thread, stops, then detaches the pool; in pool work it aborts.
- **Cross-node `migrate`.** Today it sends metadata and the target starts `nil`
  (`exec_coordinator::migrate`, `handle_migrate`). It can send `encode_process` of a process paused
  under its group's token, and the target restores it and calls `rebind_natives`
  (`state_value_codec.h:72-82`). The codec omits the inbox, watches and pending signals (`66-71`);
  Stage M (4.20) closes those gaps and builds the cross-node move. The in-process move of Stage 3
  does not use the codec.

### 4.13 Configuration and opting in

From highest to lowest precedence, following the settings rules of
[`docs/STATE_EXEC_EXCEPTIONS.md`](STATE_EXEC_EXCEPTIONS.md) 3.8:
1. the `pool_options` a host passes (`app::exec_pool(opts)`);
2. the app tree's `state_exec.threads` (a whole number or `auto`; `CVC_EXEC_THREADS` overrides
   it), `state_exec.cpu_set` (`performance` or `all`), `state_exec.deterministic` (`true`,
   `1`, `on` or `yes`; `false`, `0`, `off` or `no`), and since S2c
   `state_exec.groups.priority_weights` (read as `deterministic` is; 4.4) and
   `state_exec.worker_class` (`background`, `utility` or `normal`; 4.1), read through
   `detail::setting_value` (`pool_options_from_state`);
3. the built-in defaults: threads 0, P-cores, not deterministic, the weights off, workers at
   `normal`.

Only `app::exec_pool()` reads the tree, once, when its first call builds the pool. A pool built
with options given (`app::exec_pool(opts)`, pycvc's `ExecPool(threads=N)`) takes them as given,
with none of the tree's merged in. An unknown value is logged and the default used. Options given
once the pool is built are not applied: the built pool is kept, and a request that differs in
`threads`, `placement`, `deterministic`, `inline_below`, `priority_weights` or `worker_class` is
logged. A built pool's `threads` never changes, groups attached or not.

**The long-step monitor's threshold** (S2a.7; S2-Q11, S2-Q17), `state_exec.long_step_ms`: in
milliseconds, read under each async scheduler's watch root when a run loop starts after a setting
under `state_exec` changed, as `state_exec.slice_steps` is (4.4, Stage S). A number read strictly
(`"2ms"` is refused and leaves the value in force); 0 or less turns the monitor off; a key missing,
deleted or empty gives the scheduler's default, 1 ms for a group a pool with workers pumps, else
off (4.9). Since it is read whenever a run loop starts after a change, a scheduler given both
slice settings now reads the tree's settings version once a run loop (R2b's S-m3, accepted).

**Lock and priority settings** ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md)) follow the same
precedence: `state_exec.policy` (`round_robin` by default), `state_exec.locks.threading` (`auto`,
`single`, `shared`), `state_exec.groups.priority_weights` and `state_exec.worker_class` (the pool's,
above; the weights ship off until `prio.groups_weighted` passes, S2-Q13),
`state_exec.process_class`, and `ariadne.exec.lock_timeout` (1.0 s). `auto` makes the app's lock
manager `shared` when the build has threads and `state_exec.threads` is above 0 (`CVC_EXEC_THREADS`
counts here too), or pycvc is running the app (`detail::note_threaded_host(app)`, for each app pycvc
makes or runs an `Exec` on), or this app's `exec_pool(opts)` asked for threads above 0 before
anything had made the manager (S1-Q1). Both are app-local hints. Their names await approval as Q14's
did ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 14.2).

**One manager, one mode** (S1-Q1). Every group's scheduler attaches to `app::lock_manager()` in
the manager's own mode (`lock_attach{shared}`), as the app scheduler does: `with-lock` in a group
excludes the same keys app-wide, and at threads 0 the groups share a single-mode manager on one
thread. The manager's mode is fixed when it is made, and building a group makes it (the group's
attach calls `lock_manager()`). So workers pump only when the app's manager is shared: when it is
single, `app::exec_pool` clamps the pool to 0 threads and logs why, and every group is pumped on
the caller, as at threads 0. A host that wants workers gives its pool options before its first
call of `exec_scheduler()`, `lock_manager()` or an `exec_group` constructor, or sets
`state_exec.threads` in the tree. A group built while the manager is single, before any pool,
logs that once per app. And every pool keeps a group on a single manager on its caller (4.12),
whichever pool pumps it.

| Host | How it opts in | Stage |
|---|---|---|
| C++ embedder | make `exec_group`s; `app.exec_pool(opts).pump_all(...)`, or `register_frame_group` and `exec_pump_frame`; or `attach` them and drive them with `pump_host`, `wait_for_work`, `with_group` and `take_failed` (continuous mode, 4.12) | 1a, 2a |
| Ariadne, several documents | `state_exec.threads: auto` (or `app.exec_pool(opts)` first), `ariadne.exec.isolate_documents: true`, and each frame `drain_begin` / `app.exec_pump_frame()` / `drain_end` (4.12) | 1b |
| Ariadne, one document | as several documents, plus `ariadne.exec.parallel_actions: k` and `ariadne.exec.spawn_groups: k`, for an isolated `any` document only (4.12); its programs use `spawn-isolated` | 3 |
| pycvc | `pycvc.ExecPool(app, threads=8).run_all(...)`; several `Exec`s on several threads; `ExecPool(..., spawn_groups=k)` for `spawn-isolated` children (S3b); `ExecPool(..., mode="continuous")` for batches pumped without rounds (S2-Q6's follow-up) | 1a (0), 2, 3 |
| C++ embedder, isolated children | a `cvc::spawn_set` for the programs' owner (4.12), driven as the host's own groups; its programs use `spawn-isolated` | 3 |
| `exec_coordinator` | `attach_pool` | 2c |
| CLI | none (sync scheduler) | - |

**A program opts in** with `(spawn-isolated script [name] [priority] [args])` (Stage 3, built in
S3b; 4.15), which returns the child's pid. Without a spawn set for its owner the child runs in the
caller's own scheduler, with the same results. Plain `spawn` stays in the caller's group, and is
never placed on a spawn group automatically (D's `auto_spawn` is not taken; Q4).

**Debug knobs** (environment variables):
- `CVC_EXEC_THREADS`: overrides the tree's `state_exec.threads`, for the pool's size and for the
  lock mode's `auto` alike, so a whole suite runs threaded unchanged (AR-1). Read once per
  process. It does not override a host's `pool_options` (`ExecPool(threads=0)` stays 0).
- `CVC_EXEC_DETERMINISTIC=1`: deterministic mode (4.4). Read when a pool is built.
- The forced moves, two knobs, each read when a pool is built (so a test sets it for the pool it
  builds), and either runs without the other (Joe's decision of 2026-12-06, in place of S3-Q9's one
  knob):
  - `CVC_EXEC_FORCE_MOVE=1` (or `pool_options::force_move`, for one pool; either turns it on),
    Stage 2's group moves: every group is pumped by a different thread on each pump (4.4), a lone
    isolated Ariadne document's included, fork-join or continuous (`pool_stats::moves`). Processes
    stay in their groups;
  - `CVC_EXEC_FORCE_PROCESS_MOVE=1` (or `pool_options::force_process_move`), Stage 3's process
    moves (built in S3c, S3c.1; S3-Q9): every 10th pump of a spawn group whose set has two or more
    groups (`exec_group::options::spawn_peers`), on any thread and in every mode, threads 0 and
    deterministic mode included, the thread that pumped it posts the group, right after that pump,
    a `move` control for pid -1 to its next peer, round robin over its peers in creation order,
    itself skipped, with the walk's cap at 1 << 16 nodes (`move_order::max_nodes`). At the group's
    next drain each ready process with a `rebind` is tried, in pid order (`apply_move`, 4.15): it
    moves on, or a check refuses it and it stays, counted in `moves_refused`. Each control the
    group took counts in `pool_stats::forced_moves` (`force_process_move` in `exec_pool.cpp`, from
    `pump_entry` and `pump_attached`); the processes moved and refused count in each group's
    `move_counters()`. A set of one group, and a group of no set, make none (MV-2), so the knob does
    nothing without a spawn set. A post the group refuses (it is being torn down) or that throws is
    dropped: a lost forced move leaves the processes where they were.

  Forced process moves leave every suite's results and step counts unchanged (S3c's exit, 7),
  because no suite asserts anything that depends on the schedule. What a move keeps: it adds no
  step to the moved process and applies at the source's drain, between steps, so the process
  arrives as it left (its pid, inbox, signal handlers, budgets and steps: IS-6); and the moves are
  deterministic, so two forced runs in deterministic mode agree with each other, and two at
  threads 0 outside it agree but for `math.random`'s draws (each group's stream is then seeded
  from `std::random_device` unless the group has a seed, 4.10, forced or not).
  What a forced run can change, against an unforced one, at threads 0 and in deterministic mode
  too:
  - `math.random`'s draws. A call draws from the stream of the group whose scheduler runs it
    (4.10), and in deterministic mode each group's stream is seeded from the group's name. A moved
    process then draws from its new group's stream, and every process sharing either group's
    stream draws other numbers, since the order of the draws changed;
  - what depends on the schedule. A move changes which group a process runs in, and so its share
    of that group's pump budget and when it next runs (a target already pumped in a `pump_all`
    round runs it in the next one). So what can differ between pool sizes can differ here: the
    arrival order across senders, a lock wait's steps (a section that waits takes 2 more steps
    than one granted at once) and where in a program's steps a host-timed signal lands;
  - the cycle collector's statistics: on a walk that finds `shared`, a move collects the source's
    registry once when anything was tracked since its last collection (4.15), which only
    `cycle_stats` and `tracked_objects()` show.

  The CTest legs `*_force_process_move` run the groups, router, `exec_pool` and Ariadne runtime
  suites whole under the process knob alone, since the group knob defeats `inline_below`'s
  small-frame rule (4.4), which GR-9 asserts ([`docs/TESTING.md`](TESTING.md)). The groups and
  router suites each have a sentinel (`S3cF_ForcedMovesHappenExactlyUnderTheProcessKnob`: movable
  children living well past 10 pumps, in a pool whose options leave the trigger off) that requires
  forced moves exactly when the variable is set, so a leg that moved nothing fails. Ariadne's leg
  moves nothing: its spawn context has a hook, so its children are not movable (S3-Q5). S3c's own
  tests turn on both (IS-6, MV-2, KO-4's forced half, ST-4, LG-3), whose oracles' pools unset both
  variables, or the process knob alone (`PoolMove.*`, whose unforced runs skip their checks for no
  forced move under the variable).
- `CVC_EXEC_VERIFY=1`: in Stage 1, the pump owner's check in the schedulers' public mutators in a
  release build (4.1; debug builds always check). Read as each scheduler is made. In Stage 3 the
  isolation walk of a movable child at its creation (S3a) and the verify pump hook's walks (S3b),
  4.3. Boundary tagging is deferred (S3-Q15).
- `CVC_EXEC_FUZZ=<seed>`: yields and short pauses (0-50 us) at the protocol points, read as each
  lock manager is made (the seed is the manager's). The locks track's L3 built it for the lock manager's operations and the lock
  ports' posts, drains and close (`lock_fuzz_point`, LT-4). S2a added (S2-Q15) the pool's points,
  read when a pool is built: after `wake(g)`'s `fetch_or` and before Q, between a pop and its
  pump, in the release before its CAS, between the eventcount's prepare and its commit, and
  between a host hold's `host_held` and its token (`pool_stats::fuzz_points` counts those reached
  with a seed); and the ingress posts', read as each async scheduler is made: between a post's
  push and its wake, under the ingress mutex. S2b adds the router's posts.

### 4.14 When only one thread is available

- Every worker count is clamped (`exec_pool`'s constructor), each clamp noted once for the pool's
  owner to log (`take_notes`; `app::exec_pool` logs them):
  - to `std::thread::hardware_concurrency() - 1`;
  - to the size of the process's affinity mask, less the caller, where the OS reports one;
  - to 0 in a build without threads (`threads_compiled_in` false: Emscripten without pthreads);
  - to 0 by `app::exec_pool` when the app's lock manager is single (4.13).

  `threads()` and `stats().effective_threads` report the workers running, which the tests record.
- With 0 threads every `pump_all` pumps its groups inline on the caller, in creation order (with
  the groups skipped by the last deadline first, before `host_first`), host-affinity ones included.
  Results are those of deterministic mode.
- **Continuous mode with no worker** (S2a; S2-Q4): at threads 0, in a build without threads and in
  deterministic mode, every attached group is pumped by its attaching thread, in `pump_host` only,
  each once on the pool's budget (deterministic: one pass a call, 4.4). `wait_for_work` pumps
  nothing: it waits until a group is queued or falls due, servicing the thread's host queue, and a
  post or a kernel's completion ends the wait (the group's notifier queues it on the thread's ready
  list and signals the thread). A `with_group`'s release queues its group for the next `pump_host`
  too, and `detach` runs the group's entries. Callbacks and `host_proxied` bodies run inline in
  those pumps. In a build without threads, `wait_for_work` with no limit and nothing timed blocks
  for ever, since no other thread can post: the host's concern, as any blocking wait there.
  `state_exec_wasm_smoke` attaches a group at threads 0 and drives it with `pump_host`,
  `wait_for_work` and `with_group`.
- The cost over today is the pump scope (the scheduler's two thread-local stores and restores per
  entry, and `current()`'s per pump) and, with isolated documents, one pump per group instead of
  one shared one.
- Deterministic tests and the CLI keep 0 threads.
- The lock manager runs in `single` mode where no two threads use it at once (a scheduler's
  private manager, builds without threads, an app at 0 threads without pycvc), with no mutex or
  atomic on its path. Groups pumped inline still exchange lock wakes through their lock ports,
  whose own mutexes are then uncontended, and deadlock detection is the same exact check at
  block time ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 6.1, 9.5).
- Emscripten builds without threads compile no worker: `threads > 0` is clamped to 0 with a log
  line, and `exec_pool` pumps inline (`state_exec_wasm_smoke`; pycvc's wasm smoke runs
  `ExecPool(app, threads=0)`).

### 4.15 Spawned and isolated processes, and moving a process (Stage 1 and Stage 3)

**The spawn context** (B27, Stage 1). `intrinsics_context` gains
`std::function<spawn_setup(const intrinsics_context &parent)> spawn_context`, set by the host.
The single-scheduler part lands first, in the locks track's phase L1b
([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 12): the hook, the default and both callbacks,
with `sched` and `host` the parent's, and section 5's spawn compatibility scan in its PR. It needs
no groups. Stage 1 then only extends it to groups and adds what follows from them.
- `spawn_setup` returns the child's env and an owned context object, held by the child process.
- **The default** (`make_spawn_context`, for hosts that call plain `register_intrinsics`) gives the
  child a new heap-owned `intrinsics_context`:
  - it copies the parent's `sched`, `host`, `root` (with its pin), `root_path`, `uid` and
    `channels`;
  - it builds `extend(base)` with the intrinsics registered against that context;
  - the child gets the parent's `owner`;
  - the child's intrinsics include `with-lock` and `set-priority`, so its lock keys resolve under
    the parent's chroot. The default also copies the parent context's `lock_default_timeout`
    and `lock_wait_allowed`, so a child an Ariadne init script spawns, stepped on the host
    thread, never waits for a lock either. The child records the parent's pid and inherits its
    priority floor ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 5.5, 5.8, 7.2);
  - (Stage 3, built in S3b, S3b.2; S3-Q4, S3-Q5) the default base it makes when given none, one
    `make_default_environment()` shared by its children, is frozen once built: only its
    construction writes it, and freezing changes only `set` and `set_existing`, not lookups. Its
    children are movable (`spawn_setup::movable`) when it makes its own base and is given no
    `after_register`, or when the host promises it through the overload taking
    `spawn_flags{movable}`; a host's base without the flag is not movable (MV-1). The child's
    `sched` is the parent's `sched->resolved()` (`scheduler_base::resolved`), never a movable
    parent's forwarder, so a plain `spawn` from a movable parent stays in the parent's group when
    the parent moves on or is reaped (SI-5).
- **Ariadne's callback** (`Runtime::Impl::spawn_child`; as built in Stage 1b, S1.10) builds the
  child's context from its parent's, by value and nothing by path: its `sched` and `host` (so the
  child runs in its parent's group, and its async calls go to that group's host), its `root`,
  `root_pins` and `root_path`, `uid`, cluster and node ids, `channels` (the document's policy),
  `document` (its resource scope), both lock fields and `spawn_context` (grandchildren get one
  too). It walks no tree, so it is safe on the pumping thread, which is a worker in an `any`
  group. It then builds the child's env as an action's (`finish_context`: the intrinsics, the
  providers by kind for the parent's group, the host verbs, `has?`), and records the child so the
  drain reaps it once it ends. Its notify verbs bind from its parent's `NotifyScope`, which the
  spawn context carries from the host thread; the child keeps the document's owner, so the teardown's `kill_owner` reaches it.
  So a child of a deleted chroot keeps writing its parent's detached node, as the library's
  default does, and makes no node at the old path (SP-1). Before, it re-chrooted by path, through
  `make_action_context`, which made a new node there.
- **pycvc's callback** gives the child `extend(natives)`.
  - `natives` is a new scope holding the `Exec`'s registered natives.
  - `impl_->env` becomes `extend(natives)`, so the REPL's top-level definitions still persist
    across runs.
- **With no callback** a child keeps today's bare env.
- **The child's result.** A spawned child reports by message. A spawn set also records each of
  its `spawn-isolated` children's ended rows, status only, for `inspect` (4.12, the ended ring).

**`(fork)`** (B28, landed with the locks track's L1, #862) forks the running process,
`current_pid()`, not `ctx->pid`, which hosts leave at -1 (Ariadne's `make_action_context`) or 0
(pycvc, `pycvc_exec.cpp:416`). The child copies `owner` (`async_scheduler.cpp:957-976` copies
everything else), so `kill_owner` reaches it.

**`spawn-isolated`** (Stage 3, built in S3b: S3b.1 `core: spawn sets`, S3b.2 `state_exec:
spawn-isolated`, S3b.3 `state_exec: movable processes`; S3-Q3, S3-Q4, S3-Q5). The design had the
pool pick a spawn group of the caller's owner, making one lazily while the owner had fewer than
`threads`, and run the owner's spawn context against it. As built, the host owns a spawn set for
its owner (4.12), and the parent draws the child's pid, writes the directory and posts a spawn
entry (a posted process, below), which the target creates at its next drain.
`(spawn-isolated script [name] [priority] [args])` returns the child's pid; more than four
arguments raise, and `script`, `name` and `priority` are read as `spawn`'s.
- **The child's options** are a plain spawn's (`child_options`): its name and priority (clamped as
  `spawn`'s, the clamp counted only once the spawn goes ahead), and the caller's uid, owner, owner
  root, pid as its parent, floor and caps (each its own, as a forked child's are: the guide's
  section 7), which the target group holds it to. Its frame account is its own (none): no account
  is charged from two threads (`frame_account::charge` is a plain load and store), and a mount's
  budget does not extend to an isolated child.
- **`args`.** Given (a fourth argument, nil included), it goes through the isolating copy
  (`make_copy_job(v, copy_mode::isolate, "spawn-isolated")`, wrapped so that the copy job's memo
  drops its owners of the copy before the child is posted) as the caller's data work
  (`run_data_job`): budgeted and sliced, charged as `state-data-set`'s copy is. Anything the copy
  refuses (a closure, native, generator, future, lock form or user-class instance) at any depth
  raises `RuntimeError` (`"spawn-isolated: cannot store a closure (nested in a list)"`) before
  any pid is drawn, directory entry written or entry posted (IS-4); otherwise the call parks for
  the copy and its pid comes back when the copy ends, with the copy bound as `args` in the child's
  env. Without it the pid comes back at once, and `args` is unbound in the child.
- **Placement**, when the caller's owner has a spawn set (found through `ctx->sched->app_router()`
  and `exec_router::spawn_targets_of(owner)`; owner `""` has none), by the set
  (`detail::spawn_targets::place`):
  1. the group with the fewest `live_processes()` (its live processes and the spawn entries posted
     to it and not yet applied), ties by creation order, so deterministic mode repeats (SI-2);
  2. the owner's gate entered (4.5): while it is closing, `RuntimeError` "... can't place a child:
     its owner is being torn down";
  3. the child's context made on a view of the parent's (below);
  4. the pid drawn from the app's pid source (once, kept across the groups tried), the directory
     written for the target, the spawn entry posted (`post_process`);
  5. the target creates the child at its next drain, at that pid (`insert_ordered`, S3a): a spawn
     entry adds no step to the child.

  A target that refuses the post (it is closing) is skipped: its directory entry erased, the gate
  left, the next group tried with the same entry. With no group left, or the set closed (its
  teardown began), `RuntimeError`, and no directory entry or entry is left behind. `place` runs on
  the parent's thread, from a step in any group, and never blocks on another group.

  `place` enters the owner's gate (step 2) before the host's spawn context runs (step 3), so a
  context slower than `pool.kill_owner`'s 10 s bound (4.5) makes its child after that call has
  returned. One drain applies every spawn entry queued at a group, uncapped and not bounded by the
  pump's budget, so a host that places from threads of its own (`spawn_set::spawn`, or `place`
  through the registry) while the set's groups are driven paces itself: a DSL parent is paced by
  its own step budget, and Ariadne and pycvc place only from their programs. Backpressure for
  spawn entries (a cap, which would let `spawn-isolated` raise under load) is an open item, for
  S3c or Stage 4.
- **The child's context:** the set's `context` when it has one (pycvc's); else the parent's
  `spawn_context` on the view (Ariadne's `spawn_child`, which so keeps the child's notify scope and
  grants with no edit to the six functions); else `make_spawn_context()`'s default, made once per
  set, so its frozen base is shared by the set's children. The view is the parent's context with
  `sched`, `host` and `tracker` set to the target group's, its `document` null unless
  `document_scope::shared_across_threads()` (false by default; a host sets it, before any spawn,
  when its document scope may be used from another thread), and no watches or pins of the call in
  progress. The child's `root_path` is the parent's; `args` is bound in its env (in an env over
  the app's frozen builtins when the context gives none); and the setup's `spawned(pid)` is called
  on the target group's thread once the child exists (its entry's `placed(pid, true)`; S3b.0a),
  never for a refused entry, so a host that records children where they run writes each group's
  record from that group's thread only.
- **Movable** only when the setup says so (`spawn_setup::movable`): the set wraps the child's
  context with `make_movable` (`group_scheduler_ref.h`), whose forwarder follows the child from
  the target group, and passes the rebind as `execute_options::rebind` (below, "Group-relative
  resolution"). The library default's children over its own base are movable. Ariadne's and
  pycvc's spawn contexts never set it in Stage 3 (S3-Q5): their providers and natives capture a
  host, a group or the `Exec`, so their children run isolated in spawn groups but are not movable
  there. `pool.move`, `post_move` and forced moves move them (below, built in S3c).
- **Messaging.** Spawn groups register no prefix and are not islands (4.6), so a child's key that
  no prefix covers goes to group 0. A child resolves its channels under its parent's chroot, and
  **its keys reach its parent only when the parent's group homes the parent's chroot** (a prefix
  covering it: an isolated document's group, a pooled `Exec`'s group) **or the parent runs in
  group 0**, the home of every key no prefix covers (a `/` key among them; RT-2). A parent in a
  plain island group with no prefix never receives its children's messages: they go to group 0.
- **Without a spawn set** (no set for the owner, owner `""`, or a scheduler outside the app's
  routing: a plain pycvc `Exec`, a bare scheduler, the sync scheduler): the child runs in the
  caller's own scheduler, inside its step (`spawn_isolated_here`), with the same copy of `args`, a
  fresh env (the caller's spawn context, else `make_spawn_context()`'s default) and an account of
  its own: isolated in semantics, not in placement, and never movable (no `rebind`, whatever the
  setup says). The first fallback of each scheduler is noted
  (`scheduler_base::first_isolated_fallback()`, on `resolved()`): through the app's log at level 2
  when the scheduler is in an app's routing, else on stderr ("spawn-isolated: no spawn set for
  owner '...': its children run in the caller's scheduler, isolated but never moved (logged once
  per scheduler)"). With and without a set a program gives the same results and step counts
  (SI-1).
- **`inspect`** of a pid the caller's table lacks, for an owned caller: a live process of its owner
  in another group, as that group last published it (`exec_router::info`); else an ended child of
  its owner's set, from the set's ring (status only); else nil, as for an unowned caller (SI-3).
- **The set's other rules** (4.12): the ended ring keeps the last 1024 ended children. The set
  reaps nothing: an ended child stays in its group's table, with its context and env, until the
  host reaps it between pumps (Ariadne's sweep, `reap_spawned`, each frame; pycvc's `run_batch`
  between rounds) or the set's teardown destroys its groups; `inspect` of a reaped child still
  reads the ring. The set's teardown kills only its own groups' processes (S3b.0b), so a host
  that needs every process of its owner gone calls `pool.kill_owner` first (4.5);
  `options::host_family` puts the set's groups in the host's family (S3b.0c, 4.9); `retire()`
  unregisters and undrives a set now and destroys its groups later (S3b.0d). The verify pump hook
  walks each movable child every 1000th pump of its group (4.3).

**Moving a process between groups** (Stage 3; the move core is built in S3a, transfix/libcvc#1679,
S3-Q6, S3-Q7, S3-Q10, its rules the comment above `class async_scheduler` in `async_scheduler.h`;
the pool's moves and holders' moves are built in S3c, S3-Q8, S3-Q9). The source detaches a live
process and posts it to the target, which adopts it with its pid. What moves one:
- **`exec_pool::move(pid, to)`** (S3c.1 `core: pool.move and forced process moves`; `exec_pool.h`
  has the contract). It posts S3a's `move` control for `pid` (below: `to`, its handle, the walk's
  default cap) to the group the app's directory has `pid` in, through that group's handle, and
  waits for the control's `done`. It returns true once the adopt is posted to `to` (`to` may have
  applied it already, or killed it there: its owner's gate closing), false when nothing moved:
  - false, nothing posted: the pool has no app; the directory has no group for `pid`, or has it in
    group 0 (`move_source`); or **the target rule** refuses (`target_rule`, S3-Q9): `to` must be a
    group of the source's spawn set, its handle among the source's
    `exec_group::options::spawn_peers` (read under the source's handle), other than the source, so
    the process's owner, its key homes and its teardown stay the set's;
  - false after the post: the source refused the move (`can_move`'s refusals, the walk, the target
    closed; counted in the source's `move_counters().moves_refused`, the process left as it was),
    or the source was torn down first (its destructor's `done(false)`);
  - false from the wait: the group the directory names for `pid` (the source, or the group the pid
    went on to) is a failed attached group (its pump threw; `drain_here` drains nothing there and
    nothing wakes it until its attaching thread's `take_failed` destroys it), or the source has
    failed and the directory names no group for it;
  - `std::logic_error`, refused before anything is posted, from inside a pump, a host body or a
    callback of the pool, or from a `done` or `on_end` that the wait of a `kill_owner` or `move`
    runs in its drain of an unattached group (`in_pool_work`, with `wait_drainers`, as
    `kill_owner` is refused, 4.5), or from inside the source's own pump (`inside_its_pump`: it
    would wait for the pump it is in).

  While it waits it gets the source pumped as `kill_owner` does (`drain_here`, which the two share):
  an unattached source (a fork-join or frame group no `pump_all` holds) is drained here when its
  token is free, one attached to this thread (or held by it) under `with_group`, and one attached to
  another thread is waited for, this thread servicing its host queue. Each try also drains the group
  the directory names for `pid` then, since the control of a pid that moved on meanwhile is
  forwarded there: while the pid has gone on to a live group, the wait goes on there. So it returns
  for every drive of a spawn set (frame, listed, attached) and at threads 0 (IS-7;
  `PoolMove.AMoveReturnsForEachDrive`). The wait is `kill_owner`'s for its commands, with no stall
  timeout: a source attached to a thread that never pumps or services it again keeps it waiting.
- **`exec_pool::post_move(pid, to, done)`**: the same control, posted without waiting, from any
  thread, inside pool work too. True when the source took it; `done` (if set) is then called once
  with the verdict, by the group that applies or refuses the control (the source's drain, or the
  drain of the group its moved-to map forwards it to), or with false by a destructor. False,
  `done` never called, for what `move` refuses before posting, and for a post refused on the way
  (the source, or a group the pid went on to, torn down: the handle's forward walk,
  `group_ref::post_control`).
- **Forced moves** (`CVC_EXEC_FORCE_PROCESS_MOVE`, `pool_options::force_process_move`; 4.13): every
  10th pump of a spawn group of a set of two or more, a `move` control for pid -1 to its next peer,
  round robin, with the walk's cap at 2^16 nodes, counted in `pool_stats::forced_moves`. They never
  leave a process's set, and a set of one makes none (MV-2).
- No rebalancer is built, though this section named one (S3-Q9): spawn placement balances at birth,
  and a rebalancer waits for evidence (`mt.isolated_spawn` with `shape=uneven`, forced moves off
  and on, recorded: [`docs/STATE_EXEC_BENCH.md`](STATE_EXEC_BENCH.md)).
- S3b's `spawn-isolated` makes movable processes (the children of a spawn set whose spawn context
  says `spawn_setup::movable`, above); a host that sets `execute_options::rebind` itself makes one
  too, as the tests do. The move core's tests post S3a's `move` control by hand (AD-1..AD-9, IS-8,
  MV-1, SI-5); S3c's go through the pool (IS-6, IS-7, MV-2, KO-4, below).
- Lock holders move too (S3c.3, below); a lock waiter never does.

- **The trigger: the `move` control** (`control_cmd::kind::move`, S3-Q7). Its `move` field, a
  `move_order`, holds the target group `to`, its handle `to_handle` (the post goes through it, so a
  target torn down meanwhile refuses it), `on_adopt(pid, adopted)` (called on the target's thread
  once per moved process: true once adopted, false when the target killed it) and the walk's cap
  `max_nodes` (2^20; forced moves pass 2^16). It is posted to the source (`post_control`) and
  applied in the source's drain (`apply_move`), where no process is current, no run is open and
  the source's token is held.
  - Pid -1 moves each movable ready process, in pid order.
  - `done(true)` comes once an adopt is posted (the target may have applied it already), and
    `done(false)` when nothing moved; `on_adopt` says how each adopt ended.
  - An order whose `to` is not the group `to_handle` names, or whose handle is the source's own, is
    refused whole. The target is an `exec_group` of the source's routing (the same app's router),
    never group 0, which has no `exec_group`; a scheduler outside the routing moves nothing.
  - The sync scheduler refuses the control (`done(false)`).
- **Eligibility** (`can_move(pid)`, on the scheduler's thread). It composes single const checks,
  each public (`check_status`, `check_not_current`, `check_data_work`, `check_async_calls`,
  `check_watches`, `check_fork_family`, `check_locks`, `check_on_complete`, `check_movable`,
  `check_account`, `check_owner_gate`), so that Stage M's `can_snapshot` (MC.6) can compose them its
  own way. The first refusal wins, and `to_string(move_refusal)` names it. In `can_move`'s order:
  - `unknown`: no such pid here;
  - `reap_marked`: to be reaped after its step (its own `on_complete` reaped it), tested first,
    since only the process being stepped is ever marked; `current`: being stepped, or inside a
    run. Both come before `not_ready`, since a process being stepped is `running`;
  - `not_ready`: parked, paused, running or ended (a parked process's wait and timers live in its
    group);
  - `data_work`: deep-data work, a heap measurement included (4.7); `reading`: its script is still
    being read;
  - `async_call`: an async call in flight, found by scanning the scheduler's calls
    (`process::async_calls` counts calls made, not calls in flight);
  - `watches`: state watches, watch events pending, or inside a watch handler;
  - `fork_family`: another live process here shares its context (`keep_alive`), or, neither having
    one, it forked that process or was forked from it: they share frames (a `spawn` child has a
    context of its own, so it is no family);
  - `lock_wait`: a lock waiter, a ticket, or a lock expiry pending; `holder`: it holds a lock
    while `lock_home::moves_holders()` is false, as it was until S3c.3. It is true now, so a holder
    moves (below) and only `lock_wait` refuses a process for its locks;
  - `on_complete`: an `on_complete` callback, which may capture its group;
  - `not_movable`: `process::rebind` is null;
  - `shared_account`: another live process here charges its frame account (a plain `spawn` copies
    its parent's), which two threads would then charge;
  - `owner_closing`: its owner's gate is closing (below).

  The detach adds `other_manager` (the target's lock manager is not the source's, or one of them has
  no lock home yet; an app's groups and group 0 attach the app's as they are made), `shared` (the
  walk gave any verdict but `isolated`, 4.3) and `target_closed` (the target is the source, outside
  its routing, or refused the post). A refused move counts `moves_refused`, and the process stays
  where it was (4.17).
- **The detach**, on the source, in its drain, in this order (`detach`):
  1. `can_move`; then the target, read through its handle while it is open (`check_target`).
  2. The isolation walk: `check_isolated({p})` in `counts` mode, with a census and the order's cap
     (4.3). On `shared`, it collects the source's registry once, if anything was tracked since its
     last collection, and walks again (4.7). Until here a refusal leaves the process as it was.
     What the post needs is made now, before the process leaves the table: its owner's gate looked
     up, the adopt entry, and the process's published row (`make_row`, as `publish_info` builds
     one).
  3. A stale remote wait ends with its unsubscribe (a ready process may still have one, 4.6).
  4. `process_table::detach` takes the process out of every index and the table (S3-Q6), and its
     frame account leaves the source's list, so the source's frame reset no longer touches it.
  5. `take_tracking` (4.7).
  6. It enters its owner's gate (owner `""` has none); a gate closing by now refuses,
     `owner_closing`.
  7. The post (`post_adopt`), through the target's handle, holding the source's and the target's
     ingress mutexes together (`std::scoped_lock`, since two groups may move processes to each
     other at once: the only place two ingress mutexes nest), then the target's `pub_mu_` and a
     directory shard's mutex, leaves. The lock order is the target's handle lock, the two ingress
     mutexes, then those leaves (and, since S3c.3, the lock manager's for a holder's rekey); nothing
     takes them the other way.
     In order:
     - refused unless the target is open, neither routed out (`leave_router`'s step 2d) nor being
       destroyed;
     - what can fail, first: room in the target's queue for the adopt and for the source's queued
       commands for the pid, the pid's moved-to entry (below), and the process's row among the
       target's arriving rows, which `published_info` and so `exec_router::info` return until the
       target publishes its own;
     - a holder's lock record rekeyed to the target's home (S3c.3, `lock_home::rekey_for_move`;
       below; a refusal undoes the two entries above and refuses the post);
     - then nothing can fail: the target drops the pid from its own moved-to map (a process coming
       back), the source drops its own arriving row for it (a process moving on before the source
       published it), the entry's `under_lock` moves the pid's directory entry to the target
       (`exec_directory::move`, which keeps its owner), the adopt is pushed, the source's queued
       commands for the pid (not a `query` or `kill_owner`) follow it in their order, with their
       waiting counts, the source's counts change (`live_processes()` down, `moves` up, so no
       moment counts the process twice), and the target is woken.
  8. Refused (the target closed between the detach's two looks, or a throw): the gate is left and
     the process is put back at its pid's place (`insert_ordered`), the round-robin index left as
     the detach left it, so the next pick is the one it would have been; then its account is noted
     again and its tracking retracked into the source; the directory never changed.
     `target_closed`, or the exception goes on. With no memory even for that insert, the process
     ends where it is, as an adopt killed out of a table does (below): retracked, killed with
     "internal error", its directory entry erased, its `on_end` called. Never dropped.
  9. Posted: nothing is left to do; the control's `done(true)` follows (above).
- **The adopt**, in the target's drain (`adopt`), charging no step:
  1. The allocating steps first (room for its account's note), so a throw leaves nothing half
     done.
  2. Whether its owner's gate is closing is read. Then `inherited_priority = INT_MAX`, so no boost
     is carried; `insert_ordered` at its pid's place, the round-robin index moved past it;
     `adopt_account`; `retrack` into the target's registry.
  3. If the gate was closing, the process is killed there, "owner_reaped", as a kill kills it (its
     `on_end` called), and reaped by the host like any killed process; its directory entry, which
     names the target since the post, goes then. `on_adopt(pid, false)`; `adopt_killed`.
  4. Otherwise `rebind(target group)`, so its context follows it (below); a holder in a priority
     home re-reads its inherited priority (a `relevel` applied at once, live since S3c.3);
     `on_adopt(pid, true)`; `adopted`.
  5. The counter first, then `on_adopt`, then the gate is left, so a closer that sees nothing in
     flight has every outcome reported.

  The insert moves the table's generation; the directory moved at the post.
- **What it keeps** (B32's Stage 3 half). A moved process keeps its pid, its evaluator state, its
  inbox, signal handlers, pending signals, budgets and what it has used, and the move charges it
  no step: a moved run and an unmoved one take the same steps (`Moves.AD01_DetachAndAdopt`). It is
  a pointer move, not a codec round trip; D's transfer through `encode_process` loses the inbox,
  the handlers and the signals. What is not the process's stays: a message pending on one of its
  keys waits at the key's home (4.6).
- **Never dropped** (S3-Q7). A posted process, a spawn entry or an adopt, is the ordered ingress's
  fourth kind of entry, after messages, commands and router entries (4.6): boxed, so the variant
  does not grow, and never capped. S3b posts spawn entries; S3a creates them, at the drawn pid
  through `insert_ordered`. Every path that meets one has its case:
  - a drain applies it (`apply_process`): a spawn is created (its directory entry is the
    poster's), an adopt adopted. A spawn whose child can't be made (its script doesn't parse, with
    `parser.step_tokens` 0, the default) is the poster's error, not the group's: refused with the
    parser's message, and the drain goes on. Once the child is made, the entry keeps only what a
    refusal reads (the child's name, owner and parent, and its `on_end` until the child is in the
    table), so neither the verification walk nor a move later in the drain counts the entry as an
    owner of what the child holds;
  - one that throws as it is applied (the throw rule, 4.6): an adopt already in the table (its
    `rebind` threw) is killed there with "internal error", and one not yet in it is killed out of
    the table, as the destructor kills it; a spawn that throws (no memory) is refused; then the
    drain's exception goes on, as any entry's does;
  - behind an entry that threw, it goes back in order (`requeue_ingress`); with no memory to put
    it back, it is refused as the destructor refuses it, with "internal error";
  - `leave_router`'s step 2d keeps it for the destructor, as it keeps commands; a drain that meets
    it after that refuses it, "killed_by_user";
  - the destructor (`~async_scheduler`; for a group, after `~exec_group`'s kills, the host's
    shutdown and the lock home's reset) refuses it, "killed_by_user", as the group's own
    processes were killed.

  A spawn refused anywhere has its directory entry erased, its `on_end` given a stand-in ended
  `killed` with the reason, `placed(pid, false)` and `spawn_refused`. An adopt killed out of the
  table has its tracking retracked into the target's registry (whose deleter collects it), its lock
  mirror cleared (a record rekeyed to the target ended in its `detach_home`, S3c.3), its status
  `killed` with the reason, its directory entry erased, its `on_end` called, an exit noted,
  `placed(pid, false)` and `adopt_killed`. Each leaves the owner's gate. `post_process` itself (any
  thread) returns false for a target that is not open, and the entry then stays with its poster,
  its `placed` never called (S3b's `spawn-isolated` tries the next group with it).
- **The owner gate** (S3-Q10; `detail::owner_gate` in `exec_router.h`). `exec_router::owner_gate`
  hands out one gate per owner while anything holds it: a closing count and an in-flight count,
  sequentially consistent, so a poster either sees the gate closing or the closer's wait sees its
  count. A move's detach enters it before the post, and the target leaves it once it has applied,
  killed or refused the entry; S3b's spawn set enters it for each spawn entry it posts. A spawn
  entry applied while the gate is closing is refused ("owner_reaped"), and an adopt is killed.
  `pool.kill_owner` closes it for its whole call and waits until nothing is in flight (built in
  S3b, S3b.4; 4.5), so a child in a spawn entry or an adopt is never missed; two closers nest.
- **Commands keep their order across a move** (R3-mid C-2). One poster's commands for one pid are
  applied in the order it posted them, wherever the process is:
  - a drain that meets a `move` command with entries behind it puts those back at the front of the
    queue (still counted as waiting) before it applies the move, and takes back what is left of
    them after it, in the same drain (4.6), so the pid's later commands are still queued when the
    detach posts;
  - the post carries them behind the adopt (step 7);
  - a command posted to the source after the post finds the pid in the source's moved-to map, the
    last 4096 pids it moved with each target's handle, written and read under its ingress mutex.
    It is posted on to the target by the posting thread, after the source's mutex is released:
    `async_scheduler::post_control` posts it on itself, and `group_ref::post_control`
    (`pool.post_control` and the router's) walks from handle to handle, holding one handle's lock
    at a time (exec_router.h's lock order). A chain of moves redirects again, and a move back erases
    the pid from the map of the group it returns to, so the walk ends. `forwarded` counts each
    command the map sends on, at the source, a refused one included. A target whose handle has
    closed refuses it: `async_scheduler::post_control` calls its `done(false)` and returns false;
    `group_ref::post_control` returns false and never calls the `done`, as for any closed handle;
  - a command for a moved pid that a drain meets anyway is still forwarded from `apply_control`
    (a safety net no deterministic path reaches): its `done` goes with it, called once at whichever
    end settles or refuses it, and a refusal there counts in `control_refused` too.

  So a command posted with the directory's answer from before the move lands at the target, and
  one looked up after the move queues behind the adopt. Once 4096 later moves have pushed a pid out
  of the map, a command for it is applied as an unknown pid's, `done(false)`. A program's `kill`,
  `pause` or `resume` of an owned pid that the directory places in its own group while its table
  lacks it (an adopt or a spawn entry on its way in, `control_as`) queues behind that entry.
- **Info during a move** (R3-mid S-3). Between the post and the target's first publish of the
  process, `exec_router::info(pid)` (`pool.info`) finds it: the directory names the target, and the
  target's `published_info` falls back to the row the detach built. The row goes once the target's
  rows have the pid, or when the adopt is killed out of the table, the process is reaped, or it
  moves on.
- **Counters** (`move_counters()`, any thread): `moves` (processes detached and posted),
  `moves_refused` (each pid a move refused, and each order refused whole), `adopted`,
  `adopt_killed` (the gate, a throw, a destroyed or routed-out target), `spawned`, `spawn_refused`
  (the gate, a child that can't be made, no memory, a destroyed or routed-out target) and
  `forwarded` (each command the moved-to map sent on, a refused one included).
  `live_processes()` (any thread, relaxed) counts the live processes and the spawn entries posted
  and not yet applied; S3b's placement picks the group with the fewest. A move changes the
  source's counts inside its post, so no moment counts the process in both groups.
- **Group-relative resolution** (B31; S3-Q5; built in S3b, S3b.3 `state_exec: movable
  processes`). A moved process's natives must call the group it is in. `process::rebind`
  (`execute_options::rebind`) is the hook: the adopt calls it on the target's thread, under the
  target's token, with the target group. What it rebinds:
  - a `group_scheduler_ref` (`group_scheduler_ref.h`) per movable process, the `sched` of its
    context, which the process keeps alive (`keep_alive`). It holds the process's `exec_group` and
    forwards every virtual of `scheduler_base` to that group's scheduler: execution, control,
    messaging, watches, `locks()`, `control_as`, the priority virtuals (L4) and `app_router()`.
    Its own non-virtual members (`serial()`, `verifies_pump_owner()`, `kernel_runs_here()`, ...)
    are the forwarder's: a caller that needs the group's goes through `resolved()`;
  - `scheduler_base::resolved()` (virtual, `*this` by default; the bound scheduler in the
    forwarder), which `check_future_owner` compares a future's owner with, so a movable process
    awaits its group's threaded futures, and which `make_spawn_context` copies (above);
  - the context's `host` and `tracker`, which `make_movable`'s rebind repoints with the
    forwarder. The rebind holds no owning reference (the walk counts the context's owners: only
    the process may hold it) and never throws;
  - `register_async_fn(env, ctx, name, marshal, opts)`, a form that reads the context's `host` per
    call, keeping its `async_options` (a null host raises `RuntimeError` naming the function);
  - `exec_group::install`'s `host_proxied` wrapper, which finds its group per call
    (`exec_group::current(ctx)`, else the installing group), so a moved child's body runs on its
    new group's host thread (`Groups.S3bI_AHostProxiedWrapperFollowsThePumpingGroup`).

  There is no thread-local: `exec_group::current(ctx)` reads the evaluation context, which
  scheduler calls do not carry (S3.md section 0, row 1). Only `spawn-isolated` children of a spawn
  set whose spawn context sets `spawn_setup::movable` are created movable (a host may also set
  `rebind` itself); `fork` never copies `rebind`, and `restore` clears it. IS-8 moves one and
  finds its intrinsic and async calls, an `await` of a future made after the move, `with-lock`,
  `set-priority` and `get-priority` served by the target group only. Ariadne's `spawn_child`
  copies `parent.sched` unresolved and `group_for` compares scheduler pointers: right while
  Ariadne's children are not movable, and a later stage that makes them movable must copy
  `parent.sched->resolved()` there.
- **Lock holders** (built in S3c: S3c.2 `locks: the protocol's move, specified and
  model-checked`, S3c.3 `locks: holders move`; S3-Q8). Holders move last, now that the protocol's
  `move` is specified and model-checked
  ([`docs/STATE_EXEC_LOCKS_PROTOCOL.md`](STATE_EXEC_LOCKS_PROTOCOL.md) 4.16 and 9; LT-5's moves
  configurations, `tools/locks_model` revision 6 and its C++ port), and
  `lock_home::moves_holders()` is true. The holder's record and holds are rekeyed from the source's
  lock home to the target's inside the detach's post (`post_adopt`), under both ingress mutexes
  and then the manager's mutex, while the target is open, so the record is either adopted or ended
  by the target's `detach_home`, and the source's teardown never sees it (protocol 9.3). The call
  is `lock_home::rekey_for_move`, a source home action on the source's thread, which runs
  `lock_table::move` and delivers its hint through the source home's port delivery; a rekey
  refused (the target's home no longer attached) refuses the post, and the process goes back to the
  source with its record the source's. That refusal is unreachable while every target is a spawn
  group, which routes out before its home is detached (4.19). A moved process has no waiting
  request, so a wake or relevel posted to the source for its pid finds nothing to do, and `adopt`
  re-reads its inherited priority when its group uses a priority policy. Only a lock waiter (a
  ticket, or a lock expiry pending) is refused, `lock_wait`. LG-3 (8.11) moves holders under
  forced moves.
- **Tests** (S3c.4, S3.md section 4): IS-6 (`Moves.IS06_ForcedMoves`: forced moves on a set of 4;
  each child's result, steps, pid, inbox order, signal handlers and budgets equal an unmoved run's,
  each child moved at least once; at threads 4, 0 and deterministic mode, the last two twice,
  identical), IS-7 (`Moves.IS07_RefusedMovesThroughThePool`: `pool.move` of a parked process, one
  with a call in flight, one with a watch, one sharing an env, and one to a group outside its set
  returns false, each unaffected; per drive and at threads 0, under a watchdog), MV-2
  (`Moves.MV02_ForcedMovesStayInTheSet`) and KO-4's forced half
  (`Router.KO04_KillOwnerDuringForcedMoves`: `pool.kill_owner` during forced moves returns, and no
  child is live or made after it). ST-4 (8.8) adds forced moves to its soak. The implementers' own
  are `PoolMove.*` (`exec_pool_test`: the move and its counters, each refusal, the drives, the
  done of `post_move`, the round robin) and the `LockTable.S3cMove*` and
  `LockHomes.S3cRekeyForMoveMovesAHoldersRecord` cases (`state_exec_locks_model_test`). Their cases
  are required in every sanitizer leg (`SAN_REQUIRED_S3C`).

### 4.16 Stage 4 in reserve: several threads inside one group

Built only if Stages 2 and 3 show single groups that are DSL-bound and that `spawn-isolated` and
parallel actions cannot split. The design is option A applied to one group flagged `parallel`, with
the judges' corrections. It is recorded here so the earlier stages do not close it off.

- **Domains.** The group's processes are partitioned into domains of processes that may share
  mutable values: a fork family, the processes of one env, one Ariadne document. A domain is
  claimed by one worker at a time, and runs slices.
- **The step context.** A `thread_local step_context {group, domain, process, pid, park_forbidden}`
  stands behind `current_pid()` and `current_process()` (B1, B20).
  - `release_if_idle` releases unless `t_step->proc == &proc` (B3).
  - Only a domain's owner releases its processes.
- **Requests.**
  - Cross-domain kill, pause, resume, signal, delivery, completion and frame wakes are requests on
    the target domain's MPSC inbox, applied by its owner between steps.
  - Kill also sets an atomic `kill_requested` flag, checked before every step.
  - Processes publish their info, seqlocked, at the end of each run.
- **The domain state word** has `SCHEDULED` and `NOTIFIED` bits. Release CASes `SCHEDULED -> 0`
  only when `NOTIFIED` is clear, and otherwise re-applies the inbox. That closes the lost wakeup in
  A's release (judge 1).
- **Channels.** A sharded channel table replaces `pending_messages_`.
  - `msg-recv`'s pop-or-register is one operation under the shard lock (B4).
  - Waiters carry a `seq`, and a delivery that finds its waiter gone is re-sent.
- **Values.** Each receiver gets its own envelope (B9), a shared AST is copied at submit (B12), and
  the group's base env is frozen (B16).
- **The collector.** One registry per domain, collected at the owner's slice prologue, with no
  stop-the-world. A stop-the-world was E's own proposal, and the judges rejected it (B5).
- **Host access.** `with_domain` claims a domain, and host-proxied natives go through the
  host-call queue as in 4.9.
- **Locks.** The app's lock manager is already safe for several threads. A group's lock home
  (key cache and mirrors) becomes one per domain, and a wake to a waiter in another domain is a
  request on that domain's inbox. If the manager's mutex contends, it can be sharded by subtree;
  if handoff convoys appear, Go's 1 ms starvation rule can be added to the grant rule. The DSL
  does not change.
- **Its tests** reuse the GR oracle (8.2), the stress cases (8.8) and the sanitizer jobs (8.7),
  plus an exhaustive small-state model of the domain word and inbox.
- **Cost:** 8-12 engineer-weeks at high risk.

### 4.17 Failure modes

| Failure | Handling |
|---|---|
| A program error in a step | As today: the process ends `failed` or `killed` (`async_scheduler.cpp:228-268`) |
| A C++ exception escaping a pump | `exec_group::pump` catches it, marks the group failed (`failed()`) and returns `pump_result::failed`; the pool then kills the group's processes with "internal error" (`kill(pid, reason)`), on the pumping thread with the token taken again, and lets the other groups finish. At the join the caller logs the failure through the group's app, and `failed_groups()` returns the groups the calling thread's last `pump_all` on that pool marked failed (raw pointers, to compare with; the thread's next `pump_all` replaces them). No exception escapes a worker thread (GR-12). An `on_complete` callback run inline that throws is the host's exception, as today: it leaves the pump and is rethrown from `pump_all` after the join, as `host_first`'s is. In continuous mode (S2a, S2-Q5) the pumping thread kills the group's processes the same way, holding the token, then sets `detaching` and lists the group on its attaching thread's failed list: `wait_for_work` counts it as work once until it is taken, and `take_failed()` there returns it once, in the order groups failed, detached, and logs it through its app. The kills' own `on_complete` callbacks, queued on the host queue, run at `take_failed`; a teardown before it drops them, the kills having settled their calls. An exception a pump passes up instead of failing the group (an inline callback's on the attaching thread, or `pump` refusing a token a thread outside the pool holds) is rethrown from that thread's `pump_host` or `wait_for_work`, a worker's queued there |
| A native that loops inside one step | Bounded by its deadline guard (`max_step_time`, the pump's time budget). It holds one worker; other groups keep running, which is better than today. A fork-join join waits for it, bounded by the frame deadline plus that step |
| A worker blocked in an inline kernel or `call->wait` | Holds its group only; the long-step monitor counts the step and names its native (PL-9); no compensating worker (deferred, S2-Q11; 4.9) |
| A host-only native called in a worker-pumped group | Impossible by construction: not installed, so a NameError. A `host_proxied` body runs on the `pump_all`'s caller by construction (`run_on_host`), and an attached group's on its attaching thread (4.9) |
| A host that stops servicing its host queue (continuous mode) | A worker waiting on a waiting body of one of its groups waits until the host services; the pool counts each wait over 10 ms (`long_host_waits`), logs it once a group a minute while it waits, and leaves that worker out of `active_workers`; the other workers keep pumping other groups. A hold is handed only to a host waiting now, so a busy host freezes no group (4.4) |
| A `detach` or `with_group` that would wait for itself | Refused with `std::logic_error`: `detach` inside the group's own pump (an inline native or callback of a group its attaching thread pumps) or its own waiting body, `with_group` inside its own waiting body (4.9). `attach` of a group attached already, held by a `pump_all`, or whose scheduler has a notifier is refused the same way, as is a `pump_all` of an attached group (an assertion in debug builds) |
| An attaching thread that exits with groups attached | Not checked: nothing is kept per thread. `~exec_pool` asserts that nothing is attached; the host detaches, or destroys, what it attached first (4.12) |
| A host posts one compound value to two groups (invariant G broken) | A data race in a release build; TSan in CI. The host API documents a posted value as moved in (4.12). Stage 1 has no `CVC_EXEC_VERIFY` tagging, and `exec_group::execute(value_t)` copies the AST's lists and dicts itself |
| A subscriber assumed the main thread but its document was declared `any` | A data race in the host's code. Mitigated by the audit, the host's thread-affine declarations, `host_only` as the default, and the debug home-thread asserts of cvcGL's render-thread subscribers (4.8) |
| Cross-group ingress full (S2b) | The home refuses the `send` or host post past its cap: `msg-send` returns `{status: "error", path, reason: "ingress full"}`, `post_message` (the scheduler's or the pool's) returns false, and the home counts it (`ingress_refused`). Nothing the cap does not count is refused (4.6, "The cap") |
| A remote waiter vanishes with a delivery in flight (S2b) | The stale `deliver` goes back to the home as a `requeue` (`requeued` there), to the next waiter or the front of the FIFO; a copy of a message a local waiter took, or of a tracked broadcast already taken, is dropped instead (`stale_dropped`). A receiving group torn down refuses it at its closed handle: stale at once (4.6) |
| A drain throws on a router entry or message (S2b) | The throw rule (4.6): what it had not applied goes back, ahead of later posts; the entry that threw is counted (`throw_dropped`), a command refused (`control_refused`, `done(false)`), and a `deliver` that had not patched its frame sent back as a stale one, with a `subscribe` for its wait |
| A home torn down holding messages, waits or broadcasts (S2b) | Forwarded to the keys' new homes before its prefixes go, posters waiting (4.6, "Teardown and rehoming"); the messages of keys it did not home die with it, counted (`destroy_dropped`); its commands are refused (`control_refused`) |
| A group torn down while `pool.kill_owner` waits for it (S2b) | Its destructor refuses the command (`done(false)`), which ends the wait for that group; its own kills have killed the processes (KO-3) |
| `pool.kill_owner`'s owner gate never settles (S3b; S3-Q10) | A spawn entry or adopt of the owner queued at a target no thread drives, or a poster that entered the gate and never posted: once the in-flight count has not fallen for 10 s the call logs it through the app at level 1, with the count, reopens the gate and returns normally (4.5); what is still in flight may then make or adopt a process (`PoolKillOwnerGate.AnUndrivenTargetEndsTheWaitAtItsBound`). A call refused inside a target's pump never closes the gate (`PoolKillOwnerGate.ARefusedCallNeverClosesTheGate`) |
| `spawn-isolated` while its owner's spawn set closes or `pool.kill_owner` runs (S3b) | `RuntimeError` "spawn-isolated: the spawn set of '<owner>' is closed" (its teardown or `retire()` began; then the intrinsic no longer finds it and falls back once it is unregistered) or "... can't place a child: its owner is being torn down" (the gate closing); a target that refuses the post is skipped for the next group, and with none left "... has no group that took the child". No directory entry or posted entry is left behind. A spawn entry already posted when the set's groups go is refused by the group's teardown (`placed(pid, false)`, the gate left), so each spawn of a burst is either placed and later killed or refused (`Groups.SS01_ASetDestroyedDuringASpawnBurst`, `SpawnSet.APlaceRacingTheTeardownIsPlacedAndEndedOrRefused`) |
| A move refused (S3a) | The `move` control's `done(false)` when nothing moved (with pid -1, `done(true)` once any process did), and `moves_refused` counts each refused pid. A refusal by `can_move`, the target's check or the isolation walk leaves the process untouched; one after the process left the source's table (its owner's gate closed meanwhile, or the target refused the post) puts it back at its pid's place, the round-robin index left alone so the next pick is as it was, its account noted again and its tracking retracked into the source, with its stale remote wait, if it had one, ended and the directory never changed (4.15). With no memory for that insert, it ends in the source as an adopt killed out of a table does, "internal error" (never dropped) |
| A target that closes between the detach's two looks (S3a) | The detach reads the target through its handle before the walk, and posts through it after the process left the table. A target routed out, being destroyed or with its handle closed by then refuses the post with nothing run there: the process goes back to the source as above, `target_closed` (`MovesT.AMoveRacingTheTargetsTeardownLosesNothing`) |
| An adopt applied while its owner's gate is closing (S3a; S3-Q10) | Inserted, then killed there with "owner_reaped", its `on_end` called, never rebound; `on_adopt(pid, false)` and `adopt_killed`. It stays in the target's table, killed, until its reap, which erases its directory entry (it named the target since the post) |
| An adopt that throws (S3a) | Never dropped: in the target's table (its `rebind` threw), it is killed there with "internal error"; not yet in it (the insert threw), it is killed out of the table the same way, as the destructor kills one. `on_adopt(pid, false)`, `adopt_killed`, and the drain's exception goes on (the throw rule, 4.6), failing the group in a pool's pump as above. An adopt that a drain's throw left behind, with no memory to queue it again, is killed out of the table with "internal error" too |
| A target destroyed, or routed out, with an adopt queued (S3a) | Killed with "killed_by_user", as the target's own processes are: in `~async_scheduler`, after `~exec_group`'s kills, the host's shutdown and the lock home's reset, or at a drain after `leave_router`'s step 2d kept it for the destructor. Its tracking is retracked into the target's registry, whose deleter collects it; its lock mirror is cleared; its directory entry is erased; its `on_end` is called; `on_adopt(pid, false)` and `adopt_killed` (`Moves.AD03_ATargetDestroyedWithAnAdoptQueued`) |
| A spawn entry refused (S3a builds the entry; S3b posts it) | Its owner's gate closing ("owner_reaped"), its target destroyed or routed out ("killed_by_user"), no memory to queue it again ("internal error"), a child that can't be made (the poster's error: its script's `parse_error` when `parser.step_tokens` is 0, the default, refused with the parser's message, and the drain goes on, so the target group runs on, `MovesT.ABadSpawnEntryLeavesAPoolPumpedGroupRunning`), or no memory to make it (its message; the drain's exception then goes on, the throw rule, 4.6): its directory entry, which the poster wrote, is erased, its `on_end` is given a stand-in process ended `killed` with that reason, `placed(pid, false)`, `spawn_refused`. A spawn entry posted to a target that is not open is refused at the post: `post_process` returns false and the entry stays with its poster |
| A command for a process that moved (S3a) | Queued at the source before the post, it goes with the adopt, behind it, in order. Posted to the source after the post (with the directory's answer from before it), it finds the pid in the source's moved-to map and the posting thread posts it on to the target, holding no handle's lock (`forwarded`); a target whose handle has closed refuses it: `async_scheduler::post_control` calls its `done(false)` and returns false, `group_ref::post_control` returns false without calling it. Looked up after the move, it queues behind the adopt at the target. One poster's commands for one pid keep their order (4.15). A pid pushed out of the map by 4096 later moves is an unknown pid at the source, `done(false)` |
| A program's control of an owned process on its way into the caller's own group (S3a) | The directory names the caller's group while its table lacks the pid (an adopt or a spawn entry queued there): `control_as` queues the command behind the entry, `#t`, where it used to answer `#f` and leave the process running |
| A lock holder killed or failed, alone or with its group | Its locks are released when the kill is applied, before `release_if_idle`; an X holder whose section had started is marked abandoned for the next exclusive holder ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 5.6) |
| A lock waiter killed while its grant's wake is in flight | The grant is already a hold of the waiter in the lock manager, so the kill releases it and the next waiter is granted; the late wake is ignored. A waiter whose timeout fires after the grant takes the grant |
| A lock deadlock across groups | `DeadlockError` in the request that closes the cycle, when it blocks: the check runs under the lock manager's mutex over every group's holds and waiters, so it is exact |
| A group destroyed while pumping | Destruction takes the token, waiting for the pump; kernels in flight are waited for. Each teardown step catches and logs what it throws, so a kill or a lock release that throws (a Stage 0 follow-up) never terminates the process (4.2). Destroying a group inside a `pump_all` that holds it, or from a body or callback the pool runs, is a debug assertion; from inside its own pump (a native or inline callback of its own process) it aborts in every build. An attached group's teardown (S2a, S2-Q4) first leaves its pool: `detaching` set, its pump waited for while the host queue is serviced, the token, the lock port closed, then off the pool's queues with its notifier cleared, and only then the kills (4.4), so no worker or wake touches it after; destroyed inside its own `with_group`, host body or waiting body (`detail::host_held_here`) it aborts in every build too |
| A worker that fails to start | The pool runs with the workers that started, and notes each failure for its owner to log (`take_notes`; `app::exec_pool` logs them); the caller always pumps |
| Under `CVC_EXEC_FORCE_MOVE`, no worker reaches a call's groups before its deadline | The caller, which may not take a group it pumped last, waits for the workers no longer than the deadline, then skips those groups itself, and a worker that skips them tells it (4.4): the frame ends on time, and the skipped groups go first next frame |
| Teardown of an Ariadne Runtime (`~Runtime`; built in Stage 1b, S1.10, S1-Q8) | On the host thread, outside a pump: while a `pump_all` of the app's pool holds the document's group it is refused in every build, from any thread, printed and logged and then aborted before anything is touched (`refuse_if_held`, 4.12); a group-0 document's, or one whose group no pump holds, goes ahead. In this order, each step catching and logging what it throws: (1) the document's resources close (`doc_scope_.clear()`: a stream marks its descriptor closed and posts its last seq and "closed" to the scheduler it names); (2) on the scheduler its processes run on (its group's, else group 0's if it ever used it), `kill_owner` of the Runtime's owner tag, then a reap of every process the Runtime knows of, its actions' own processes included: the actions and the children they forked, the spawned children, the residents and the mount ticks (S1-Q8: a killed record left in group 0 was a leak whose context was already gone; HZ-8); (3) its frame registration, then its group, whose own teardown (4.2) kills, shuts its host down and reaps whatever is left, and then any group a move retired, each waiting for its kernels (a cancelled http request ends its transfer within about a second, 4.9). The group goes first of the Runtime's members, before the channel policy and the document scope its processes' contexts point at. Why this order: an open stream holds the group's scheduler and posts to it, from its producer thread too, so the streams close while the group lives; a started net call holds the group's host's finisher, and the host's shutdown, after the kills, cancels it before the scheduler goes (4.9). A resident a reload or a mount reconcile stops is killed and reaped then (`stop_resident`), so nothing of the Runtime's owner is left in group 0 (`AriadneHazards.AResidentAReloadStopsIsReaped`). With action groups (S3d, 4.12) each is refused as the document's group is, one `pool.kill_owner` of the owner precedes (2), (2) runs on each action group's scheduler too, and in (3) the action groups go before the document's group (`AriadneIsolatedDocs.PA02_TeardownWithActionGroups`). With a spawn set (S3b, 4.12) its groups are refused the same way, the one `pool.kill_owner` precedes (2) too, and the set is destroyed right after it, before (2): closed, its placements waited for, unregistered, its groups destroyed, each killing and reaping its children (`SpawnContext.IS10_TeardownWithChildrenInFourSpawnGroups`, `AriadneIsolatedDocs.S3bA_TeardownWithChildrenInTheSpawnGroups`) |
| A document moved (its placement changed) while its programs run | Its processes are killed and reaped where they ran, a `run_program` caller whose program had not ended is told "did not complete: the document moved to another group", its residents start again in the new place, the streams it owns are re-pointed there (closed if that fails), and the old group is retired: unpumped at once, destroyed at a later `drain_begin` once its kernels have ended, so the move does not wait for them (4.12) |
| Teardown of the app | The groups' owners destroy them first (an attached group's teardown detaches it); the pool owns none, and `~app` asserts in debug builds that none is left. Then `~app` destroys the pool, whose workers stop after their current pumps, before the app's async host shuts down and its kernel pools, which ran the groups' kernels, close (`background_cpu` with the background pool, its queued tasks destroyed unrun). Group 0's scheduler closes its handle first (S2b), then drops what is still posted to it, counted, and refuses its commands; the router and directory go after it, with group 0's state |

**The ingress counters** (built in S2b; S2-Q10, S2-Q17; `async_scheduler::ingress_counters()`, any
thread, since the scheduler was made). Each is counted by the group where it happens:
- `ingress_refused`: capped entries (a `send` that is not uncapped, a host `post_message`) refused
  at the cap, at the home.
- `requeued`: messages a requeue gave back to this home: a stale copy's `requeue` applied, a tracked
  broadcast applied once when every copy came back stale, and a `deliver` this home posted that a
  closed receiver refused.
- `stale_dropped`: stale copies dropped because a waiter already had the message: at a receiver, a
  `deliver` sent with `requeue_if_stale` false; at a home, a tracked broadcast's stale copy once
  another was taken, and a copy a closed receiver refused when a local waiter took the message.
- `pending_dropped`: messages a full pending FIFO dropped (`max_pending_messages`), for a local
  `msg-send`, a host post and a routed `send` alike; requeued and uncapped messages go past the cap.
- `control_refused`: commands refused: never applied (the destructor's), or one that threw before
  its call returned.
- `throw_dropped`: entries and settled calls a drain's throw left unapplied, not put back (the
  throw rule), and those left when putting back failed for want of memory.
- `destroy_dropped`: messages and router entries no home took: the destructor's plain messages, a
  teardown's messages of keys it did not home, and a forward, bounce or stale copy whose key had no
  home left (group 0 closed, as the app goes).
- `priority_refused` (S2c, appended last): `set_priority_as` commands the target's check refused
  (no caller, a pid not in its table or finished, or the change the check refuses: S2-Q8, silent),
  and one settled false for a pid whose family moved away (Stage M's forwarder does not take the
  kind). A `set_priority_as` refused before its check (by the destructor, a drain's throw, or a
  failed requeue or forward) counts in `control_refused`, as any command does.

A posted process (S3a, 4.15) is in none of these counts: each one ends in `move_counters()`, as
`spawned`, `spawn_refused`, `adopted` or `adopt_killed`. A command the moved-to map sends on
counts in `forwarded`, refused or not; one a drain forwards (`apply_control`'s safety net) and a
closed target refuses counts in `control_refused` too.

The bench's `mt.cross_group_msg` records the groups' sums (`docs/STATE_EXEC_BENCH.md`).

### 4.18 Every blocker, resolved

| ID | Resolution | Section, stage |
|---|---|---|
| B1 | A group is stepped by one thread at a time; Stage 4: thread-local step context | 4.1; 4.16 |
| B2 | Owned by the pumping thread; hosts touch them between pumps or under the token; cross-thread input only through posts | 4.1, 4.5; Stage 1-2 |
| B3 | Same; across groups, `post_control` applied between the target's steps; Stage 4: requests and owner-only release | 4.5; 4.16 |
| B4 | Same group: one thread. Across groups: subscription at the home with seq and re-send; Stage 4: atomic pop-or-register | 4.6; 4.16 |
| B5 | Registry per group, bound by its scheduler on every entry; collected and freed with its owner; threads opt in to a collection at exit; re-tracked on a move | 4.7; Stage 1a |
| B6 | Unchanged: under invariant G the walk reaches only owned and frozen nodes | 4.7 |
| B7 | The built-in class dicts refuse mutation (`TypeError`) | 4.3, 5; Stage 0 |
| B8 | Fork families stay in one group; `(fork)` fixed (B28); Stage 4: one domain | 4.15; 4.16 |
| B9 | Inside a group, unchanged; across groups a fresh envelope per receiving group; Stage 4: per receiver | 4.6; 4.16 |
| B10 | `state-data-set` stores an isolating copy; closures, natives, generators, futures, lock forms, lock waits and user-class instances refused at any depth | 4.3; Stage 0 |
| B11 | Processes sharing an env or context stay in one group; a move requires the isolation walk | 4.3, 4.15 |
| B12 | `exec_group::execute(value_t)` copies the AST's lists and dicts; generators cannot cross (isolating copy) | 4.3, 4.12; Stage 1a |
| B13 | Per-watch root | 4.8; Stage 0 |
| B14 | Pinned lookups and a pinned chroot; `state-delete` erases one node | 4.8; Stage 0 |
| B15 | `affinity::host` when the host declared a thread-affine prefix at, above or under the document (`AriRuntime` declares its scene), or its env holds a `host_only` native; the audit, with debug home-thread asserts in cvcGL's render-thread subscribers | 4.8; Stage 1b |
| B16 | One frozen builtins scope (`frozen_builtins()`), extended per group | 4.2; Stage 1a |
| B17 | Atomic stop flags; `post_control` on both schedulers; `exec_coordinator` uses it | 4.5, 4.12; Stage 0 |
| B18 | Futures cannot leave their group (isolating copy, messages are strings); `finish_async_call` idempotent, every waiter woken; the foreign-future check raises on another scheduler's threaded future | 4.9; Stage 0 (the check: Stage 1a) |
| B19 | `perf/sched`'s `wait_for_work`; Stage 2's group state word and pool eventcount | 4.4; Stage 2 |
| B20 | Only the reactive lane arms it, on the host thread; Stage 4: in the step context | 4.12; 4.16 |
| B21 | Blocks one worker only; long-step monitor; optional compensating worker | 4.9; Stage 2 |
| B22 | Provider kinds `any`, `host_proxied`, `host_only` (`exec_group::install`); host-call queue; `affinity::host` groups; Ariadne's providers registered by kind and installed by it (`register_action_intrinsics(app, provider, affinity)`) | 4.9; Stage 1a (Ariadne's providers: Stage 1b) |
| B23 | `perf/async` | 2.4 |
| B24 | `perf/async` | 2.4 |
| B25 | Per-process parsing; a shared AST copied at submit; class dicts frozen and measured (`mt.groups` raise/catch); per-group copies if contention shows (Q2) | 4.3, 6; Stage 1 |
| B26 | Random stream per group, bound by its scheduler; line-atomic `print` | 4.10, 4.11; Stage 1a (`print`: Stage 0) |
| B27 | Spawn context with a default; Ariadne's and pycvc's callbacks; Ariadne's builds the child from its parent's context | 4.15; Stage 1 (Ariadne's in groups: Stage 1b; its single-scheduler part landed with the locks track's L1b, which passes IS-1 and IS-2 on one scheduler; Stage 1 re-runs them in groups) |
| B28 | `(fork)` forks `current_pid()`; the child keeps `owner` | 4.15; landed with the locks track's L1 |
| B29 | `drain_begin` / `exec_pump_frame` / `drain_end` | 4.12; Stage 1b |
| B30 | `ictx.host` and `ictx.sched` in every Ariadne context and at every posting and async-function site; posts to `ictx.host->parking_scheduler()`, else group 0 | 4.9; Stage 1a (the field), Stage 1b (Ariadne) |
| B31 | A movable process's context holds a `group_scheduler_ref`, which forwards every scheduler call to the group holding the process; `rebind` repoints it, the context's `host` and its `tracker` at the adopting group; async functions read the context's host per call, `host_proxied` wrappers find their group per call, and the foreign-future check reads `resolved()`. No thread-local (`exec_group::current(ctx)` reads the evaluation context, which scheduler calls do not carry) | 4.15; Stage 3 (built in S3b) |
| B32 | One pid source per app, for group 0 and every group; `adopt` keeps the pid | 4.5, 4.15; Stage 1a, 3 |

### 4.19 Locks and process priority across groups

[`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) designs DSL locks and priority changes. This
section says how they meet the groups.

- **One manager.** Every group's scheduler is a *lock home* (key cache, the mirrors of its
  processes' holds, a port) over the one `app::lock_manager()` (in shared mode when several threads
  use it; `single` at 0 threads without pycvc, 4.14). All lock state is under the manager's one
  mutex: holds on absolute tree paths, each owned by (home, pid), the waiting requests in arrival
  order, and a record per process. A request is granted all at once or waits holding nothing new.
- **No domains.** Groups on disjoint prefixes share the mutex but no hold; a lock on a common
  ancestor (an unchrooted `docs`) excludes every document below it. If the mutex contends at high
  thread counts, the locks design's fallback is sharding the manager by subtree (its 3.3), measured
  by `lock.cross_thread` and `mt.groups.locks`.
- **Stage 1 (fork-join).** Uncontended locks are immediate from any group. A grant to a waiter in
  another group is decided in the manager and announced by a wake post, applied at that group's
  next pump: the next frame for Ariadne. The spawn context gives children the lock intrinsics, as
  it already does on one scheduler from the locks track's L1b. At 0 threads the groups share a
  `single`-mode manager on one thread and still exchange wakes by post. As built in Stage 1a
  (S1-Q1): each group's scheduler attaches to the app's manager in the manager's own mode, and
  workers pump only when that manager is shared (4.13); a group's teardown closes its lock port
  before its kills (4.2). GL-1 and GL-2 test both; the LG cases stay the locks track's L4.
- **Stage 2 (continuous).** Lock posts are followed by `wake(g)`, so a cross-group grant costs a
  post plus a wake when the group is parked (5-20 us). A post calls `wake(g)` inside its port's
  mutex while the port is open, and a group's teardown closes its lock port right after it takes the
  group's token, before it kills its processes (4.2), so no post reaches a dying group (4.6).
  `pool.kill_owner`'s acknowledgement covers locks. Built in S2c: a program's `set-priority` of a
  pid in another group is checked against its published row and posted as `set_priority_as`
  through the router, the target checking it again (4.5, LG-4); with `priority_weights` on, the
  ready queue weights groups by each pump's `best_runnable`, lock boosts included (4.4, LG-5).
- **Stage 3 (moves; built in S3c, S3c.2 and S3c.3; S3-Q8).** Holders move across groups; waiters
  never do (`check_locks` refuses a waiter, a ticket or a lock expiry pending, `lock_wait`; 4.15).
  The lock manager's `move` (protocol 4.16, `lock_table::move`), which rekeys a holder's record
  and every hold of it from `(H1, pid)` to `(H2, pid)`, was specified and model-checked first
  (protocol 7 and 9: the `moves`, `moves3` and `moves_mut` configurations).
  - **The rekey is in the post,** not the adopt (protocol 9.6). Inside `post_adopt`, holding the
    source's and the target's ingress mutexes, the source's home calls `move` under the manager's
    mutex (`lock_home::rekey_for_move`, on the source's thread; it reads the target home's id and
    runs none of its actions). The target is open then, neither routed out nor destroying, and a
    group leaves the router before its scheduler resets its home, so a rekeyed record is ended
    once, by the target: adopted and ended there, or ended by the target's `detach_home` when the
    adopt is refused. The source's teardown never sees it (protocol 9.3). `move` refuses a target
    whose home is no longer attached, and the post is then refused; in that order the open test
    refuses first, so the manager's refusal is defensive while every target is a spawn group.
  - **The lock order's new edge:** an ingress mutex, then the manager's mutex. Nothing takes them
    the other way: no manager operation takes another lock, and notes are delivered outside the
    manager's mutex (protocol 9.4).
  - **The priority hint.** `move` recomputes inheritance (only the moved record's own value, which
    it keeps), and when the target applies priorities it returns one `relevel` note to the target,
    coalesced on the record's flag, which travels with the record. The source delivers it to the
    target's port. It is a hint: applied before the adopt it finds no process, after it it reads
    the current value. A boost is never carried: `adopt` resets the arriving process's
    `inherited_priority` and, in a priority home, re-reads it from the manager at once (protocol
    9.2), so a holder moved to a round-robin home shows no stale boost.
- **Deterministic mode.** Conflicting requests are granted in arrival order; cross-group wakes are
  posts applied in post order; the deadlock victim is the requester that closes the cycle, found
  when it blocks.
- **Slices** (Stage S, 4.4). A contended acquire parks, which ends the run; an uncontended one does
  not, so a holder may run a whole run. A lock post ends the run, as any post does, and so does a
  release that readies a waiter at a better level than the runner's, or that drops the runner's
  inherited boost, so the best level is run within one step.
- **Priority.** Strict priority holds inside a group. A lock holder in a group under a priority
  policy inherits the best base priority of the processes it blocks, directly or through up to 8
  edges (a round-robin waiter lends nothing but passes on what it inherits), computed in the manager
  over paths, not from the direct waiters' effective priorities; across groups a `relevel` post
  makes the holder's group re-read it, so a late post changes nothing. Inheritance is not user
  control; this design reads Q5 as not gating it (9.2).
- **OS priority.** Workers take `worker_class` once, as they start (S2c; 4.1); a group's
  `thread_class` is not applied yet (S2-Q13). It is host-only.
- **Tests:** LG-1 to LG-7 (8.11).

### 4.20 Moving programs between hosts (Stage M)

A DSL program can run on a server or a client, and may move between them. This is scheduled last,
after the single-machine work. It needs only Stage 0 (`post_control`) and the locks track's L1-L3,
hardened: nothing here uses groups, and a cross-host restore is not an in-process move.

- **The move.** `exec_coordinator::migrate` pauses the process through `post_control` (under its
  group's token once Stage 2 runs the coordinator's jobs in groups; a pool-attached coordinator
  refuses `migrate` until PR E, 4.12), ships `encode_process`, and the target restores it. Today
  it ships metadata and the target starts `nil` (4.12).
- **What the codec keeps today.** `encode_process` (the comment on it in `state_value_codec.h`
  has the full list) keeps the evaluator state, the name, identity, chroot, owner, priority,
  limits, signal handlers, exit values and what the process has used. Since MC.3-MC.5 it also
  keeps:
  - the park (`recv_path`, `recv_seq`, the time left of `recv_deadline` and `wake_time`,
    `awaiting_frame`). `restore` parks the process again in both schedulers, so a parked
    `msg-recv` gets the message sent after the restore (or one already waiting on its key), a
    sleep keeps its time left, and an `(await v)` waits for the restoring scheduler's next frame.
    The channel is the key the process's own context resolved, whichever context restores it. An
    await on an async call is not parked again: its call can't resume, and the await raises. Nor is
    a process parked inside a call that runs as deep-data work (a method `send` calls, `apply`,
    `map`): its stack is written cut back to that call, which runs again and parks again;
  - a running signal or watch handler's interrupted program (`saved_stack`, `saved_result`), so
    the restored process finishes the handler and goes on with it;
  - watches (handler, path, last value seen), `next_watch_id`, pending watch events and pending
    signals. The restoring scheduler pins each watch at the process's root: a chrooted one's node
    at its `root_path`, under the restore context's root (MC.7) or else the watch root (with
    neither, the restore is refused); an unchrooted one at the context's root or the watch root. A
    change made since the snapshot is delivered. With a restore context (MC.7), its
    `state-unwatch` knows a restored watch;
  - user classes: methods are closures already; the constructor and an inherited `init` or
    `finalize` hold only class dicts, and are written as those dicts and made again;
  - a `range` generator (where it is, where it ends; held twice, still one). Any other generator
    refuses the snapshot, naming where it is.

  It leaves out:
  - `on_complete`;
  - the inbox: `process::inbox` is unused, and the messages waiting for the process are the
    scheduler's `pending_messages_`, keyed by channel (MC.6 carries a family's).

  A snapshot is one walk (MC.2): the frames, the global scope, the macros, the signal handlers,
  a handler's interrupted frames, the watches and the exit values share one `__envs__` and one
  `__spill__` table, so a scope, list or dict they share decodes as one object. A snapshot
  written before that, with a walk per part, still decodes, with what its parts shared as copies;
  one written before MC.3 restores ready, with no watches.
- **Freezing (MC.3a).** `async_scheduler::freeze(pid)` keeps a ready, paused or parked process
  out of the run queue until `thaw(pid)`. A parked one stays parked, and a wake that falls due
  meanwhile (a delivery, its timer or timeout, a frame boundary) is applied as it comes, so the
  first one wins, in order; the process runs only once thawed. `pause` and `resume` keep their
  meaning, a move refuses a frozen process, and the codec writes it as its status says.
- **Families (MC.6-MC.8; SH17 4.14).** SH17f moves a running application, a family of processes
  that share scopes and values, to a process of its own.
  - **`async_scheduler::snapshot_family(pids, node, opts)`**
    - It writes the members as one walk (`encode_family`, one `__envs__`/`__spill__` table), with
      the messages waiting on the family's keys (`opts.key_roots`) and the members' pids.
    - `can_snapshot` checks first. It composes Stage 3's single checks: unknown, being stepped,
      deep-data work, an async call in flight, a lock wait or hold.
    - Then the isolation walk runs in `reach` mode (S3-Q2), with the scheduler's other processes
      as outsiders, the messages on the family's keys as the members' own, and the rest as
      outsiders' values.
    - A refusal names the member, and for a shared object its path and the outsider's pid. A call
      made mid-step is refused (`current`). A value the codec refuses (a closure generator) comes
      back as `unwritable`, not a throw. The node must be empty (`std::invalid_argument`).
    - Frozen, paused and parked members, fork families, watches and handlers are members, not
      refusals.
  - **`restore_family(node, env_for, pids)`**
    - It restores the family frozen. The family's waiting messages are queued again before the
      members, so a restored receiver takes the first.
    - `family_pids::keep` keeps each pid. It is refused, with nothing restored, if a process here
      or in the app has one, and the pid source then draws past them.
    - `family_pids::remap` draws new pids and returns the map. Parent links inside the family
      follow and one outside it becomes -1, but pids inside values are not rewritten.
    - Afterwards the source's `take_pending_messages(key_roots, check.carried)` drops what the
      snapshot carried and returns what was sent since, for the host to forward. The host holds or
      forwards sends under the family's keys from the snapshot until it switches their route, and
      nothing else takes from those keys meanwhile (the count is from the front).
  - **`env_for` (MC.7)**
    - It builds the environment of each context group (members that shared a keep_alive, a fork
      family, or a global scope): `restore_env{env, keep_alive, context}`, called once per group.
      A fork child is told from a spawned one by the program it shares with its parent, so a
      spawned child gets its own environment.
    - `rebind_natives` binds each member's natives in its own global scope, and reconnects every
      scope chain the walk made, a closure held in a value included. A scope several members'
      natives reach gets only the names all of them bind.
    - With a context, a restored watch pins at the context's root and is recorded in its registry,
      so `state-unwatch` finds it.
    - `restore_with(node, env_for)` does the same for one process.
  - **Moved-away pids (MC.8).** Once the host killed its copies, `async_scheduler::moved_away(pids,
    place, pid_map)` makes each old pid's directory entry say "moved to <place>, pid <n>".
    - Only the scheduler's own entries are written. The entry outlives the copy's reap, until
      `exec_directory::forget_moved_away` or `forget_moved_away_to(place)`.
    - `exec_router::moved_away(pid)` gives `{place, pid}`.
    - A `kill`, `pause` or `resume` from the same owner, and a posted kill, pause, resume, signal
      or set_priority, go to the forwarder
      the host sets (`exec_router::set_moved_away_forwarder`). It answers `#t` ("requested"), or
      `#f` with none set (Joe, 2026-12-04, SM.md Q2).
- **The codec gaps close here.** Its watches, pending signals and park state travel with it
  (MC.3-MC.5, above), and so do the messages waiting on its channels (a family's in MC.6, a
  migrated process's in MC.9).
- **Eligibility:** ready, no async call in flight, no fork family (a subset of Stage 3's rules:
  watches travel, and a codec copy needs no isolation walk). A lock waiter is never moved, since
  `pause` fails on a waiting process.
- **Pids are not portable across hosts.** The target assigns a new pid. The source answers control
  messages for the old pid with "moved to <node>, pid <new>" until it forgets the process.
- **Never on two hosts.** The source kills its copy only after the target acknowledges the restore;
  until then the target keeps the process paused. A failure in between leaves exactly one copy (the
  source's, resumed) and is reported.
- **Locks** follow [`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) section 10 (its phase L7, built
  with this stage). Until now `migrate` killed the source, which released its locks like any kill.
  From here a holder is refused unless the caller asks to release its locks; the refusal is checked
  inside the paused control entry, on the pumping thread. The release is applied by the same entry,
  marks the locks abandoned, and marks the source process `locks_lost`: if a failure resumes the
  source, `LockError` ("lost") is raised into it before its next step, so it never continues its
  section without the lock. Cross-host locks are leases with fencing tokens, renewed in the
  coordinator heartbeat and rebound to the new host and pid before the process resumes.
- **Priority.** Base priority and floor travel; boosts never do. The target applies its own floor.
- **Deterministic mode** is per host. A move is applied at a step boundary on both sides.
- **Tests:** MG-1 to MG-6 (8.12).

## 5. Semantics changes and compatibility

Each item says when it applies. "Always" items land whether or not a host enables threads.

1. **Always (Stage 0, built): built-in exception classes are read-only.**
   - All 19 built-in class dicts: the 13 this design started from, the locks track's
     `LockError`, `DeadlockError` and `PermissionError`, `AssertionError`, and the wasm guests'
     `WasmError` and `RecursionError`. Each is one per OS
     process, shared by every environment (`exceptions.cpp`, `classes()`).
   - `set-attr` and `del-attr` on one raise `TypeError` "set-attr: built-in class is read-only:
     ValueError" ("del-attr: ..." likewise), and the C++ `set_field` raises `TypeError` "built-in
     class is read-only: ValueError". That covers `Exception.__cls_dict__` and the others, a
     caught exception's `__class__` and its `__super__` when built in, and a class's `init` called
     on the class dict itself. A shape test (2-3 entries, `__name__` first) keeps the lookup off
     the hot paths (`builtin_class.h`).
   - User classes, including ones derived from the built-ins, are unaffected: each has its own
     dict.
   - `(raise ValueError.__cls_dict__)` is still the `TypeError` "raise: expected an exception, got
     dict": `raise` refuses a non-exception before anything annotates it. The evaluators'
     `annotate` (and `async_call::outcome()`) leave a built-in class dict as it is for another
     case: a native function that throws a `dsl_exception` holding one, which is then raised
     unchanged rather than turned into the read-only `TypeError`.
   - Before, one program could redefine `init` for every program in the OS process.
2. **Always (Stage 0, built): `state-data-set` stores an isolating copy** (4.3).
   - A list changed after it was stored no longer changes what `state-data-get` returns.
   - Nil, booleans, numbers, strings and symbols are stored as they are, and `bytes` as raw
     octets; everything else is copied (`data_object`s included, so the internal ones are
     refused). An ordinary `data_object` is shared, but for a volume or a mesh (4.3).
   - Refused at any depth, with `runtime_error` (the DSL's `RuntimeError`) "state-data-set: cannot
     store a `kind`" ("an" before a vowel), plus " (nested in a list)" or " (nested in a dict)":
     a closure, native function, generator, future, lock form or lock wait. Before, only a
     top-level callable was refused. A refused value leaves the node as it was.
   - An object instance, an instance of a user class, was refused too (S0-Q4: its methods hold
     the writer's live environment). Since the data-channel roadmap item (DI-1..DI-7) it is
     stored as its fields and its class's chain of names, and `state-data-get` rebuilds it with
     the reader's class of that name, or gives a plain dict (4.3). An instance is known by its
     shape: a dict whose first key is `__class__`, holding a dict whose first key is `__name__`
     and which is not a built-in class. Any other dict is data, `__class__` key or not; plain
     data of exactly an instance's shape (`(json-parse "{\"__class__\": {\"__name__\":
     \"P\"}}")`) is stored as an instance of `P`.
   - A built-in exception's instance is copied, its class dict shared (item 1), so an exception
     read back with `state-data-get` can be stored again. So can one restored from a snapshot and
     one that passed through Python (a Python function's return value, alone or in a list, and
     `pycvc.make_exception`'s, by class name or class dict): the codec and pycvc's converter
     relink a copy of exactly a built-in class's shape to the class itself, by one rule
     (`builtin_class_of_copy`, `exceptions.h`).
     `state-data-get`'s share-mode copy, and the copies of async arguments, share the built-in
     class dicts too: a read-back exception's `__class__` is the shared read-only class, so
     `set-attr` on it raises `TypeError` (it changed a private copy before), and the copy costs
     fewer data nodes.
   - A built-in exception that holds an instance (one whose `cause`, set automatically, is a
     user-class exception) was refused too ("state-data-set: cannot store an object instance
     (nested in a dict)"); it is stored now, its cause by its class's names (DI-7).
   - The copy is deep-data work charged to the writer: `data_nodes` grows by one per element, with
     a deadline check per element. With `data.step_nodes` 0 (the bare schedulers' default) it adds
     no step. On the hosts (`data.step_nodes` 1024: the app's scheduler, pycvc's `Exec`, Ariadne)
     the first slice runs in the call's step within what the step has left, and the rest takes
     about one data step per 1024 nodes visited, a container's end counting as one: none for a
     small value, but a deeply nested one (600 nested one-element lists) can take one. With
     `data.step_nodes` above 0, freeing the node's previous value goes through the release backlog
     and is charged to the writer too; a bare scheduler frees it unmetered.
3. **Always (Stage 0, built): `state-delete` deletes only its node** (4.8). It no longer sweeps
   every other expired node under the context's root as a side effect: an expired node stays until
   a sweep. It unlinks the node from its parent (`childChanged` once, `expiring` never), and an
   empty path does nothing. pycvc's `state_remove` does the same: before Stage 0 any
   `state_remove`, and `state_remove(app, "")`, swept the whole tree's expired nodes.
   `state-set-tree` removes its stale children the same way, and charges a unit for each, not
   what a sweep removed.
4. **Always (Stage 0, built): `state-watch` from a chrooted process no longer moves the
   scheduler's watch root** (B13, 4.8). It did more than change where the scheduler reads its
   settings: `set_watch_root(ctx->root)` from a step moved the shared scheduler's whole watch root
   to the chroot, so the submit limits, the async charge rate (where a 0 removed the
   per-millisecond step charge) and the published settings (`effective.async_steps_per_cpu_ms`,
   and `load_settings`'s values) all moved into the document, and every other process's watches
   resolved under the new root. Now each watch resolves under its own context's root, gated per
   root, and the scheduler's root stays the host's. Kept: an unchrooted context on a scheduler
   with no watch root still sets it (`ProducerConsumerTest` relies on it), and the scheduler
   holds that root while it is its watch root (`set_watch_root(root, pin)`). A host's own
   `scheduler_base` subclass must override the 5-argument `register_watch_handler` (or a
   chrooted watch resolves under its watch root), `watch_root()` (or every unchrooted
   `state-watch` sets its root again) and the 2-argument `set_watch_root` (or a root a step gave
   it is not kept alive).
5. **Always (landed with the locks track's L1, #862): `(fork)` forks the running process.** Under
   Ariadne and pycvc it used to fork pid -1 or 0, which fails. The child keeps `owner`, so
   `kill_owner` reaps it. Stage 0 added HZ-8's host tests (8.1).
6. **Always (the locks track's L1b, or Stage 1 if it lands first): spawned children get an
   intrinsics context** and the parent's chroot, owner and channel policy, where the host
   installed a spawn context: Ariadne, pycvc, and hosts that use `make_spawn_context`. Today they
   get the bare builtins. IS-1 and IS-2 (8.5) verify it in whichever of the two merges first, on
   one scheduler; Stage 1 re-runs them in groups.
7. **Always (Stage 1a, built): `math.random` draws from a stream per scheduler** where the
   scheduler has one: each `exec_group`, the app scheduler and each pycvc `Exec` (4.10). Bare
   schedulers and evaluators still draw from the thread's engine. This is visible only to programs
   in several such schedulers on one thread, whose sequences no longer interleave.
8. **Always (Stage 1a, built): cycle-collector statistics** (`tracked_objects()`, `cycle_stats`)
   and collections are per scheduler, not per thread, for the schedulers with a registry: each
   `exec_group`, the app scheduler and each pycvc `Exec` (4.7); since the thread markers went,
   every bare scheduler and evaluator has a registry of its own too, and no thread does.
   `tracked_objects(*sched.registry())`, `Exec.tracked_objects()` and `Exec.collect_cycles()` read
   them. An idle group keeps its garbage longer than a thread did, until its own run collects it
   (4.7). This is visible only to tests and diagnostics.
9. **Always (Stage 1a, built): `on_complete` callbacks** given through `exec_group::execute` run
   on the `pump_all`'s caller after the join in a threaded `pump_all`, whichever thread pumped
   their group, and a throw among them is rethrown once all have run (4.9). At threads 0 and in
   deterministic mode they run inline, as today; so do the app scheduler's and pycvc's `Exec`'s.
10. **Opt-in (several Runtimes and `exec_pump_frame`; built in Stage 1b): the shared scheduler is
    pumped once per frame.** Its `wake_awaiting` half was already true before Stage 1: with
    plain `drain()`, `starts_frame()` and the app's pump clock wake the awaiting processes once per
    app frame however many Runtimes drain, so an `await` already crossed exactly one frame
    (`SeveralRuntimesResumeAnAwaitOncePerFrame`), and that path is unchanged. What
    `drain_begin` / `exec_pump_frame` / `drain_end` changes is the step budget: group 0 gets one
    `sync_run` a frame, 200000 steps, instead of one per Runtime, N x 200000 (AR-2).
11. **Opt-in (`isolate_documents`; built in Stage 1b): an isolated document runs in its own
    scheduler** (4.12).
    - Its pump budget is 200000 steps and 0.1 s per frame, of its own.
    - Its `ps`, `kill` and `inspect` see only its own group's processes, not other documents'
      (AR-3).
    - Since S2b (S2-Q16) a document with no `channels:` block, a `global: true` channel or a
      static `/` reference is isolated too: its channels outside its prefix are homed at group 0
      or another document's group and routed (item 12), a frame per group a message passes.
    - Its natives and subscribers may run on a worker thread, if its group is `any`.
    - In an `any` group a worker pumps, an action that calls a `host_proxied` verb completes a
      frame later (4.11 item 7), and `has?` answers from the frame's snapshot (4.9).
    - A change of its placement (a reload that makes it eligible or not, a program, the channel
      policy, the key bindings or a declaration) kills and reaps what it runs, tells a
      `run_program` caller, and restarts its residents in the new place; in group 0 an action
      survives a reload.
    - A host verb, function or provider registered once its programs run moves it only when
      nothing of it runs, so the move kills nothing. Until then, at the latest until its next
      load, a `host_only` one is a NameError in its `any` group (logged once), where in group 0 it
      binds at once.
    - Pids stay unique app-wide.
12. **Opt-in (Stage 2's S2b router; built in S2b): cross-group messages,** once a group other
    than group 0 registers a prefix (an isolated Ariadne document, a pycvc `ExecPool`, a host's
    `channel_prefixes`; 4.6).
    - A message to a channel homed in another group arrives at that group's next drain; a
      receive of one parks and subscribes there.
    - FIFO holds per sender group and channel, with no order across groups.
    - A message bounced by a vanished waiter may be reordered (handed out after later ones).
    - A full ingress makes `msg-send` return `{status: "error", path, reason: "ingress full"}`.
    - `msg-pending` on a key homed in another group gives the count the home last published
      (S2c, MS-11): at most one run loop of the home stale, 0 once that home is closed.
    - A group with no prefix keeps the keys no prefix covers, as before, unless it is made not an
      island (Stage 3, 4.6); two such groups exchange messages only on keys a group with a prefix
      homes.
13. **Opt-in (Stage 2's S2b and S2c): cross-group control.** Built in S2b: `kill`, `pause` and
    `resume` on a process of the caller's (non-empty) owner in another group return `#t`,
    "requested", and land at its next drain; any other pid in another group gives `#f`. Built in
    S2c (4.5): `set-priority` and `get-priority` of a live process of the caller's owner and uid
    in another group (no descent across groups); `set-priority` returns `#t`, "requested", once
    its check of the published row passes, a raise past the floors is PermissionError there, and
    the target checks again, silently; `get-priority` gives the row as of its group's last
    publish. An owned caller's `ps` lists its own group's rows, then the owner's rows from other
    groups in pid order, and `inspect` of such a pid gives its row with `elapsed_time` and
    `memory`: published rows, as of their group's last publish. `send-signal` is dropped: no
    intrinsic.
14. **Opt-in (Stage 3, built in S3b): `spawn-isolated`.** With a spawn set for the caller's owner
    (a host's opt-in: `ariadne.exec.spawn_groups`, `ExecPool(spawn_groups=)`, a C++ host's
    `spawn_set`), the child runs in one of the set's groups, on another thread when the pool has
    workers, with a copy of its arguments and a fresh env. It cannot share values with its parent,
    only messages and the tree, and its keys reach the parent only through a home both reach
    (4.15). Its frame account is its own, so a mount's budget does not cover it. Without a set the
    child runs in the caller's scheduler with the same results and step counts (SI-1), and the
    first such spawn of each scheduler is logged.
15. **Opt-in (Stage 3, built in S3d): `parallel_actions`.** An isolated `any` document's fire-once
    actions from one frame may run at the same time, in its action groups (4.12), so their state
    writes within a frame are in no fixed order. With the setting at 0, the default, nothing
    changes. Built with it and always on (S3-Q11): a sandboxed program's `kill`, `pause` and
    `resume` give `#f` for a pid its own scheduler does not have, where item 13's rule posted one of
    its owner's to the group holding it, and a sandboxed principal's `spawn-isolated` raises
    `PermissionError`.
16. **Opt-in (Stage S, `slice_steps > 1`; built in `perf/threaded-ss`): runs** (4.4).
    - Processes in one scheduler take turns in runs of up to `slice_steps` steps, so the
      interleaving changes. Each process's step count does not.
    - Watch events coalesce over a run. Watches are polled once per pick, so a watched node changed
      several times in one run gives one event, with its value at the next poll, and a change
      undone within the run gives none.
    - Per-kind step time (`evaluation_stats::step_time`) is apportioned: a run's seconds are split
      over eval, read and data by its steps of each kind.
    - `max_time` is checked there too, and CPU time is charged at the run's end, so it overshoots by
      up to 16 steps. The per-step CPU cap (`max_time / 32`) applies to the run's total, so one
      long native step among cheap ones is charged in full where at slice 1 its charge is capped:
      a run can end a process for time that a pick of one step would not.
    - A process with an async call of its own in flight is charged for it at the 1 ms charge beat
      (and its timeout), not at every step, so its `max_steps` and `max_time` can overshoot by up
      to a run while the call runs.
    - A sleeper at a better level waits up to 16 steps: due timers are checked at those readings. A
      process made ready at a better level by a step or a post, or the runner's own level getting
      worse, ends the run within one step, so the best level is run within one step. The
      `priority` policy's lowest-pid tie-break within a level is not kept: a runner goes on while
      a lower pid at its own level becomes ready.
    - Kept: `max_steps` and the message limits (`max_messages`, `max_message_bytes`) are exact,
      checked before every step of a run (but for a process's own call in flight, above), a posted
      kill lands within one step, and a process with `max_step_time` or `max_memory` keeps one step
      a pick.
    - `slice_steps = 1`, the default, is today's loop exactly.
17. **With exec workers (Q9; built in S2a, S2-Q11): the split kernel pools.** Once the app's exec
    pool has workers, an async call's kernel runs on `background_cpu` (the cores the exec workers
    leave, at least 1), unless it is an I/O call's (`async_options::io`), which stays on the
    background pool, `background_io` then (4.9). `setThreadPoolSize` then bounds `background_io`
    alone, not the CPU-bound kernels, and `getActiveThreadCount` and `getPendingThreadCount` count
    `background_io`'s tasks only. At threads 0 nothing changes.
18. **Opt-in (Stages 1-2): locks and priority across groups**
    ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md)).
    - A contended lock handed to a waiter in another group lands at that group's next drain (the
      next frame in fork-join mode; in continuous mode the lock post wakes the group, S2a).
    - A `set-priority` on a process of the same owner and uid in another group returns `#t` for
      "requested" (S2c).
    - Under a priority policy, with `priority_weights` on, a group's pump share follows its best
      runnable priority (S2c, which ships the weights off).
    - Inside a group, locks and priority behave exactly as on one scheduler.
19. **Unchanged, deliberately:**
    - fork's shared environments;
    - the shared broadcast envelope inside a group;
    - a host env used as the global env;
    - strict priority within a group;
    - every host API that exists today, apart from `exec_coordinator`'s asynchronous contract
      and Stage 1a's and Stage 1b's always-on changes (all below).

**Hosts (Stage 0, built): `exec_coordinator`'s asynchronous contract** (4.12; S0-Q2, S0-Q3).
`migrate()` returns `{true, -1, target, ""}` once it has posted the migration, and a failure shows
in `stats().migrations_failed` after the scheduler's next step instead of in the result; a sent
migration whose source survived its kill, in the new `migrations_kill_failed`, with the source left
paused for the host to decide. The local `admin_pause`, `admin_resume` and `admin_kill` return true
once posted, an unknown pid included, and act at the next step. A submission or migration from
another node, and a control message, are applied at the next step too. A submission from another
node whose script doesn't parse is answered `accepted: false` and counted in `submissions_received`
and `submissions_rejected`; before, the throw was lost on the bus thread, with no answer and no
count. A local `submit()` of such a script still throws and counts nothing. A host that steps only
while something is runnable steps for a pending command as well (`has_pending_control()`).

**Step counts (Stage 0).** Every existing program takes the steps it took before, except:
- `state-data-set` of a list or dict on the hosts, whose copy can add data steps (item 2);
- the share-mode copies (`state-data-get`, async arguments) of a value holding built-in
  exceptions: they now share the class dicts, so they count fewer data nodes, and on the hosts
  can take a data step fewer at a 1024-node boundary;
- `state-set-tree`, whose stale children cost one unit each, where the sweep counted what it
  removed (item 3);
- the coordinator's tests, which now step before they check what a posted command did (4.12).

**Compatibility checks before Stage 0 merges.** Scan the corpus, the tests and the shipped
documents for each of these, and list any hits in the PR:
- `set-attr` or `del-attr` on built-in classes;
- `state-data-set` of a list that is mutated afterwards, or that holds a callable, a future, a
  lock form or an object instance;
- reliance on `state-delete`'s sweep;
- a chrooted `state-watch` relied on to move the scheduler's settings;
- `(fork)` under Ariadne or pycvc, in the PR of Stage 0 or the locks track's L1, whichever merges
  first (L1's, #862).

Before the locks track's L1b (or Stage 1) merges, scan the same for `spawn` under Ariadne and
pycvc whose child relied on the bare builtins (item 6), and list any hits in its PR.

**Always (Stage 1a, built), besides items 7-9** (S1.md section 1):
- **Another scheduler's threaded future raises** (S1-Q2): `await`, `await-all` and `msg-recv` on
  a threaded future whose owner is not the awaiting process's scheduler raise `RuntimeError`
  "await: the future belongs to another scheduler", origin `"async"` (4.9). An inline future is a
  value, as before. In this repo only a future carried between two pycvc `Exec`s through Python
  reached the check, and it raced before.
- **pycvc's pump-thread rule is enforced** (S1-Q4): while another thread pumps a scheduler (an
  `Exec.run`, a raw pump call), its raw calls, its pump calls, `Exec.run` and the `Exec` calls that
  change its scheduler or natives raise `RuntimeError` "scheduler: another thread is pumping it"
  instead of racing it (4.12). Only `stop()`, `is_running()` and `post_message()` stay callable
  from any thread, and `Exec.set_priority`, `get_priority` and `lock_query` keep their rules. A
  C++ host's debug build aborts on the same race in the schedulers' public mutators (4.1).
- **`kill_owner` tries every kill** (S1.4): it kills the owner's processes from a snapshot, and
  rethrows the first throw after the rest, where one throw used to end the loop (4.5).

**Step counts (Stage 1a).** Every existing program takes the steps it took before: the
registry's and stream's binding, the pid source and the idle collection change no step, and
`state_exec_bench_gates` pins `sched.single.*`'s `steps_total` through a group too. The reworked
tests change none: `AriadneHeap.FinishedActionsAreReapedAndTheirCyclesFreed` (AH-1) reads group
0's registry (reworked in Stage 1a, where the old reads went vacuous), and the deep-data test
threads opt in to the thread-exit collection (RX-1).

**Compatibility scan (Stage 1a)**, at master 5878932d (S1.md section 8; the PR repeats it at its
head):
- `math.random` sequences relied on across schedulers on one thread (item 7): none.
- `tracked_objects()`, `cycle_stats` or `pycvc.collect_cycles()` read after pumping the app
  scheduler or an `Exec` (item 8): only AH-1. The pycvc data test uses a bare evaluator, and the
  heap tests bare schedulers, which keep the thread's registry.
- `on_complete` on a group pumped off the host thread (item 9): none. pycvc's raw
  `execute_options` and the bench's tracker use it on schedulers no worker pumps; `mt.groups`
  reads completion after the join.
- A threaded future awaited from another scheduler: none in the repo.
- A raw pycvc scheduler call from another thread while one pumps: none but `stop()` and
  `is_running()`. Priority calls across the quiesce stay legal.
- `cvc::pump_exec_frame` users (cvcGL tests on `app.exec_scheduler()`): covered by the scheduler's
  own binding (RX-3).
- Trees that set `state_exec.threads`: only the `AppLockManager` tests.
- `kill_owner` callers: none throws from a kill.

**Always (Stage 1b, built)** (S1.md section 1). With `ariadne.exec.isolate_documents` off and no
host calling `exec_pump_frame`, Ariadne runs every document in group 0 as before, with these
changes:
- **The init lane charges its async calls to init's process** (S1-Q2): a provider that registers
  on `*ictx.host` runs its async functions inline on the lane's own host, charged to init's
  process, where nobody was charged before. Their done channels still post to group 0, and the
  lane's cycles are collected and freed when the run ends (4.9).
- **Teardown reaps every process of the Runtime's owner** (S1-Q8): the actions' own processes too,
  which used to stay in group 0's table, killed (HZ-8), and a resident a reload or a mount
  reconcile stops is reaped when it is stopped (4.17).
- **A spawned child takes its context from its parent's** (S1.10): a child of a deleted chroot
  writes its parent's detached node instead of making a node at the old path (4.15, SP-1).
- **`post_input` and `post_signal` are host-thread calls** (S1.10): their header called them
  thread-safe, and a debug build now asserts they run outside a pump (4.12). Every shipped caller
  calls them from its frame thread.
- **A cancelled request stops its transfer** (R1b skeptic m1): an `http-get`, `http-request`, or
  `fetch` of an http(s) URI, whose program is killed, or whose host shuts down, has its transfer
  aborted within about a second (`HttpRequest::cancelled`, 4.9), where it used to run on to the
  reply or its timeout, with its result dropped. The browser's fetch is unchanged.

AppRuntime's names resolve as before (its seven providers keep the one provider's binding order,
4.9), error texts and warnings are unchanged, and the new log lines come only with the setting on
or from a teardown step that throws.

**Step counts (Stage 1b).** Every existing program takes the steps it took before, except an
`init:` script's async calls, now charged to init's process (no shipped document has one). The
reworked test is HZ-8, whose Ariadne case now expects the action's own process reaped too.

**Compatibility scan (Stage 1b)**, at master 5878932d (S1.md section 8; the PR repeats it at its
head):
- `init:` scripts calling async verbs: none. The five shipped documents that call async verbs
  (`oidc_sign_in.ari`, `nav_compute.ari`, `l4_frames.ari`, `net_probe.ari`, `oidc_probe.ari`) call
  them from actions.
- Hosts that drive several Runtimes with `drain()`: none shipped;
  `SeveralRuntimesResumeAnAwaitOncePerFrame` keeps its behaviour.
- Tests or hosts relying on a torn-down Runtime's killed actions staying in the table: HZ-8's
  Ariadne case, reworked.
- A spawned child of a deleted chroot relied on to write at the old path: none.
- Trees that set `ariadne.exec.isolate_documents`: none ship.

**Always (S2a, built)** (S2.md sections 1 and 8). With nothing attached, no wake notifier
installed and a pool with no workers, behaviour and step counts are those before S2a:
- **The run report** (S2-Q4) is the one always-on change in the run loop: its end computes
  `async_scheduler::run_report` (runnable, the next deadline, `best_runnable`, frame waiters), and
  only while a wake notifier is installed, that is while a pool has attached the group or a host's
  batch waits on it (`ExecPool.run_all`, the bench's fork-join `mt.groups.async`). With none it
  leaves the report as it was, and the loop is the one before S2a (the report's timer peek pops
  stale heap entries, which at `slice_steps` above 1 could change where a run ends: R2b's S-m2).
- **Costs, not behaviour:** a post reads one atomic more (`wakeup::notify`, `notify_work`); each
  step stores the native's call-site name for the long-step monitor (`evaluator_state::native_site`,
  a copy only for a form only its frame holds, and on the throw path); `pump_all` reads one atomic
  per group for its refusal of attached groups; `run_on_host`, `defer_on_complete` and
  `worker_pool` one more each; a scheduler given both slice settings reads the tree's settings
  version once a run loop (4.13); and with no exec pool built, a kernel's submission reads one
  atomic to find so. The headers stay source-compatible; the ABI grows (`wakeup` gains a mutex,
  `evaluator_state` a pointer and a string, `async_scheduler` members).
- **`ExecPool.run_all`'s wait** (S2-Q6): fork-join stays; between rounds it waits once for the
  batch instead of 1 ms at a time, rotating, and a slot with a queued program starts at once
  (4.12). `ExecPool.stats()` is new.

**Hosts (S2a, built), with workers or opted in:**
- **Continuous mode** (4.4, 4.12) is opt-in, by `exec_pool::attach`: an attached group is pumped
  whenever it has work, its host touches it only under `with_group`, services its host queue in
  `pump_host` and `wait_for_work`, takes failed groups with `take_failed`, and detaches before it
  exits; its `on_complete` callbacks run on that queue, not after a join. Nothing changes for a
  host that never attaches.
- **The split kernel pools** (item 17), once the app's exec pool has workers.
- **The long-step monitor** (4.9), on for every group a pool with workers pumps (a 1 ms default,
  fork-join included) and wherever `state_exec.long_step_ms` is set: a step over its threshold is
  counted and logged through the app at level 2, once per native per minute. On a loaded machine
  the OS's preemption can make any step long at 1 ms.

**Step counts (S2a).** Every existing program takes the steps it took before, at `slice_steps` 1
and at `CVC_EXEC_SLICE_STEPS=256`, and an attached group's programs take the steps they take
fork-join: `state_exec_bench_gates` pairs `mt.groups`' continuous points with its fork-join ones,
`steps_total` unchanged point by point (6.3).

**Compatibility scan (S2a)**, at 2e6ad8c27 (S2.md section 8; R2b): `.ari` documents calling `ps`,
`kill`, `pause`, `resume` or `inspect`: none (one comment). Code reading the background pool's size:
none in production; the bench's `app_pool_active_after` and `app_pool_pending_after` count
`background_io` only once the pools split, and records add `app_cpu_pool_size_after`;
`setThreadPoolSize`'s callers are tests, and [`THREAD_POOL.md`](THREAD_POOL.md) and
[`THREAD_POOL_API.md`](THREAD_POOL_API.md) say what it sizes once split. pycvc never attaches its
`Exec`s. Per-step interleaving: Stage S's list, unchanged. S2a changes no ingress order, so the
message-and-control pattern is S2b's to check.

**Always (S2b, built)** (S2.md sections 1 and 8). With one group, or with no group registering a
prefix, the router is never consulted (RT-1: a scheduler checks `router && router->active()`, two
atomic loads, and takes the one-scheduler path), and these are the only changes:
- **One ordered ingress** (S2-Q10): every async scheduler applies its posted messages and commands
  (and router entries) in the order they were posted, with the lock port's posts before them in a
  drain and the settled calls after them. Before, a drain applied all messages, then all
  completions, then all commands, so a command now comes before the completions it used to follow,
  and before a message posted after it. The throw rule is unchanged (S0.7), with the router entries
  under it.
- **The owner filter** (S2-Q8): on both schedulers a process with an owner sees and controls only
  its owner's processes locally: its `kill`, `pause` and `resume` of another owner's pid give `#f`,
  `ps` leaves another owner's rows out and `inspect` gives `nil`. Unowned processes and hosts are
  unchanged. Ariadne gives every process of a Runtime its owner tag, so a document in group 0 no
  longer sees other documents' processes there (Q5).
- **`async_scheduler::post_message` returns `bool`** (source-compatible): false, posting nothing,
  when the ingress already holds `state_exec.groups.ingress_cap` capped entries (65536 by default,
  0 for none; host posts and other groups' sends), or the scheduler is being destroyed. With the
  router on it forwards a key homed elsewhere to its home, whose cap applies.
- **Costs, not behaviour:** a post takes the same mutex and pushes onto one vector of a variant; a
  scheduler in an app's routing writes the directory at each create and reap (a shard's mutex) and
  publishes at each run loop's end (a pointer test per process when nothing moved, a rebuild when
  the generation or a hold moved, a refresh at most every 100 ms); the process table bumps a
  generation counter; `recv_seq` moves at every park. The headers stay source-compatible; the ABI
  grows (`process_info::owner`, `control_cmd`'s `owner`, `process::recv_seq`, `async_scheduler`
  members, `exec_pool`'s app).

**Hosts (S2b, built), with prefixes registered or opted in:** messages across groups (item 12),
`pool.post_message`, `pool.post_control`, `pool.kill_owner` and `pool.info` (4.12), cross-group
control from programs (item 13), group 0 pumped for what is posted to it (4.6), and S2-Q16's wider
eligibility of isolated documents (item 11). pycvc's pooled `Exec`s carry owner tags and register
their chroots, so an `ExecPool` turns the router on for its app: a key outside a pooled `Exec`'s
chroot is homed at group 0, which `run_all` drains (4.12). An Ariadne host and `run_all` on one app
run on one thread (4.12).

**Step counts (S2b).** Every existing program takes the steps it took before, at `slice_steps` 1
and at `CVC_EXEC_SLICE_STEPS=256`: the router and cross-group control add no step to a local
operation, and `state_exec_bench_gates` pins `mt.cross_group_msg`'s `steps_total` across groups to
the same programs' in one group, point by point (6.3).

**Compatibility scan (S2b)**, at its cut and head (S2.md section 8):
- `.ari` documents calling `ps`, `kill`, `pause`, `resume` or `inspect`: master's
  `components/dev/processes.ari` (#1499, the Ariadne shell's Processes view) and its test
  `processes_component.ari`. Every process of a Runtime has its owner tag, a loaded document's
  too, so the component now lists only its own Runtime's processes in group 0, where it listed
  every document's (Q5's intent); its Kill acts on rows it listed, and its test's assertions hold.
- Tests posting both a message and a command to one async scheduler: only
  `AsyncPostControl.HasPendingControlCountsCommandsOnly` changes (its query, posted before a
  message, is now applied before it: it sees `waiting`, not `ready`);
  `WakeNotifier.EveryPostCallsIt` counts calls only; the bench's `mt.control` and `msg.ingress` (at most 16000 undrained, under the
  cap), the lock tests' queries and the sync scheduler's tests are unchanged. No test relied on a
  command applying after a settled call.
- Tests where an owned process controls or lists another owner's in one scheduler: none.
- Readers of `msg-send`'s `"error"` status: none in `.ari` documents or the intrinsics tests.
- Owner `""` relied on by pooled `Exec`s: `Exec.lock_query`, whose viewer follows the tag.
- `post_message`'s callers (now `bool`): source-compatible.

**Always (S3b, built)** (S3.md sections 1 and 8). With no spawn set, `spawn-isolated` gives the
same results and step counts as with one (SI-1), and with no spawn set, no action group and no
prefix registered the router is never consulted (RT-1). Plain `spawn`, `fork` and every existing
path keep their behaviour, with these changes:
- **`make_spawn_context`'s default base is frozen** (S3-Q4): the one default environment a
  callback made without a base shares among its children. Nothing changes for a DSL program: its
  `set` and `defun` bind in its own scope, before S3b and after (`step_set_value` binds in the
  frame's env), so a child's `(set + -)` never reached its siblings. What the freeze changes: the
  isolation walk skips the frozen base (`env_edge`, 4.3), which is what lets those children be
  movable (WK-1, WK-2, MV-1); a C++ or pycvc `environment::set_existing` on a child's env of a
  name the base binds now shadows it in the child's env instead of writing it into the base; and
  a write into the base itself (`set`, `set_existing`) now throws `std::logic_error`. Callers
  that pass a base of their own are unchanged.
- **A pooled `Exec`'s programs carry its owner tag** (S3-Q13): `run_all`'s have since S2b
  (S2-Q7), and the new `ExecPool.run` goes through the same batch. S3.md counted "a pooled
  `Exec.run`" here, but a pooled `Exec`'s own `run()` has no caller, so nothing that ran before
  changes.
- **`inspect` of a pid the caller's table lacks** (S3-Q4): for an owned caller, a live process of
  its owner in another group of the app gives that group's last published row (pid, name, status,
  priority, uid, scope, steps, parent pid, locks held, effective priority, floor and what it waits
  on), and an ended child of its owner's spawn set the set's row; it gave nil. This reaches any
  process of the owner, a document's in group 0 or an action group included, not only isolated
  children, whether or not any spawn set exists. Unowned callers, and a sandboxed program (whose
  wrapper answers nil for a pid its own scheduler lacks), are unchanged. S3.md section 8's list of
  always-on changes does not name this one; S3-Q4 asks for it for isolated children
  (`Groups.S3bI_InspectOfAPidPublishedElsewhere`, `Groups.SI03_InspectOfAnIsolatedChild`).
- **Costs, not behaviour:** the foreign-future check reads `resolved()`, a virtual call; the
  verify pump hook (4.3) counts pumps and lists the movable processes every 1000th pump in a debug
  build, under `CVC_EXEC_VERIFY` and in TSan builds, and costs one test of a bool otherwise. The
  headers stay source-compatible (new members appended, new virtuals non-pure); the ABI grows
  (`spawn_setup::movable`, `exec_group::options::spawn_peers`, `scheduler_base`'s virtuals).

**Hosts (S3b, built), opted in:** a spawn set (4.12), made by a C++ host, by Ariadne for an
isolated `any` document at `ariadne.exec.spawn_groups: k`, or by pycvc for each pooled `Exec` at
`ExecPool(spawn_groups=k)`; `ExecPool.run` (a pycvc API addition); `pool.kill_owner`'s owner gate
(4.5), which closes the windows a spawn entry or adopt in flight left, and adds the 10 s
no-progress bound.

**Step counts (S3b).** Every existing program takes the steps it took before, at `slice_steps` 1
and at `CVC_EXEC_SLICE_STEPS=256`. A spawn entry adds no step to the child, and `spawn-isolated`'s
copy of `args` is the caller's data work, charged as `state-data-set`'s copy is.
`state_exec_bench_gates` pins `mt.isolated_spawn`'s isolated children's `steps_total` to the same
children's spawned with `spawn` in the parent's group, point by point, at t=1 and t=2 (6.3).

**Compatibility scan (S3b)**, at the lead's head fdc6acf65 (S3.md section 8):
- A document, test or binding defining `spawn-isolated`: the intrinsic, and Ariadne's sandbox
  refusal for non-local principals (S3d.2), which `has?` hides. No `.ari` document or component
  calls it.
- Callers of `make_spawn_context` (its default base frozen; `movable` only without a hook):
  Ariadne's init lane (with a hook, so its children are not movable), the spawn set's default
  (`spawn_set.cpp`), the bench (`mt.isolated_spawn`'s parent over a frozen base of its own with
  `spawn_flags{movable}`; another world over a host env), and tests in the intrinsics, groups,
  moves, locks, priority and pool binaries. None writes the default base after construction.
- A pooled `Exec.run` relying on owner `""`: none (above). The owner `""` readers left are plain
  `Exec`s': OW-1 and `test_pycvc_state_exec_locks.py`'s `kill_owner("")`.
- `(inspect pid)` relied on to give nil for a pid of the caller's owner in another group: none.
  The Ariadne shell's `processes` component inspects the pids its own `(ps)` lists.

## 6. Expected performance

### 6.1 The data points

Section 2.5 has the measured anchors:
- the bare step: 86-104 ns;
- the scheduled step: 249-263 ns sync, 456-470 ns async, before `perf/sched`;
- `mt.independent`: 4.45x at 8 threads for fib, 3.76x with a shared AST;
- `msg.pingpong`: 23-95 us a round trip;
- `msg.ingress`: 46-61k messages/s.

The expectations below are estimates derived from them. Each names the scenario that will confirm
or refute it.

### 6.2 What to expect

| Workload | Expected | Why | Scenario |
|---|---|---|---|
| Independent CPU-bound groups (several `Exec`s, an `ExecPool` batch, coordinator jobs) | 90-97% of the `mt.independent` curve: about 2.4-2.6x at 4 threads, 4.0-4.3x at 8 on this machine | Nothing added per step; a pump adds three thread-local stores and a token CAS per 2 ms or per frame; private ASTs | `mt.groups`, `mt.pycvc_threads` |
| The same past 8 threads | perhaps 5.5-7x at 14-16, flattening as E-cores join (unmeasured) | E-cores at about 0.5-0.6 of a P-core | `mt.independent` and `mt.groups` at t = 12, 16, 20 |
| One group (one document, one `Exec` program, a fork family) | 1.0x from threads | One thread steps a group | `mt.groups` G=1 |
| One group with Stage S slices | measured by the spike (SS.0, a loaded box): 46% fewer ns/step at `slice_steps` 256 than at 1, a geomean over 17 `sched.single` points (ratios 0.37-0.82) | The clock read, the step-time atomic, drain, watch poll, pick and bookkeeping once per run (the guards were already armed only for limits) | `sched.single.*` `slice_steps` |
| Floods of tiny programs | Near the independent row when pooled `Exec`s are reused; a fresh group per program pays its setup (a scheduler and an extended frozen builtins scope, tens of us, against about 150 allocations without lightweight groups) | `ExecPool` reuses its `size` groups | `mt.groups.flood` |
| Ariadne, one document | 1.0x | Group 0 | `ariadne.frames` D=1 |
| Ariadne, D isolated documents with heavy residents | up to min(D, threads) x about 0.6 per-thread efficiency on the DSL share of the frame, unless documents are host-affine | One group per document, fork-join per frame | `mt.ariadne_docs` |
| Ariadne, a typical small frame | no change; no helper woken | Adaptive helper wake | `mt.ariadne_docs` small, `extra.helper_wakes` = 0 |
| Message-heavy inside one group | 1.0x | Unchanged | `msg.*` |
| Request and reply across two groups | per message about 0.5-1 us of post and copy, plus a 5-20 us wake when the target is parked; small against today's 23-95 us round trip | Ingress hop | `mt.cross_group_msg` pingpong |
| Fan-out from one dispatcher to many isolated workers (Stage 3) | Like independent groups once each worker's work per message exceeds about 30 us | Receivers' work is parallel | `mt.cross_group_msg` fanout, `mt.isolated_spawn` |
| State-tree loops in disjoint chrooted subtrees | about 2-3x at 8 groups (estimate) | Per-segment locks below each chroot; writes emit up the parent chain | `mt.state_tree` disjoint |
| State-tree loops on a shared subtree, or unchrooted | about 1x, contended | Locks on the same nodes | `mt.state_tree` shared |
| Async-heavy | The DSL side (marshal, copy, park, charge) scales with groups; kernel throughput with the pools; completion latency loses its polling floor (`perf/sched`) | Each group has its own ingress and drain | `mt.groups.async`, `async.flood.*` |
| Stage 4, if built | Up to the independent row for separate domains inside one group | Domains claimed per slice | `mt.sched.independent` |

**What limits all of it on this machine.**
- The 1.6x per-thread inflation at 8 threads: E-cores, the all-core clock, and the allocator.
- A scalable allocator (mimalloc from cvcpkg, or the Windows segment heap) is the most likely next
  lever, since `malloc` is about 21% of a single-thread step. It is measured against
  `mt.independent` raise/catch, whose per-thread time doubles at 8 threads, before the worker count
  for `auto` (4.1) is settled (Q8).

### 6.3 How the benchmark suite verifies it

**Existing scenarios** that must not regress:
- `sched.single.*`, `flood.*` and `limits.*`: at `threads = 0`, within 3% of the base, since the
  pump scope must cost under 1 ns a step;
- `msg.*`, `async.*`: unchanged at `threads = 0`;
- `mt.independent`: the ceiling, re-measured in the same rep as each `mt.*` point that reports
  `extra.of_ceiling` (`mt.multi_exec` and `mt.groups`; `mt.groups.flood` and `mt.state_tree`
  measure no ceiling); it already runs at t = 12, 16 and 20.

**New scenarios** (in `make_scenarios()` of `state_exec_bench.cpp`, marked `spawns_threads`):

| Scenario | Stage | What it runs | Reports |
|---|---|---|---|
| `mt.multi_exec` | 0 | T threads, each with a full `async_scheduler`, app-tree intrinsics and async host, running fib and raise/catch; the TSan shape. As built, a third program, `prog=tree` (recorded, never gated), runs Stage 0's code on every thread: chrooted state natives, `state-data-set`, a `state-watch`, and controls posted across threads | `extra.speedup`, and `extra.of_ceiling` against `mt.independent` in the same rep |
| `mt.groups` | 1a | `groups` (8, 16) `exec_group`s over the frozen builtins on the app's pool, fork-join, `t` (1, 2, 4, 8, 16) pumping threads (`t - 1` workers and the caller); each group runs `prog` (fib, exceptions, or `cycle`: closure cycles) `runs` (5) times, completion read from process info after each round, not from `on_complete`. As built. S2a adds `pump` (`fork_join`, implicit; `continuous`: the groups attached to `t` workers, none at t=1, driven by the caller's `pump_host` and `wait_for_work`, so `t` counts pumping threads in both modes) and `shape` (`even`, implicit; `uneven`: one heavy group and light ones with equal work in runs of unequal length, S2-Q6's evidence) | `extra.speedup` against one group alone through the pool, in the same mode, `extra.of_ceiling` against `mt.independent` in the same rep with the pool's placement, the pool's `pumps`, `helper_wakes`, `worker_pumps`, `skipped` and `effective_threads`; continuous mode's `wakes`, `timer_wakes`, `requeues`, `parks`, `empty_wakes`, `moves` and `host_pumps` |
| `mt.groups.flood` | 1a | `n` (2000) tiny programs on the app's pool at `t` 1 and 4, through `t` reused groups (`mode=reuse`) or a group per program built and destroyed in the region (`mode=fresh`). The `ExecPool` twin, a pycvc script, is not written yet | `programs_per_s`, `extra.group_setup_ns`, `extra.group_teardown_ns` |
| `mt.pycvc_threads` | 0 | T Python threads, one `Exec` each. As built, a standard-library script (`tools/bench/mt_pycvc_threads.py`) writing the bench's records, not pytest-benchmark; recorded, not gated | speedup |
| `mt.ariadne_docs` | 1b | `docs` (1, 2, 4, 8) `AppRuntime`s on one app, each at its own prefix, loading one eligible document with `ariadne.exec.isolate_documents` on, through `drain_begin` / `exec_pump_frame` / `drain_end`, at `t` (0, 1, 2, 4, 8) pool workers besides the caller; `frame=heavy` (each tick about 8000 steps) and `frame=small` (one `state-incr`). As built ([`STATE_EXEC_BENCH.md`](STATE_EXEC_BENCH.md)) | ns per frame, the pool's `helper_wakes`, `pumps` and `skipped`, `worker_pumps`, and `extra.isolated` (documents in a group of their own), which guards the small-frame gate from passing vacuously |
| `mt.cross_group_msg` | 2 | pingpong within one group and across two; fan-out from one dispatcher to k groups; broadcast to waiters in k groups | ns per message, wake latency percentiles |
| `mt.state_tree` | 1a | `state-get`/`state-set` loops from G (1, 2, 4, 8) groups, a pumping thread each, on disjoint and on shared subtrees, chrooted and not, at depths 1 and 4 | ns per op against G (`extra.ns_per_op`, `extra.group_ns_per_op`) |
| `mt.groups.async` | 2a | G (8) groups, each one program of `calls` (200) async calls in turn, the kernel spinning 20 us (`kernel=spin`, `background_cpu` once split) or blocking 1 ms (`kernel=sleep`, an I/O call); `pump=fork_join` (`pump_all` rounds and a batch wait, as `ExecPool.run_all`'s) or `continuous` (`pump_host` and `wait_for_work`); as built | `extra.lat_p50_ns` and `lat_p99_ns` (a kernel's end to its process running on), `extra.calls_per_s`, the pool's counters |
| `mt.groups.move` | 2a, 3 | G (16) groups attached in turn to two pools of `t` workers that differ only in `pool_options::force_move`, in pumps of `steps` (2000) steps, both pools in each rep, twice each, ABBA; as built. S3c added process moves: `heap` (100, 10^4, 10^5) above 0 moves one process of that many heap nodes back and forth between two groups of a spawn set with `pool.move` | `extra.ns_per_move` (the time `force_move` added over the moves it added, `pool_stats::moves`), `extra.moves`, each pool's time, moves and pumps; for process moves `extra.ns_per_process_move`, recorded |
| `mt.isolated_spawn` | 3 | one parent in a group of its own spawning k (32) `spawn-isolated` fib children into a spawn set of t groups (drive `listed`), each reporting by message to a key the parent's group homes; `spawn=plain` runs the same parent with `spawn`, for the CTest pin; each rep also runs the children's work in one group and over t groups (an `mt.groups`-shaped baseline); as built in S3b | `extra.of_groups` (the speedup over the one-thread run, divided by the baseline's), `extra.threads_seen`, `extra.child_ns`, the children per group, the pool's counters |
| `sched.single.*` `slice_steps` (built for `sched.slice`) | S | the `sched.single` workloads at `slice_steps` 1, 16, 64, 256, 1024, paired in one binary | ns/step; fairness in the bench's Stage S points |
| `mt.groups.locks` | 2 | G groups (one per document or `ExecPool` `Exec`) whose processes take `with-lock` on keys under their own prefix, then on one shared `/` key; the same workload without `with-lock` alternated in the same rep. Built in S2c with the disjoint keys only: 8 groups on the app's pool, each chrooted at its own prefix, running sections of `(with-lock "k" (bench-work))`, the same loop with `begin` first in each rep; the shared-key half is not built | throughput (`extra.ratio_to_nolock`); cross-group handoff latency not built |
| `mt.groups.locks.isolated` | 3 | `spawn-isolated` children locking their parent document's keys; disjoint keys, then one hot key; as built in S3c | throughput, handoff latency |
| `prio.groups_weighted` | 2 | 2 busy groups at best priorities 0 and 10 at threads 1; 4 busy groups at 0, 0, 10, 10 on 2 workers; continuous, `weights=on` and `off` (built in S2c) | `extra.share_ratio` against the CFS ratio expected for the configuration (`extra.share_over_expected`) |
| `mt.migrate` | M | a program moved between two hosts on loopback, with and without held leases | move latency, rebind round trips |

**New keys on existing scenarios** (Stage 1a). `sched.single.*`'s async points take `driver`
`group` beside today's `spin`: the same program pumped through an `exec_group` at threads 0 by the
app's `exec_pool`, with the same slices, so `driver=group` against `driver=spin` is the pump
scope's cost, paired within one binary. For `driver=group`, `base` is `own` (the default, the
world's default environment) or `frozen` (the frozen builtins with the natives in a scope over
them, a pooled `Exec`'s shape), whose difference is the frozen base's extra lookup hop. A base
binary's records match the candidate's default points (`driver=spin`, `base=own`).

**Gates.** Base and candidate are interleaved twice with 5 reps, as `docs/STATE_EXEC_BENCH.md`
("Getting stable numbers") prescribes.
- **Stage 0:**
  - `mt.multi_exec` TSan-clean;
  - `sched.single.*` within 3%;
  - `mt.multi_exec` at 8 threads at least 0.9x `mt.independent` (`extra.of_ceiling`, for `prog`
    fib and exceptions).
- **Stage 1** (S1.md section 6; `docs/STATE_EXEC_BENCH.md`, "Threaded execution's Stage 1
  gates"; recorded, as Stage 0's were, when the machine gives no verdict):
  - `steps_total` unchanged on `eval.*`, `sched.single.*`, `flood.small` sync, `native.*`, `data.*`
    and `limits.*`;
  - `sched.single.*`, `flood.*` and `limits.*` at `threads = 0` within 3%, and `msg.*` and
    `async.*` unchanged;
  - the pump scope's cost: `sched.single.*` `driver=group` within 3% of `driver=spin`, paired in
    one binary over runs in both orders, and `base=frozen` against `base=own` recorded;
  - `mt.groups` fib at 8 threads at least 0.9x `mt.independent`'s speedup in the same rep
    (`extra.of_ceiling`), on Windows;
  - `mt.groups` clean under gcc's and clang's TSan (CI);
  - Stage 1b: `mt.ariadne_docs` small frames show 0 helper wakes (`extra.helper_wakes`).
- **Stage 2** (S2a's and S2b's gates as built: S2.md section 6, `docs/STATE_EXEC_BENCH.md`,
  "Threaded execution's Stage 2a gates" and "... Stage 2b gates"):
  - S2a: `steps_total` unchanged, and `sched.single.*`, `flood.*`, `limits.*`, `msg.*` and
    `async.*` at threads 0 within 3%, as Stage 1's; `mt.groups` fork-join within 3%;
  - S2a: `mt.groups` `pump=continuous` fib at 8 threads at least 0.9x (`extra.of_ceiling`; even
    groups only, `GATE_GUARDS`);
  - S2a: `mt.groups.move` group-move cost under 5 us (`extra.ns_per_move`, judged where
    `force_move` added moves). With as many workers as groups a forced move measures the OS's
    wake latency, not the migration (4.4), so only the configurations with more runnable groups
    than workers judge it;
  - S2a, recorded: `mt.groups.async`, and continuous against fork-join `mt.groups` on uneven
    groups (S2-Q6's evidence for a continuous `ExecPool`);
  - S2a, in CTest: `state_exec_bench_gates` runs `mt.groups`' smoke points in both modes and
    pins continuous mode's `steps_total` to fork-join's, point by point;
  - S2b: `mt.cross_group_msg` wake latency p50 under 50 us on Windows, one pair's pingpong across
    groups (`pattern=pingpong span=cross k=1`, `GATE_GUARDS`); `steps_total` unchanged on `msg.*`
    and `sched.single.*`, and `msg.*` in one group within 3% (RT-1's path); fan-out, broadcast and
    several pairs recorded, in one group and across groups (`docs/STATE_EXEC_BENCH.md`, "Threaded
    execution's Stage 2b gates");
  - S2b, in CTest: `state_exec_bench_gates` runs `mt.cross_group_msg`'s smoke points in one group
    and across groups, in both pump modes, and pins `steps_total` across groups to one group's,
    point by point;
  - S2c, recorded: `mt.groups.locks` with disjoint keys, its locked run's ratio to the same
    workload without `with-lock` in the same rep, by thread count and section length. S2c changes
    nothing on the lock path, so this measures L1's per-lock cost, and the 5% gate this list first
    set moved to the sharding item ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 14.2 item 9;
    9.2's D1). The shared `/` key half and the handoff latency are not built;
  - S2c: `prio.groups_weighted` within 20% of the CFS ratio expected for each configuration
    (about 9.3 between a 0 and a 10 group), or the weights ship off. Weights matter only while
    runnable groups outnumber workers, so the scenario fixes the thread count, and its
    `GATE_GUARDS` entry judges `weights=on` only and fails a point whose `extra.excess_groups`
    (the runnable groups less max(1, workers)) is under 1 as vacuous (`gate --scenario
    prio.groups_weighted --metric extra.share_over_expected --min 0.8 --max 1.2`;
    [`docs/STATE_EXEC_BENCH.md`](STATE_EXEC_BENCH.md), "Threaded execution's Stage 2c gates");
  - S2c: `mt.groups` fork-join unchanged by the tie-break: it is behind `priority_weights`, off by
    default, so the order with the weights off is Stage 1's.
- **Stage 3:** `mt.isolated_spawn` with children of at least 1 ms of work reaches at least 0.8x
  `mt.groups` at 8; `mt.groups.locks.isolated` recorded. As S3.md section 6 states S3b's gate:
  at t=8, `extra.of_groups` at least 0.8, the in-rep ratio of its speedup to the `mt.groups`-shaped
  baseline's (`gate --scenario mt.isolated_spawn --where t=8 --metric extra.of_groups --min 0.8
  --max-noise 10`), judged on `spawn=isolated` only, a point whose children ran on fewer than two
  threads or did under 1 ms of work each failing as vacuous (`GATE_GUARDS`); isolated children's
  `steps_total` equal to plain spawn's (the CTest pin, every build); `msg.*` with no spawn set
  within 3% (RT-1); `mt.ariadne_docs` with spawn groups on, recorded
  ([`docs/STATE_EXEC_BENCH.md`](STATE_EXEC_BENCH.md), "Threaded execution's Stage 3b gates").
- **Stage S** (`threaded-impl/S2.md` section 6). `sched.slice` is built as a `slice_steps` key on
  `sched.single.*` (1 by default), so both sides of the pair run in one binary:
  - `slice_steps = 1` identical: SL-1, and `steps_total` unchanged against master;
  - the default path: `sched.single.*`, `flood.*` and `limits.*` at `slice_steps` 1 within 3% of
    master (`compare --fail-on-worse --max-noise 3 --same-pin`), so the shared step body costs it
    nothing;
  - `slice_steps = 256` at least 20% fewer ns/step on `sched.single.*`, as a geomean over the
    matched points: `compare POOLED POOLED --pair slice_steps=1:256 --geomean-better 20`, in one
    binary, over runs in reversed order, or the stage is dropped. The spike measured 46% (4.4).

## 7. Phases

Each stage ships on its own, after the previous one, with its tests and its benchmark gate. Stage S
is independent of the others. The locks track (L) needs the perf branches; it brings B28 forward
(its L1) and B27's single-scheduler part (its L1b), and adds `post_control` for `set_priority` if
Stage 0 has not landed (its L2). Stage M comes last.

| Stage | Content | Builds on | Done when |
|---|---|---|---|
| 0 | Process-global hazard fixes; no threads added | `perf/async` (pool), `perf/sched` (ingress flag) | HZ cases pass; TSan clean on `mt.multi_exec` |
| 1 | 1a (built): `exec_group`, a fork-join `exec_pool`, registry and random stream per group, lightweight groups, pid source, pump owner, the foreign-future check, provider kinds, `ExecPool`. 1b (built): host natives classified, Ariadne one pump per frame and isolated documents, the spawn context in Ariadne's groups | Stage 0 | GR, IS-1, IS-2 and AR-1 to AR-4 pass; Stage 1 gate |
| 2 | In three PRs (S2-Q1). S2a (built): the continuous pool with wakeups, split kernel pools, the long-step monitor, pycvc's batch wait. S2b (built): router with channel homes, cross-group control, bounded ingress, the pid directory, published info. S2c (built): priority across groups, merged `ps`, the home's `msg-pending` count, the weights (off by default), `worker_class`, `exec_coordinator` on the pool (test-only) | Stage 1, Stage S; `perf/sched` (timer heap, `wait_for_work`) | S2a: S2.md section 4's PL, CT, ST-3, LG and RA-1 cases and its gates; then MS and AR-7; Stage 2 gate |
| 3 | `spawn-isolated`, spawn groups, movable processes and moves, Ariadne parallel actions | Stage 2 | IS-3 to IS-10, AR-5 and AR-6 pass; Stage 3 gate |
| S | Slices (runs) in today's `async_scheduler`, single-threaded; built in `perf/threaded-ss` | `perf/sched` (direct step, one clock reading); cut from master | SL-1 to SL-10 pass; Stage S gate |
| L | Locks and priority on one machine, one thread and several `Exec`s ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) L0-L3, with the spawn context on one scheduler in L1b); its L4 rides Stages 1-3 | `perf/sched`, `perf/eval`, `perf/async`; it lands B28 (L1) and B27's single-scheduler part (L1b) itself, and Stage 0's `post_control` for `set_priority` if Stage 0 has not landed (L2) | that document's phase exits, with section 5's compatibility scans; its L1b also passes IS-1 and IS-2 on one scheduler (they move to whichever of L1b or Stage 1 merges first, and Stage 1 re-runs them in groups) |
| 4 | Several threads inside one group (4.16) | Stage 3, and data showing DSL-bound single groups | its own design review |
| M | Moving programs between hosts (4.20); cross-host lock leases (locks L7) | Stage 0 and the locks track's L1-L3, hardened; scheduled last; not Stages 1-4 | MG pass; `mt.migrate` recorded |

**Stage 0: hazards** (built). This design estimated 1.5-2 engineer-weeks; the plan, from reading
the code, 2.5-3: pinned walks through links, chain pins for the writers that span several slices,
the coordinator's other bus-thread paths, and the sync scheduler's control wakeups.
- **Files:**
  - `exceptions.h`/`.cpp` (`is_builtin_class_dict`, and `builtin_class_of_copy`, the exact-shape
    rule that relinks a copy of a built-in class dict), `builtin_class.h` (the shape prefilter),
    `builtins.cpp` (`set-attr`, `del-attr`), and the evaluators' `annotate`
    (`stackless_evaluator.cpp`, `evaluator.cpp`; `async_evaluator.cpp` has no raise path of its
    own), which leaves a built-in class dict a native function throws as it is: read-only class
    dicts;
  - `data_job.h`/`.cpp`: `copy_mode::isolate`, its refusals, built-in class dicts shared in both
    modes, and a memo that holds what it memoized until the copy ends;
  - `state.h`/`state.cpp`: `findThroughLinksShared`, `childThroughLinksShared`, the start-pinned
    `findDescendantShared(self, ...)` and `sharedChild(self, ...)`, and `removeChild`;
    `cvc::pin_vector`, a vector of pins that drops them from the back when it goes, is cleared or
    is assigned over, which `link_resolution::target_pins` and the pinned chains use;
  - `state_json.h`/`state_json.cpp`: the JSON reader writes through held nodes (`state-from-json`,
    `state::json(j)`, `restore()`), and the subtree cursor releases its deepest level first;
  - `intrinsics.h`/`intrinsics.cpp`:
    - the isolating copy in `state-data-set`;
    - pinned lookups, `root_pins` (a `cvc::pin_vector`) and `pinned_root`, and the pinned
      chroot;
    - chain pins for the sliced writers (`state-set` of a list, `state-data-set`,
      `state-from-json`, `state-set-tree`, whose stale children `removeChild` removes);
    - a single-node `state-delete`;
    - the per-watch root, and the pinned root a `state-watch` gives a scheduler with none;
  - `process.h` (`watch_handler_entry::root`) and `scheduler_base.h` (`control_cmd`'s kinds,
    `signal` and `done`; the 5-argument `register_watch_handler`; `watch_root()`; the 2-argument
    `set_watch_root(root, pin)`);
  - `process_table.h`, `process.cpp`: `settings_changes` holds the node it counts, and `clear()`
    lets go of it;
  - `scheduler.h`/`.cpp`: atomic stop flags and a `stop()` that ends the idle wait, holding the
    wakeup it notifies; the idle wakeup made with the scheduler; `post_control`'s kinds, `done`,
    order and wakeups, `has_pending_control()`, and a destructor that refuses until nothing is
    queued; per-root watch gating (`detail::watch_roots`, `watch_polls()`); the watch root's pin;
    settings read and published through `detail::setting_value` and `detail::publish_setting`,
    which `data_job.cpp`'s, `heap.cpp`'s and `parser.cpp`'s settings readers use too;
  - `async_scheduler.h`/`.cpp`: the same atomics, `post_control`, destructor and gating; a drain
    that puts back what a throw left unapplied; an idempotent `finish_async_call` that wakes the
    call's waiters even when it throws; `cancel_async_calls` settling each call it claims with
    the cancelled-call `RuntimeError` and waking every waiter;
  - `async_call.h`, `async_host.cpp`: the `closed_` claim; `outcome()`'s backstop check of a
    cancel, and a built-in class dict left as it is;
  - `exec_coordinator.h`/`.cpp`: control, submissions, `migrate()` and the migrate ingest through
    `post_control`; `admin_pause/resume/kill` posted; `policy_` read under its lock; the lifetime
    token; a failed migration resumes its process, and a source that survives its kill is left
    paused (`coordinator_stats::migrations_kill_failed`);
  - `src/cvc-cli/main.cpp`: the serve loop steps for a pending command, and logs a step that
    throws (`exec: <what>`) and goes on serving;
  - `state_value_codec.cpp`: a restore relinks a decoded dict of exactly a built-in class's shape
    to that class, so a restored exception keeps its read-only class (and can be stored);
  - `bindings/pycvc`: `pycvc_state.cpp`'s pinned accessors, `state_remove` through `removeChild`,
    and a `state_observer` that is never called once dropped; `pycvc.i`'s converter relinking a
    built-in class (`builtin_class_of_copy`), the pinned walks and `removeChild` kept out of
    Python, and which calls are thread-safe; `pycvc_exec.cpp`'s async-argument copy label and
    its held read of `state_exec.policy`;
  - `builtins.cpp`: line-atomic `print` (`write_print_line`, whose lock outlives static
    destruction);
  - not changed: `sendMessage` (`msg-send` holds its node's chain across it instead), and `(fork)`
    of `current_pid()` with the child's `owner`, which the locks track's L1 landed;
  - the bench (`state_exec_bench.cpp`: `mt.multi_exec`, `chroot` sizes for `native.state_get`,
    `native.state_set` and `sched.watch_poll`, `native.state_delete`), `tools/bench`
    (`mt_pycvc_threads.py`) and [`STATE_EXEC_BENCH.md`](STATE_EXEC_BENCH.md);
  - docs: [`STATE_EXEC_DEVELOPER_GUIDE.md`](STATE_EXEC_DEVELOPER_GUIDE.md),
    [`STATE_EXEC_EXCEPTIONS.md`](STATE_EXEC_EXCEPTIONS.md) (the class and data-channel rules),
    `docs/roadmap/STATE_LIFETIME_AND_ATOMICITY.md` 3.4, `docs/roadmap/STATE_EXEC_ROADMAP.md`
    ("Planned"), `bindings/pycvc/README.md` (the pump-thread rule), and this document.
- **CI:** C0's `sanitizers` job, extended (S0-Q1): gcc 13 on ubuntu-24.04, legs `tsan` and
  `asan-ubsan`, pycvc included. It runs Stage 0's binaries (`state_exec_hazards_test`,
  `state_lifetime_stress_test`, `state_exec_intrinsics_test`, `state_exec_exceptions_test`,
  `state_exec_async_calls_test`, `state_exec_data_steps_test`) beside the locks track's, adds
  `test_pycvc_state.py`, and runs `mt.multi_exec` at t = 8 (`.github/sanitizers/run.sh`'s
  `SAN_BENCH`). Every HZ case's line, and each of `mt.multi_exec`'s three points, is required in
  both legs. The suppressions files are empty. The state_exec binaries no sanitizer ran before
  join after a baseline run. A Linux clang TSan job stayed Stage 1's (TS-1), and Stage 1a added it.
- **Tests:** HZ-1 to HZ-14, and the `post_control` cases (`AsyncPostControl`, `SyncPostControl`).
- **Exit:** HZ-1 to HZ-14 pass; every state_exec, Ariadne and pycvc suite passes on Windows,
  Linux and macOS, with step counts unchanged except as section 5's "Step counts" lists; both
  sanitizer legs are clean with every required line found; the compatibility scan of section 5
  is in the PR; no thread is added.
- **Risk:** low. The behaviour changes are items 1-4 of section 5 and the coordinator's
  asynchronous contract (section 5, "Hosts"); item 5 landed with the locks track's L1.

**Stage 1: groups and a fork-join pool.** This design estimated 3-4 engineer-weeks; the plan
(`threaded-impl/S1.md`), from reading the code, 6-7 weeks plus a 2-day baseline for the clang leg.
What it added: the cycle registry and random stream bound by the schedulers themselves (several
drivers step group 0 with no pump scope) with final collections at every owner; a pump owner on
both schedulers and its check in pycvc (S1-Q4); the lock attach and the manager's mode (S1-Q1);
worker stacks and CPU placement; the init lane's host and the foreign-future check's owner accessor
(S1-Q2); more B30 sites and two providers to split by kind (S1-Q7); isolation eligibility and a
subscriber audit (S1-Q6); the host-call queue's rules and concurrent `pump_all` callers (S1-Q11);
four bench scenarios and a clang TSan leg. It ships as two PRs (S1-Q12): **Stage 1a** (groups, the
pool, pycvc; about 4 weeks), then **Stage 1b** (Ariadne's half; 2-3 weeks), each with its own
reviews and A/B.

**Stage 1a** (built).
- **Files:**
  - new `exec_group.h`/`exec_group.cpp` (`inc/cvc/state/state_exec`, `src/cvc/state/state_exec`):
    the group, its pump and token, its teardown, `execute`'s AST copy, `install` by kind and the
    `host_proxied` wrapper;
  - new `exec_pool.h`/`exec_pool.cpp` and `cpu_placement.h`/`cpu_placement.cpp` (`inc/cvc/core`,
    `src/cvc/core`): the fork-join pool (LPT, the adaptive helper wake, the frame deadline, the
    host-call queue, deferred `on_complete`, deterministic mode, failures, several callers) and the
    CPU placement the pool and the bench share;
  - `app.h`/`app.cpp`: `exec_pool()`, `exec_pool(pool_options)`, `exec_pool_probe()`,
    `exec_pump_frame()`, `exec_pump_generation()`, `register_frame_group` and
    `frame_group_handle`, `exec_pid_source()`; group 0's registry, stream and pids
    (`exec_group0_state`); the pool's settings, `CVC_EXEC_THREADS` and the lock-mode hint; `~app`
    destroying the pool first;
  - `heap.h`/`heap.cpp`: the opaque `cycle_registry`, `cycle_registry_scope`, the deleter, the
    explicit-registry overloads, registry ids, the thread-exit opt-in;
  - `stdlib.h`/`stdlib.cpp`: `random_stream` and `random_stream_scope`, `math.random` from the
    bound stream; `builtins.h`/`builtins.cpp`: `frozen_builtins()`;
  - `async_scheduler.h`/`.cpp` and `scheduler.h`/`.cpp`: the registry and stream bound on every
    entry and named for the due check and the exit note, the idle collection, the pump owner and
    its debug check, `close_lock_port()`; on the async one also the base-env constructor, the pid
    source, `kill(pid, reason)` and `kill_owner` over a snapshot; `process.cpp`: the debug check
    that an insert never replaces a live pid;
  - `stackless_evaluator.h`/`.cpp`: `awaitable::owner()`, `owner_serial()` and
    `kForeignFutureError`, the closure-body cache tagged by registry; `async_call.h`: `owner()` and
    `owner_serial()`; `scheduler_base.h`: `serial()`;
  - `intrinsics.h`/`intrinsics.cpp`: `ictx.host`, `provider_affinity`, `make_spawn_context` copying
    `host`, the foreign-future check in `await` and `await-all`;
  - `bindings/pycvc`: `pycvc_exec.cpp`/`.h` (each `Exec`'s registry and stream, `ictx.host`, the
    pump owner in `run()` and the priority calls, the pooled `Exec` in group mode and `run_batch`),
    new `pycvc_exec_pool.cpp`/`.h` (`ExecPool`), `pycvc.i` (the pump-owner check on the raw calls,
    `ExecPool`, `Exec.tracked_objects()` and `Exec.collect_cycles()`), `README.md`, and the wasm
    smoke line;
  - the bench (`state_exec_bench.cpp`: `mt.groups`, `mt.groups.flood`, `mt.state_tree`,
    `sched.single.*`'s `driver=group` and `base`; the placement through `cpu_placement.h`),
    `state_exec_bench_gates.cmake`, `tools/bench`, and [`STATE_EXEC_BENCH.md`](STATE_EXEC_BENCH.md);
  - CI: the sanitizer jobs run `state_exec_groups_test`, `test_pycvc_exec_pool.py` and `mt.groups`
    at `t=8 groups=8`, and a third leg, `clang-tsan`, builds with the runner's clang (S1-Q9; its
    TSan runtime from `libclang-rt-<major>-dev` when the image lacks it), where
    `.github/sanitizers/run.sh` preloads clang's shared TSan runtime for Python, since clang links
    its runtime into each executable; `state_exec_wasm_smoke` pumps an `exec_pool` at threads 0;
    [`TESTING.md`](TESTING.md) lists the legs;
  - docs: this document, [`STATE_EXEC_DEVELOPER_GUIDE.md`](STATE_EXEC_DEVELOPER_GUIDE.md),
    [`APP_API.md`](APP_API.md), [`STATE_EXEC_EXCEPTIONS.md`](STATE_EXEC_EXCEPTIONS.md),
    [`STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) (9.2, 12) and [`STATE_API.md`](STATE_API.md) (the
    state APIs Stage 0 added).
- **Tests:** `state_exec_groups_test` (the `Groups` suite: GR-1 to GR-12, RX-1 to RX-3, PO-2, FF-1,
  FF-2, GL-1, GL-2, RB-1, AS-1, BF-1, OC-1, PA-1, DT-1, DT-2), `exec_pool_test` (the pool, the
  group and the app's pool, by their implementer), KO-1 and KO-2 in `state_exec_async_test`, the
  unit cases in the heap, scheduler, async-calls and intrinsics suites, and pycvc's
  `test_pycvc_exec_pool.py` (AR-4, IS-2 in a pooled `Exec`, GR-5's pycvc half, FF-3's pycvc half,
  PO-1) with cases in `test_pycvc_exec.py` and `test_pycvc_state_exec_locks.py` (section 8).
  AH-1 is reworked in Stage 1a, since group 0's registry made the old reads vacuous.
- **Exit:** these pass; every `state_exec_*`, Ariadne, cvcGL and pycvc suite passes on Windows,
  Linux and macOS with step counts unchanged (5, "Step counts (Stage 1a)"); the gcc TSan, clang
  TSan and ASan legs are clean with every required line found; TS-2's MSVC ASan run and TS-3's
  `CVC_EXEC_VERIFY` run are recorded in the PR; the compatibility scan is repeated at the PR's
  head; the Stage 1 gates pass or are recorded as no verdict with the owner's agreement; with
  `state_exec.threads` unset and no host opting in, nothing runs on a worker.
- **Risk:** medium-low. The host-call queue is the one new blocking protocol (a worker waits for the
  caller), kept deadlock-free by its rules (4.9); a host that relied on pycvc's raw cross-thread
  race now gets a `RuntimeError`; a host whose app made a single lock manager before its pool gets
  an inline pool and a log line.

**Stage 1b** (built): Ariadne's providers on `ictx.host`, registered by kind (S1-Q7), with posts
on the caller's group; the init lane on an inline host of its own (S1-Q2); `drain_begin` /
`drain_end` and one pump per frame; isolated documents with S1-Q6's eligibility, their placement
and its moves; `spawn_child` from its parent's context; the teardown reap (S1-Q8); the subscriber
audit and the thread-affine declarations; `uri_state`'s and streams' pin vectors; `mt.ariadne_docs`.
- **Files:**
  - `ariadne.h`/`ariadne.cpp`: `Runtime::drain_begin`, `drain_end` (`pump_frame`,
    `sweep_actions`); `register_action_intrinsics(app, provider, affinity)`, the app's list keeping each
    provider's kind, and `install_providers`; the init lane's inline host and cycle registry
    (`run_scoped_program`); `ictx.host` in every context; isolated documents
    (`ensure_placement`, `isolation_verdict`, `host_only_bindings`, `probe_env`, `move_out`,
    `kill_and_reap`), `isolated_group`, `isolation_reason`, `current_group`,
    `declare_thread_affine_prefix`, `set_document_programs`; `has?`'s snapshot for an `any` group;
    `spawn_child` from the parent's context; the teardown's order and reap, and `stop_resident`'s
    reap; retired groups (`destroy_idle_retired_groups`) and late registrations
    (`nothing_running`); the host-thread asserts (`assert_outside_pump`) and the refusal by a held
    group (`refuse_if_held`);
  - `app_runtime.h`/`app_runtime.cpp`: seven providers by kind, in the old binding order; done
    channels on the calling program's group; `drain_begin`, `drain_end`,
    `declare_thread_affine_prefix`, `wait_idle`; `idle()` counting the document's group; `load()`
    handing over `init:` and `tests:` and deciding the placement; the verb table's lock;
  - `intrinsics.h` (the provider rules), `async_scheduler.h`/`.cpp` (`ingress_posts_for_test`, for
    AR-3b), `async_host.h`/`.cpp` (`finisher`, `make_finisher`; a shutdown that runs its calls'
    cancel hooks outside its lock);
  - `net_intrinsics.h`/`.cpp`: two providers by kind on `*ictx.host`, a started request keeping its
    host's finisher, the kernels' cancel passed to the request, `resolve` and `renew`;
    `http_client.h`/`.cpp`, `http_client_curl.cpp`: `HttpRequest::cancelled`; `uri.h`:
    `UriCancelled`; `credentials.h`: `renew`'s `cancelled`; `ws_client.cpp`: a frame sent whole;
  - `stream.h`/`stream.cpp`: `stream_params::scheduler`, posts under a per-stream lock, the member
    `stream::retarget(from, to)`, the descriptor pins a `cvc::pin_vector`;
    `stream_intrinsics.h`/`.cpp`: `any`, posting to the opener's group, and the raster verbs
    (master's #1236) `host_proxied`;
    `retarget_document_streams` and `close_document_streams` over a document's stream table;
  - `room_intrinsics.cpp`, `room_media_intrinsics.cpp` (a subscribed proxy on the caller's group),
    `oidc_host.cpp`: `host_proxied`;
  - `e2ee_intrinsics.cpp` (master's #1191): its async functions on `*ictx.host`;
  - `uri_state.cpp`: its chains are `cvc::pin_vector`s;
  - `exec_pool.cpp`: a force-moved call ends at its deadline (4.4);
  - `state_sync_adapter.h`/`.cpp`: what is not thread-safe, in comments;
  - cvcGL: `AriRuntime.h`/`.cpp` (the scene prefix declared, `wait_idle` through
    `AppRuntime::wait_idle`); the debug home-thread asserts (`CameraController.cpp`,
    `TouchGestures.cpp`, `StageLighting.cpp`, `FpsHud.cpp`, `ScreenTextHud.cpp`, `Settings.h`,
    `Settings.cpp`); `GraphicsNode.h`/`.cpp` (the pose mark, thread-local);
  - `examples/ariadne/nav_compute/nav_compute.cpp`: `any`, on `*ictx.host`;
  - `bindings/pycvc/pycvc_ariadne.i`: `AriApp.wait_idle` through `AppRuntime::wait_idle`;
  - the bench (`state_exec_bench.cpp`'s `mt.ariadne_docs`, `tools/bench`'s gate guard
    `GATE_GUARDS`) and [`STATE_EXEC_BENCH.md`](STATE_EXEC_BENCH.md);
  - CI: the CTest entries `ariadne_runtime_test_threads_auto` and `ariadne_host_test_threads_auto`
    (AR-1: both suites again with `CVC_EXEC_THREADS=auto`, `AppLockManager.*` filtered out); the
    sanitizer jobs' `SAN_REQUIRED_S1B`, required in every leg; the clang leg runs
    `state_lifetime_stress_test` and `ariadne_runtime_test`, the latter at `CVC_EXEC_THREADS=4`
    with `AppLockManager.*` filtered out (its `cxx_runs`, `run.sh`'s `SAN_CXX_RUNS`);
    [`TESTING.md`](TESTING.md);
  - docs: this document, [`ARIADNE.md`](ARIADNE.md),
    [`STATE_EXEC_DEVELOPER_GUIDE.md`](STATE_EXEC_DEVELOPER_GUIDE.md), [`APP_API.md`](APP_API.md),
    and the pycvc README's `AriApp` passage.
- **Tests:** IS-1b, AR-1, AR-2, AR-3, AR-3b, SP-1, EL-1, FF-3's init case, HZ-8's rework and
  PIN-1 (section 8), and the implementers' own cases beside the code's existing tests (8.6).
- **Exit:** these pass; every Ariadne, cvcGL and pycvc suite passes on Windows, Linux and macOS
  with step counts unchanged (5, "Step counts (Stage 1b)"); the three sanitizer legs are clean
  with every Stage 1b line found; with `ariadne.exec.isolate_documents` off and no host calling
  `exec_pump_frame`, nothing runs on a worker (AR-1); `mt.ariadne_docs`' small frames wake no
  helper, or the gate is recorded as no verdict with the owner's agreement.
- **Risk:** the surprises are host natives and subscribers that assume the main thread. Any
  doubtful one defaults to `host_only` or not thread-safe, and arigl's documents stay `host`.
- **Follow-ups** (recorded, not built):
  - every AppRuntime's verbs bind into every Runtime's env (the process-global registry; only the
    `data-*` provider checks its program is its own), so a host with several AppRuntimes, one of
    which registered a host verb or function, makes every isolated document `host`: affinity counts
    other hosts' verbs (pre-existing cross-binding; conservative, R1b-mid s-m5);
  - no host API declares a host verb's or function's kind other than `host_only`: a host that
    wants an `any` verb registers a provider of its own (4.9);
  - the subscriber audit's (4.8): `state_sync_adapter`'s pinned walks and atomic `_attached`;
    the settings classes and render-thread subscribers moving out of arigl's document prefix;
    volren's and volslice's settings; `state_object`'s teardown against a slot on another thread,
    which covers the two-scenes read in `GraphicsNode`;
  - the job forms of `register_job_op` (the skeleton and segmentation providers, 4.9) start their
    sliced task on group 0's scheduler from the calling step, so their providers stay `host_only`
    until the start leaves the worker (a hop to the host thread for the async forms, `-start` in a
    `host_proxied` provider, `job_keys` through pinned walks) or the task runs in the calling
    program's own group.

**Stage 2: continuous pool, router and control** (3-4 weeks). The plan (`threaded-impl/S2.md`)
splits it in three PRs (S2-Q1): S2a, the continuous pool; S2b, the router and process control;
S2c, priority across groups, the weights and the coordinator, after Stage 3's pool commits.

**S2a: the continuous pool** (built in `perf/threaded-s2a`; S2.md section 2's S2a.0-S2a.12).
- **Files:**
  - `exec_pool.h`/`exec_pool.cpp`: `attach`, `detach`, `pump_host`, `wait_for_work`, `with_group`,
    `take_failed` and `attached`; the state word's transitions with `queued`, `host_held` and
    `deferred` under the ready-queue mutex; the ready queue by virtual time with the clamp; the
    `next` slot and its valve; the eventcount, the timer heaps and the keeper; the host queue per
    attaching thread, the hold handoff and its give-back; failures and `take_failed`;
    `force_move` and deterministic mode in continuous mode; the fuzz points; `pool_options`'
    `pump_steps`, `pump_seconds`, `priority_weights` and `force_move`, and `pool_stats`' Stage 2
    counters; `detail::detach_begin`, `detach_end`, `host_held_here`, `with_attached` and
    `long_host_wait`; the 1 ms long-step default for a pool with workers;
  - `exec_group.h`/`exec_group.cpp`: `group_pool_link`'s state word and `attached`;
    `pump_result`'s report, copied in `pump`; the teardown of an attached group (S2-Q4's order);
    `execute` under `with_group` from a host; the group's long-step sink;
  - `process_table.h`, `process.cpp`: `wake_notifier`, `wakeup::set_notifier` and
    `has_notifier`, `process_table::best_runnable()`;
  - `async_scheduler.h`/`.cpp`: `set_wake_notifier`, `notify_work`'s notifier rule and its fuzz
    point, the run report, the long-step monitor (`set_long_step_sink`, `set_long_step_default`,
    `long_steps()`, `state_exec.long_step_ms` in `refresh_slice`); `heap.h`/`heap.cpp`:
    `cycle_collection_due_at`;
  - `stackless_evaluator.h`/`.cpp`: `evaluator_state::native_site` and its copy;
  - `app.h`/`app.cpp`: the kernel pools (`trySubmitKernel`, `background_cpu`, `kernelPoolHere`,
    `backgroundCpuPoolSize`), group 0's long-step sink; `async_host.cpp`: kernels through
    `trySubmitKernel`; `async_call.h`'s comments;
  - `ariadne.cpp`: `refuse_if_held` and `assert_outside_pump` learn the continuous holder;
  - `bindings/pycvc`: `pycvc_exec.cpp`/`.h` (`run_all`'s batch wait), `pycvc_exec_pool.cpp`/`.h`
    and `pycvc.i` (`ExecPool.stats()`);
  - tools: `tools/locks_model/state_word.py` and `test_state_word.py` (PL-1); the bench
    (`state_exec_bench.cpp`: `mt.groups`' `pump` and `shape`, `mt.groups.async`, `mt.groups.move`,
    `app_cpu_pool_size_after`), `tools/bench/state_exec_bench.py` (`IMPLICIT_DEFAULTS`,
    `GATE_GUARDS`), `state_exec_bench_gates.cmake`;
  - CI: ci.yml's `SAN_REQUIRED_S2A` in every sanitizer leg, `SAN_BENCH`'s `mt.groups` in both
    modes, the clang leg's additions, the wasm smoke's attached group; `run.sh`; `locks-deep.yml`'s
    `state-word-model` lane; the CTest entry `state_exec_state_word_model_test`;
  - docs: this document, [`APP_API.md`](APP_API.md),
    [`STATE_EXEC_DEVELOPER_GUIDE.md`](STATE_EXEC_DEVELOPER_GUIDE.md),
    [`STATE_EXEC_EXCEPTIONS.md`](STATE_EXEC_EXCEPTIONS.md) (settled question 4),
    [`STATE_EXEC_BENCH.md`](STATE_EXEC_BENCH.md), [`TESTING.md`](TESTING.md),
    [`THREAD_POOL.md`](THREAD_POOL.md), [`THREAD_POOL_API.md`](THREAD_POOL_API.md),
    `tools/locks_model/README.md` and `bindings/pycvc/README.md`.
- **Tests:** PL-1 to PL-5, PL-9, PL-10, CT-1 to CT-4, ST-3, LG-1, LG-2, LG-6, LG-7 and RA-1 (S2.md
  section 4), and the implementers' own beside them: `ExecPoolContinuous`, `ExecGroupTeardown`,
  `WakeNotifier`, `PumpReport`, `LongSteps`, `LongStepSink`, `KernelPools`, `NativeSite`, pycvc's
  batch wait, and the review rounds' cases.
- **Exit:** these pass; with nothing attached, no notifier installed and a pool with no workers,
  behaviour and step counts are those before S2a (section 5), at the default and at
  `CVC_EXEC_SLICE_STEPS=256`; the sanitizer legs are clean with `SAN_REQUIRED_S2A` found; the S2a
  gates (6.3) pass or are recorded as no verdict with the owner's agreement.

**S2b: the router and process control** (built in `perf/threaded-s2b`; S2.md section 2's
S2b.0-S2b.9, with S2b.0a's amendments).
- **Files:**
  - new `exec_router.h` (the frozen rules in its header comment; `group_ref`, `route_entry`,
    `exec_directory`, `exec_router`), `exec_router.cpp` (handles, homes, the host's post, the
    protocol's ends in the async scheduler, broadcast tracking, rehoming, `leave_router`) and
    `exec_control.cpp` (the directory, `control_as`, the router's `post_control` and `info`,
    published info);
  - `scheduler_base.h`: `process_info::owner`, `published_process`, `control_cmd`'s `kill_owner`
    and `owner`, `control_as`; `process.h`: `recv_seq`; `process_table.h`/`process.cpp`: the
    generation;
  - `async_scheduler.h`/`.cpp`: the ordered ingress, the throw rule over router entries, the
    destructor's bounce, the cap and the counters, per-pid delivery, the branch points, the
    directory's writes and the publish;
  - `intrinsics.cpp`: `msg-send`'s `reason`; `kill`, `pause`, `resume`, `ps` and `inspect` under
    the owner rule;
  - `exec_pool.h`/`.cpp`: `exec_pool(opts, app)`, `post_message`, `post_control`, `kill_owner`,
    `info`; `exec_group.h`/`.cpp`: the handle, `channel_prefixes` registered, `leave_router` in the
    teardown; `app.h`/`app.cpp`: `exec_router()`, `exec_scheduler_probe()`, group 0's registration
    and its frame pump for pending ingress;
  - `ariadne.cpp`: document prefixes registered, `retire_from_router` at a move, S1-Q6's channel
    rules lifted, group 0's drain for pending ingress under its token; the comments of `app.h`'s
    `compute_async` and `intrinsics.h`'s `resolve_channel_key` (routed host posts);
  - `bindings/pycvc`: owner tags and chroot prefixes for pooled `Exec`s, `run_all`'s group 0
    drain, `ExecPool.info`, `process_info.owner`, `post_message`'s `bool`;
  - tools: `tools/locks_model/router.py` and `test_router.py` (the router model); the bench's
    `mt.cross_group_msg`, its `GATE_GUARDS` entry and the gates CTest's pin;
  - CI: `SAN_REQUIRED_S2B`, `SAN_CXX_RUNS_S2B` and `run.sh`'s `--keep-stress-suites`, the router and
    stress binaries in every sanitizer leg, `mt.cross_group_msg` in `SAN_BENCH`; the nightly
    `state-exec-stress.yml`; `locks-deep.yml`'s `router-model` lane; the CTest entries
    `state_exec_router_model_test` and `state_exec_stress_test`;
  - docs: this document, [`STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) (7.2, 7.5),
    [`ARIADNE.md`](ARIADNE.md), [`APP_API.md`](APP_API.md),
    [`STATE_EXEC_DEVELOPER_GUIDE.md`](STATE_EXEC_DEVELOPER_GUIDE.md),
    [`STATE_EXEC_BENCH.md`](STATE_EXEC_BENCH.md), [`TESTING.md`](TESTING.md) and
    `bindings/pycvc/README.md`.
- **Tests:** MS-1 to MS-10, MS-7b, MS-12, PL-6 to PL-8, KO-3, OW-1, RT-1, DT-3, DT-4, ST-1, ST-2
  (8.4, 8.8), and the implementers' own beside them (8.4); MS-11 moved to S2c, built there.
- **Exit:** these pass; with one group, or no group with a prefix, the router is never consulted,
  and step counts are those before S2b (section 5), at the default and at
  `CVC_EXEC_SLICE_STEPS=256`; the sanitizer legs are clean with `SAN_REQUIRED_S2B` found; the S2b
  gates (6.3) pass or are recorded as no verdict with the owner's agreement.

**S2c** (built in `perf/threaded-s2c`, S2c.0-S2c.6; the decisions are 9.2's D0-D7):
- **Files:**
  - `scheduler_base.h`: `caller_identity`, `control_cmd`'s `set_priority_as` and `caller`, and
    `published_process`'s policy, `floor_explicit`, gid, limits, `peak_memory` and
    `message_count`; `detail/priority.h`/`priority.cpp`: the rule across groups (`identity_of`,
    and `visible_to` and `check_priority_change` on a caller identity);
  - `async_scheduler.h`/`.cpp`: `set_priority_checked` and `get_priority_as` across groups,
    `apply_control`'s `set_priority_as` and `ingress_stats::priority_refused`, the published
    pending counts (`publish_pending`, `published_pending`) and `pending_message_count`'s read of
    the home's; `scheduler.cpp`: the sync scheduler refuses `set_priority_as`;
  - `exec_router.h`/`.cpp` and `exec_control.cpp`: `owner_rows`, `published_pending`, group 0's
    no-op when the router turns on;
  - `intrinsics.cpp`: the merged `ps`, `inspect`'s `elapsed_time` and `memory`;
    `lock_intrinsics.cpp`: the priority verbs' comments; `program_host.h`/`.cpp`: a sandboxed
    program's `set-priority` and `get-priority` (`confine`);
  - `exec_pool.h`/`.cpp`: `priority_weights` (the weighted virtual time and `pump_all`'s
    tie-break), `worker_class`, and `kill_owner`'s drain of group 0 publishing; `app.cpp`: the two
    tree keys and the built-already note's fields; `spawn_set.h`/`.cpp`: the ended ring's memory;
  - `exec_coordinator.h`/`.cpp`: `attach_pool`, `job_group`, `service_jobs`, `detach_pool`,
    `pool_attached`, routed control, observation from published rows, the refusals by name and
    `coordinator_stats::job_groups_failed`;
  - tools: the bench's `prio.groups_weighted` and `mt.groups.locks`, `prio.groups_weighted`'s
    `GATE_GUARDS` entry and its tool test; no CTest pin (`state_exec_bench_smoke` runs both
    scenarios' smoke points);
  - CI: `SAN_REQUIRED_S2C`, with no new binary and no suppression;
  - docs: this document, [`STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) (7.2, 7.5, 7.6, 12),
    [`STATE_EXEC_DEVELOPER_GUIDE.md`](STATE_EXEC_DEVELOPER_GUIDE.md), [`ARIADNE.md`](ARIADNE.md),
    [`ARIADNE_SPEC.md`](ARIADNE_SPEC.md), [`APP_API.md`](APP_API.md),
    [`THREAD_POOL.md`](THREAD_POOL.md), [`STATE_EXEC_BENCH.md`](STATE_EXEC_BENCH.md),
    [`TESTING.md`](TESTING.md), [`ARIADNE_SHELL.md`](roadmap/ARIADNE_SHELL.md) (4.12),
    `bindings/pycvc/README.md`, `components/dev/processes.ari`'s comment, and the comments S2c's
    review asked for (`async_scheduler`, `exec_router.h`, `exec_pool.h`, `scheduler_base.h`,
    `exec_coordinator.h`).
- **Tests:** MS-11, AR-7, LG-4, LG-5 (8.4, 8.6, 8.11), and the implementers' own beside them
  ([`docs/TESTING.md`](TESTING.md) lists them).
- **Exit:** these pass; the sanitizer legs are clean with `SAN_REQUIRED_S2C` found; the S2c gates
  (6.3) pass or are recorded as no verdict with the owner's agreement, and the weights stay off
  until `prio.groups_weighted` passes.
- **Risk:** medium. The router's corner cases (timed waits on remote homes, kills between subscribe
  and deliver, caps at the home, teardowns) were S2b's, checked by the router model, MS-12 and
  ST-1.

**Stage 3: isolated spawns and moves** (3 weeks, plus 1-2 for parallel actions).
- **Files:**
  - `intrinsics.cpp`: `spawn-isolated`;
  - `exec_pool.cpp`: spawn groups, `move`, the rebalancer (as built: the spawn groups are a host's
    `spawn_set`, S3-Q3; `exec_pool.cpp` gets `kill_owner`'s gate in S3b and `move` in S3c; no
    rebalancer, S3-Q9);
  - new `group_scheduler_ref`;
  - `async_host.cpp`: host resolution through the current group for movable processes (as built:
    a per-call `register_async_fn` reading the context's host);
  - `async_scheduler.cpp`: `adopt`, detach;
  - `heap.cpp`: the isolation walk and re-tracking;
  - `ariadne.cpp`: `parallel_actions`.
- **Tests:** IS-3 to IS-10, AR-5, AR-6, ST-4.
- **Exit:** the Stage 3 gate; forced moves (`CVC_EXEC_FORCE_PROCESS_MOVE`) leave every suite's
  results unchanged (no suite asserts what depends on the schedule, which a move can change: 4.13).
- **Risk:** medium. The isolation walk must refuse whenever it is unsure. Parallel actions make
  write order within a frame nondeterministic (opt-in only).

It ships in four PRs (S3-Q1): S3a, the move core (#1679), and S3d, Ariadne's parallel actions
(#1671), are on master; S3b follows; S3c, the pool's moves and lock holders' moves, is built in
`perf/threaded-s3c`.

**S3b: isolated spawns** (built in `perf/threaded-s3b`; S3.md section 2's S3b.0-S3b.9, with the
lead's S3b.0a-S3b.0e).
- **Files:**
  - new `inc/cvc/core/spawn_set.h` (the frozen rules in its header comment) and
    `src/cvc/core/spawn_set.cpp`: spawn sets, their drives, placement, the ended ring, `retire`
    and the teardown (S3b.1);
  - `detail/spawn_targets.h`: `spawn_request`, `place`, `ended`; `intrinsics.h`:
    `spawn_setup::movable`, `spawn_flags`, `make_spawn_context`'s overload,
    `document_scope::shared_across_threads`; `scheduler_base.h`: `resolved()` and
    `first_isolated_fallback()`; `exec_group.h`: `options::spawn_peers` and
    `detail::verify_walk_counts` (S3b.0);
  - `intrinsics.cpp`: `spawn-isolated`, its isolating copy of `args` and its fallback;
    `make_spawn_context`'s frozen base, `movable` and `resolved()` copy; `inspect` of a published
    row and of the ring; `check_future_owner` through `resolved()` (S3b.2);
  - new `group_scheduler_ref.h` and `group_scheduler_ref.cpp` (the forwarder, `make_movable`);
    `async_host.h`/`.cpp`: the per-call `register_async_fn`; `exec_group.cpp`: `install`'s wrapper
    per call and the verify pump hook; `async_scheduler.h`/`.cpp`: `movable_processes`, S3b's one
    edit to `async_scheduler.*`, agreed with the coordinator (S3b.3);
  - `exec_pool.h`/`.cpp`: `kill_owner`'s owner gate (S3b.4);
  - `bindings/pycvc`: `pycvc_exec.cpp`/`.h`, `pycvc_exec_pool.cpp`/`.h` and `pycvc.i`: pooled
    `Exec`s' spawn sets, the children's context, `run_batch`'s spawn groups and idle rule,
    `ExecPool.run`, `close()` from a child (S3b.5);
  - `ariadne.cpp`: `ensure_placement`, `move_out`, `group_for`, `children_in`, `pump_frame`,
    `~Impl`, the sweep, `quit_app`, `destroy_idle_retired_groups`, the retired groups' calls;
    `ariadne.h`: `Runtime::spawn_groups()`; `app_runtime.cpp`: `idle()` and `wait_idle()` (S3b.6;
    none of SH17c's six functions);
  - tests (S3b.7, and each implementer's own): `state_exec_groups_test.cpp`,
    `state_exec_moves_test.cpp`, `state_exec_router_test.cpp`, `state_exec_intrinsics_test.cpp`,
    `exec_pool_test.cpp`, `ariadne_runtime_test.cpp`, `test_pycvc_exec_pool.py`;
  - the bench: `mt.isolated_spawn`, `mt.ariadne_docs`' `CVC_BENCH_SPAWN_GROUPS`, its
    `GATE_GUARDS` entry and its test, the gates CTest's pin (`state_exec_bench_gates.cmake`);
    CI: `SAN_REQUIRED_S3B` in every sanitizer leg and `mt.isolated_spawn` in `SAN_BENCH` (S3b.8);
  - docs (S3b.9): this document, [`ARIADNE.md`](ARIADNE.md), [`ARIADNE_SPEC.md`](ARIADNE_SPEC.md)
    (11.6, the DSL's `spawn-isolated`), [`APP_API.md`](APP_API.md),
    [`STATE_EXEC_DEVELOPER_GUIDE.md`](STATE_EXEC_DEVELOPER_GUIDE.md),
    [`STATE_EXEC_BENCH.md`](STATE_EXEC_BENCH.md), [`TESTING.md`](TESTING.md) and
    `bindings/pycvc/README.md`.
- **Tests:** IS-3, IS-4, IS-5, IS-8, IS-10, AR-6, SI-1 to SI-5, SS-1, RT-2, KO-4 and MV-1 (S3.md
  section 4; 8.5, 8.6), and the implementers' own beside them (8.5).
- **Exit:** these pass; with no spawn set, `spawn-isolated` gives the same results and step counts
  as with one (SI-1), and with no spawn set, no action group and no prefix the router is never
  consulted (RT-1); step counts are those before S3b (section 5), at the default and at
  `CVC_EXEC_SLICE_STEPS=256`; the sanitizer legs are clean with `SAN_REQUIRED_S3B` found; the S3b
  gates (6.3) pass or are recorded as no verdict with the owner's agreement.

**Locks across Stages 1-3** ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) L4, about 1 week per
stage).
- Stage 1: a lock home per group over the app's lock manager, the spawn context (on one scheduler
  since the locks track's L1b) in groups.
- Stage 2: `wake(g)` after lock posts and the teardown's order, with LG-1, LG-2, LG-6 and LG-7
  (S2a, built: a cross-group grant to an idle attached group wakes it); cross-group
  `set-priority` (LG-4), `best_runnable` and the pool weights (LG-5), `worker_class` (S2c,
  S2-Q13).
- Stage 3: `adopt` renames a holder's lock record, through the lock protocol's `move`, which is
  specified, proved and model-checked first; `group_scheduler_ref` forwards `locks()` and the
  priority virtuals (`set_priority`, `get_priority`, `set_priority_checked`, `get_priority_as`,
  `set_priority_floor`, `policy`), so a movable process's `set-priority` and `get-priority`
  reach its group's scheduler.
- **Tests:** LG-1 to LG-7. **Exit:** each stage's gate, plus `mt.groups.locks` and
  `prio.groups_weighted` in Stage 2, and `mt.groups.locks.isolated` recorded in Stage 3.

**Stage S: slices** (built in `perf/threaded-ss`). This design estimated 1-2 engineer-weeks; the
plan (`threaded-impl/S2.md`, SS), from reading the code, 11-14 engineer-days. A spike (SS.0) first
showed the gain: 46% fewer ns/step at 256 (4.4).
- **Files:**
  - `async_scheduler.h`/`.cpp`: `set_slice` (`set_slice_steps`, `set_slice_seconds`),
    `slice_steps()` and `slice_seconds()`; the tree's
    settings (`refresh_slice`) and `CVC_EXEC_SLICE_STEPS`; `run_loop` taking `step_once` at 1 and
    `step_run` above it; the run in `execute_process_step` behind `max_run > 1`, its limits in
    `continue_run`; the run's CPU charge, and its seconds split by kind;
  - `process.h`: `charge_cpu_time(seconds, steps)`, the scaled cap; `evaluator.h`:
    `add_step_time(kind, seconds)`;
  - `process_table.h`, `process.cpp`: `begin_run`, `end_run` and `preempted`, raised in the
    enqueue;
  - `exec_group.h`/`.cpp`: `options::slice_steps` and `slice_seconds`;
  - not changed: `scheduler_base.h` and the sync scheduler;
  - `state_exec_groups_test.cpp`: `Groups.OC01` pins `slice_steps` 1, since it asserts round
    robin's completion order;
  - the bench: `sched.single.*`'s `slice_steps` key (`state_exec_bench.cpp`; 1 by default, smoke 1
    and 256);
  - docs: this document and [`STATE_EXEC_DEVELOPER_GUIDE.md`](STATE_EXEC_DEVELOPER_GUIDE.md).
- **Tests:** SL-1 to SL-10 (8.10); the async suite at `slice_steps` 1, and at
  `CVC_EXEC_SLICE_STEPS=256` with the cases that assume per-step interleaving tagged.
- **Exit:** with `slice_steps` unset (1), behaviour and step counts are today's exactly (SL-1); the
  Stage S gate (6.3).
- **Risk:** low.

**Stage 4: several threads inside one group** (8-12 weeks, high risk). Only on evidence: Stage 2-3
benchmarks or user reports showing a single group that is DSL-bound and cannot be split. It gets
its own design review, starting from section 4.16.

**Stage M: moving programs between hosts** (3-4 weeks, scheduled last; it needs Stage 0 and the
locks track's L1-L3, hardened, and no groups).
- **Files:**
  - `exec_coordinator.*`: `migrate` ships `encode_process`, waits for the target's acknowledgement,
    then kills its copy; it refuses a lock holder unless asked to release its locks, checked and
    released in the paused control entry (locks L7); control messages for a moved pid answer with
    its new place;
  - `state_value_codec.*`: the inbox, watches and pending signals; `priority_floor`; held lock
    leases (locks L7);
  - `state_change_journal.h`, `state_cluster_shard.cpp`: lock fencing (locks L7).
- **Tests:** MG-1 to MG-6.
- **Exit:** a program moved mid-run between two hosts on loopback ends as an unmoved run does, with
  its inbox, watches, signal handlers and pending signals.
- **Risk:** medium. Pids and leases across hosts, and a host failing mid-move.

## 8. The test list

Unless a case says otherwise, cases run on Windows (MSVC) and Linux (gcc). The TS cases also run on
Linux clang. Each stage turns its cases into gtest and pytest cases with these IDs.

### 8.1 Hazards (HZ, Stage 0)

| ID | Situation | Result |
|---|---|---|
| HZ-1 | `(set-attr ValueError.__cls_dict__ "init" (lambda (self m) self))` | `TypeError`, "built-in class is read-only"; a later `(ValueError "v")` is unaffected |
| HZ-2 | the same on a user class derived from `ValueError` | works, as today |
| HZ-3 | `(begin (set l (list 1 2)) (state-data-set "k" l) (set-nth l 0 9) (state-data-get "k"))` | `(1 2)` |
| HZ-4 | `(state-data-set "k" (list 1 (lambda (x) x)))`; the same with a generator, a native and a future nested in a dict | `runtime_error` naming the kind for each; the node is unchanged |
| HZ-5 | `state-delete` of a node while a sibling has expired but not been swept | only the node is gone |
| HZ-6 | one thread loops `state-delete` and re-create of a node while another `state-get`s its siblings (ASan, TSan) | no use after free, no race |
| HZ-7 | a chrooted process calls `state-watch`; then a process is submitted | its settings are read from the host's watch root |
| HZ-8 | `(fork)` in a pycvc program and in an Ariadne action | the running process forks: both continue, with 0 and the child's pid; the child has the parent's `owner`; `kill_owner` reaps it. `kill_owner` exists on the async scheduler only, so the reaping half is checked there, under pycvc's `Exec` and Ariadne's app scheduler (both schedulers' fork is covered by `LocksReview.ForkInAStepReturnsZeroInTheChild` and `Locks.LW06_Fork`). As built in Stage 0, the Ariadne case's teardown reaped the forked child and left the action's own process in the table, killed with `owner_reaped`; S1-Q8 decided that teardown reaps it too, and Stage 1b reworked the case (`AriadneHazards.HZ08_ForkedChildKeepsOwnerAndTeardownReapsIt`): after teardown the forked child and the action's own process are both gone |
| HZ-9 | `exec_coordinator` control messages on a bus thread while the scheduler runs (TSan) | no race; the commands apply between steps |
| HZ-10 | `mt.multi_exec` at 8 threads under TSan | clean |
| HZ-11 | two `pycvc.Exec`s on two Python threads, raising and catching built-in exceptions and using `state-data-set` (Linux TSan) | correct results, clean |
| HZ-12 | `print` from 8 schedulers on 8 threads, 1000 lines each | every line whole |
| HZ-13 | a future awaited twice (`finish_async_call` reached twice) | one charge, one result |
| HZ-14 | `stop()` from another thread during `run()` on both schedulers (TSan) | clean; run returns |

### 8.2 Groups and the fork-join pool (GR, Stage 1)

As built in Stage 1a: the gtest cases are `Groups.<ID>_<Name>` in `state_exec_groups_test.cpp`
(GR-5's pycvc half, PO-1 and FF-3's pycvc half are in `test_pycvc_exec_pool.py`, KO-1 and KO-2 in
`state_exec_async_test.cpp`). Oracles that compare step counts run with
`state_exec.async_steps_per_cpu_ms` at 0, so an async call is charged a fixed step and no CPU
time. Timing assertions are one-sided, with generous ceilings; no name says "Stress".

| ID | Situation | Result |
|---|---|---|
| GR-1 | **The oracle** (`GR01_EveryGroupEqualsItsSoloRun`). G groups (2, 8, 32) x M processes mixing fib, exception loops, cycle-making closures, `set-attr` on own dicts, `state-set`/`get`/`delete` under the group's prefix, in-group `msg-send`/`msg-recv` with broadcast, fork, spawn (through `make_spawn_context`), and `await` on inline-executor kernels. Each group run alone on one thread with steps-only budgets, then all on the pool at threads 1, 2, 4, 8, 16 (the effective count printed) | every group's per-process results, step counts, exit statuses and registry's `tracked_objects()` after a final collection equal its solo run (time limits excluded). With workers, some pump ran on one (`stats().worker_pumps`; GR-2 and GR-3 too) |
| GR-2 | GR-1 with `CVC_EXEC_FORCE_MOVE` and seeded random pump budgets, the solo runs given the same budgets (`GR02_ForcedMovesAndRandomBudgets`) | the same |
| GR-3 | GR-1 with host-affinity groups mixed in, every third, each recording its native's thread (`GR03_HostAffinityGroupsStayOnTheCaller`) | the same; every pump of a host-affinity group, and every call of its native, ran on the caller's thread |
| GR-4 | a cycle made in group A, whose process then parks, while B on another thread collects (`GR04_ACycleBelongsToItsGroup`) | B's collections and registry never see it; A's registry tracks it and, once A's process ends, frees it |
| GR-5 | a group destroyed after its last process, with cycles through its global env (`GR05_ARegistryDiesWithItsGroup`); an `Exec` run from 100 short-lived Python threads, each making cycles (`test_gr05_exec_from_short_lived_threads`) | its registry and every cycle in it freed (weak observers); the `Exec`'s `tracked_objects()` stays bounded, and the ASan leg finds no leak |
| GR-6 | `math.random` with a fixed seed in a group pumped by a different worker every pump (`GR06_ARandomStreamFollowsItsGroup`) | the stream equals a one-thread run's |
| GR-7 | pids from 8 groups and the app scheduler on one pool, submitted in turn and spawned during the pumps (`GR07_PidsAreUniqueAcrossGroups`) | unique app-wide, increasing within each group (narrowed from "increasing app-wide": one source gives pids in creation order, and a group sees only its own) |
| GR-8 | `pump_all` of 16 groups each with 0.1 s of work, threads 4, frame deadline 0.1 s (`GR08_TheFrameDeadlineBoundsAFrame`) | the groups that did not start count in `stats().skipped` and go first next frame; the frame's time is printed, under a generous ceiling |
| GR-9 | last-pump durations injected (`set_last_pump_for_test`) under 100 us in total, then above (`GR09_SmallFramesWakeNoHelper`) | no helper woken (`stats().helper_wakes` 0); then helpers woken |
| GR-10 | a `host_only` and a `host_proxied` native installed by kind in a worker-pumped group (`GR10_HostOnlyAndHostProxiedNatives`) | NameError; the `host_proxied` native runs on the caller's thread, outside any pump, and the process resumes at the group's next pump; at threads 0 it runs inline |
| GR-11 | a `host_proxied` native called inside a generator body on a worker (`GR11_AProxiedCallInAGeneratorBlocksItsWorker`) | blocks that worker until the caller runs it during the join; the frame completes, under a generous ceiling; pumped by the caller, it runs inline |
| GR-12 | `pump_hook_for_test` throws a C++ exception from one group's pump, on a worker and on the caller (`GR12_AnExceptionEscapingAPumpFailsOnlyItsGroup`) | that group in `failed_groups()`, its processes killed with "internal error", `pump_all` does not throw; other groups equal their solo runs |
| RX-1 | a bare scheduler on a `boost::thread` leaves a cycle and the thread ends, with and without `collect_cycles_at_thread_exit()` (`RX01_AnOptedInThreadsCyclesAreCollectedWhenItEnds`; S1-Q3) | with it the cycle's weak observer has expired after the join, without it not; the ASan leg finds no leak |
| RX-2 | on a bare scheduler with `set_cycle_registry`, `kill(pid)` from the host thread between pumps (`RX02_AHostKillNotesTheSchedulersRegistry`) | that registry's exit is pending, not the thread's or a registry bound around the kill |
| RX-3 | one scheduler stepped through `cvc::pump_exec_frame`, `sync_run`, `sync_step` and `restore` (`RX03_EveryDriverTracksIntoTheSchedulersRegistry`) | every new cycle is in its registry; the thread's own gains nothing |
| PO-1 | `Exec.run` pumping on thread A; raw calls and `register_fn` from thread B (`test_po01_raw_call_while_another_thread_pumps`; S1-Q4) | `RuntimeError` with S1-Q4's text; `set_priority` across the quiesce works; after `run()` the raw call works; `stop()` and `is_running()` work throughout; `run` still releases the GIL |
| PO-2 | the pump owner (`PO02_TheOwnerRule`) | a scope nests on one thread; another thread's is refused while one is held; a sync scheduler pumped from successive threads works |
| FF-1 | a threaded future of scheduler A awaited from B, through `await`, `await-all` and `msg-recv` (`FF01_AnotherSchedulersFutureRaises`; S1-Q2) | `RuntimeError` with S1-Q2's text at once; A's call list untouched, and A's own await gets the value |
| FF-2 | an inline future awaited from another scheduler (`FF02_AnInlineFutureIsAValue`) | its value |
| FF-3 | `Exec` B awaiting `Exec` A's threaded future (`test_ff03_future_across_execs_raises`); Stage 1b's init case, a new one beside an unchanged HZ-13 (`AriadneHazards.FF03_InitLaneRunsProviderCallsOnItsOwnHost`): a provider registering on `*ictx.host`, from `init:`, awaits a future twice and calls the function once | raises at once instead of waiting to its idle limit; the init lane gives `(21 21 6)`, its providers saw a host that is neither null, nor the app's, nor one that parks, and `(budget-usage)` in init's process counts its 2 calls, a step each at least |
| GL-1 | a holder in group A and a waiter in group B on one key, at threads 0 (single manager) and 4 (shared) (`GL01_TwoGroupsExcludeOneKey`; S1-Q1) | B waits; once A releases, B is granted at its next pump |
| GL-2 | group B destroyed with a waiter while A holds; `teardown_hook_for_test` releases A between B's port close and its kills (`GL02_TeardownClosesThePortBeforeItsKills`) | B's waiter's kill releases the grant, and group C's waiter is granted |
| KO-1 | the step rate's publication during `kill_owner` fires a tree slot that reaps one of the owner's processes and submits another (`AsyncScheduler.KO01_KillOwnerSurvivesSlotsThatReapAndSubmit`) | every process of the owner alive at the call is killed; the count is right |
| KO-2 | one kill throws (`AsyncScheduler.KO02_AThrowingKillDoesNotStopTheRest`) | the others are still killed; the first throw propagates |
| RB-1 | two groups alternate on one thread, then with `CVC_EXEC_FORCE_MOVE`, making closures from one lambda form with equal atom bodies (`RB01_ClosureBodiesAreNotSharedAcrossGroups`) | each group's body lists are its own |
| AS-1 | one `value_t` with a quoted literal executed into two groups (`AS01_ASharedAstIsCopied`) | one mutates its literal; the other, and the host's AST, see the original |
| BF-1 | an env-less top-level `set` of a builtin's name in group A (`BF01_TheFrozenBaseIsShared`, `BF01a_TheFrozenScopeRefusesASet`) | group B does not see it; the frozen scope keeps the builtin and refuses a `set` |
| OC-1 | `on_complete` in a worker-pumped and a caller-pumped group, one throwing (`OC01_OnCompleteRunsOnTheCallerAfterTheJoin`) | the worker-pumped group's run on the caller after the join, in completion order, the throw rethrown after the others ran; the caller-pumped group's run inline |
| PA-1 | two threads call `pump_all` on one pool with disjoint groups, one making a `host_proxied` call (`PA01_TwoCallersShareThePool`; S1-Q11) | both finish; each caller services only its own queue; a group given to both asserts in debug builds |

The pool's implementer added `exec_pool_test.cpp` (`CpuPlacement`, `ExecPool`, `ExecGroup`,
`AppExecPool`: clamps, order, the helper wake, deadlines, failures, `on_complete`, install by kind,
the AST copy, the teardown hook, the app's pool and its lock mode, `exec_pump_frame`, the shared
pid source), and with the R1-mid fixes: single-manager groups kept on the caller, a busy group 0
not starving frame groups, `wants_pump` counting a frame-waiter, threaded callbacks after the join
with their registry, the default owner, deterministic group 0, failed groups per caller, and
`ExecGroupDeathTest.DestroyedFromInsideItsOwnPumpAborts`. `state_exec_async_calls_test.cpp` has
`AsyncCalls.AwaitAllRefusesAForeignFutureBeforeItWaits` and
`AsyncCalls.AFutureOfAGoneSchedulerRaisesAtItsAddress` (the serial check). pycvc's
`test_pycvc_exec.py` covers `ExecPool`'s order, async functions, first failure, idle limit
(frame-yielding programs kept alive), default size and `close()`, and `Exec.collect_cycles()`;
`test_pycvc_state_exec_locks.py` covers the pump owner on the raw pump calls and `run()` holding
it until it returns.

### 8.3 Continuous pool and wakeups (PL, Stage 2)

| ID | Situation | Result |
|---|---|---|
| PL-1 | the state word model: a post during release, a release during a post, two posts at once, in all orders (exhaustive, 2-3 actors) | no lost wake, no double queueing |
| PL-2 | the eventcount: a post between a worker's last look and its sleep, fuzzed 10^6 times | the worker wakes every time |
| PL-3 | everything parked; a host thread posts a message | the receiver runs within 1 ms |
| PL-4 | a group with a 5 ms sleeper and nothing else | it is pumped within 1 ms of the deadline; no worker spins meanwhile |
| PL-5 | one CPU-heavy group and one latency-sensitive group on one thread | the light group's wake-to-run latency stays under one slice (virtual time) |
| PL-6 | `post_control` kill from a host thread while the target's group pumps | the target takes at most one more step; `(kill p)` from a same-owner program in another group returns `#t` and the same holds |
| PL-7 | a program kills a pid in another owner's group | `#f`, nothing happens |
| PL-8 | `kill_owner` with the owner's processes in 4 groups, then the host frees the contexts (ASan) | every group acknowledged first; no use after free |
| PL-9 | a worker blocked 100 ms in an inline kernel | other groups keep running; the long-step monitor logs it |
| PL-10 | `~exec_pool` with 8 busy workers (ASan) | joins; no leak, no use after free |

As built in S2a (`threaded-impl/S2.md` section 4, which narrows the cases above against wall-clock
assertions): PL-1 is the state-word model (4.4), with hosts, the attaching thread and a liveness
check besides the posters and workers; PL-3, PL-4 and PL-5 record their latencies and assert
counts (PL-4's "no worker spins" is `pool_stats::empty_wakes` 0; PL-5 counts the light group's
pumps against the heavy one's); PL-6 to PL-8 are S2b's (8.4, as built). S2a adds CT-1 (attached
groups at threads 0 to 8 equal their solo runs), CT-2 (teardown during continuous pumps), CT-3 (host bodies and the
token), CT-4 (caller-only groups stay on their thread), ST-3 (group churn with kernels in flight)
and RA-1 (a post ends `ExecPool.run_all`'s batch wait), in `exec_pool_test`,
`state_exec_groups_test` and pycvc's `test_pycvc_exec_pool.py`.

### 8.4 Messaging across groups (MS, Stage 2)

| ID | Situation | Result |
|---|---|---|
| MS-1 | a send from group S to a channel homed at H with a waiter in H | delivered once at H's next drain |
| MS-2 | a send to H with no waiter, then a receive in H | the receive takes it from H's pending FIFO |
| MS-3 | a receive in R on a channel homed at H, then a send from S | delivered to R once |
| MS-4 | a broadcast at H with waiters in H, R1 and R2 | all three get it; each envelope is its own |
| MS-5 | a delivery to R in flight when R's timed wait expires | R raises or returns its timeout; the message is requeued at H; the next receiver gets it |
| MS-6 | the same when R's process is killed, or reaped | requeued, not lost |
| MS-7 | 8 groups x 1000 messages each to one channel | FIFO per sender group; none lost; none duplicated |
| MS-8 | an app-global key sent from a document group | homed at group 0; a receiver there gets it |
| MS-9 | a `#` tick channel in a document group | local; the host's posts reach the group |
| MS-10 | H's ingress at its cap | the sender's `msg-send` returns `{status: "error", reason: "ingress full"}`; `post_message` returns false |
| MS-11 | `msg-pending` on a remote-homed key | the home's count, at most one run loop of the home stale; 0 for a closed home and for a `#` key |
| MS-12 | **Semantics matrix**: for {same group, home remote, receiver remote, both remote} x {waiter present or absent, broadcast to M waiters, timed receive expiring with a message in flight, waiter killed, pending cap, chroot-resolved key, future channel}; deterministic mode | every outcome equals the single-group outcome, except the documented requeue order |

As built in S2b (`threaded-impl/S2.md` section 4, narrowed against wall-clock assertions: counts
and outcomes, with 60 s ceilings only as hang guards), in `state_exec_router_test`, suite `Router`:
`MS01_ASendReachesAWaiterAtItsHomeOnce`, `MS02_ASendWithNoWaiterIsTakenFromTheHomesQueue`,
`MS03_AReceiveElsewhereThenASendIsDeliveredOnce`,
`MS04_ABroadcastReachesThreeGroupsEachWithItsOwnEnvelope`,
`MS05_ATimedWaitExpiringWithADeliveryInFlight`, `MS06_AKilledOrReapedWaiterRequeues`,
`MS07_EightGroupsSendingToOneKeyKeepFifoPerSender` (fork-join and continuous, threads 1, 2 and 4),
`MS07b_FifoPerSenderHoldsAcrossItsHomesTeardown` (S2b.0a), `MS08_AnAppGlobalKeyIsHomedAtGroupZero`
(with group 0 drained for a routed entry, and an island keeping its own key),
`MS09_AHashKeyStaysInTheGroupThatResolvesIt`, `MS10_AFullIngressRefusesSendsAndPosts` and
`MS12_SemanticsMatrix` (its columns also a hand-built future, broadcasts with every copy stale and
with one taken, a local taker with a stale remote copy, and a tracked broadcast whose home is torn
down; each cell checks that the protocol posted what it should, so a remote cell cannot pass by
delivering locally). MS-11 moved to S2c and is built there (`MS11_RemotePendingIsAtMostAPumpStale`:
a reader in another group sees 0 before the home drained the sends, then each count the home
published at its pumps, never one it has not published, and with group 0 alone the router is
never consulted), with S2c's `RouterS2cR` cases beside it (pending counts published at each pump,
keys pending before the router turned on, one group publishing nothing, a reader on a pool) and
`RouterF2`'s (group 0's counts published when the router turns on, and after `kill_owner`'s
drains). The same suite has PL-6..PL-8 (`PL06_ControlAcrossGroups`, `PL07_AnotherOwnersPid`,
`PL08_KillOwnerIsAcknowledged`), `KO03_KillOwnerSurvivesADyingGroup`, `RT01_OneGroupNeverRoutes`,
`DT03_DeterministicEqualsThreaded` and `DT04_CrossGroupOrderRepeats`; ST-1 and ST-2 are
`state_exec_stress_test`'s `RandomPrograms.ST01_SixteenGroupsLoseAndDuplicateNothing` and
`ST02_TheSameUnderFuzzSeeds` (8.8). The implementers' own cases, in the same binary:
`RouterInterfaces.*` (the handle, the longest prefix, a forward past closed homes), `RouterR.*`
(the ordered ingress, the throw rule, the destructor's bounce, the cap, per-pid delivery,
requeues, broadcast tracking, a torn-down home's forward and adopted tracker, islands, the cache's
epoch, the directory and the publish following a process, a second `leave_router`),
`ExecDirectory.*`, `PublishedInfo.*`, `OwnerRule.*`, `PoolKillOwner.*` and
`GroupZeroDriver.AFrameSkipsGroupZeroWhileAnotherThreadHoldsIt`. Ariadne's are
`AriadneRouter.S2b6_*` (`ariadne_runtime_test`: a `/` channel between group 0 and a document's
group, group 0 with no live process still delivering, a moved document still receiving, a drain
skipping a group 0 another thread holds) and
`AriadneRouterHost.S2b6_AHostPostToGroupZeroReachesAnIsolatedDocument` (`ariadne_host_test`); pycvc's, OW-1 (`test_ow01_pooled_execs_have_owners`) and the S2b.7 cases of
`test_pycvc_exec_pool.py`. The router protocol's model (`tools/locks_model/router.py`, S2-Q15) runs
its quick suite in CTest (`state_exec_router_model_test`) and its deep one in `locks-deep.yml`.

### 8.5 Isolated spawns and moves (IS, Stage 3)

| ID | Situation | Result |
|---|---|---|
| IS-1 | an Ariadne action `spawn`s a child that `msg-send`s on a document channel and `state-set`s (Stage 1); Stage 1b's IS-1b, the same in an isolated document's group under `CVC_EXEC_FORCE_MOVE`, so workers pump it (`SpawnContext.IS01b_InAnIsolatedDocument`) | the message reaches a resident; the write lands under the document's prefix; `kill_owner` reaps the child. In IS-1b also: a worker pumped the group, the child is in the group and not in group 0, nothing is written outside the prefix, and the group goes with the document |
| IS-2 | a pycvc program `spawn`s a child that calls a registered Python function (Stage 1; Stage 1a re-runs it in a pooled `Exec`, `test_is02_in_a_pooled_exec`) | the child calls it; the parent's top-level definitions persist across `run()`, and in a pooled `Exec` across its programs |
| IS-3 | `(spawn-isolated "fib" ... (list 1 2))` from a parent whose owner has an attached spawn set (S3b: `Groups.IS03_SpawnIsolated`) | runs in a spawn group on another thread than the test's (thread ids); `args` is a copy (the parent's later append and `set-nth` unseen); it reports by message; its ring row says terminated, with its name, owner and parent |
| IS-4 | `spawn-isolated` with an argument holding a closure, nested in a list and in a dict (`Groups.IS04_AClosureInArgs`) | `RuntimeError` naming the closure and where it is nested; no child; no pid drawn; no directory entry; the set's groups spawned and refused nothing |
| IS-5 | 32 isolated children of one owner, threads 8, a set of 8, all alive until the last is placed (`Groups.IS05_ThirtyTwoChildren`) | all 8 groups used; at most 4 children per group (counts); every child in a set group |
| IS-6 | moving a ready isolated process every 10 pumps (`CVC_EXEC_FORCE_PROCESS_MOVE`; S3c: `Moves.IS06_ForcedMoves`, a set of 4 at threads 4, 0 and deterministic mode, with `force_process_move` and `force_move` both on) | its results, step count, pid, inbox, signal handlers and budgets equal an unmoved run |
| IS-7 | a move of a parked process, one with a call in flight, one with a watch, one sharing an env (S3c: `Moves.IS07_RefusedMovesThroughThePool`, through `pool.move`, per drive and at threads 0; also one to a group outside its set) | refused (`move` returns false); the process is unaffected |
| IS-8 | a movable `spawn-isolated` child (`spawn_flags{movable}`) moved between two set groups, each pumped by a thread of its own, through S3a's `move` control (`Moves.IS08_MovedCallsAreServedByTheTarget`, S3b) | its intrinsic calls, an async call (the per-call host form), `await` of a future made after the move, `with-lock`, `set-priority` and `get-priority` are served by the target group only (thread ids, the resolved scheduler, the kernel calls' owner; TSan) |
| IS-9 | the isolation walk on a process holding a list another process also holds | refused |
| IS-10 | the owner's document is torn down with children in 4 spawn groups (`SpawnContext.IS10_TeardownWithChildrenInFourSpawnGroups`, S3b) | `pool.kill_owner` acknowledged; the children gone before the contexts are freed (ASan) |

As built in S3b (`threaded-impl/S3.md` section 4: counts and outcomes, no wall-clock assertion;
the cells that count threads are skipped with no workers and set
`state_exec.locks.threading=shared`). A parent there is a process in a group whose channel prefix
is its own name and chroot (a document group's shape), so its children's messages reach it (4.15,
"Messaging"). Besides IS-3, IS-4, IS-5, IS-8 and IS-10 above, in S3.md section 4's names:
- `state_exec_groups_test`: `Groups.SI01_NoSpawnSetSameResults` (one program with a set of 3 and
  with none: equal results and steps, parent's and each child's; with none, the children in the
  parent's group and the fallback noted), `SI02_DeterministicPlacement` (two deterministic runs:
  equal pids, placement, steps and result), `SI03_InspectOfAnIsolatedChild` (`inspect` of a live
  child gives its published row, of an ended one the set's), `SI04_AtThreadsZero` (a set at
  threads 0: every child on the host thread; results and steps equal threads 4's),
  `SI05_PlainSpawnFromAMovableParent` (a movable parent `spawn`s, is moved, then reaped: the plain
  child runs on and is served in the old group; ASan, TSan) and
  `SS01_ASetDestroyedDuringASpawnBurst` (each spawn of 4 parents' burst placed and later killed,
  or refused with `RuntimeError`; the gate's count back to 0; ASan, TSan);
- `state_exec_moves_test`: `Moves.MV01_MovableOnlyWithoutAHook` (`make_spawn_context` with an
  `after_register`: children not movable and the move refused; with none, or with
  `spawn_flags{movable}`: movable and adopted);
- `state_exec_router_test`: `Router.RT02_AGroupZeroParentMeetsItsChild` (a group-0 parent with no
  prefix and its spawn-group child exchange messages both ways; the router on while the set
  lives) and `Router.KO04_KillOwnerDuringSpawnsAndMoves` (`pool.kill_owner` during a spawn burst
  and moves between set groups: it returns, and no child is live, queued or made after it).

The implementers' own, beside them: `IsolatedSpawn.*` and `SpawnContext.S3b_*`
(`state_exec_intrinsics_test`: the fallback and its copy, `args` unbound without it, the closure
refusal, the argument checks, a child's own account, the frozen default base and the movable rule,
a plain child of a forwarder, the foreign-future check through `resolved()`, `make_movable`'s
rebind, the per-call async function); `Groups.S3bI_*` (the set's request, the owned fallback,
`inspect` of a row published elsewhere, a `host_proxied` wrapper following the pumping group, the
verify pump hook); `SpawnSet.*` (`exec_pool_test`: construction and peers, one set per owner,
placement, refusals, the ended ring's last 1024, each drive, `retire`, a teardown that ends only
its own groups' children, a placement racing the teardown); `PoolKillOwnerGate.*`
(`state_exec_router_test`: a spawn entry at an undriven group or listed after the read refused, a
throw reopening the gate, two calls nesting, the 10 s bound, a refused call never closing it);
`AriadneIsolatedDocs.S3bA_*` (`ariadne_runtime_test`, 4.12's spawn set); pycvc's `test_s3by_*`
(`test_pycvc_exec_pool.py`, 4.12's spawn sets for pooled `Exec`s). The cases in `SAN_REQUIRED_S3B`
are required lines in every sanitizer leg, with `mt.isolated_spawn`'s point.

### 8.6 Hosts (AR)

| ID | Stage | Situation | Result |
|---|---|---|---|
| AR-1 | 1b | the Ariadne host and runtime suites with `CVC_EXEC_THREADS=auto` and no document opted in (CTest `ariadne_runtime_test_threads_auto`, `ariadne_host_test_threads_auto`, `AppLockManager.*` filtered out); and three documents in group 0 at threads `auto` running an `init:` script, tick residents, actions, a spawned child and an await through `drain_begin` / `exec_pump_frame` / `drain_end` (`AriadneFrames.AR01_NoDocumentOptedInStaysOnTheFrameThread`) | both suites pass; an `any` probe native in every lane ran on the frame thread only, and the app's pool counted no worker pump (`pool_stats::worker_pumps`) |
| AR-2 | 1b | 3 documents in group 0 via `drain_begin` / `exec_pump_frame` / `drain_end`; an action `(await (slow-op-async))` whose call ends between two Runtimes' `drain_end`s (`AriadneFrames.AR02_ThreeDocumentsInGroupZeroPumpOnceAFrame`) | resumes exactly one frame later, at the next frame's pump, not in a later `drain_end` of its frame; another component's `(await #f)` loop advances once a frame |
| AR-3 | 1b | 4 eligible isolated documents, each with a busy resident, threads 4 (`AriadneFrames.AR03_IsolatedDocumentsRunOnWorkers`) | residents step on at least two threads and workers pump; no frame begins inside a `pump_all` (the test renders between pumps itself, so that check cannot fail: the real latch is render's debug assertion, compiled out of Release builds); a quick action completes in its drain, or in the next frame when the frame's deadline skipped its group (4.10: a Debug build on a 3-core runner, 2 workers and the caller for 4 busy groups); one document's `ps` lists none of the others' processes, and its `inspect` and `kill` of another's pid are refused; pids are unique |
| AR-3b | 1b | an isolated `any` document at threads 4 under `CVC_EXEC_FORCE_MOVE`: an AppRuntime async verb with a done channel, a stream opened, posted to from a producer thread and closed, and a request to the suite's local HTTP server, each call held at a gate (`AriadneFrames.AR03b_ProvidersPostToTheirGroup`; required in both TSan legs) | each call is tracked by the document's group, never group 0; the done message, the stream's `live` and `closed` and the producer's seq reach a resident in the group; group 0's ingress count does not move across the action (`ingress_posts_for_test`), and it holds no message; a worker pumped the group, and an `any` probe in the action ran off the frame thread |
| AR-4 | 1a | `pycvc.ExecPool(app, threads=8).run_all` of 64 fib programs; the same with a Python native; `fresh_env=True` (`test_ar04_run_all`) | correct results; with the native, at most one Python call at a time (a counter in the native); a fresh env per program. Scaling is recorded by the bench (`mt.groups`), not asserted |
| AR-5 | 3 | an isolated `any` document with `parallel_actions: 4`, 8 actions in one frame, beside a local mount's action and a sandboxed mount's (`AriadneFrames.AR05_ParallelActions`, S3d) | ran on at least two threads (skipped with no workers); each completed in its drain; host-proxied verbs ran on the frame's thread; mount-scoped and sandboxed actions ran in the document's group |
| AR-6 | 3 | a pooled pycvc `Exec`'s program (`ExecPool(spawn_groups=k)`) spawning 8 isolated children that report by message, through `ExecPool.run` and through `run_all` (`test_pycvc_exec_pool.py::test_ar06_isolated_children`, S3b; S3-Q13: a plain `Exec` falls back) | correct; children on at least two threads; the parent wakes on each message; no idle-timeout kill (TSan leg) |
| CM-1..CM-12 | 2 | `ExecPool(..., mode="continuous")` (S2-Q6's follow-up; `test_pycvc_exec_pool.py::test_cm01_*`..`test_cm12_*`, at threads 0 and 2 where it matters): the `mode` argument; results in program order with per-`Exec` definitions; errors equal to fork-join's; the idle rule by its looks alone; every kind of end, and `close()` from another thread, waking the batch with the beat at an hour (`CVC_PYCVC_TEST_POOL_BEAT_MS`); `close()` from inside; Python functions and frames; spawn sets; a group-0 key; `host_waits`; a fork-join and a continuous pool sharing one app's pool | the same results and errors as fork-join; no hang (a lost wake would hang its case) |
| AR-7 | 2 | `exec_coordinator` with a pool attached: 16 local jobs (`Coordinator.AR07_JobsInJobGroups`, S2c: node id `node-A`, threads 2 and 0, 8 jobs from the test thread and 8 from another thread at once; `Coordinator.S2cAR07b_AJobMidMoveIsListedOnce` beside it, and the `CoordinatorPool` suite) | each in a job group (not group 0, owner `coordinator:node-A`, at most max(1, threads) groups); results correct; `ps_all` lists a job parked in `msg-recv`; `migrate` refused by name and counted; a kill control message on another thread kills the parked job (TSan-clean); `service_jobs` reaps every job; `detach_pool` leaves no job group |

As built in Stage 1b: the Ariadne cases are in `ariadne_runtime_test.cpp` (the section's own at its
end, under `// --- Stage 1b Ariadne (td 8.2) ---`; HZ-8's rework beside HZ-8), and PIN-1 is in
`state_lifetime_stress_test.cpp`. All of them and HZ-8 are required lines in every sanitizer leg
(`SAN_REQUIRED_S1B`), and so are the implementers' cases below in `ariadne_runtime_test` and
`state_exec_async_calls_test` (`ExecPool.AForceMovedCallEndsAtItsDeadline` is in Stage 1a's list).
Beside the rows above:

| ID | Situation | Result |
|---|---|---|
| SP-1 | a resident's chroot is unlinked (`state::removeChild`), then it spawns a child that writes (`SpawnContext.SP01_AChildOfADeletedChrootWritesTheDetachedNode`; S1.10, 4.15) | the write lands in the detached node the resident's context holds; no node is made at the old path |
| EL-1 | with `isolate_documents` on, documents breaking each rule of S1-Q6 (no `channels:` block, `lint: channels: warn`, a `global: true` channel, a writable hole leaving the prefix, a static `/` reference in a button's `on_click`, the empty prefix, oidc), and eligible ones (plain, a writable hole inside, a read-only hole leaving, a thread-affine prefix declared under and above, a `host_only` native in the env) (`AriadneFrames.EL01_IneligibleDocumentsStayInGroupZero`) | each ineligible one stays in group 0 with a reason, logged once over its frames (read through `system.log_output`; not checked in a log4cplus build); the `/` reason names the channel; each eligible one gets a group, `host` for the declarations and the native, else `any` |
| PIN-1 | modelled on Stage 0's `ContextRootPinsReleaseTheChrootFirst` (`StateLifetime.UriStateChainsReleaseTheLeafFirst`, `StateLifetime.StreamDescriptorPinsReleaseTheLeafFirst`) | a `destroyed()` slot on the leaf sees its ancestors alive |

The implementers' own cases, beside the code's existing tests:
- `ariadne_runtime_test.cpp`: `AriadneScheduler.DrainEndDoesNotPumpAgainAfterAFramePump`;
  `AriadneIsolatedDocs.ProvidersAreInstalledByTheirKind` (an `any` native on a worker, a
  `host_proxied` one on the frame thread and its constant bound, and a `host_only` one,
  registered while the document's tick resident runs, a `NameError` that `has?` does not see),
  `IdleAndWaitIdleCountTheDocumentsGroup`,
  `AnInitThatUsesOidcKeepsTheDocumentInGroupZero`, `TeardownReapsItsProcessesAndDestroysItsGroup`,
  `ALaterDocumentThatIsNotEligibleMovesToGroupZero`,
  `AThreadAffinePrefixAboveTheDocumentMakesItHost`, `AProgramSetAfterThePlacementIsScanned`,
  `AMovedDocumentsStreamPostsWhereItNowRuns`, `AnEligibilityThatFlipsKeepsOneGroupAtMost`,
  `IdleAndWaitIdleDecideNothing`; with the skeptic round's fixes,
  `IdleAndWaitIdleCountARetiredGroupsCalls` (after a move, `idle()` is false and `wait_idle()`
  waits while the retired group's kernel runs),
  `AMoveLeavesANestedDocumentsStreamAlone` (a group-0 document nested under a moving one keeps its
  stream on group 0, and after the mover's teardown the stream still names group 0),
  `AStreamTheDocumentOwnsFollowsItsMoveWhateverItsScope` (a proxy the document owns, with its
  publisher's scope, follows the move), `AMoveDoesNotWaitForTheOldGroupsCalls` (the move returns
  while the old group's 1.5 s kernel runs, the action is told it moved, and the retired group goes
  at a drain once the kernel has ended), `AHostVerbRegisteredWhileItRunsBindsAtTheNextLoad` (a verb
  registered while a resident runs does not move the document: a parked action finishes, the verb
  is a `NameError` in the `any` group, and the next load binds it, the group then `host`) and
  `AHostVerbRegisteredBeforeTheFirstFrameIsBound` (renamed from
  `AHostVerbRegisteredAfterLoadIsBound`: before the first frame the registration still moves the
  document to a `host` group and binds the verb); and `AriadneIsolatedDocsDeathTest`'s
  `ATeardownInsideAPumpIsRefused` (the victim an isolated document whose group the same
  `exec_pump_frame` holds; the death prints "refused"),
  `ATeardownFromAnotherThreadWhileAPumpHoldsItsGroupIsRefused` and
  `TearingDownAnUnpumpedDocumentInsideAPumpIsAllowed` (a host group's native tearing down a
  never-run group-0 document inside the pump exits cleanly);
  `AriadneInit.RunsAScriptThatLeavesCycles`;
  `AriadneNetIntrinsics.RequestsGoThroughTheContextsHost`;
  `AriadneNetL4.AStartedRequestKeepsTheHostItStartedOn`;
  `AriadneStreamIntrinsics.AStreamPostsToItsOpenersGroup` and
  `AStreamOfAnInlineHostPostsToGroupZero`; `AriadneHazards.AResidentAReloadStopsIsReaped`;
  `AriadneNetHost.ACancelledRequestStopsItsTransfer` (an `http-get` to a server that stalls 20 s:
  its host's shutdown, and a kill, end the kernel in about a second; the ceilings are 8 s, for a
  loaded machine).
- `ariadne_host_test.cpp`: `AriadneHostVerbs.AnInitLanesAsyncVerbPostsItsDoneChannelToGroupZero`
  and `ANameTwoTablesBindResolvesInTheirOrder`.
- `stream_test.cpp`: `Stream.EventsGoToTheSchedulerItWasOpenedWith` (from another thread too).
- `state_exec_async_calls_test.cpp`: `AsyncCalls.AStartedCallsFinisherPostsOnlyWhileItsHostIsUp`
  (the guard checked directly; the race itself is not deterministic) and
  `AsyncCalls.AShutdownsCancelHookMayWaitForAThreadInTheFinisher` (a hook that waits up to 5 s for
  a thread finishing the call through the finisher ends in time, and nothing is posted).
- `net_http_client_test.cpp`: `NetCurlBackend.ACancelledRequestStopsItsTransfer` (against a server
  that never answers, a request whose predicate turns true ends about a second later with
  "cvc::net: cancelled", not at its 30 s timeout; one cancelled
  before it goes is never made).
- `net_ws_client_test.cpp`: `NetWsClient.TwoThreadsSendingOnOneConnectionSendWholeMessages`.
- `exec_pool_test.cpp`: `ExecPool.AForceMovedCallEndsAtItsDeadline`, which times the call in its
  own caller's thread: it must end within half the busy worker's nap, at its deadline, not when
  the worker comes. It counts a try only when the worker napped on for over half its nap after the
  call began (a caller thread started late on a loaded machine is tried again, five times at most).
- cvcGL's `cvcgl_unattached_node_thread`:
  `test_another_threads_matrix_during_the_nodes_own_pose_write_is_not_its_echo` (4.8).

As built in S3d (`threaded-impl/S3.md` section 4: counts and outcomes, no wall-clock assertion;
the cells that count threads are skipped with no workers): AR-5 above; RT-3,
`Router.RT03_NonIslandGroups` in `state_exec_router_test` (a non-island group's `/`-global key
reaches group 0, and RT-1 still holds without one; 4.6); and S3.md's PA-1..PA-6, a series apart
from 8.2's PA-1, in `ariadne_runtime_test`'s `AriadneIsolatedDocs`:
`PA01_ASandboxCannotKillAcrossGroups`, `PA02_TeardownWithActionGroups`,
`PA03_AMoveRetiresTheActionGroups`, `PA04_ZeroIsToday`, `PA05_SandboxRefusesSpawnIsolated` and
`PA06_AStreamOpenedInAnActionGroup`; then the R3 reviews' PA-7..PA-12:
`PA07_QuitKillsAnActionInAnActionGroup`, `PA08_ASandboxedScopesActionStaysInTheDocumentsGroup`,
`PA09_HostBodiesNeverRunBesideTheDocumentsSteps` (the host family, 4.9: a body that samples a
counter its family's steps raise sees it at 0, parked calls and calls that cannot park included),
`PA10_StreamInfoAndCloseFromTwoActionGroups`, `PA11_IdleSeesAMessageBetweenGroups` and
`PA12_ASecondDecisionDoesNotStrandAPlacedAction`. All fourteen are required lines in every
sanitizer leg (`SAN_REQUIRED_S3D`).

### 8.7 Sanitizers (TS)

| ID | Situation | Result |
|---|---|---|
| TS-1 | Linux clang `-fsanitize=thread` (Stage 1a: the sanitizer job's `clang-tsan` leg, S1-Q9): state_exec tests, GR (`state_exec_groups_test`), PL, MS, IS and ST at threads 4, the Ariadne runtime tests at threads 4, the TSan pycvc set (`test_pycvc_exec_pool.py` among it), `mt.groups` | clean, every required line found |
| TS-2 | ASan and UBSan jobs on the same set (and gcc's TSan leg); MSVC `/fsanitize=address` on GR and IS, run locally and recorded in the PR | clean |
| TS-3 | Windows debug build with `CVC_EXEC_VERIFY` on GR, MS and IS (MSVC has no TSan), run locally and recorded in the PR | no ownership assertion (in Stage 1, the pump owner's check) |

### 8.8 Stress (ST)

| ID | Situation | Result |
|---|---|---|
| ST-1 | A random program generator over 16 groups, threads 8, 10 minutes nightly, under TSan and in Release. It mixes spawn trees, fork, cross-group sends and receives with timeouts, kill and pause storms within and across groups, sleeps, `state-get`/`set`/`delete` on disjoint and shared subtrees, async calls with random latency and timeouts, and `set-attr` on received envelopes | Every message delivered once, queued, or dropped by a cap (counted). Every kill lands within one step of being applied. No budget exceeded by more than one step (16 with slices). The collector never clears a value a host still reads. Memory flat after warmup |
| ST-2 | ST-1 with `CVC_EXEC_FUZZ` over 1000 seeds | the same invariants |
| ST-3 | group churn: 10k groups each running one program, destroyed while kernels are in flight (ASan) | thread and handle counts flat; nothing leaked |
| ST-4 | a one-hour soak: Ariadne-shaped frames with 4 isolated documents, document churn, isolated children and moves | registries, ingress queues, the pid directory and spawn groups return to their baseline |

As built in S2b (`state_exec_stress_test`, suite `RandomPrograms`, a name without "Stress" so
CTest and every sanitizer leg run its short form): ST-1 is S2b's half, the router's. A run is an
app with a pool (threads 1, 2 or 4, fork-join or continuous, by seed), 16 groups in Release (8 in
Debug, 6 under a sanitizer) each the home of a unicast and a broadcast key, and group 0 with two
global keys; receivers (timed or not), senders and victims in random groups; host kills (direct and
through `pool.post_control`), kills of waiting receivers, pauses and resumes, killer programs
across groups, and every 40 passes a group churned (destroyed and replaced, its keys rehomed to
group 0). Every id must be received once or drained once from its key's home at the end, never
both or neither, with no phantom, no failed receiver and no hang (run ceiling 300 s); FIFO is
MS-7's. ST-1 runs seeds 1-6, or seed after seed for `CVC_EXEC_STRESS_MINUTES`; ST-2 seeds 1000-1002 under
`CVC_EXEC_FUZZ`, or `CVC_EXEC_STRESS_SEEDS` of them. The nightly `state-exec-stress.yml` runs both
long, under gcc's TSan and in Release. The spawn trees, tree writes, async calls and `set-attr` on
envelopes of td's ST-1 are not in it.

### 8.9 Determinism (DT)

| ID | Situation | Result |
|---|---|---|
| DT-1 | deterministic mode, the same program set twice, threads 4 (`Groups.DT01_DeterministicRunsRepeat`) | identical per-group step counts at every pump (narrowed from step traces: no trace hook exists), results, random streams, and order of host posts and callbacks; cross-group message order is Stage 2's |
| DT-2 | `threads = 0` against today's scheduler (`Groups.DT02_ThreadsZeroEqualsBareSchedulers`: GR-1's programs through the pool against bare `async_scheduler`s pumped with the same budgets; the whole suite at threads 0 is today's default and already runs) | identical results, step counts and statuses; the bench's pinned `steps_total` covers the scheduler families |
| DT-3 | deterministic mode against threaded mode on MS-12 | the same outcomes |

### 8.10 Slices (SL, Stage S)

SL-1 to SL-9 are as `threaded-impl/S2.md` section 4 restates them, and SL-10 covers the settings'
precedence. The gtest cases are `Slices.<ID>_<Name>` in `state_exec_async_test.cpp`, and their
oracles use steps-only budgets (but SL-9, since `slice_seconds` applies only under a time budget)
and `limits.async_steps_per_cpu_ms` 0. SL-5 is restated: on one thread, only three things can act
during a process's run (its own step, a tree slot inside it, or a posted control), so it covers a
self or slot kill and a posted kill. SL-7 to SL-9 are new.

| ID | Situation | Result |
|---|---|---|
| SL-1 | the async suite at `slice_steps` 1; a three-process program | passes; per-process results, step counts and completion order equal master's (narrowed from a per-step trace: no trace hook exists, and none is added to the default path) |
| SL-2 | `max_steps` 1000 on an endless loop, `slice_steps` 256 | killed at exactly 1000 steps |
| SL-3 | `max_time` 0.05 s on an endless loop | killed, at most 16 steps over (step counts) |
| SL-4 | a resident with `max_step_time` 0.05 s whose native loops | killed by its per-step deadline |
| SL-5 | a self kill and a tree-slot kill during a run; a kill posted from another thread | the first two end the run at once; the posted kill lands within one step |
| SL-6 | a watched node changes during a run | the handler fires at the watcher's next run |
| SL-7 | under the priority policy, a process readied at a better level during a run; a better-level sleeper that falls due | the first runs within one step; the sleeper within 16 steps |
| SL-8 | a script-engine activation whose slices charge several steps each | its charged steps end a run at `slice_steps` |
| SL-9 | data steps in a run, under a run loop with a time budget | the run ends at `slice_seconds` (step counts at each run's end) |
| SL-10 | `set_slice`, either half alone (`set_slice_steps`, `set_slice_seconds`), or `exec_group::options` given one or both; the tree's `state_exec.slice_steps` and `slice_seconds`; and `CVC_EXEC_SLICE_STEPS`, set in combination | `set_slice` wins over the tree, the tree over `CVC_EXEC_SLICE_STEPS`, and that over 1; a half set alone, or a group given one option, leaves the tree's other in force; a tree write applies when the next run loop starts; a tree value that is not a whole number above 0 (steps), or not a number read strictly (seconds: `"2ms"`), leaves the one in force; tree seconds of 0 or less mean 1 ms; a tree key deleted or emptied reverts to the default (`CVC_EXEC_SLICE_STEPS`, else 1; 1 ms) |

### 8.11 Locks and priority across groups (LG, Stages 1-3)

The locks track's L4 runs these with Stages 1-3. Stage 1a took S1-Q1's part instead: GL-1 and
GL-2 (8.2), the lock attach and the teardown's order; the LG cases stay L4's.

| ID | Situation | Result |
|---|---|---|
| LG-1 | the GR-1 oracle with `with-lock` sections inside each group | every group equal to its solo run |
| LG-2 | a cross-group grant racing a kill and a timeout, fork-join and continuous (`CVC_EXEC_FUZZ`); a lock post racing the target group's destruction, 10^4 times (ASan, TSan); a grant to a waiter of a group in teardown, between its port's close and its kills | one outcome each (released by the kill, or adopted by the timeout); nothing lost or doubled; no use after free, no race: each post's `wake(g)` completes before the close or the post is dropped; that waiter's kill releases the grant, and the next waiter is granted |
| LG-3 | forced process moves (`force_process_move`, with `force_move` too) on lock holders; a move of a lock waiter | results unchanged; the waiter's move refused |
| LG-4 | `set-priority` on a pid in another group, same owner and uid, and another owner (as built in S2c, `LocksGroups.LG04_SetPriorityAcrossGroups`: also the same owner with another uid, an unowned caller, raises past either floor, refusals at the target and a moved-away pid) | posted and applied at the next step boundary, `#t`, and `get-priority` gives the target's row; `#f` and nil, nothing posted; PermissionError at the caller, and a raise to exactly the worse floor applied; refusals at the target silent, counted in `priority_refused`, not `control_refused`; `#f` and nil |
| LG-5 | group weights under a priority policy: 2 busy groups at best priorities 0 and 10 at threads 1; 4 at 0, 0, 10, 10 on 2 workers | `extra.share_ratio` within 20% of the CFS ratio for each configuration (about 9.3 between a 0 and a 10 group). As built in S2c, `LocksGroups.LG05_WeightsOrderGroups` asserts only the order (each 0 group's pumps at least 5:4 of each 10 group's, the 10 groups still pumped, none starved with the weights off), and the ratio is `prio.groups_weighted`'s gate (6.3) |
| LG-6 | deterministic mode, threads 4, LG-1's programs twice | identical grant order |
| LG-7 | a lock cycle across two groups, in deterministic mode | the same `DeadlockError` victim every run |

### 8.12 Moving programs between hosts (MG, Stage M)

| ID | Situation | Result |
|---|---|---|
| MG-1 | a running program moved between two hosts on loopback | the same result as an unmoved run; inbox, watches, signal handlers and pending signals kept |
| MG-2 | locks LM-1 (refusal, `release_locks`, the source resumed after a failure) through a real move | as LM-1; the moved process raises `LockError` ("lost") |
| MG-3 | with lock leases (locks L7): rebind acknowledged, refused, timed out | resumes; `LockError` ("lost"); the same |
| MG-4 | a lock waiter or a process with a call in flight | refused |
| MG-5 | locks PR-11 (priority and floor carried, the target's floor applied) through a real move; a boosted holder | as PR-11; the boost not carried |
| MG-6 | the target fails before acknowledging; the source fails after; the first with `release_locks` | one copy left, the source's resumed; the target's copy runs; reported either way; the resumed source raises `LockError` ("lost") before its next step |

## 9. Risks and decisions

### 9.1 Risks

1. **Coarse grain.** One document, one `Exec` program or one fork family gets 1.0x until Stage 3
   (`spawn-isolated`, parallel actions) or Stage 4. The shipped Ariadne hosts drive one document, so
   Stages 1-2 give them no speedup. Real DSL-level parallelism needs programs written around
   `spawn-isolated` and messages.
2. **Invariant G is a convention.** It is enforced by the isolating copy, debug tagging and TSan,
   not by the type system. A host that hands one compound value to two groups, a native that
   captures per-group state, or a non-thread-safe `data_object` becomes a data race in release
   builds. TSan runs on Linux only, while development is on Windows.
3. **Host code that assumes the main thread.** If most providers and subscribers turn out
   `host_only` or not thread-safe, isolated documents stay on the host thread and gain nothing. The
   audit is real work, and a missed case is a race in replication code outside state_exec.
4. **The state tree** stays one shared structure with per-segment locks and emission up the parent
   chain. State-heavy workloads may scale only 2-3x, and unchrooted ones about 1x.
5. **The router is the one new protocol before Stage 4.** Its corner cases (timed waits on remote
   homes, kills between subscribe and deliver, caps) are where bugs will be. The semantics matrix
   and deterministic mode are the mitigation.
6. **Per-group overhead.** Each group costs a scheduler, a lazily built async host and an extended
   builtins scope. Floods of tiny groups lose to reused groups, and `ExecPool` reuses by default.
7. **The behaviour changes of Stage 0** (frozen classes, data-channel copies and refusals,
   single-node delete, fork) are unconditional. Programs or tests that relied on them break.
8. **Thread oversubscription.** Group workers, the kernel pools and `computePool` together can
   exceed the core count. They must be sized together, and on hybrid parts an E-core worker sets the
   frame time in fork-join mode.
9. **Measurement.** The scaling data is one rep on a hybrid CPU with 1.6x per-thread inflation at 8
   threads. Defaults past 8 threads, and whether the allocator is the main cause, need P-core-only
   and allocator runs first.
10. **Locks across groups.** Every lock operation takes the app's one lock-manager mutex, which can
    contend at high thread counts with short sections; `lock.cross_thread` and `mt.groups.locks`
    measure it, and sharding the manager by subtree is the fallback. A hot key also pays a post
    and a wake per handoff; placement keeps hot keys in one group, as for chatty channels.
11. **Migration.** Pids and leases across hosts, and a host failing mid-move, are Stage M's hard
    parts. A process must never run on two hosts at once.

### 9.2 Decisions

The user adopted this design on 2026-10-26, with the proposed answer to each question below. Four
questions offered no proposal of their own (Q7, Q10, Q13, and Q11's width). Their answers are the
plan the rest of this document already follows, marked "default".

1. **Q1. The model: groups first (E).** Option A is kept as Stage 4, built only on evidence
   (section 7). Parallelism inside one program comes from Stage 3's `spawn-isolated` and parallel
   actions.
2. **Q2. The built-in exception classes are made read-only** in Stage 0, not copied per group. This
   is a behaviour change (section 5, item 1): `set-attr` and `del-attr` on one raise `TypeError`.
   Per-group copies stay the fallback if `mt.groups` raise/catch shows refcount contention (B25).
3. **Q3. Callables are refused at any depth** in a value crossing groups: closures, natives,
   generators, environments and futures (D's structured clone). Closures are not copied with their
   environments (4.3).
4. **Q4. Spawn.**
   - A spawned child inherits the parent's intrinsics, chroot, owner and channel policy, through a
     host callback (4.15).
   - A pycvc child also inherits the `Exec`'s Python natives.
   - Only `spawn-isolated` places a child in another group. Plain `spawn` stays in the caller's
     group; D's `auto_spawn` is not taken.
5. **Q5. Cross-group control.** `kill`, `pause`, `ps` and `inspect` from a program reach other
   groups only when they have the caller's owner (4.5). Documents stop seeing and killing each
   other's processes.
6. **Q6. The router.** App-global channels are homed at the pool's group 0. A receive on a channel
   homed in another group is allowed, through the subscription protocol (4.6).
7. **Q7. Ariadne (default).**
   - Stage 1 builds its Ariadne half as planned.
   - Stage 1's audit answers the questions for the owners: whether any shipped host (tvision
     desktop, conference room, holon participants) runs several Runtimes in one process, and which
     providers and subscribers must stay on the host thread. A doubtful one is `host_only` or not
     thread-safe.
   - The deferred-notification sink stays rejected (3.4). It is reconsidered only if the audit
     leaves most documents on the host thread.
8. **Q8. Defaults.** `state_exec.threads` defaults to 0, so nothing moves to workers until a host
   or the app tree opts in. `state_exec.cpu_set` defaults to `performance`: workers on P-cores
   only.
9. **Q9. The kernel pools are split** in Stage 2, into `background_cpu` and `background_io` (4.9).
   This reverses settled question 4 of
   [`docs/STATE_EXEC_EXCEPTIONS.md`](STATE_EXEC_EXCEPTIONS.md) from Stage 2 on, and that document
   says so.
10. **Q10. Slices (default).** `slice_steps` stays 1 by default after Stage S, so the round robin
    stays exact. Hosts opt in to longer runs.
11. **Q11. Pids.** One pid source per pool (4.5). Pids stay `int` (default): widening them to
    64 bits is a separate change, outside this design, and the wrap after 2^31 processes stays a
    known limit.
12. **Q12. `ExecPool` reuses its pooled `Exec`s**, so top-level definitions persist per pooled
    `Exec`. `fresh_env=True` gives each program a fresh env (4.12).
13. **Q13. `exec_coordinator` (default).** Its local jobs move to job groups through `attach_pool`
    in Stage 2. The sync-scheduler path stays for the CLI (4.12).
14. **Q14. The names** are as proposed:
    - `state_exec.threads`, `state_exec.cpu_set`, `state_exec.deterministic`,
      `state_exec.groups.ingress_cap`;
    - `ariadne.exec.isolate_documents`, `ariadne.exec.parallel_actions`;
    - `spawn-isolated`, `pycvc.ExecPool`.

The locks and priority design ([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md)) and Stage M were
added on 2026-10-27 at the user's request. Their open questions are recorded in that document
(section 14.2), and three of them touch decisions here:
- **Bringing B27 and B28 forward, for approval.** The locks track lands B28 whole in its L1
  (before Stage 0) and B27's single-scheduler part in its L1b (before Stage 1), each with section
  5's compatibility scan, so forked and spawned programs can lock on one machine before any
  group exists. Sections 4.15, 4.18, 5 and 7 record it.
- **A reading of Q5, for approval.** Q5 stops documents seeing and controlling each other's
  processes. The locks design lets lock inheritance cross owners (a waiter may raise another
  owner's holder, only while the holder blocks it and only to a priority the waiter already has),
  lets `lock-query` count other owners' holders without their pids, and shows other owners' pids
  in a `DeadlockError` cycle as `nil`. None gives control of another owner's process or names its
  pid; without inheritance a document could be starved through a shared `/` key by another
  document's low-priority holder.
- **New names, for approval as Q14's were:** the forms `with-lock`, `locks-held`, `lock-query`,
  `set-priority`, `get-priority`, `state-incr`, `state-cas`, `state-swap`; the classes
  `LockError`, `DeadlockError`, `PermissionError`; the settings `state_exec.policy`,
  `state_exec.locks.threading`, `state_exec.groups.priority_weights`, `state_exec.process_class`,
  `state_exec.worker_class` and `ariadne.exec.lock_timeout`; and the pycvc and C++ host API:
  `Exec(policy=, idle_timeout=)`, `Exec.set_priority`, `Exec.get_priority`, `Exec.lock_query`,
  `pycvc.set_thread_class`, `execute_options.priority_floor`, `resource_policy::priority_floor`,
  `pool_options::worker_class`, `exec_group::options::thread_class`,
  `lock_manager::options::inheritance` (test-only) and `intrinsics_context::lock_wait_allowed`.

Locks are not channels, so Q6 does not home them at group 0: all lock state is in the app's lock
manager, under one mutex (4.19). Stage M depends on Stage 0 and the locks track's L1-L3 only, and
is scheduled last.

Stage 0's plan added six decisions, which the user approved on 2026-11-01:
- **S0-Q1.** Stage 0's TSan runs extend C0's gcc 13 `sanitizers` job; the Linux clang job stays
  Stage 1's TS-1 (7).
- **S0-Q2.** `exec_coordinator::migrate` is asynchronous: one posted entry pauses, serializes,
  sends and kills, and `migrate()` returns "requested" (4.12).
- **S0-Q3.** The coordinator's other bus-thread paths (`handle_submit`'s `execute`, the migrate
  ingest, `admin_pause/resume/kill`) are posted too (4.12).
- **S0-Q4.** `state-data-set` refuses user-class instances and the internal objects (`with-lock`'s
  form, a lock wait, an async call) at any depth; built-in exception instances are stored with
  their class dict shared (4.3, 5 item 2). Rebuilding an instance by class name is a roadmap item.
  (Superseded for instances on 2026-12-06: the data-channel item stores an instance by its
  class's names and rebuilds it with the reader's class, DI-1..DI-7, approved as recommended.)
- **S0-Q5.** pycvc's raw scheduler mutators are the pump thread's; only `stop()` is made safe
  from any thread (4.12).
- **S0-Q6.** No foreign-future `RuntimeError` in Stage 0; it comes with Stage 1's per-group host
  (4.9).

Stage 1's plan added twelve decisions, which the user approved as recommended on 2026-11-07
(`threaded-impl/S1.md` section 1 keeps the alternatives weighed):
- **S1-Q1. Locks in groups before L4.** Every group's scheduler attaches to `app::lock_manager()`
  in the manager's own mode, as the app scheduler does, so `with-lock` in a group excludes the same
  keys app-wide. Workers pump only when the app's manager is shared; with a single one the pool
  pumps every group on the caller and logs why. `app::exec_pool(opts)` asking for threads above 0
  before the manager exists makes it shared, for that app only. A group's teardown closes its lock
  port first. GL-1 and GL-2 prove it; L4 keeps the LG cases and the rest (4.13, 4.19).
- **S1-Q2. The init lane's host, its charging, and the inline exemption.** A threaded future whose
  owner is not the awaiting scheduler raises `RuntimeError` "await: the future belongs to another
  scheduler"; an inline future is a value and exempt. The init lane gets an inline host of its own,
  which charges its async verbs to init's process, and its done channels still post to group 0
  (built in Stage 1b). The check closes the pycvc cross-`Exec` race (4.9).
- **S1-Q3. The registry a thread leaves when it ends.** Every group owns its registry and collects
  and frees it after its scheduler and envs. A thread's own registry is collected at its exit only
  if the thread opted in (`collect_cycles_at_thread_exit()`): the pool's workers and test threads
  do, Python threads and the main thread never (4.7).
- **S1-Q4. Enforcing pycvc's pump-thread rule (S0-Q5).** Each scheduler gets a pump owner, held by
  every driver while it drives: `Exec::run` until its quiesce (as built, until it returns, R1-mid),
  a group's pump, the Python pump wrappers per call. The rule is "no owner, or me": a raw call, and
  `Exec`'s pump-thread calls, raise `RuntimeError` "scheduler: another thread is pumping it" only
  while another thread holds the owner. Debug builds and `CVC_EXEC_VERIFY=1` assert it in the
  schedulers' public mutators (4.1, 4.12).
- **S1-Q5. `ExecPool`'s API and the app's pool.** `pycvc.ExecPool(app, threads=None, size=None,
  prefix="exec_pool", fresh_env=False, idle_timeout=60.0)` on the app's one pool, sized by whoever
  builds it first; pooled `Exec` i chrooted at `<prefix>.<i>`; `run_all`, `register_fn`,
  `register_async_fn`, `threads` and `close()` the whole API (4.12).
- **S1-Q6. Which documents may leave the host thread** (built in Stage 1b, 4.12): with
  `ariadne.exec.isolate_documents` on, only a document with a prefix, a strict `channels:` block
  with no global channel or static `/` reference, no oidc and no writable `link:` hole leaving its
  prefix; `affinity::host` when its env holds a `host_only` native or its host declared a
  thread-affine subscriber under its prefix. As built, a declared prefix at or above the
  document's counts too, since a write emits `childChanged` on every ancestor (R1b-mid S-M2), and
  the placement is decided again after each change it reads.
- **S1-Q7. The kind of each native and subscriber** (built in Stage 1b, 4.8, 4.9). Kinds are
  registered per provider, so AppRuntime's provider splits in four and net's in two; a doubtful one
  is `host_only` or not thread-safe; S1.md's table records each. As built, AppRuntime's four kinds
  are seven providers, which keep the one provider's binding order.
- **S1-Q8. Ariadne's teardown reaps the action processes** (built in Stage 1b, 4.17), its own
  included (S0.11's question; HZ-8), and a resident a reload stops is reaped then.
- **S1-Q9. The clang TSan job (TS-1)** is a third leg of the sanitizer job, `clang-tsan`, with the
  runner's clang; TS-2's MSVC ASan and TS-3's `CVC_EXEC_VERIFY` runs are local and recorded in the
  PR (8.7).
- **S1-Q10. Stage 0's pre-existing bugs Stage 1 does not need** (a restored process's unshared
  scopes, `election_start_time_`, the coordinator ignoring the addressed node): three small PRs
  from master, after R1-mid, each with a failing-first test.
- **S1-Q11. Two callers of the one pool at once.** Each `pump_all` call has its own work list,
  host-call queue and accounting; concurrent calls share the workers; a group belongs to one call
  at a time (asserted); each caller services only its own queue (4.4, 4.9).
- **S1-Q12. Two PRs, in order:** Stage 1a (groups, the pool, pycvc), then Stage 1b (Ariadne's
  half), each with its own reviews and A/B (7).

The plan for Stage S and Stage 2 (`threaded-impl/S2.md`) added seventeen decisions, which the user
approved as recommended on 2026-11-12 (its section 1 keeps the alternatives weighed). Its section
0 lists where this document's first text differed from the code, and so from what was built:
- **S2-Q1. Order and PRs.** SS, S2a, S2b, Stage 3, then S2c; the coordinator's two Stage 0 bugs
  (CB-1, CB-2) at once. LG-4, LG-5, MS-11, AR-7, `mt.groups.locks` and `prio.groups_weighted` move
  to S2c, so Stage 3 starts before Stage 2's whole exit. S2a was cut after SS merged, since both
  edit the step and run paths (7).
- **S2-Q2. Where `wake(g)` hooks** (built in S2a): a notifier inside `detail::wakeup`, under its
  own small lock, called instead of the signal while installed, so lock posts reach it with no
  change to the lock files; installed by `attach` and by `ExecPool.run_all`'s batch. The lock
  order is the host's state, then an ingress mutex or a port's `mu_`, then the notifier lock, then
  the pool's ready-queue mutex (4.4).
- **S2-Q3. Parking** (built in S2a): an eventcount of an atomic epoch and a `detail::wakeup` per
  worker, a spin of about 20 us first, a timeout at the earliest published deadline, precise only
  for sleeper and timed-wait deadlines (4.4).
- **S2-Q4. The state word, the token, timers and teardown** (built in S2a): four bits, pop and
  `pumping` in one step under the ready-queue mutex; a worker that finds the token held leaves the
  group `notified`; the release reads the pump's report, never `wants_pump()`; frame waiters a
  coarse 1 ms timer; the teardown's five steps, detaching the group before the kills; groups on a
  single manager, host-affinity groups and every group of a pool with no workers pumped by their
  attaching thread; `pump_all` refuses an attached group (4.4, 4.17).
- **S2-Q5. Host bodies, callbacks and failures in continuous mode** (built in S2a): a host queue
  per attaching thread; a waiting body under its blocked worker's token, any other under the
  group's; callbacks there too; a failed group detached and reported through `take_failed()`; the
  rule that the host thread never blocks without servicing extends to the new waits; a worker
  blocked over 10 ms on a host queue is logged (4.9). As built, the debug assertion that an
  attaching thread detaches before it exits is not made: it would need a `thread_local`, which the
  no-singletons rule forbids; `~exec_pool` asserts that nothing is attached.
- **S2-Q6. Which hosts go continuous** (built in S2a): Ariadne and `ExecPool.run_all` stay
  fork-join, `run_all` waiting once for its batch on the notifiers (S2a.8); continuous mode serves
  C++ embedders, then Stage 3's spawn groups and S2c's job groups; a continuous `ExecPool` only if
  `mt.groups` shows continuous more than 10% ahead on uneven groups (4.12). S2a's A/B recorded
  10.3% (geomean, 18 pairs), so the follow-up built `ExecPool(..., mode="continuous")`, fork-join
  staying the default (4.12, "Continuous `ExecPool`").
- **S2-Q7. Owners across groups** (built in S2b): the rule is per process; pooled `Exec`s get owner
  tags, `pycvc:<prefix>.<i>`; owner `""` has no rights across groups.
- **S2-Q8. Process control across groups** (built in S2b and S2c): `kill`, `pause` and `resume`
  posted when the directory gives the pid the caller's owner, returning `#t` for "requested";
  owned processes see only their owner's processes locally too; `set-priority`, `get-priority`,
  `ps` and `inspect` across groups in S2c (same owner, then same uid for the priority verbs; 4.5);
  no `send-signal` intrinsic; `pool.kill_owner` with a `done`.
- **S2-Q9. Published info** (built in S2b): published at the end of every run loop; rows rebuilt
  when a generation moves, counters refreshed at most every 100 ms; `pool.info(pid)` returns that
  row. Its readers across groups (merged `ps`, `inspect`, the priority verbs' check, the
  coordinator's reads; the tie-break reads the summary) are S2c's, built; the weights read each
  pump's own report instead (4.4).
- **S2-Q10. The router** (built in S2b, as S2b.0a amended it, below): one ordered ingress for
  messages, controls and router entries; the throw rule kept; router entries bounced, not dropped;
  `#` keys never routed; requeue to the front; the cap `state_exec.groups.ingress_cap` (65536) with
  `msg-send`'s `reason`; per-group counters; the router on from the first prefix registration (as
  built: while a group other than group 0 has a prefix, or a remote-waiter record exists).
- **S2-Q11. Kernel pools and blocking steps** (built in S2a): the split only while the app's pool
  has workers, `background_cpu` the cores less the exec workers (at least 1), `background_io` the
  existing pool at its size, picked by the existing `io`; the long-step monitor on with workers or
  `state_exec.long_step_ms`, naming the call site, once per native per minute; the compensating
  worker deferred (4.9).
- **S2-Q12. Stage S's runs** (built in SS): `step_once` untouched at `slice_steps` 1; runs count
  charged steps; what ends a run; preemption at a better level; the limits at the 16-step
  readings; the settings (4.4).
- **S2-Q13. L4's Stage 2 half**: lock-post wakes, the teardown order, LG-1, LG-2, LG-6 and LG-7 in
  S2a (built), with the virtual-time clamp; LG-4, `best_runnable`'s use, the weights (shipped off,
  `priority_weights` false) and `worker_class` in S2c (built; per-group classes wait).
- **S2-Q14. The coordinator**: CB-1 and CB-2 as two small PRs from master; `attach_pool` with k job
  groups in S2c (built, test-only for now: 9.2's D5).
- **S2-Q15. Model checking and fuzzing** (built in S2a): a Python model of the state word in
  `tools/locks_model`'s style, with no C++ port, in CTest and a `locks-deep.yml` lane (PL-1);
  `CVC_EXEC_FUZZ` points at the word's transitions, the ingress push and the eventcount, the
  router's in S2b (4.13).
- **S2-Q16. Documents leaving the host thread** (built in S2b): S1-Q6's channel rules lifted once
  the router exists; oidc, writable `link:` holes and the thread-affinity rules stay.
- **S2-Q17. Names**: `state_exec.slice_steps`, `state_exec.slice_seconds`, `CVC_EXEC_SLICE_STEPS`,
  `async_scheduler::set_slice`; `pool_options::pump_steps`, `pump_seconds`, `priority_weights`;
  `exec_pool::with_group`, `published_process`, `caller_identity`, `exec_router`;
  `state_exec.long_step_ms`; the router's counters.

S2a's lead decided these within the S2 decisions, recorded in the frozen headers (`exec_group.h`,
`exec_pool.h`): `queued`, `host_held` and `deferred` kept beside the word under the ready-queue
mutex; `pump_result::deadline_precise` and `awaiting_frame`; the run report computed only while a
notifier is installed (R2b's S-m2); the hold handoff to a host waiting now, with its give-back
(R2b's S-M3, PL-1's model); deterministic continuous frames driven by `pump_host` (R2b's S-M4,
within 4.4's reproducible schedule); `detach` and `with_group` refused where they would wait for
themselves, and the teardown aborting in a group's own waiting body (R2a's C-M2, C-M3);
`pool_options::force_move`; and `attach` refusing a scheduler that already has a notifier.

S2b's lead decided these within the S2 decisions, recorded in the frozen header comment of
`exec_router.h` and the S2b headers (S2b.0):
- A group is named by a `group_ref`, a shared handle whose close waits for posts in progress: the
  lifetime rule for every post across groups. The router (homes by registered prefix) and the
  directory live in the app's group-0 state (`app::exec_router()`), outliving every scheduler.
- The cache of homes is each scheduler's, capped, checked against the router's epoch; the router's
  lookup is uncached and counted (`consulted()`, RT-1). `active()` counts prefixes of groups other
  than group 0 and outstanding remote-waiter records, so group 0's `""` alone never turns it on.
- Broadcast tracking needs an answer per copy: a sixth entry kind, `taken`. Tracking only when no
  local waiter took the message and k >= 2 remote copies went out; one copy is untracked (a stale
  one requeued); with a local taker the copies go with `requeue_if_stale` false (a stale one
  dropped). Rehomed messages travel as `uncapped` sends.
- The drain's order: the lock port, then the ordered queue, then the settled calls (messages keep
  coming before completions; commands move to their post place). `deliver_to_receivers` returns
  -1 for a send the home refused (msg-send's "ingress full"), with no new virtual.
- The owner rule's local half is `scheduler_base::control_as` (a default both schedulers have),
  with `process_info::owner` added; the async scheduler adds the directory's half.
- `published_process` carries `name` and `scope` beside S2-Q9's list (the user's answer,
  2026-11-23: `scope` alone, no chroot or owner root, so S2c's merged `ps` rows match local ones
  field for field); `published_summary::processes` counts live processes.
- `ingress_stats::destroy_dropped` counts what a teardown drops (S2-Q10: plain host posts are still
  dropped, and now counted). `exec_pool(opts, app)`: a pool's S2b calls use its app's router, and a
  standalone pool finds nothing. `has_pending_ingress()` makes group 0's drivers pump it for a
  router entry (S2.md section 0, row 22), each taking group 0's token in a try.
- `app::exec_scheduler_probe()` (with S2b.0a) lets pycvc drain group 0 only once it exists, and
  `exec_router::prefix_home_of` lets an island ask whether another group's prefix covers a key
  without building group 0.
- Two limits documented, not fixed: an Ariadne host and pycvc's `ExecPool.run_all` on one app run
  on one thread (both drive group 0; S1-Q4); and a document moving into a group leaves its keys'
  pending messages, and other groups' waits on them, at group 0 (registering a prefix moves
  nothing).

The router model (`tools/locks_model/router.py`, S2-Q15) found eleven problems in S2b.0's frozen
text; the lead amended it as S2b.0a, before the implementation:
- Taken as proposed: the teardown closes its handle first, a refused poster resolving the home again
  and waiting while it is still the closed group, then forwards to new homes resolved without
  closed groups (`exec_router::new_home_of`), and only then unregisters; it forwards its pending
  messages first, then its records, its trackers and its queue; a queued send (and a queued host
  post of a key it homed) forwards uncapped; an uncapped send with no waiter goes past the pending
  cap; a forwarded `deliver`, and one that threw, follow `requeue_if_stale`; one that threw before
  patching also resubscribes with the same seq; a `deliver` a closed receiver refuses is stale at
  once; a tracked broadcast with every copy stale is applied as a requeue; broadcast ids are unique
  in the app (`new_broadcast_id`); a requeue's next waiter is the earliest local waiter, else the
  earliest record.
- Not as proposed: the model's "router on while any group exists", which would have routed every
  plain Stage 1 group's own messaging through group 0, which its hosts never pump; instead the
  island rule (`has_prefix`), with the gap that islands no longer exchange messages on a prefix's
  keys once its home goes.
- Closed rather than documented: a torn-down home's broadcast trackers are forwarded (`adopt`,
  with `outstanding` and `taken`), which unique ids and the poster's wait make safe. (S2b.R3
  replaced the wait with the handle's late queue and forwarding addresses: the wait could not be
  given to a teardown's own posts without a deadlock between two teardowns, and without it a
  receiving group's teardown overlapping its home's sent answers ahead of the adopt.)
- Then (ae66f1952) an island homes nothing for another group, so its teardown forwards none of its
  own keys' messages: they die with it, counted, as a Stage 1 group's do.
- Kept as documented: the requeue position (`gap-requeue-order`).

S2c's report recorded eight decisions within the S2 decisions, which Joe accepted as
recommended on 2026-12-13:
- **D0.** S2c started before the triage of the 2026-12-13 A/B night's regressions, since it changes
  no default hot path; `pump_all`'s tie-break went behind `priority_weights` with the weights
  (4.4).
- **D1.** `mt.groups.locks` is recorded, not gated: it measures L1's per-lock cost, which S2c does
  not change, and its 5% gate moved to the sharding item (6.3).
- **D2.** A pool-attached coordinator refuses `migrate`, and an incoming migrate, by name, until
  Stage M's PR E; one function routes its controls (4.12).
- **D3.** No descent across groups: the priority verbs' rule there is the same owner, then the same
  uid, as S2-Q8 approved (4.5).
- **D4.** Every key whose pending count changed is published, not only keys with a remote waiter
  (MS-11; 4.5).
- **D5.** `attach_pool` is test-only: the CLI keeps `attach_scheduler`.
- **D6.** The checked `set-priority` and `get-priority` of a pid moved away to another host give
  `#f` and nil, until Stage M's control forwarding defines what the far side answers.
- **D7.** One PR, as S2.md planned.

## 10. Prior art and lessons

The survey is `prior-art.md` in the design scratchpad. These are its lessons that shaped this
design.

- **CPython PEP 684 and PEP 734.**
  - A GIL per interpreter took years of moving global state into the interpreter. Shared built-in
    singletons were made immortal (PEP 683).
  - PEP 734 copies values between interpreters, and `InterpreterPoolExecutor` is a thread pool with
    one interpreter per worker.
  - Lessons: groups are PEP 684 for state_exec, with a short global-state list (Stage 0); the
    exception classes are the PEP 683 case; `ExecPool` is the executor. PEP 703's 5-6%
    single-thread cost for per-object locks is why option F was rejected.
- **V8 isolates and `Locker`.**
  - An isolate is single-threaded but not tied to a thread. Any thread may enter it under `Locker`.
  - Lesson: that is the pump token, and a group moving between workers.
  - `postMessage` transfer (move and detach) is attractive, but `use_count()==1` is only a
    heuristic here (`types.h:86-96`), so values are copied.
- **Racket.**
  - Places came first: isolated instances with copied messages. Shared-memory parallel threads came
    years later (Racket 9.0, 5.2-5.4x on `fib 40` at 8 threads on a 4P+4E part, close to
    `mt.independent`).
  - Futures run until a blocking operation, then wait for the touching thread.
  - Lessons: the stage order; `host_proxied`; and that shared subsystems (file I/O locks capped some
    workloads at about 1.6x) set the ceiling, as the state tree may here.
- **Lua Lanes and effil.**
  - Separate states per thread, copying channels, and "deep userdata" for shared native objects
    (`data_object` here). It is the cheapest route to parallelism in an embedded VM, and state_exec
    already has all three parts.
  - effil's second collector for shared tables is the warning: once mutable containers are shared,
    a cross-thread collector follows. That is why invariant G has no exceptions.
- **Erlang/BEAM.**
  - It has per-scheduler run queues, reductions as preemption, a heap and GC per process, and
    asynchronous signals handled by the receiver.
  - Separate dirty CPU and I/O pools take native work, and a long-schedule monitor reports offenders.
  - Lessons: Stage S slices, the split kernel pools, the long-step monitor, a collector per
    isolation unit with no global pause, and Stage 4's receiver-applied requests.
- **Go and Tokio.**
  - Per-worker queues, an injection queue, `runnext` (a LIFO slot disabled after 3 uses), wakes
    throttled to one searching thread, and a P handed off from a blocked thread.
  - Lessons: the `next` slot, the eventcount wake protocol, the adaptive helper wake and the
    compensating worker.
  - state_exec already has what Go 1.14 had to add, a safe point at every step.
- **Akka and CAF mailboxes.** An actor is scheduled by a CAS on a status word, and a "notified" bit
  makes a message arriving during release reschedule the actor. Lesson: the group state word of
  4.4, and Stage 4's domain word.
- **Ruby Ractors and Pony.**
  - Their vocabulary: unshareable values are copied, shareable ones deeply frozen, `move` detaches.
  - Class objects were Ractor's loophole, as the exception class dicts are here.
- **Guile Fibers.** A scheduler per thread with stealing, which breaks on state tied to a kernel
  thread. Here that is the random stream and `t_park_forbidden` (B20, B26), both handled per group.

Sources: the survey's links. Erlang: `erl_vm.h`, `erl_nif`, ProcessManagementOptimizations. Go:
`proc.go`, Vyukov's scheduler design, proposal 24543. Tokio: "Making the Tokio scheduler 10x
faster". Python: PEPs 683, 684, 703, 734. Racket: the parallelism guide and "Parallel threads in
Racket 9.0". Lua: Lanes, effil. V8: the embedder's guide, `v8-locker.h`. Guile: the Fibers manual.
Ruby: the Ractor docs. Pony: the ORCA paper.
