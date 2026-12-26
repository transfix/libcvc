# state_exec benchmark suite

`state_exec_bench` measures what the state_exec DSL runtime costs: time and allocations per step,
per program and per call, latency under load, memory per process, and the threads and handles it
leaves behind. It covers every executor:

| executor    | what runs                                                                                          |
|-------------|----------------------------------------------------------------------------------------------------|
| `recursive` | `cvc::state_exec::evaluator`, the tree walker. Standalone only: no scheduler uses it.              |
| `stackless` | `stackless_evaluator`, stepped by hand (`create_state` + `step` until done).                       |
| `sync`      | `scheduler`, driven in `run(steps)` slices with no time budget (the CLI's `run()` has none).       |
| `async`     | `async_scheduler`, set up the way `app::exec_scheduler()` and pycvc's `Exec` set theirs up (`host_parser_defaults`, `host_data_defaults`, the app tree as watch root) and pumped the way Ariadne and pycvc pump it. |

The numbers are the baseline for single-thread optimization of the runtime and, after that, for a
threaded-execution design. So they must be stable and comparable between runs, and they must show
how costs scale; most scenarios sweep a size for that reason.

The pieces:

- `src/cvc/tests/state_exec_bench.cpp`: the executable (plain `main()`, no gtest), built as
  `state_exec_bench` with the tests (`CVC_BUILD_TESTS=ON`), on every native platform (not
  Emscripten). CTest runs it as `state_exec_bench_smoke` (`--smoke`).
- `tools/bench/state_exec_bench.py`: runs the executable once per scenario, collects JSON lines,
  prints a table, and compares two runs. Standard library only.
- `tools/bench/mt_pycvc_threads.py`: `mt.pycvc_threads`, the one scenario that runs through pycvc
  rather than the executable; it writes the executable's JSON records.
- `src/cvc/tests/state_exec_bench_test.cpp`: the older gtest micro-benchmarks (gated on
  `CVC_STATE_EXEC_BENCH=1`). They stay as they are.

## Running it

The executable lands in the build tree's `bin` directory: `build/bin` with the CMake presets
(`build-win/bin` in a Windows tree configured by hand). Examples use `build/bin`.

```sh
# What is there, with default and smoke sizes:
build/bin/state_exec_bench --list

# Every scenario at tiny sizes, about 15 s (the lock.* scenarios about 3 s of it); fails if
# any program returns the wrong thing:
build/bin/state_exec_bench --smoke

# A real run: a fresh process per scenario, 5 reps after 1 warmup, the driver pinned to a P-core:
python3 tools/bench/state_exec_bench.py run --pin auto --reps 5 --out base.jsonl

# Some scenarios, a size sweep of your own, one executor:
python3 tools/bench/state_exec_bench.py run --scenario 'flood.*' --size n=100,1000,3000 \
    --executor async --out floods.jsonl

# Summarize, then compare:
python3 tools/bench/state_exec_bench.py table base.jsonl
python3 tools/bench/state_exec_bench.py compare base.jsonl cand.jsonl
```

On Windows use `python` and the executable needs the cvcpkg DLLs on `PATH`. Run it from an
environment that has them, or pass `--dll-dir` to the runner (repeatable). The runner puts the
executable's own directory on `PATH` for you. A full default run (`--reps 1`) takes about
15 minutes on the 22-thread machine this suite was written on, and the `lock.*` scenarios add
about 5 more (`lock.uncontended`'s 96 `threading=single` points most of it), plus about as much
again for its 96 `threading=shared` points (phase L3); `--reps 5` about five times that.

### Executable options

| option | meaning |
|--------|---------|
| `--list`, `--list-json` | the scenarios, their executors, default and smoke sizes (`--list-json` is what the runner reads) |
| `--scenario NAME\|GLOB` | run these (repeatable; default all), e.g. `'eval.*'` |
| `--executor E` | only `recursive`, `stackless`, `sync` or `async` (repeatable; anything else is a usage error) |
| `--reps N` | measured reps per sweep point (default 5; 1 with `--smoke`) |
| `--warmup N` | unrecorded reps before them (default 1; 0 with `--smoke`) |
| `--json FILE` | append one JSON record per rep |
| `--smoke` | every scenario at its smoke sizes |
| `--size KEY=V[,V...]` | override a sweep key for every chosen scenario that has it (repeatable); integers are written in canonical form |
| `--pin auto\|none\|CPU` | pin the driver thread (below) |
| `--priority high` | raise the process priority (`HIGH_PRIORITY_CLASS`; `nice -10` on POSIX, which needs privileges) |
| `--timeout S` | give up on a rep after S seconds of driving (default 120); the record carries `ok:false`. A rep whose driver is blocked inside the runtime can't notice, so a watchdog ends the process 60 s past the timeout, after writing an `ok:false` "hung" record for the rep; a sweep point whose setup or teardown blocks (`~app` joins every thread it started) is ended the same way once it outlives all its reps' budgets. The exit code is then 3 |
| `--bg-oversubscribe` | run background-pool points that make more calls at once than the app's pool has workers (skipped otherwise: on builds before the persistent-worker pool they stall and can hang, "Known pathologies") |
| `--sample PREFIX` | sample the driver's stack during the first measured rep of each point and, at the end of the run, write `PREFIX.<scenario>.<executor>.<point>.folded` and `.top.txt` (Windows x64; "Profiling") |
| `--sample-us N` | the sampling interval in microseconds (default 1000, at least 100) |
| `--sample-depth N` | frames kept per sample (default 64, at most 1024) |
| `--sample-all-reps` | sample every measured rep, not just the first (files get `.repN`) |

The header gives the compiler, whether `NDEBUG` is set, `sizeof` of `value_t`, `process`,
`eval_frame`, `evaluator_state`, `environment`, `closure` and `native_fn`, the logical CPU count,
the pinned CPU and its SMT siblings, how long `sleep_for(1 ms)` really takes on this machine, the
app's background pool size, what the allocation counter counts, and whether peak memory resets per
sweep point.

The exit code is 1 if any check failed, 2 for a usage error (including a selection that runs no
sweep point), 3 when the watchdog ended a hung rep or point.

### Runner options

`run` takes `--scenario`, `--executor`, `--size`, `--reps`, `--warmup`, `--pin` (default `auto`),
`--priority`, `--timeout`, `--smoke` and `--bg-oversubscribe`, and passes them on. `--split` runs one
process per executor and sweep point instead of one per scenario, so even the points of one sweep
don't share a peak working set or a thread count. `--out` names the JSONL file; it is appended to,
so several runs can go into one file (`compare` and `table` take the median over every rep they
find). `--process-timeout` (default 3600 s) kills a process that outlives it, as a backstop to the
executable's own watchdog. When a process is killed, or exits nonzero without having written an
`ok:false` record (a crash), the runner appends a synthesized `ok:false` record for it.

`compare BASE CAND` matches records on scenario, executor and params. For each metric (default
`wall_ns` and `ns_per_step`; `--metric` for any other field, dotted for nested ones such as
`latency_ns.p99`, `allocs_per_step` or `extra.ns_per_call`) it prints both medians, the change in
percent of the base's magnitude, and the noise: per side, the larger of half the min-max range and 3
times the scaled median absolute deviation, relative to the median; the larger side's counts. A
change is flagged `better` or `WORSE` only when it is larger than both the noise and `--threshold`
(default 3 %). A base median of 0 has no relative change and prints `n/a`. With one rep per side
there is no noise estimate, so only the threshold applies: use 5 reps or more for decisions, and
for derived differences such as `extra.ns_per_call` (a difference of two timed loops) all the more.
A point whose checks failed on either side is reported as `CHECK FAILED` rather than compared, and
a point only the base has is reported as `only in base`; `--fail-on-worse` exits 1 on a regression,
a failed candidate point or a missing one.

More `compare` rules, for gates:

- **Implicit defaults.** Some sweep keys were added after records existed: `policy` and `locks`
  (on `sched.single.*`, `flood.small` and `msg.*`), and with threaded execution's Stage 0 `chroot`
  (on `native.state_get`, `native.state_set` and `sched.watch_poll`; `lock.uncontended` always had
  it) and `writes` (on `sched.watch_poll`), with Stage 1 `base` (on `sched.single.*`'s async
  points), with Stage S `slice_steps` (on `sched.single.*`'s and `limits.*`'s async points), and
  with Stage 2a `pump` and `shape` (on `mt.groups`), and with IO-1 `flow` (on `msg.*`). Every
  point ran at `policy=rr`, `locks=none`, `chroot=0`, `writes=none`, `base=own`, `slice_steps=1`,
  `pump=fork_join`, `shape=even` and `flow=none` before them. A param at its implicit default is left out of the match, so a
  record from an older binary (no such param) and one at the default are the same point.
  (`sched.single.*`'s `driver` key was there before Stage 1 gave it the value `group`: its records
  carry `driver=spin`.)
- **`--pair KEY=A:B`** compares the base's points whose `KEY` is `A` with the candidate's whose
  `KEY` is `B`, matched without `KEY`. Both files may be the same run: `compare run.jsonl run.jsonl
  --pair op=set:incr` compares two points of one sweep. A point at neither value is left out. A
  scenario with records on one side only (a value misspelled, or never run) exits 1, whatever the
  other options: a pair that matched nothing never passes.
- **The driver's CPU.** A matched point whose base and candidate records ran the driver on
  different CPUs (`pin_cpu`) gets a warning: another core, or another scheduling class on a hybrid
  part, is a bias of the size of the gates. `--same-pin` makes it exit 1.
- **`--max-noise P`**: a point whose noise is above `P` percent gets `INCONCLUSIVE` instead of a
  verdict. It cannot rule out a change of the size asked for.
- **`--fail-on-change`** exits 1 on any change beyond the noise, in either direction, and on a
  failed or missing point. Use it for `steps_total`, where a drop is as wrong as a rise
  (`--fail-on-worse` would pass a drop as `better`). A base of 0 that the candidate left counts as
  a change (`CHANGED (base 0)`).
- **`--geomean-better PCT`** judges a family as one number, for a gate that asks a whole family to
  be faster rather than each point. For each metric compared it takes, over the matched points
  (with `--pair KEY=A:B`, the pairs), the geometric mean of the candidate's median over the
  base's (B's over A's), and prints it with the count of pairs; it passes when that is at most
  `1 - PCT/100` (`--geomean-better 20`: at most 0.800, 20 % fewer). With the default metrics both
  `wall_ns` and `ns_per_step` must pass (on a fixed step count they move together). For a metric
  where higher is better (`extra.fairness`, say) the ratio is the base's over the candidate's, so
  the rule reads the same. It fails when a point failed its checks on either side or is missing in
  the candidate, when a `--pair` leaves a scenario unpaired, and when a metric has no pair, or a
  point whose median is 0 or below (no ratio). With `--max-noise P`, a pair noisier than `P`
  percent makes it `INCONCLUSIVE`, whichever way the geomean falls: a noisy pair could carry it
  either way, as compare judges no noisy point. A point only the candidate has is not a pair, and
  is left out. Without `--max-noise` it judges the geomean alone.
- **Exit status:** 1 when anything fails under the rule asked for (or a `--pair` leaves a scenario
  unpaired); otherwise 2 when any point is `INCONCLUSIVE`; otherwise 0. An exit of 2 means repeat
  the run on a quieter machine. It is never a pass. With `--geomean-better`: 1 when it fails, 2
  when it is `INCONCLUSIVE`, 0 when it passes (after `--fail-on-worse`, `--fail-on-change` and
  `--same-pin`, which still exit 1 first).

`gate RUN --scenario GLOB --metric M [--max X] [--min X]` checks an absolute bound on one run:
for each matching point it takes a statistic (`--stat median|min|max`, default median) of `M`
over the measured reps and prints `PASS` or `FAIL`. Options:

- `--executor E` and `--where K=V` (repeatable; implicit defaults apply) narrow the points.
- `--min X --max X` together pin a value, such as a step count.
- `--max-noise P` makes a point noisier than `P` percent `INCONCLUSIVE`.

A scenario whose gate could pass without judging anything has an entry in the runner's
`GATE_GUARDS`, for the metrics it names (`mt.ariadne_docs`' `extra.helper_wakes`,
`extra.wakes_per_frame` and `extra.worker_pumps`; `mt.groups`' `extra.of_ceiling` and
`extra.speedup`; `mt.groups.move`'s `extra.ns_per_move`; `mt.cross_group_msg`'s
`extra.wake_p50_ns`; `mt.isolated_spawn`'s `extra.of_groups`; `prio.groups_weighted`'s
`extra.share_over_expected` and `extra.share_ratio`):

- **vacuous**: metrics each row must hold at least at one of its params, else the point prints
  `FAIL (vacuous: ...)`. For `mt.ariadne_docs`, `extra.isolated` and `extra.any_groups` at `docs`:
  every document in an `any` group of its own;
- **n/a**: a point whose rows all have a metric at 0 (`extra.wakeable`: no helper to wake) prints
  `n/a`, counted neither as a pass nor as a failure. A gate where every point is n/a fails;
- **control**: the same run's points matching a `where` that could be judged (`frame=heavy` with
  `extra.wakeable` above 0) must have a metric's median at least a bound (`extra.worker_pumps` at
  least 1), else the gate fails: a pool whose helpers never pump would pass small frames too;
- **applies**: params a point must have to be judged; any other point prints `n/a (K=V:
  recorded, not gated)`. `mt.groups`' speedup gates (`extra.of_ceiling`, `extra.speedup`) judge
  `shape=even` only: an uneven point's speedup is bounded by its heavy group (S2a). S3c's
  recorded points are n/a the same way: `mt.groups.move`'s process moves (`heap` above 0) and
  `mt.isolated_spawn`'s uneven or forced points and their pumps of N steps (`shape=uneven`,
  `force_process_move=on`, `pump_steps=N`).

Each key of an entry is optional, and a `vacuous` bound may be a number instead of a param:
`mt.groups.move`'s `extra.ns_per_move` needs `extra.moves` at least 1, else the point fails as
vacuous (`force_move` added no move: no other worker to move to, or `CVC_EXEC_FORCE_MOVE` set for
both pools). `mt.cross_group_msg`'s `extra.wake_p50_ns` judges `pattern=pingpong span=cross k=1`
only (other points are n/a: one group, fan-out, broadcast, and several pairs, which at t=1 queue
behind each other) and needs `extra.receipts` at least 1, else the point fails as vacuous.
`mt.isolated_spawn`'s `extra.of_groups` judges `spawn=isolated` with `shape=even`,
`force_process_move=off` and `pump_steps=slice` only (`spawn=plain`, the CTest pin's twin, and
S3c's uneven and forced points and their pumps of N steps are n/a: recorded, not gated) and
needs two bounds, else the point fails as vacuous:
`extra.threads_seen` at least 2 (its children ran on fewer than two threads: no pool threads, or
every child in one group, so there was no parallelism to compare) and `extra.child_ns` at least
10^6 (its children did under 1 ms of work each on one thread, where the gate is stated for
children of at least 1 ms, whose spawn costs little beside their work).
`prio.groups_weighted`'s `extra.share_over_expected` and `extra.share_ratio` judge `weights=on`
only (`weights=off` points print `n/a (weights=off: recorded, not gated)`, so a gate on them alone
fails as judging nothing) and need `extra.excess_groups` at least 1, else the point fails as
vacuous (`vacuous: extra.excess_groups 0 below 1`, or `vacuous: no extra.excess_groups` for a
record without it): with no more runnable groups than threads pumping them, every group is pumped
whenever it has work, and the weights cannot matter. `mt.groups.locks` (S2c) has no entry: it is
recorded, by S2c's decision D1.

It exits 1 when a point fails, a matching point has a failed rep or leaves the gate vacuous,
nothing matches, every point is n/a, or a control fails. Otherwise it exits 2 when a point is
inconclusive, and 0 when every judged point passes.
Gates that are a ratio between
two points (one sweep value against another) are `compare --pair` runs instead. Gates on a count
(steps, allocations) take no noise rule.

How the lock gates use these:

- **Paired gates** take two runs, the second with the paired values in reverse order (`--size
  op=set,incr`, then `--size op=incr,set`). A sweep's values run in the order given, so load that
  starts between them would bias one side. The two runs are concatenated and compared with
  `--pair`.
- **Regression gates** use `--fail-on-worse --max-noise 3` on time, and `--metric steps_total
  --threshold 0 --fail-on-change` on the deterministic families.

`tools/bench/test_state_exec_bench.py` tests these rules on synthetic records. CTest runs it as
`state_exec_bench_tool_test` when a Python 3 is found.

### Gates in CTest

The gates that count rather than time hold on any machine and under any load, so CTest runs them
as `state_exec_bench_gates` (`src/cvc/tests/state_exec_bench_gates.cmake`, a `cmake -P` script):

- `lock.uncontended --size n=2000` (one rep, no warmup, one timing round), then `gate --scenario
  lock.uncontended --where form=single` on `extra.steps_per_lock --max 0` and on
  `extra.allocs_per_lock --max 0`: an uncontended lock adds no step and no allocation over
  `(begin ...)` (docs/STATE_EXEC_LOCKS.md 8.8, 11.2), at every depth, mode, chroot and owner, on
  both schedulers, and on both kinds of manager (`threading` single and shared: the manager's
  mutex adds neither);
- `sched.single.*` (one rep, no warmup, at `--size driver=spin,group --size base=own,frozen`),
  then `gate --metric steps_total --min N --max N` for `sched.single.arith_loop` (n 40000) and
  `sched.single.tail_rec` (n 1000, 10000, 100000), the same N on both schedulers and through an
  `exec_group` at threads 0 (threaded execution's Stage 1: a group adds no step). A deliberate
  change to one of these step counts updates the script in the same commit, with the reason;
- the same two programs on the async scheduler at `--size slice_steps=256` (spin and group, own
  and frozen base), then the same pins with `--where slice_steps=256`: a run of up to 256 steps
  takes the steps that 256 picks of one step take (threaded execution's Stage S). The `--where`
  makes a binary that wrote no 256 point fail rather than pass on nothing;
- `mt.groups --smoke` at `--size t=1,2 --size pump=fork_join,continuous --size
  shape=even,uneven`, then `compare RUN RUN --pair pump=fork_join:continuous --metric steps_total
  --threshold 0 --fail-on-change`: attached groups, pumped whenever they have work in pumps of the
  pool's budget, take the steps that groups pumped by `pump_all` rounds take, point by point, on
  the caller (t=1) and on workers (t=2), even and uneven (threaded execution's Stage 2a). A
  fork-join point without its continuous twin, or a continuous point that failed its checks,
  fails it;
- `mt.cross_group_msg --smoke` at `--size span=one,cross --size t=1,2 --size
  pump=fork_join,continuous`, then `compare RUN RUN --pair span=one:cross --metric steps_total
  --threshold 0 --fail-on-change`: the same programs take the same steps across groups, through
  the router, as in one group with it off (threaded execution's Stage 2b), 12 pairs. A
  cross-group point that failed its checks (routing off included) fails it;
- `mt.isolated_spawn --smoke` at `--size t=1,2 --size spawn=plain,isolated`, then `compare RUN RUN
  --pair spawn=plain:isolated --metric steps_total --threshold 0 --fail-on-change`: a parent's
  `spawn-isolated` children, placed in a spawn set's groups and reporting by message through the
  router, take the steps the same children take spawned with `spawn` in the parent's group, at
  threads 0 (t=1, every group pumped on the caller) and with a worker (t=2, the children on two
  threads), point by point (threaded execution's Stage 3b: a spawn entry adds no step to a child).
  An isolated point that failed its checks (a set that refused, or a child that fell back to the
  parent's group) fails it. Since S3c the smoke sweep also takes `shape`, `force_process_move`
  and `pump_steps` (20 points: forced points run at t=2 only, in pumps of 256 steps), and each
  pair is matched within them. An isolated forced point fails its checks unless a child moved, so
  with forced process moves on, isolated children must still take plain spawn's steps (S3c's
  exit: a move adds no step).

Every command must exit 0. The test is registered where the tool test is (a working Python 3),
and only for Release and RelWithDebInfo: MSVC's Debug STL allocates for its iterator debugging,
so the allocation count is a Release number. With a single-config generator it exists only when
`CMAKE_BUILD_TYPE` is one of the two, and `ctest` runs it only with `-C` naming it (CI passes
`--build-config`): `ctest --test-dir build -C Release -R state_exec_bench_gates
--output-on-failure`. It took 30-40 s on the machine this was written on before the
`threading=shared` points (phase L3) doubled `lock.uncontended`'s share of it.

## Getting stable numbers

- **Pin the driver to a performance core.** The bench reads the CPUs and pins the driver through the
  library's placement (`cvc/core/cpu_placement.h`, which the `exec_pool` places its workers with),
  but `--pin auto` (the runner's default) keeps the bench's own rule, so a binary from before the
  library had it pins the same CPU and an A/B's two sides run on one core: not the library's
  `pin_current_thread(-1)`, whose CPU is the one the pool keeps for its caller. On Windows it picks,
  of the CPU sets with the highest `EfficiencyClass` from `GetSystemCpuSetInformation`, the first by
  index off the core that logical CPU 0 is on (most interrupts land there), and pins the driver
  thread to it with `SetThreadAffinityMask` and `SetThreadSelectedCpuSets`. On Linux it picks among
  the CPUs with the highest `/sys/devices/system/cpu/cpu*/cpu_capacity` (hybrid and big.LITTLE
  parts), or, where the kernel reports no capacities, the P-cores listed in
  `/sys/devices/cpu_core/cpus` (Intel hybrid), skipping CPU 0 and its SMT siblings; otherwise it
  pins nothing. `--pin 2` pins to CPU 2 anywhere but macOS, which has no thread affinity. On a
  hybrid Intel part an unpinned driver that the OS moves to an E-core runs about half as fast, which
  is noise far larger than most changes worth measuring.
- **Only the driver is pinned.** The app's background threads, lanes, compute pool and the bench's
  own threads float, as they do in a real host. Windows gives a new thread the process's affinity,
  so this holds by itself. Linux gives a new thread its creator's mask, so there the bench builds
  apps, lanes and its threads with the driver's mask widened, and widens every other thread again
  when a measured region begins. Threads the driver starts inside a region (a background kernel's
  thread) would still inherit the pin, so on Linux the scenarios that start threads (`async.*`,
  `msg.ingress`, `mt.*`; `spawns_threads` in `--list-json`) run with the driver unpinned, and their
  records say `pin_cpu: -1`. The pool scenarios (`mt.groups`, `mt.groups.async`, `mt.groups.move`,
  `mt.groups.flood`, `mt.state_tree`, `mt.ariadne_docs`, `mt.isolated_spawn`,
  `mt.groups.locks.isolated`, and since S2c `mt.groups.locks` and `prio.groups_weighted`) are the
  exception: their `exec_pool` places its workers, the region leaves them placed, and a pinned
  driver moves for the point to the CPU the pool keeps for its caller (mt.groups, "Placement").
- **Keep the pinned core's SMT sibling idle.** The header and the records (`pin_sibling`) name the
  other logical CPUs on the driver's core. A busy sibling slows the driver by tens of percent and
  is a large part of the rep-to-rep spread. On Windows, keep other work off it (for example
  restrict other processes with `SetProcessDefaultCpuSets` or Task Manager affinity); on Linux,
  isolate it (`isolcpus`, `taskset` for other work) or turn SMT off.
- **Power plan.** On Windows use the High performance or Ultimate Performance plan, on AC power.
  On Linux set the `performance` governor (`cpupower frequency-set -g performance`). Turbo still
  varies with temperature; long runs drift.
- **An idle machine.** Close browsers, IDE indexers, builds and sync clients. Antivirus scanning
  of the build directory can stall the first run of a fresh binary; the warmup rep absorbs some
  of it.
- **Reps.** 5 reps and 1 warmup per point is the default. For a decision, run base and candidate
  twice each, interleaved (base, cand, base, cand) into two files, so drift over the session lands
  on both sides. Allocation counts (`allocs_per_step`) are deterministic and show an
  optimization's effect well below the wall-time noise; compare them first.
- **Same build, same sizes.** Compare Release builds (`NDEBUG 1` in the header) from the same
  compiler. A record carries its params, `pin_cpu`, `logical_cpus` and `sleep_1ms_ns`; `compare`
  matches on params, so a size override on one side only shows as "only in base/cand".
- **`--priority high`** keeps other user processes off the driver's core. It doesn't help with
  interrupts and can starve the app's own threads if overused; leave it off for the async
  scenarios unless you are chasing noise.

## What a record holds

One JSON object per measured rep (`rep` 0..N-1; a failed warmup, a hung point and a synthesized
failure are recorded as rep -1). Fields that don't apply are left out.

| field | meaning |
|-------|---------|
| `scenario`, `executor`, `params` | what ran; `params` is the sweep point (keys an executor doesn't vary, such as `driver` and `reap` for `sync`, are left out) |
| `ok`, `error` | whether every program returned what it should (and finished) |
| `wall_ns` | the measured region: first submit (or first step) through the last program's end; setup, parsing for pre-parsed scenarios and teardown are outside it |
| `driver_cpu_ns` | CPU time of the driver thread in the region (`thread_cpu_seconds`: the cycle counter on Windows, `CLOCK_THREAD_CPUTIME_ID` elsewhere) |
| `process_cpu_ns` | CPU time of all threads in the region, threads that exited included (`QueryProcessCycleTime` over the TSC rate on Windows, falling back to the 15.6 ms-tick `GetProcessTimes`; `CLOCK_PROCESS_CPUTIME_ID` on POSIX) |
| `steps_total`, `ns_per_step` | evaluator steps in the region: the scheduler's `total_steps`, or the evaluator's own count; `wall_ns / steps_total` |
| `steps_by_kind` | `eval`, `read` (script read a slice per step), `data` (deep-data slices), `async` (CPU time of async calls charged as steps), summed from `process_info` / `evaluation_stats` |
| `iterations`, `ns_per_iter` | the scenario's unit of work (a loop iteration, a call, a round trip, a parse) and `wall_ns` per unit |
| `allocs_driver`, `allocs_per_step`, `allocs_per_iter` | allocations the driver thread made in the region. POSIX: `operator new` calls (this executable replaces it, and every shared library's resolves to it; it replaces the nothrow form and `operator delete` too, all over `malloc` and `free`, so the executable runs under ASan, whose own new and delete would see blocks from the wrong allocator). Windows: `malloc`/`calloc`/`realloc` calls from every module outside the Windows directory (`cvc.dll` included), counted through their import tables, since each DLL links its own `operator new`. The two counts differ in kind, so compare them within a platform |
| `programs`, `programs_per_s` | programs submitted, and throughput |
| `latency_ns` | `p50`, `p90`, `p99`, `max`, `n` (nearest rank) of submit-to-finish per program, from `execute_options::on_complete` |
| `async_calls`, `async_latency_ns` | async calls made; from each kernel's end to its caller's end (the resume path) |
| `peak_working_set_bytes`, `peak_private_bytes`, `peak_inherited` | peaks (`PeakWorkingSetSize`, `PeakPagefileUsage`; `VmHWM` on Linux, reset per sweep point through `/proc/self/clear_refs`; `resident_size_max` on macOS). Where the peak can't be reset (Windows, macOS) it is the process's, and `peak_inherited: true` marks a record whose process ran an earlier point: its peak may be that point's. `--split` gives every point its own process |
| `working_set_bytes`, `working_set_delta_bytes`, `private_bytes`, `private_delta_bytes` | at the region's end, and the change across it (private: commit on Windows, `RssAnon` on Linux) |
| `heap_delta_bytes` | bytes the C heap handed out across the region (`HeapSummary` on the process heap, `mallinfo2`, `malloc_zone_statistics`), which a working-set delta can't see once a warmup freed the same amount; recorded for `eval.*`, `sched.single.*`, `data.*`, footprint and retention scenarios |
| `thread_count_before`, `thread_count_after`, `thread_count_teardown` | OS threads of the process before and after the region, and after the sweep point's app and schedulers were destroyed |
| `threads_created` | threads the process started during the region, counted as they attach (Windows only: a TLS callback), so a thread that started and exited inside the region still counts |
| `handle_count_before`, `handle_count_after`, `handle_count_teardown` | Windows handles; open file descriptors on POSIX |
| `app_threads_before`, `app_threads_after`, `app_pool_active_after`, `app_pool_pending_after`, `app_cpu_pool_size_after` | the app's thread map (`app::threads()`: entries it has not erased) and its background pool's active and pending counts, for the scenarios that use the background pool. Once the app's exec pool has workers the kernel pools split (threaded execution's S2a, td 4.9) and the counts are `background_io`'s only; `app_cpu_pool_size_after` is `background_cpu`'s size (`app::backgroundCpuPoolSize()`, 0 until the split) |
| `extra` | scenario-specific figures (below) |
| `sampled`, `sample_file`, `sample_top_file`, `samples`, `samples_waiting`, `samples_syscall`, `sample_interval_us`, `sample_timer`, `sample_depth`, `sample_held_us_mean`, `sample_held_us_max`, `samples_truncated`, `samples_unwind_stopped`, `samples_failed`, `samples_overwritten`, `sample_warning` | with `--sample` only: whether this rep was sampled, and for the sampled one its files, the stacks kept, those caught blocked in a wait and those in another system call, the mean achieved interval and the timer behind it, how long a sample held the driver suspended, and the stacks cut short ("Profiling") |
| `pin_cpu`, `pin_sibling`, `logical_cpus`, `sleep_1ms_ns`, `smoke` | the run's conditions (`pin_cpu` -1: this point ran unpinned) |

Thread counts include the OS's own worker threads (on Windows the loader's thread-pool workers come
and go on their own), so read a change of a few threads as noise and a change that grows with `n`
as the runtime's.

Every scenario checks its programs' results: the value each returned (compared as printed), that
every one finished, and where it applies that every process parked, that endless loops are still
running, or that a step count is exact. A failed check makes the record `ok:false` with the reason,
the line on stdout says `FAIL`, and the exit code is 1. A benchmark that measures failing programs
measures nothing.

### How the schedulers are driven

- **sync**: `scheduler::run_steps(200000 steps)` slices, with no time budget, until every program
  has ended. The CLI calls `run()` with neither; the slices only let the bench check its timeout
  and sweep. (`run_steps()` is `run()` without the map of results: the bench reads the results it
  needs. Before it existed the driver called `run()`, whose map of every finished process is most
  of what `flood.stream` measured on `sync` once the scans were gone.) The bench doesn't reap on the sync scheduler (it had no `reap()` when the suite was
  written).
- **async**: per pump iteration, `drain_ingress()`, `wake_awaiting()`, then, if `has_runnable()`,
  `sync_run_steps(200000, 0.1)` (Ariadne's pump budget; `sync_run()` without its map of results,
  as pycvc's `Exec` runs it); then the finished programs are reaped
  (`get_process_info`, then `reap`). When nothing is runnable the driver either yields
  (`driver=spin`, for throughput) or sleeps 1 ms (`driver=poll1ms`, what pycvc did when its
  program was parked; it now blocks in `wait_for_work()`, which these drivers don't use, so the
  numbers stay comparable with the first runs). The record's `driver` param says which.
- **host**: by default (`host=bare`) the sweep looks only at the programs that just finished and no
  limits are armed: a lower bound. Ariadne arms `max_steps` 5000, `max_time` 0.1 s and `max_memory`
  4 MiB on every action and sweeps every live action with `get_process_info` on every pump
  (`ariadne.cpp:1675-1730`); `flood.small_host` runs both (`host=ariadne`).
- Each scheduler gets the app's state tree as its watch root and the intrinsics (`msg-*`,
  `state-*`, ...) registered with that tree as their root, like a host. No `state_cluster_shard` is
  installed, so `msg-send`'s write into the tree (`state::sendMessage`) returns `no_shard` after
  its registry lookup (`state.cpp:1613-1617`); Ariadne and arisrv hosts install one and pay the
  shard's send path, which these numbers leave out.
- A sweep point gets one `cvc::app`, created before its reps and destroyed after them, and each rep
  a fresh scheduler, host and environment (outside the measured region). The scenarios on the
  app's background pool (`async.*`) build a fresh app per rep instead, outside the region, because
  the pool accumulated state up to the baseline and starts its workers on demand (see "Known
  pathologies"); a shared app would make the reps a trend, not samples. `async.pool_aging` and `async.pool_batches` measure that accumulation on purpose.
- Processes run in their own scope over one shared environment (`environment::extend`): the
  builtins, intrinsics and natives are shared, while each process's top-level `set`s stay its own,
  so concurrent programs don't clobber each other's globals. That is one scope level more than
  pycvc, which runs its one program in its shared environment directly (`pycvc_exec.cpp:565`), and
  than Ariadne, which gives each action a whole default environment (`ariadne.cpp:1657`): every
  builtin lookup walks one more scope. `env=own` (`flood.small`, `flood.small_host`) gives each
  process a whole default environment instead.

## Profiling

A record says how fast a point ran; `--sample` says where the time went. It is a sampling profiler
inside the bench, because the system profilers need rights a developer box often lacks: WPR/xperf
and the Visual Studio collector (`VSDiagnostics`) need elevation (its `stop` fails with
`E_ACCESSDENIED` without it). An in-process sampler needs none, and it sees exactly the measured
region and nothing else.

```sh
# The first measured rep of each point, sampled every 1 ms; files land next to the prefix when
# the run ends:
build/bin/state_exec_bench --scenario sched.single.arith_loop --executor sync \
    --size n=200000 --reps 1 --sample prof/arith
# -> prof/arith.sched.single.arith_loop.sync.n=200000.folded
#    prof/arith.sched.single.arith_loop.sync.n=200000.top.txt
```

Use a build with symbols: Release flags plus PDBs (`/Zi` for the compiler, `/DEBUG` for the
linker, so `/O2` code is what gets sampled). Without PDBs the stacks still come out, named by
export or by `module+offset`.

How it works. When the sampled rep's measured region begins (the meter's `begin()`, where its
clocks start), a sampler thread started at launch wakes every `--sample-us`: it calls
`SuspendThread` on the driver and `GetThreadContext` (control and integer registers only), unwinds
the driver's stack in place with `RtlLookupFunctionEntry` (with a per-sample history table) and
`RtlVirtualUnwind`, writes up to `--sample-depth` addresses into a ring allocated and faulted in at
startup, and calls `ResumeThread`. Only the top frame may lack unwind info (a leaf, whose return
address is at `[RSP]`); a deeper frame without it stops the walk, and the stack is marked
`[unwind stopped]` rather than followed through a guessed address. The walk's own reads stay
between the suspended `RSP` and the stack's base. While the driver is suspended the sampler
allocates nothing, takes no lock and prints nothing, since the driver may hold the heap lock. A
second thread watches each sample from the moment the driver is suspended until the sampler goes
idle after the region: if one keeps the driver suspended over 50 ms (the unwinder waiting on a
lock the driver holds, say), it resumes the driver, the unwind stops, the sample is dropped and
sampling is off for the rest of the region; the record's `sample_warning` says so. A sample that
would land after the region has ended (in the meter's closing probes) is dropped too. The handle
on the driver is opened at launch, so the sampled rep's `handle_count` matches the others'.

The interval comes from a high-resolution waitable timer (Windows 10 1803+), else
`timeBeginPeriod(1)` and `Sleep`, else spinning on `QueryPerformanceCounter`, whichever first keeps
the mean interval within 25 % at startup. With `timeBeginPeriod` the raised timer rate is on only
while a sampled region runs (it makes every 1 ms sleep in the process last 1 ms instead of
`sleep_1ms_ns`, so a `poll1ms` driver's sampled rep runs differently from its others). Ticks are
paced against a schedule: the high-resolution timer fires on a ~0.5 ms grid, so a single 1 ms wait
takes 1.5 ms, but a late tick shortens the next wait and the mean stays at 1 ms (the jitter also
keeps the samples from locking onto a periodic loop). The header line names the timer and any it
passed over; the records carry the achieved mean (`sample_interval_us`). Both threads start
floating before the driver is pinned and are then moved off the driver's CPU and its SMT sibling,
so a spinning sampler never competes with the driver for its core (the header says so).

A sample whose RIP sits at the return of a system-call stub in `ntdll.dll` or `win32u.dll` (the
bytes before it are `syscall`, the bytes at it the `ret; int 2Eh; ret` every x64 stub ends with,
so a stray `0F 05` inside other code does not count) caught the driver in the kernel. The stub's
export name says which kind: a wait (`NtWait*`, `NtSignalAndWait*`, `NtDelayExecution`,
`NtRemoveIoCompletion*`, `NtReplyWait*`, `NtUserMsgWait*`, `NtUserWaitMessage`) counts in
`samples_waiting`, its folded stack ends in `[waiting]`, its self time goes to `[waiting] <stub>`,
and the top list breaks the waits down by caller (the first frame outside ntdll, KERNELBASE,
KERNEL32 and win32u); any other system call (`NtAllocateVirtualMemory`, `NtYieldExecution`, ...)
counts in `samples_syscall` and ends in `[syscall]`.

When the run ends, with every point measured, the bench loads DbgHelp (at run time, so a run
without `--sample` never loads `dbghelp.dll`), calls `SymInitialize` on the process, searching the
exe's directory and the directory of the `cvc.dll` that was loaded, with `SYMOPT_UNDNAME |
SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES`, names each address (`SymFromAddr`, cached per address;
a return address is looked up one byte back, at its call) and its module (`SymGetModuleBase64`),
and writes for each sampled rep:

- `<stem>.folded`: collapsed stacks, `outer;...;inner count`, one line per distinct stack. Names
  lose `cvc::state_exec::`, template argument lists over 24 characters become `<...>`, and frames
  outside `cvc.dll` and the bench carry their module (`ntdll!RtlAllocateHeap`). Functions are told
  apart by module and full name: two that shorten to the same label get ` #2`, ` #3`, ... (in the
  order the run met them), so overloads and instantiations stay separate. A stack cut at the depth
  starts with `[truncated]`, one stopped at a frame without unwind info with `[unwind stopped]`.
- `<stem>.top.txt`: the sample count and achieved interval, how long samples held the driver,
  running versus waiting versus other system calls, the waits by caller, then the top 40 functions
  by self samples, the top 40 by inclusive samples (a function counted once per stack it is on),
  and the top 20 source lines by self samples (`SymGetLineFromAddr64`, per line and function), as
  percent of the samples. A failed `SymInitialize` is a `WARNING` line here and on stderr.

To view a folded file, drop it on [speedscope.app](https://www.speedscope.app) (it opens collapsed
stacks as they are; "Left Heavy" and "Sandwich" are the useful views), or make an SVG with
`flamegraph.pl stem.folded > stem.svg` from Brendan Gregg's FlameGraph scripts.

Limits:

- Windows x64 only (MSVC or clang-cl, which have `__try`). Elsewhere `--sample` says so on stderr
  and the run goes on unsampled. On Linux use perf on the whole process, e.g.
  `perf record -F 999 -g --call-graph dwarf -- build/bin/state_exec_bench --scenario ... --reps 1`,
  then `perf script | stackcollapse-perf.pl` for the same folded format; it sees setup and
  teardown too, so keep the sizes large enough that the region dominates.
- Only the driver thread is sampled. Scenarios whose work runs on the app's pools or lanes
  (`async.*`) show the driver waiting; their worker threads are not followed.
- The sampled rep is slower (every sample stops the driver for a few to tens of microseconds) and
  its `process_cpu_ns` includes the sampler's thread. Only the first measured rep is sampled unless
  `--sample-all-reps` is given, so the other reps' timings stay clean; compare timings from
  unsampled runs only.
- `--sample` costs memory and handles for the whole run, sampled reps or not: the ring (33 MB at
  the default depth), the two threads and their handles, so its records show two more threads,
  about six more handles and about 35 MB more private memory than an unsampled run's. Each sampled
  rep's stacks are copied out of the ring until the run ends (a few hundred KB per sampled
  second), which later records' memory includes. DbgHelp and its PDBs (over 100 MB with `cvc.pdb`)
  load only after the last point, so no record's memory, handles or peaks include them; the price
  is that the files appear only at the end, and a run the hang watchdog ends (exit code 3) writes
  none.
- Without `--sample` nothing runs: no thread, no ring, no `dbghelp.dll` (it is loaded at run time,
  not imported), one false flag tested per region.
- A sample sees where the driver is, not whether it had a CPU: on a busy machine a driver preempted
  in user code is sampled as running there. `[waiting]` only marks a driver blocked in a waiting
  system call.
- The ring holds about 65 s of 1 ms samples at depth 64 (4 Mi frame slots, never more than 1 Mi
  samples); a longer region keeps the last ones (`samples_overwritten`). Stacks deeper than
  `--sample-depth` (deep recursion in the recursive evaluator) lose their outer frames, so their
  inclusive counts are low; raise the depth.
- The stack is unwound in place while the driver is suspended, as asked of the design, rather than
  copied and unwound after resuming it (as Chromium's sampler does). For code in loaded images
  `RtlLookupFunctionEntry` reads the loader's tables without blocking, but code registered at run
  time (dynamic function tables, JIT code) is looked up under a lock the driver may hold; the
  watchdog is the backstop for that.
- Inlined functions are attributed to the function they were inlined into (DbgHelp names the
  physical function); source lines still point into the inlined code.
- Without Windows' own PDBs, frames in `ntdll.dll` and the other system DLLs are named after the
  nearest export. Where the image's `.pdata` puts the start of the function holding the address
  past that export, the frame is named by that start instead, so a heap internal shows as, say,
  `ntdll!RtlAllocateHeap+0x1200` (the function starting 0x1200 bytes past `RtlAllocateHeap`), and
  distinct internals stay apart. Read them as "inside ntdll". `_NT_SYMBOL_PATH` (and
  `_NT_ALT_SYMBOL_PATH`) are added to the search path, so a local symbol cache or a symbol server
  there names them properly (a server also needs `symsrv.dll` beside the `dbghelp.dll` that gets
  loaded).
- The sampled rep's numbers carry the sampling: each sample holds the driver suspended for about
  30 us (`sample_held_us_mean`; on the machine this was written on, about 3 % at 1 ms), and caches
  disturbed by the sampler cost a little more.

## Scenarios

`--list` prints the sizes. Each scenario runs every executor it lists at every sweep point.

### eval.* (recursive, stackless)

The bare evaluators, run to completion on a pre-parsed AST: `evaluator::evaluate` for `recursive`,
`create_state` and `step` until done for `stackless`. The same program for both:

| program | work per iteration |
|---------|--------------------|
| `arith_loop` | `(set s (+ s i))` in a `while` loop |
| `fib` | a call of a recursive `defun` (an iteration is a call: `2 fib(n+1) - 1` of them) |
| `closure_calls` | a call of a stored `lambda` |
| `closure_map` | `collections.map` with a `lambda` over a list (stackless only: the recursive evaluator's natives can't call DSL functions) |
| `list_build_walk` | `append` to a list, then a `for` over it |
| `dict_ops` | `get-attr` + `set-attr` on a dict of `k` keys (dicts are linear vectors: `k` 4, 64, 512) |
| `string_ops` | `str`, `str-concat`, `string.substring`, `string.length`; `lit=long` uses a 24-character literal, past the 15-character small-string buffer |
| `exceptions` | `try` / `raise ValueError` / `catch` |
| `generators` | `next` on `(range n)` until it returns nil |
| `for_range` | `for` over `(range n)` (stackless only: the recursive `for` takes lists only) |
| `native_calls` | a registered trivial native, `(bench-inc s)` |
| `closure_body` | a call of a `defun` of `p` parameters (0, 1, 4) whose body is 1 or 3 forms (`forms`): a binding per parameter, and a body of more than one form evaluated as a `(begin ...)` list (rebuilt on every call when this suite was written; see "Known pathologies") |
| `lookup_depth` | the arith loop over globals run `depth` scopes down (0, 4, 16 nested closures), so each reference walks `depth + 1` scopes; `names=long` uses 24-character names |
| `try_noraise` | a `try` whose body doesn't raise: the form's setup alone |
| `raise_depth` | a `raise` `d` calls deep (0, 16, 64), caught at the top: traceback capture and unwinding |
| `yield_gen` | a value from a DSL `generator` that `yield`s (stackless only) |
| `tail_rec` | one level of a tail-position self call `n` deep (1e3, 1e4, 1e5; no TCO, so the stack grows: `heap_delta_bytes`); stackless and schedulers only, the recursive evaluator would overflow the C++ stack |
| `range_create` | `(next (range 3))`: a generator built and stepped once |
| `method_send` | `(send o "m" s)` with `m` defined `depth` classes up the `__super__` chain (1, 4; stackless only) |

Read `ns_per_iter` across executors: that is the same work. `ns_per_step` is not comparable
between them: a recursive "step" is an `eval_form` (one per AST node), a stackless step is one
phase of a frame (about twice as many).

### sched.single.* (sync, async)

The `eval.*` programs from `arith_loop` to `native_calls`, and `tail_rec`, as one process on each
scheduler, submitted as a pre-parsed AST. The difference from `eval.*.stackless` in `ns_per_iter`
(both run the stackless evaluator) is the scheduler's per-step overhead: selecting the process, the
per-step guards and clock reads, and on the async scheduler the ingress drain and the coroutine
frames.

`sched.single.*`, `flood.small` and `msg.*` have two more sweep keys, both at one value by default:

- `policy`: the scheduler's policy. `rr` (round robin, the default), `priority` or `priority_rr`.
  `rr` is the bench's short name only: on the state tree `state_exec.policy` takes `round_robin`,
  and logs `rr` as unknown.
- `locks`: which lock manager the scheduler gets (docs/STATE_EXEC_LOCKS.md 11.2). `none` (the
  default) passes none: the scheduler every existing suite builds, which makes its private manager
  and lock home only at its first lock request, so programs that never lock run as they did
  before the locks. `private` gives the scheduler a single-mode manager of its own through
  `set_lock_manager`, which attaches the home at once, so its points carry an attached home's
  per-step costs (design 8.8). `shared` gives it a shared-mode manager of its own (design 8.3:
  every manager operation under the manager's mutex), attached the same way; the async
  scheduler's home attaches with `lock_attach{cross_thread}` (`threads_compiled_in`), as pycvc's
  `Exec` attaches its own. From phase L3 an attached home pays a port test and a progress store
  per step (design 8.4, 8.8), so the async `locks=shared` points are the threaded hosts' shape: an
  `async_scheduler` with a shared-mode home, running a program that never locks, which is what
  pycvc's `Exec`s run for a program without `with-lock`, and `app::exec_scheduler()` too when the
  app's manager is shared. A plain `ari` run makes it `single`, attached on one thread: the
  async `locks=private` shape. Any other value is skipped, with a line saying so.

`msg.*` has a third, `flow` (IO-1, docs/roadmap/ARIADNE_STDIO.md 5.3): `none` (the default) leaves
the scheduler's channel table empty, as every document without `capacity:` or `full:` does;
`other` declares a policy for one channel the programs never use (`bench.other`), so each send,
delivery and pop on the undeclared channels they do use looks the table up. Any other value is
skipped. `compare run.jsonl run.jsonl --pair flow=none:other` is what a document with one declared
channel costs the rest.

Sweep them with `--size policy=rr,priority_rr` or `--size locks=none,shared`, and compare the two
sides of a sweep with `compare --pair` ("Runner options"; L3's gate is under "lock.cross_thread",
"The phase L3 gates"). Records from binaries that predate the keys still match, because both are
implicit defaults.

The async points also take `driver`, at one value by default, `spin`: the bare scheduler pumped by
the loop of "How the schedulers are driven" (`poll1ms` sleeps 1 ms when idle instead of
yielding). Threaded execution's Stage 1 adds a value and a key:

- `driver=group`: the same program pumped through an `exec_group` at threads 0, by the app's
  `exec_pool` (`pool_options{}`), which pumps it on the driver with the same slices
  (`exec_group::pump`: the group's token taken, its registry and `math.random` stream bound,
  `drain_ingress`, `wake_awaiting`, `sync_run_steps`). The submit copies the AST, as a group's
  `execute` does (td B12). At `locks=none` the group is built without the app, so its scheduler
  has no lock manager, as the bare one; at `locks=private` it is built on the app and attached to
  the app's manager (single at threads 0), the `locks=private` shape. Other `locks` values and
  policies but `rr` are skipped. It takes the same steps (`state_exec_bench_gates` pins them).
- `base`: what the group's global env and each process's scope extend. `own` (the default) is the
  world's own default environment with the bench's natives and intrinsics, as for `driver=spin`;
  `frozen` is the frozen builtins (td 4.2) with the natives and intrinsics in a scope over them, a
  pooled `Exec`'s shape, so a builtin is one lookup hop further. `base=frozen` with another driver
  is skipped.

Neither is swept by default (`--size driver=spin,group`, `--size base=own,frozen`); the smoke sizes
run both. `driver=group` against `driver=spin` is the pump scope's cost (td 6.3: under 1 ns a
step), `base=frozen` against `base=own` the frozen base's hop ("Threaded execution's Stage 1
gates").

Threaded execution's Stage S adds `slice_steps` to the async points: how many steps one pick may
run of the process, a run (`async_scheduler::set_slice`, threaded-impl/S2.md S2-Q12). `1`, the
default, is today's loop: the bench calls `set_slice` only above 1, so a point at 1 builds the
scheduler as a binary without the key did, and is today's loop only while `CVC_EXEC_SLICE_STEPS`
is unset. A run takes the same steps (`state_exec_bench_gates` pins them at 256); what it saves is
the per-pick work done once a run rather than once a step (the selection, the guards, the clock
reads and the accounting), which is why `ns_per_step` falls. Sweep it with `--size
slice_steps=1,16,64,256,1024`; the smoke sizes run 1 and 256. `slice_seconds` stays at its
default, 1 ms, past what most runs of these programs take (1024 steps of 100-550 ns each, on the
spike's numbers: S2.md section 11). Records from binaries without the key match
`slice_steps=1`, an implicit default. A value that is not a step count of 1 or more is skipped,
with a line saying so. The Stage S gate pairs 1 with 256 in one binary ("Threaded execution's
Stage S gates").

### flood.small (sync, async)

`n` tiny programs, half `(+ 1 2)` and half a 10-iteration loop, submitted at once as source text
(so parsing, or on the async scheduler the in-process read, is part of each), then run to the end.
It reports per-program latency, throughput, peak memory, the processes left behind
(`extra.processes_left`) and the submit phase's share (`extra.submit_ns_total`,
`extra.ns_per_submit`). On the async scheduler `reap=1` reaps each program as it ends and `reap=0`
doesn't. `env` is `extend` or `own` (above). `n` is 100, 300 and 1000 by default: every step scans
every process the scheduler holds, so a flood submitted at once costs O(n^2) on both schedulers
(n=1000 takes 2-3 s a rep; n=10000 several minutes). Sweep further with
`--size n=3000,10000 --timeout 900`. Since everything is submitted at once, most processes are
live for most of the run whether or not they are reaped; `flood.stream` separates the cost of
finished processes kept. It takes the `policy` and `locks` keys (`sched.single.*`).

### flood.small_host (async)

`flood.small` at `n=300` with `host=bare` against `host=ariadne` (Ariadne's limits armed, every
live process swept each pump), `watch=1` against `watch=0` (no watch root: no settings reads per
submit and per charge from the tree), and `env=extend` against `env=own`.

### flood.large (sync, async)

`p` loops at once, `work / p` iterations each, so the total work is the same at every `p`
(1, 10, 100, 1000). At large `p` each loop is short (at `p=1000`, 10 iterations, the same program
as `flood.small`'s loop), so parse, submit and exit weigh in; `sched.scaling` measures the pure
per-step cost against the process count. `extra.finish_spread` is (last finish - first finish) /
last finish: near 0 means round robin kept them level.

### flood.mixed, flood.mixed_stream (sync, async)

`flood.mixed`: `large` long loops submitted first, then `small` tiny programs, all at once.
`latency_ns` is the small programs' submit-to-finish latency, `extra.latency_large_ns` the long
ones'. On the sync scheduler the finished small programs stay in every scan the long loops' steps
make, which is most of the sync-async gap here.

`flood.mixed_stream`: `live` endless loops (10, 100) start first; then one `(+ 1 2)` is submitted
per pump of `slice` steps, as Ariadne submits an action per frame, until `small` of them have
finished. `latency_ns` is each small program's submit-to-finish latency at a fixed live set. The
loops are killed afterwards (and checked to be still running).

### flood.stream (sync, async)

`r` batches (20) of `b` (500) `(+ 1 2)` programs into ONE scheduler, each batch run to the end
before the next is submitted. `extra.batch_ns` (every batch), `batch_first_ns`, `batch_last_ns` and
`batch_last_over_first`: batch time rising with the batch index is what keeping finished processes
costs (the sync scheduler never erases one; async `reap=0`).

### sched.scaling, sched.bystanders, sched.watch_poll (sync, async)

Steady-state cost per step, with nothing submitted or finishing in the region:

- `sched.scaling`: `p` endless loops (1 to 2000), warmed up, then exactly `steps` (50000) steps
  timed: `ns_per_step` against the number of runnable processes. `extra.fairness` is the fewest
  steps a process got over the most. The step count is checked exactly, and every loop must still
  be running.
- `sched.bystanders`: one endless loop beside `b` processes (0 to 3000) parked on a channel nobody
  sends to: the loop's `ns_per_step` against `b`, since the scans walk parked processes too.
  `extra.loop_share_of_steps` is the loop's share of the steps (below 1 means parked processes were
  stepped).
- `sched.watch_poll`: the same with `w` parked processes (0 to 1000) that each registered a
  `state-watch` on a path of its own (`watch=1`) or not (`watch=0`, the control). A scheduler polls
  its watches only once something under their root changed (a change counter on the root node), so
  with nothing written no step polls. Two keys write, and move the root:
  - `chroot`: 1 registers the watches from a context of their own, chrooted at `bench.doc` on the
    same scheduler, as a document's processes are; the loop's context stays unchrooted. A
    `watch=0` point has nothing to chroot and is skipped at `chroot=1`.
  - `writes`: `elsewhere` makes the loop `state-set` the node `bench.elsewhere` every iteration:
    under the app root, outside every watched path and outside `bench.doc`. Unchrooted, each write
    changes the watches' root, so the next step polls all `w` watches. A chrooted watch's root is
    its chroot (Stage 0, td 4.8, a counter per root; before Stage 0 a chrooted `state-watch` moved
    the whole scheduler's watch root there), which those writes never change, so they poll
    nothing: `chroot=1 writes=elsewhere` should cost what `watch=0 writes=elsewhere` does.

  Stage 0's gates: `chroot=0 writes=none` within 3 % of the base (the implicit defaults match the
  base's points, which have neither key); `chroot=1` and `writes=elsewhere` recorded, `chroot=1`
  paired with `chroot=0` in the candidate over two runs in reverse order (`--size chroot=0,1`, then
  `--size chroot=1,0`, and `compare --pair chroot=0:1`).

### sched.slice_fair (async)

Threaded execution's Stage S: what runs cost round robin's fairness. `p` (3) equal endless loops,
`sched.scaling`'s measurement (warmed up until each has started, then exactly `steps`, 50000,
timed, the step count checked and every loop still running), at `slice_steps` 1 and 256, both by
default:

- `extra.fairness`: the fewest steps a loop got over the most, as in `sched.scaling`, with
  `extra.process_steps_min` and `extra.process_steps_max`;
- `extra.process_steps_spread`: the most less the fewest. Round robin one step a pick keeps it at
  1 or less; runs of 256 let it reach about a run, 256 (the warmup's and the measurement's last
  runs are clipped to their budgets, so it is seldom a multiple of 256).

`step_time=on` (both values by default) arms `max_step_time` (1e6 s, never reached) on every loop.
Such a process keeps one step a pick at any `slice_steps`, so at 256 its spread should stay at 1
or less and its `ns_per_step` within the noise of 1's: the `max_step_time` point. Check the first
with `gate RUN --scenario sched.slice_fair --where step_time=on --metric
extra.process_steps_spread --max 1`, and the second in the `step_time=on` rows of `compare RUN RUN
--pair slice_steps=1:256` (or in `limits.max_step_time`'s, under "limits.*").

### sched.sleepers (sync, async)

`n` processes (1, 100, 300) each `(sleep 0.001)` 20 times (n=1000 took 13-21 s a rep). `extra.driver_cpu_per_wall` near 1.0
means the driver spun while everything slept; `extra.lateness_ns` is each program's latency minus
the 20 ms it asked for; `extra.steps_per_wall_s`.

### sched.gc_spike (sync)

One process holding a list of `n` items (0, 1e4, 1e5) while it makes 2000 closures in fresh
scopes, stepped one `step()` at a time with each step timed. `extra.step_ns` (p50/p99/max): an
unsliced collection or release shows as the max.

### async.flood.noop, async.flood.sleep1ms, async.flood.cpu100us (async, sync)

`n` programs (10, 100, 1000), each calling one async function once, registered with
`register_async_fn` on an `async_host`. The kernel returns its argument at once (`noop`: the call's
pure overhead), after blocking for 1 ms (`sleep1ms`: I/O-like; on Windows a high-resolution
waitable timer, since `sleep_for(1 ms)` there lasts a ~15.6 ms timer tick), or after 100 us of busy
CPU (`cpu100us`). `where` picks the executor:

- `background`: the app's background task pool (`async_host(async_scheduler, app)`, the same as
  `app::exec_async_host()`); the process parks until the kernel's result comes back through the
  ingress.
- `lane`: a `cvc::async_lane` added with `add_lane`: one persistent thread, FIFO.
- `inline`: the sync scheduler's host; the kernel runs inside the step, which blocks.

Both drivers run on the async scheduler. `async_latency_ns` is the time from a kernel's end to its
caller's end (the completion path: ingress, drain, wake, resume). `extra.kernel_threads` is the
number of distinct OS threads the kernels ran on (on the background pool: its persistent workers
that took a call, at most its size; one per call before them; one for a lane); `threads_created`
and `app_threads_after` show the same from the process and the app (pooled kernels have no entry
in the app's thread map any more, so `app_threads_after` is 0).

With `where=background`, a point that makes more calls at once than the app's background pool has
workers (`app::getThreadPoolSize()`, the hardware concurrency) is skipped unless
`--bg-oversubscribe` is given (`n` here, `k` for `async.futures`, `b` for `async.pool_batches`, `c`
for `async.inflight_tax`, `m` for `async.compute_fanout*`): on builds before the persistent-worker
pool, the pool stalls 5 s per key collision past its size and can hang (see "Known pathologies"),
so the skip keeps those builds comparable. The skip is printed. With `--smoke` the count is clamped
to the pool size instead, so hosted CI runners with 2-4 workers still run the path. To measure it:
`--scenario async.flood.noop --size n=100 --executor async --bg-oversubscribe --timeout 60`; the
watchdog ends the process if it hangs.

### async.futures (async, sync)

One program launches `k` futures with `<fn>-async` and waits with `await-all`; `kernel` is `noop`
or `sleep1ms`, `where` as above. `extra.await_all_tail_ns` is the time from the last kernel's end
to the program's end.

### async.pool_aging, async.pool_batches, async.pool_retention (async)

What the background executor accumulates in one app, against a lane:

- `pool_aging`: ONE program making `k` sequential calls (100, 1000, 3000) with at most one in
  flight, so the pool never oversubscribes. `extra.first_ns_per_call` and `last_ns_per_call` are
  the mean time per call over the first and the last 10 % (from the kernels' end times), and
  `last_over_first` their ratio; `app_threads_after` is the app's thread-map entries.
  `extra.first_fast_cpu_share`, `last_fast_cpu_share` and `fast_cpu_share` are the share of those
  calls (and of all of them) whose kernel ended on a CPU of the fastest efficiency class: P-cores
  on a hybrid part (Windows; -1 elsewhere or on a uniform part). The kernels' threads float, and a
  call is mostly the OS waking one, so where they land sets the time per call more than either
  executor does: on a Core Ultra 9 185H, stretches of calls with at least 99 % of kernels on
  P-cores took a median 9.1 us a call, and stretches with under half on them 22.5 us. Read a
  change in `first_ns_per_call` or `last_ns_per_call` against these shares before reading it as
  the executor's.
  Each call is also split: `extra.turnaround_ns`, from the previous kernel's end to this call
  being made, is `handoff_ns` (to the first step slice after that end: the completion posted, seen,
  drained and woken) plus `driver_work_ns` (from that slice's start to the call: the steps); and
  `wake_ns` runs from the call being made to its kernel starting (the post, and the kernel thread
  picking it up). Each is the mean of its middle 90 % (the clock's ticks are 100 ns on Windows,
  and a call the OS preempted would swamp a plain mean), over all calls; `first_` and `last_`
  forms of `driver_work_ns` and `turnaround_ns` cover the first and last 10 %. The kernel thread
  spins a few us in its wait before it blocks, so the wake is bimodal: `slow_wake_share` (with
  its `first_` and `last_` forms) is the share of wakes over 2 us. On a Core Ultra 9 185H with the
  kernels on one P-core, the spin lasts about 5.2 us: a call made within it waits about 1 us for
  its kernel, one made after it about 7 us. The driver's turnaround is about 5.1-5.3 us, right at
  that edge, and the two feed each other: with 25 ns more driver work per call, `driver_work_ns`
  rose about 250 ns, `slow_wake_share` 0.1-0.2 and the time per call 11-26 %; with 100 ns, about
  400 ns, 0.1-0.4 and 15-31 % (interleaved, quiet, up in 8-10 of 10 rounds). Over a run,
  `driver_work_ns` grows 13-19 % and `slow_wake_share` from under 0.1 to about 0.5, which is what
  makes `last_ns_per_call` 40-50 % above `first_ns_per_call`. So neither the time per call nor any
  leg is linear in the executor's cost: compare executors on the step scenarios (`inflight_tax`,
  `sched.single`), and read a `pool_aging` change against `slow_wake_share`; one that moves it is
  mostly calls crossing the spin. (S1a's pool_aging points were +6.5 % to +15.7 % slower in 15-18
  of 20 quiet rounds, from a step cost of at most about 1 % in `inflight_tax`.)
- `pool_batches`: `r` batches (20) of `b` (16) concurrent calls into one app: `extra.batch_ns`
  against the batch index.
- `pool_retention`: `k` (100) sequential calls whose kernel returns a 1 MiB string that the program
  drops: `extra.private_bytes_per_call` and `heap_bytes_per_call` near 1 MiB would mean every
  call's result is kept until the app goes.

### async.inflight_tax (async)

`c` callers (0, 1, 4, 8; `--size c=20` for more) blocked in async calls that stay in flight (on the background pool, or on
`c` lanes, one per caller), then one `arith_loop` process (`n` 10000) timed: its `ns_per_step`
against `c`. `rate=tree` leaves the callers' step rate to the tree, read live (the async
scheduler reads it again at a charge only once something under the watch root changed);
`rate=opt` sets `execute_options::async_steps_per_cpu_ms` on them. `watch=0` (sweepable) drops the
watch root. The latch is released after the region and every caller must return its argument.

### async.compute_fanout, async.compute_fanout_narrow, async.compute_fanout_herd (async)

Kernels that run `parallel_for` over `app.computePool()`:

- `compute_fanout`: `m` processes (1, 4, 16), each making `r` calls of 64 chunks of 50 us, as wide
  as the pool. Each fan-out saturates the pool alone, so serializing them costs no throughput.
  `extra.pool_efficiency` is the chunk work over (wall time x pool concurrency).
- `compute_fanout_narrow`: 4 chunks of 1 ms at most 4 wide, `m` 1 and 4, `r` 5: fan-outs that
  could run side by side. `extra.fanout_stretch` is the median fan-out's time over the time it
  takes alone (about 1 if concurrent fan-outs overlap, about `m` if they serialize);
  `extra.fanout_wait_ns` is the time from calling `parallel_for` to its first chunk starting.
- `compute_fanout_herd`: `r` (200) fan-outs of 22 chunks of 1 us at most 2 wide:
  `extra.fanout_ns` is mostly waking the pool's workers.

### msg.* (sync, async; msg.ingress async)

- `pingpong`: two processes, `r` (2000) round trips of `msg-send` / `msg-recv`, beside `bystanders` (0,
  100, 1000) processes parked on another channel; `extra.round_trip_ns`.
- `producer_consumer`: one producer `msg-send`s `m` messages, one consumer receives them
  (`max_pending_messages = 0`, unbounded, so nothing is dropped); `extra.messages_per_s`.
- `broadcast`: `k` receivers parked on one channel, one sender; per round the sender polls a
  native (`bench-parked`, which reads the `k` receivers' status) until all `k` are parked, sends
  once, and collects `k` acks. `extra.ns_per_delivery` is per receiver per round, the polls
  included; `extra.parked_polls` and `parked_poll_ns` are the polls' count and time, and
  `ns_per_delivery_without_polls` takes their time out (the polling loop's own DSL steps stay in).
- `fanout`: one sender cycling `m` rounds over `k` receivers (10, 100, 300; k=1000 took ~24 s a rep), each on its own
  channel, no gate (a send to a receiver that isn't parked queues): `extra.ns_per_delivery`.
- `ingress`: `t` native threads (1, 4) calling `async_scheduler::post_message`, the thread-safe
  entry, into `r` parked receivers: `extra.messages_per_s` and `extra.post_to_receive_ns`.
- `tee`: one producer sends `m` (2000) messages of `bytes` (16, 65536) bytes on `bench.q`, whose
  policy copies each to `k` (0, 1, 8) channels (IO-1b's `tee:`, `channel_flow_policy::copies`),
  each read by its own consumer, as `bench.q` is. The channel and its copies are declared
  capacity 64, `full: wait`, so the slowest reader paces the producer and the copies stay
  bounded. `extra.ns_per_send` against `k` is what the copies add; `extra.copies_per_s` counts
  them. A run fails if a copy target took fewer than `m` copies.

All of them take the `policy` and `locks` keys (`sched.single.*`).

### native.* (sync, async)

The per-call cost of one call of a kind: a loop of `n` iterations with the call against the same
loop without it, `rounds` (3) of each alternated within every rep, the fastest of each kept. The
record is the fastest run with the call; `extra.baseline_wall_ns` and `baseline_steps` are the
loop's without it; `extra.ns_per_call` is the difference over `n`; `extra.steps_per_call` the
evaluator steps the call form adds; `extra.native_ns_per_call` the difference less those steps at
the baseline's ns/step, the call itself. `plain` is `(bench-inc i)`; `apply` is
`(apply bench-inc (list i))`, the list included; `state_get` and `state_set` read and write a node
`depth` levels down (1, 4, 8), from an unchrooted context (`chroot=0`) or one chrooted at
`bench.doc` (`chroot=1`, `apply_chroot`, as `lock.uncontended` does; the node is then at
`bench.doc.<path>`, the same walk under the chroot); `state_delete` is a `state-set` and a
`state-delete` with `nodes` (100, 10000) other nodes under the root; `state_data_set` is
`(state-data-set "bench.data" (list i 1 2 3 4 5 6 7))`, the list included; `msg_send` sends to a
channel nobody receives on, so messages queue up to `max_pending_messages` (1024) and are then
dropped. These are differences of two timed loops: use 5 reps or more before reading a change in
them.

What threaded execution's Stage 0 (docs/STATE_EXEC_THREADED.md 4.3, 4.8) changed here:

- `state_get` and `state_set` take pinned walks, and a chrooted context holds its chroot's chain
  pinned. Gate: `chroot=0` within 3 % of the base (the base's points, which have no `chroot`,
  match it through the implicit defaults). `chroot=1` is recorded, and paired with `chroot=0` in
  the candidate over two runs in reverse order (`--size chroot=0,1`, then `--size chroot=1,0`).
- `state-delete` unlinks its one node. Before, it marked the node expired and swept the whole tree
  for expired nodes, so `state_delete` cost grew with `nodes`; now it follows the path's depth.
  Recorded; expected far better at `nodes=10000`.
- `state-data-set` stores an isolating copy of a list or dict. `extra.data_nodes_per_call` is the
  deep-data nodes the process was charged per call (its `data_nodes` with the call, less without,
  over `n`): the copy's nodes, plus, on the async scheduler, whose host data defaults release a
  dropped value through the step's budget, the release of the list each call replaces. Before Stage
  0 it was that release alone: about 9 on `async`, 0 on `sync`.

`native.state_atomic` times the atomic updates against `state-set`, on a node `depth` levels down
(1, 4). The node starts at 0 before each timed loop and must end at `n`. `op` picks the loop body:

- `set`: `(state-set P (+ i 1))`;
- `incr`: `(state-incr P)`;
- `cas`: `(state-cas P i (+ i 1))`, which succeeds and writes on every iteration.

Its gate (docs/STATE_EXEC_LOCKS.md, 11.2) is `incr` and `cas` each at most 1.1x `set` in
`extra.ns_per_call`, on both schedulers and both depths. It is a paired gate: take two runs, the
second with the order reversed (`--size op=set,incr,cas`, then `--size op=cas,incr,set`), pool
them, and run

```sh
python3 tools/bench/state_exec_bench.py compare pooled.jsonl pooled.jsonl --pair op=set:incr \
    --metric extra.ns_per_call --threshold 10 --max-noise 10 --fail-on-worse
```

and the same with `--pair op=set:cas`. `cas` takes one more argument than `set` and `incr` one
fewer. `extra.steps_per_call` shows the difference in evaluator steps, so a `WORSE` verdict can be
told apart from an extra argument's lookup.

### footprint.idle_process (sync, async)

`n` processes (1000, 3000) parked on `msg-recv`: `extra.heap_bytes_per_process`,
`working_set_bytes_per_process` and `private_bytes_per_process` are the deltas across submitting
and parking them, divided by `n`. The heap figure is the reliable one. The region ends when every
process has parked, so it holds no time with everything idle; `sched.sleepers` and
`sched.bystanders` measure what idle processes cost.

### footprint.closure, footprint.closure_forms, footprint.environment (stackless)

`n` closures kept in a list: sharing one environment (`closure`, a one-form body; `closure_forms`,
a body of two forms, which a call evaluates as a `(begin ...)`), or each over an environment of its
own made by a call (`environment`). `extra.heap_bytes_per_item`; the difference between `closure`
and `environment` is what an environment costs.

### limits.* (sync, async)

The `arith_loop` process with one resource limit armed, set beyond what it uses, so only the
guard's cost is measured: `max_time` 1e6 s, `max_memory` 1 GiB, `max_steps` 2^62, and
`max_step_time` 1e6 s (async only: the sync scheduler ignores `max_step_time`). Compare
`ns_per_step` with `limits.none`.

- `max_time_ariadne`: `max_time` 0.1 s, Ariadne's action default, on a loop sized (`n` 8000) to run
  ~70 ms, so its second half runs past the budget's midpoint, where every step also reads the
  thread's CPU time. It must still finish. Resize `n` on a much faster or slower machine.
- `max_memory_bigheap`: the loop holding a list of `b` (100000) items, `mem=none`, `mem=1g`, or
  `mem=near` (`max_memory` = what the process measures to unlimited, x 2; a tighter budget
  makes the async scheduler's sliced `collect` hit the allocation limit). `extra.heap_measurements` counts the measurements.
- `ariadne`: an Ariadne action's process. All three of the limits Ariadne arms on an action, as
  `ariadne.cpp` sets them: `max_steps` 5000, `max_time` 0.1 s and `max_memory` 4 MiB, so every step
  pays the step cap's test, the deadline guard, and the memory tracker's lookups for the
  allocation guard and the heap accounting. The loop is sized to finish under them, as an action
  must: `n` 150 is 4070 steps (27 an iteration and 20 more, the numbers `state_exec_bench_gates`
  pins), under the cap and far short of `max_time`'s midpoint, where the CPU reads would start.
  `n` above 184 is killed at the cap. Compare it with `limits.none` at the same `n` (`--size
  n=150`).

Every `limits.*` scenario but `max_memory_bigheap` takes `slice_steps` on its async points
(threaded execution's Stage S; `sched.single.*`), 1 by default, 1 and 256 in the smoke run. Two of
its points are Stage S's:

- `limits.ariadne` at 256 against 1 is what runs save an Ariadne-shaped action, whose limits make a
  step dearer than `sched.single.*`'s (`compare RUN RUN --pair slice_steps=1:256`);
- `limits.max_step_time` at 256 against 1 is the `max_step_time` point: such a process keeps one
  step a pick at any `slice_steps` (S2-Q12), so 256 should change nothing, `steps_total` included.
  `sched.slice_fair`'s `step_time=on` points show the same through the interleaving, exactly.

### data.copy_equal, data.print_floats, data.release (stackless, sync, async)

Deep data, `n` 1e3 and 1e5 (1e3 and 5e3 for `print_floats`: `str` caps its result at 64 KiB): a `slice` copy of a list and `=` of the two (`copy_equal`), `str` of a
list of floats (`print_floats`: one formatted double each; the stackless evaluator's answer is the
reference the schedulers must match), and building then dropping a nested list (`release`). On the
schedulers `deadline=1` arms `max_time`, which adds a clock read per node in the walks.
`extra.ns_per_node`; `steps_by_kind.data` shows the slicing on the async scheduler.

### mt.independent (stackless)

`t` threads (1, 2, 4, 8, and 12, 16, 20 for threaded execution's ceiling, td 6.3), each with its
own stackless evaluator and default environment, running `fib 18` or 2000 caught raises `runs` (5)
times; `ast=private` parses per thread, `ast=shared` runs one parsed AST on every thread.
`ns_per_iter` is aggregate; `extra.speedup` is t x the single-thread time (measured in the same
rep) over the wall time, from the barrier to the last join; `extra.thread_ns_per_iter` is per
thread; `extra.allocs_per_iter_all_threads`; `extra.threads_on_lower_efficiency_class` (Windows)
counts the threads that ended on a slower core class. These are the "before" numbers for threaded
execution: refcounts on a shared AST, the global exception class tables and the allocator under
contention. Each thread collects the reference cycles its runs left (`collect_cycles`; fib's
`defun` makes one a run) before it ends, a few microseconds inside the region: the collector tracks
them per thread, so nothing else could free them, and LeakSanitizer would report them.

### mt.multi_exec (async)

Threaded execution's Stage 0 (td 6.3): a scheduler per thread, sharing only the runtime and one app
tree. `t` threads (1, 2, 4, 8) each pump an `async_scheduler` of their own, in a world of their own
over the point's one app: the app tree's intrinsics, the hosts' parser and data defaults, the app
tree as its watch root (so every submit reads the scheduler's settings from that one tree, on every
thread), and an async host on the app's background pool (`make_host("background")`). Each thread
is pumped as pycvc's `Exec::run` pumps its scheduler (as `lock.cross_thread`'s are):
`drain_ingress()`, `wake_awaiting()`, a `sync_run_steps(2000000, 0.05)` slice while anything is
runnable, else `wait_for_work(now + 50 ms)`. It runs its program, a parsed AST of its own,
`runs` (5) times, one run at a time to its end, reaping each, as `Exec::run` runs one program at a
time. The threads start from a barrier, and the region runs from its release to the last thread's
end.

`prog`:

- `fib` and `exceptions`: mt.independent's programs (fib 18, 2000 caught raises). They touch
  neither the tree nor another thread, so the gate measures how a scheduler per thread scales.
- `tree`: Stage 0's code on every thread, for the sanitizer jobs; recorded, never gated. World j's
  intrinsics are chrooted at `bench.mt.t<j>` (`apply_chroot`), and a bystander is parked in it
  (`msg-recv` on a channel nobody sends to). The program registers a `state-watch` on `w` whose
  handler `state-incr`s `events`, then runs 2000 rounds (50 with `--smoke`) of `state-set` of `x`,
  `state-get` of `x` and `state-data-set` of `k` (a two-item list); every 16th round writes `w`
  and calls `(bench-post i)`, a native that posts to world j+1's scheduler (`post_control`, from
  thread j): a pause and then a resume of its running program (first in, first out, so it is never
  left paused), a signal it has no handler for (dropped at its next step), a `set_priority` of its
  bystander, and a query that reads its stats between its steps. Once its runs are done, thread j
  posts a kill of world j+1's bystander. At t = 1 the thread posts to its own scheduler. The result
  checks the reads: the sum of the `x`s read, plus the last `k`'s first item.

A rep runs, in order: mt.independent's `ast=private` worker on one thread and then on t (not for
`prog=tree`), this scenario on one thread, then on t, the region. `steps_total` is the region's
steps on every thread. Extras:

- `speedup`: t x the one-thread run's time over the region's;
- `ceiling_speedup`: mt.independent's speedup in the same rep, and `of_ceiling`, `speedup` over it
  (not for `prog=tree`, which mt.independent can't run);
- `thread_ns_per_iter` (the median thread), `single_thread_ns_per_iter` (the one-thread run) and
  `independent_ns_per_iter` (mt.independent's one thread): the last two differ by what the scheduler
  and its host cost a program;
- `threads_on_lower_efficiency_class` (Windows);
- `prog=tree`: `watch_events` (the handler's runs in each thread's last run, summed),
  `controls_posted` and `queries_posted` (the commands bench-post and the threads' last posts sent),
  `controls_done` (their `done` callbacks: once each, on the target's thread when a drain applied
  it, or with false from the target's destructor), `controls_applied` (those that ran with true) and
  `queries_run`. They depend on when each command landed, so nothing checks them; with Stage 0's
  `post_control`, `controls_done` equals `controls_posted`.

Gate (Stage 0; td 6.3): at t = 8, `of_ceiling` at least 0.9, for `prog=fib` and for
`prog=exceptions`, on Windows, from one run (`compare --pair` cannot pair two scenarios, which is
why the ceiling is measured in the same rep):

```sh
for prog in fib exceptions; do
  python3 tools/bench/state_exec_bench.py gate run.jsonl --scenario mt.multi_exec --where t=8 \
      --where prog=$prog --metric extra.of_ceiling --min 0.9 --max-noise 10
done
```

A gate that names no `prog` fails, since `prog=tree` has no `of_ceiling`.

The sanitizer jobs (ci.yml's `sanitizers`, `.github/sanitizers/run.sh`; HZ-10) run it at t = 8,
one run of each program, under TSan and under ASan with UBSan and LeakSanitizer:
`state_exec_bench --scenario mt.multi_exec --size t=8 --size runs=1 --reps 1 --warmup 0
--timeout 900 --json san-logs/mt.multi_exec.jsonl`. Each point's line (`t=8 prog=fib runs=1`, and
`exceptions` and `tree`) is required in the log: a run whose points were all skipped would exit 0.
The worker threads collect the cycles their runs left before they end, as mt.independent's do.

### mt.groups (async)

Threaded execution's Stage 1 (td 4.1, 6.3): `groups` (8, 16) `exec_group`s on the app's
`exec_pool`, fork-join (`pump=fork_join`, the implicit default; Stage 2a's `pump=continuous` and
`shape` are below). `t` (1, 2, 4, 8, 16) is the number of pumping threads: the pool is built
with `t - 1` workers (`app::exec_pool(pool_options{threads = t - 1})`), and the caller, the
driver, pumps as the pool's thread 0. Every group runs the program `runs` (5) times, one run at a
time, each run a process of its own reaped once read: fib 18 and 2000 caught raises, as in
mt.multi_exec, or `prog=cycle`, 2000 closure cycles (each iteration a `let` scope binding the
lambda that captured it), so each group's cycle registry has work. The groups take the frozen
builtins as their base (td 4.2), and their processes are env-less: each run gets a scope of its
own over the group's global env, so nothing persists from run to run (fib's `defun` binds its
closure in that scope, a cycle a run). A pooled `Exec` runs its programs in its own env instead,
and keeps their top-level definitions.

The driver submits each group's first run, then calls `pump_all` on every group that still has a
run, with `Exec::run`'s slice (`pump_budget{2000000, 0.05}`) and no frame deadline, until every
group's last run has ended. After each round it reads each group's process info: a run that ended
is checked (terminated, its result) and reaped, and the group's next run submitted. Completion is
never read from `on_complete` (which a worker-pumped group defers to the caller). The pool, its
workers and the groups are built once a point, before any rep and outside every meter: the pool
first, so that `threads` above 0 makes the app's lock manager shared and the workers pump (S1-Q1),
under `unpinned_scope`. The groups are kept from rep to rep, so the pool's order and its helper
wake (both by the groups' last pumps) are primed by the warmup rep. With `--warmup 0` only group
0 has a last pump, from the reference run just before the region, and it counts toward the
helper wake's `inline_below`, so a program longer than that wakes the helpers in the first round
too (the sanitizer jobs' run).

**Placement.** The pool puts worker i on the i-th CPU of `placement_cpus(performance)`
(`cvc/core/cpu_placement.h`), and starts it under `unpinned_scope`. The list's last CPU, a
performance core off logical CPU 0's, is the one the pool keeps for its caller: no worker of a
pool smaller than the list takes it. A driver pinned by `--pin` (auto's CPU, the bench's own rule,
can be worker 1's) moves there for the point when no worker takes it (`extra.caller_cpu`, and
`pin_cpu`), and back once the point ends, so at every t the caller, the one-group reference and
mt.independent's thread 0 run on the same CPU of the workers' class, which no worker shares. An
unpinned driver (`--pin none`, or Linux, where `spawns_threads` points run unpinned) stays
unpinned. The region does not widen the other threads' masks (Linux), which would undo the
workers' placement. mt.independent's threads are placed as the pool's: thread 0 as the caller,
thread k as worker k.

A rep runs, in order: mt.independent's `ast=private` worker on one thread and then on t, with the
pool's placement, the ceiling; one group alone, `runs` runs (the caller pumps it), the reference;
then every group, the region. `steps_total` is the region's steps in every group. Extras:

- `speedup`: `groups` x the one group's time over the region's;
- `ceiling_speedup`: mt.independent's speedup at t in the same rep, and `of_ceiling`, `speedup`
  over it. Both count pumping threads, so with fewer groups than threads (`groups=8` at `t=16`)
  `of_ceiling` is at most `groups / t`;
- `pumps`, `helper_wakes`, `worker_pumps` and `skipped`: the pool's counters over the region
  (`pool_stats`); `rounds`, the `pump_all` calls;
- `effective_threads`: the pool's workers after its clamps (`t - 1` unless `hardware_concurrency()
  - 1`, the affinity mask, or a single lock manager clamped it; td 4.14);
- `single_group_ns_per_iter` (the reference) and `independent_ns_per_iter` (mt.independent's one
  thread): they differ by what a scheduler, a group and a pump cost a program;
- `caller_cpu`: where the driver pumped, or -1.

**`pump`** (threaded execution's Stage 2a, td 4.4): `fork_join` (the default) is the loop above;
`continuous` attaches the groups to the pool for the point (detached before they go) and drives
them from the caller: `pump_host` with a 1 ms budget, else `wait_for_work` up to 100 ms, each run
submitted, read and reaped only under `with_group` once its `on_complete` (an atomic flag the
callback and the driver share) says it ended; a wait that finds nothing reads every live group,
the backstop for a failed run, which calls no `on_complete`. `t` keeps meaning pumping threads:
continuous mode builds the pool with `t` workers, since with workers an attaching thread pumps
only host-affinity and single-manager groups and these are neither, and with none at t=1, where
the caller pumps every group in `pump_host`. (With `t - 1` workers, at most 7/8 of the ceiling at
t=8, the 0.9 gate could not pass.) The ceiling's threads then sit on the workers' CPUs. The
reference, one group alone, runs in the same mode, so `speedup` and `of_ceiling` measure each
mode's own scaling, and `single_group_ns_per_iter` compares the two modes' absolute cost. Continuous points add the pool's Stage 2 counters over the region:
`extra.wakes`, `timer_wakes`, `requeues`, `parks`, `empty_wakes`, `moves` and `host_pumps`, and
`idle_waits`, the driver's `wait_for_work` calls.

**`shape`** (S2-Q6's evidence for a continuous `ExecPool`, recorded, never gated): `even` (the
default) gives every group the same runs; `uneven` gives group 0 the program at about 11 times its
work (fib + 5, 11 times the raises or cycles) `runs` times, and every other group the program
itself 11 times as often, so the groups have equal work in runs of unequal length. Fork-join
resubmits a finished run only at a round's end, so the light groups wait for the heavy group's
pump each round; continuous mode restarts them at once. Its `speedup` is over the groups' solo
runs summed (the heavy group alone and the light ones alone, both measured), and
`extra.heavy_group_ns_per_iter` is beside `single_group_ns_per_iter`. The default sweep is four
times Stage 1's (120 points): an A/B narrows it with `--size pump=... --size shape=...`.

B25 (the frozen builtin classes under raise/catch on several threads) is read from
`prog=exceptions`. The sanitizer jobs run it at `t=8 groups=8`, one run of each program, in both
modes (`--size t=8 --size groups=8 --size runs=1 --size pump=fork_join,continuous --size
shape=even`, one line, since a scenario named twice in `SAN_BENCH` is an error), and require each
point's line (`t=8 groups=8 prog=fib runs=1 pump=fork_join`, and `exceptions` and `cycle`, and the
same three at `pump=continuous`), as for mt.multi_exec.

### mt.groups.async (async)

Threaded execution's Stage 2a (td 6.3; S2.md section 6, recorded): `groups` (8) groups on the
app's `exec_pool`, `t` (1, 2, 4, 8) as mt.groups' (fork-join: `t - 1` workers and the caller;
continuous: `t` workers, none at t=1), each running one program of `calls` (200) async calls in
turn, `(bench-lat (bench-async i))`. The kernel spins 20 us (`kernel=spin`: `background_cpu` once
the kernel pools split) or blocks 1 ms (`kernel=sleep`, an I/O call: the background pool), each
group's on its own host, and returns when it ended; `bench-lat` takes the time since. `pump`:
`fork_join` drives `pump_all` rounds and, when no live group wants a pump, waits up to 50 ms for a
post on a notifier every group's scheduler calls, as pycvc's `ExecPool.run_all` waits for its
batch (S2-Q6); `continuous` attaches the groups and drives them as mt.groups does. Smoke: t 1 and
2, 2 groups, 5 spinning calls.

`extra.lat_p50_ns` and `extra.lat_p99_ns` are a call's completion latency, from its kernel's end to
its process running on (`latency_ns` holds every call's, so every percentile), `extra.calls_per_s`
the throughput, then the pool's `pumps`, `worker_pumps`, `helper_wakes`, `effective_threads`, the
driver's `rounds` and `idle_waits`, and in continuous mode the Stage 2 counters. Its records carry
`app_cpu_pool_size_after`, which shows the split ("What a record holds"). It is the evidence for
S2-Q11's deferred compensating worker: workers starved by inline kernels would show here.

### mt.groups.move (async)

Threaded execution's Stage 2a (td 4.4, 6.3): what a group's move to another thread costs in
continuous mode. `groups` (16) groups running `prog` (fib) `runs` (5) times, in pumps of `steps`
(2000) steps (`pool_options::pump_steps`), attached in turn to two pools of `t` (2, 4, 8) workers
built apart from the app's (`std::make_unique<exec_pool>`), alike but for
`pool_options::force_move` (on: every pump on another thread than the group's last). The app's
lock manager is made shared by `state_exec.locks.threading=shared` before the first group, since
no app pool is built. Each rep attaches the groups to one pool, runs them, detaches them, then the
other, four legs in the order off, on, on, off, so a drift across the rep falls on both alike.
Smoke: t 2, 4 groups, 1 run, 500 steps.

`extra.ns_per_move` is the time `force_move` added over the moves it added: (`wall_on_ns` -
`wall_off_ns`) / (`moves_on` - `moves_off`), the pools' `stats().moves`; `extra.moves` is that
denominator, and `moves_off`, `moves_on`, `pumps_off`, `pumps_on`, `wall_off_ns`, `wall_on_ns`
and `effective_threads` are recorded. The pool keeps a requeued group on its releasing worker, so
`moves_off` is small, and small pumps keep the moves many against the noise; `groups` at least
2 t keeps `force_move` from stalling a worker that may not take the one group queued. With as many
workers as groups each forced pump hands the group to an idle worker, so the cost is the OS's wake
latency (tens of us on a loaded Windows machine), not the migration; with more runnable groups
than workers it is the heap work and the group's cache misses on its new core, which is what the
gate below judges. At smoke size the difference is noise (a negative `ns_per_move` happens); the
gate is for the A/B's medians.

**Process moves** (threaded execution's Stage 3, S3c; td 4.15, S3.md section 6: recorded). The
key `heap` (implicit default `0`: every point above) above 0 measures a process's move between
groups instead (`run_process_moves`). One movable process holding `heap` (100, 10^4, 10^5) list
nodes, a list of `heap - 1` one-element lists given as its `spawn` args (so its own copy), runs
`(while #t 0)` in a `cvc::spawn_set` of 2 groups (owner `bench.pm`, drive `listed`) on the app's
pool with no worker, the app's manager shared. It is pumped (64 steps a pump, steps only) until it
has run, then moved back and forth between the two groups by `pool.move`, which drains the source
on the caller: so a move is the source's drain (the adopt of the move before it, `can_move`, the
isolation walk of the heap in `counts` mode at the default cap of 2^20 nodes, the detach and the
post) and `pool.move`'s wait. A rep makes about 2 * 10^6 nodes' worth of moves, clamped to 20-2000
(100: 2000; 10^4: 200; 10^5: 20; smoke: 10). Smoke: `heap` 0 and 100. A process point uses no
other key, so it runs only at their first values (`t=2` and the rest; a full run has 3), and says
so for the others.

It records `extra.ns_per_process_move` (the moves' time over the moves done), `process_moves` (the
groups' `move_counters().moves`), `process_moves_refused`, `adopted` (one fewer than the moves:
the last adopt is still queued when the rep ends, and `pool.kill_owner` kills it there),
`moves_asked` and `heap_nodes`; `iterations` is the moves asked, `programs` 1, and `steps_total`
the setup pumps' steps, since a move adds no step. A rep fails when a `pool.move` returns false,
when the groups counted another number of moves than `pool.move` made, or when a process is still
live after `kill_owner` and the reap.

### mt.cross_group_msg (async)

Threaded execution's Stage 2b (td 4.6, 6.3; S2.md section 6): messages between exec_groups on the
app's exec_pool through the router, against the same programs in one group. `t` (1, 2, 4) and
`pump` (`fork_join`, `continuous`) are mt.groups'. `pattern=pingpong`: `k` (1, 2, 4, 8) pairs
trading a ping and a pong; `pattern=fanout`: one sender sending to `k` receivers, each on a key of
its own, then taking their `k` acks; `pattern=broadcast`: one send on round i's key, which `k`
receivers wait on, the host starting each round once every receiver waits again (it posts the
round's go to the sender's group, after the receivers' subscribes in that group's ordered
ingress). `span=cross` puts each process in a group of its own whose name is its channel prefix
(the router on; a broadcast's receivers wait on the sender's key: remote deliveries, tracked at
k >= 2); `span=one` runs the same programs in one group with no prefix (the router off, RT-1's
fast path; it fails if the router was consulted). `m` rounds (200). Smoke: every pattern, both
spans, t 1 and 2, k 2, m 10, both pumps.

Records `extra.ns_per_msg` (the region over the timed receipts), `extra.wake_p50_ns` and
`extra.wake_p99_ns` (a send's post to its receiver's step; `latency_ns` has every percentile),
`extra.receipts`, `extra.groups`, `extra.router_active`, `extra.router_consulted`, the groups'
ingress counters summed (`requeued`, `stale_dropped`, `ingress_refused`, `pending_dropped`), the
pool's (`pumps`, `worker_pumps`, `helper_wakes`, `effective_threads`, and continuous mode's),
`rounds`, `idle_waits` and, for broadcast, `go_posts`. A rep fails unless every program returns
`m`, the timed receipts are 2km (pingpong, fanout) or km (broadcast), every receipt carries its
send time, and the router is on exactly when `span=cross`. A cross-group point first checks that a
send reaches its key's home (it fails at once while the router does not route).

### mt.isolated_spawn (async)

Threaded execution's Stage 3b (td 4.15, 6.3; S3.md section 6): one parent's `spawn-isolated`
children in a spawn set's groups, against an `mt.groups`-shaped baseline doing their work in the
same rep. The parent runs in an exec_group of its own whose channel prefix is its name, under the
owner `bench.is`, on the app's `exec_pool` with `t - 1` workers and the caller (`t` 1, 2, 4, 8). It
spawns `k` (32) children, each running fib `fib` (18: over 1 ms of CPU) and sending the result as
text to a key the parent's group homes, then takes the `k` messages and sums them:

- `spawn=isolated` spawns them with `spawn-isolated` into a spawn set (`cvc::spawn_set`) of `t`
  groups for the owner, drive `listed`, pumped with the parent's group by `pump_all` rounds; each
  child goes to the group with the fewest live processes. The children's spawn context is
  `make_spawn_context` over a frozen base with `(bench-tid)`, which notes the calling thread, and
  `spawn_flags{movable}` (the host's promise: the native captures no scheduler, host or group);
- `spawn=plain` runs the same parent with `spawn`, its children in its own group: the CTest pin's
  twin ("Gates in CTest"), recorded and never gated.

Each rep also runs the children's work as `k` plain processes in one group (the one-thread run)
and spread over `t` groups (the baseline: group j runs it `k / t` times, once more for j below
`k % t`). The app's lock manager is shared (`state_exec.locks.threading=shared`) at every `t`.
Smoke: t 1 and 2, k 4, fib 10.

Records `extra.speedup` (the one-thread run's time over the parent's, from its submit to its end)
and `extra.baseline_speedup` (the one-thread run's over the baseline's), and `extra.of_groups`, the
first over the second: the ratio the gate below judges, taken in one rep so the machine's state
falls on both alike. Also `extra.threads_seen` (the distinct threads the children ran on, from
`(bench-tid)`), `extra.children_per_group` (the set's groups' child counts, or the parent's group's
for `plain`) with `children_min` and `children_max`, `extra.child_ns` (a child's work on one
thread: the one-thread run over `k`), `one_thread_ns`, `baseline_ns`, `set_groups`, `pool_threads`,
the pool's `pumps`, `worker_pumps`, `helper_wakes` and `effective_threads`, `rounds`,
`router_active`, `caller_cpu` and, for `isolated`, `children_with_parent` (0). A rep fails unless
the parent returns `k` times fib(`fib`), all `k` children ran in the groups the mode names, and for
`isolated` none fell back to the parent's group (no spawn set for the owner). `steps_total` is
every group's steps over the parent's run and its children's last steps. With no pool threads
(`t=1`, or a build without threads) every group is pumped on the caller: no parallelism, and the
point prints a `note:` line. The sanitizer jobs run its point at `t=4 k=8 fib=14 shape=even
force_process_move=off pump_steps=slice`.

**Uneven children and forced moves** (threaded execution's Stage 3, S3c; S3-Q9's evidence for a
rebalancer, recorded). Three keys, after `spawn`, all swept at full and smoke sizes:

- `shape` (implicit default `even`): `uneven` makes one child in four (`i % 4 = 0`) run fib `fib`
  8 times and send the sum, so `heavy_children` is `ceil(k / 4)` and the work is `work_units` =
  `k + 7 * heavy_children` fib runs. The one-thread run and the baseline run the same `work_units`,
  so `extra.of_groups` is the set against an even spread of the same work. Placement is by fewest
  live processes, so at `k=32`, `t=8` the heavy children land on two groups: the imbalance a
  rebalancer would fix;
- `force_process_move` (implicit default `off`): `on` builds the app's pool with
  `pool_options::force_process_move` only, whose forced process moves (td 4.13) move ready
  children between the set's groups. It makes no group move (`force_move` stays off), so the
  one-thread run and the baseline are untouched;
- `pump_steps` (implicit default `slice`; full sizes `slice` and `20000`, smoke `slice` and `256`):
  the parent's and the set's `pump_all` rounds take pumps of that many steps (still at most 50 ms
  each) instead of `kGroupSlice`'s 2*10^6 steps or 50 ms. The trigger moves a group's ready
  children on its every 10th pump, and at the slice the children end within a pump or two, so a
  forced point at the slice would move nothing. Forced points take `pump_steps=N`, where the
  children live dozens of pumps, and `pump_steps=N` with `force_process_move=off` is their
  unforced twin, so S3.md 6's "forced moves off and on" compares two points with the same pumps.

`accept` skips `force_process_move=on` at `pump_steps=slice`, and at `t=1`, whose set of one group
makes no forced move (MV-2). A forced `isolated` point fails its checks when no child moved (the
set's groups' `process_moves` delta is 0), so a forced point that measured no move never passes.
The counter of a group's pumps carries across reps and warmups (the set is built once a point), so
one rep's moves can differ from the next one's by a trigger a group. Any of the three modes adds
`forced_moves` (the pool's `pool_stats::forced_moves`), `process_moves` and `process_moves_refused`
(the set's groups' `move_counters()`), `group_moves` (`pool_stats::moves`), `work_units` and
`heavy_children`; an `even`, `off`, `slice` point records exactly the fields it did before.

### mt.groups.locks.isolated (async)

Threaded execution's Stage 3 (td 6.3's row: `spawn-isolated` children locking their parent
document's keys; S3c, recorded; [`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 11.2). It is
`mt.isolated_spawn`'s world: one parent in a group of its own, the document, whose prefix
(`bench.il.p`) names its keys, spawning `k` (32) `spawn-isolated` children into a spawn set of `t`
(1, 2, 4, 8) groups (owner `bench.il`, drive `listed`), pumped by `pump_all` rounds on the app's
`exec_pool` with `t - 1` workers and the caller. Each child runs `sections` (50) sections of fib
`fib` (8), then sends its count to the parent, which sums the `k` counts:

- `keys=disjoint`: each child's sections are `(with-lock key (fib n))` on a key of its own under
  the parent's prefix (`bench.il.p.k<i>`);
- `keys=hot`: one key there for every child (`bench.il.p.hot`), each section noting its first and
  last form's time and thread.

Each rep runs the same children first with `begin` in place of `with-lock` (the same steps on the
uncontended fast path), then locked, metered, so `ratio_to_nolock` (the no-lock run's time over
the locked run's) comes from one rep. Smoke: t 1 and 2, both keys, k 4, 5 sections, fib 5.

Records `extra.ratio_to_nolock`, `extra.sections_per_s` (the locked run's throughput) and
`nolock_sections_per_s`, `locked_ns`, `nolock_ns`, `nolock_steps`; on the hot key each handoff,
from a section's last form to the next section's first on another thread (`handoff_p50_ns`,
`handoff_p99_ns`, `handoffs`, `latency_ns`), with `local_grants` the next sections on the same
thread; the app's lock manager's `grants`, `waits` and `posts`; `threads_seen`, `set_groups`,
`pool_threads`, the pool's `pumps`, `worker_pumps` and `effective_threads`, and `rounds`.
`iterations` is the sections, `programs` `k + 1`, `steps_total` the locked run's steps. A rep
fails unless the parent's sum is `k * sections`, the manager granted `k * sections` locks with no
hold or request left, the disjoint keys never waited, and no child ran in the parent's group.

### mt.groups.locks (async)

Threaded execution's Stage 2 (td 6.3's row; S2c, recorded by S2c's decision D1;
[`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 11.2). `groups` (8) `exec_group`s on the app's
`exec_pool`, pumped as `mt.groups`' are: `pump=fork_join` in `pump_all` rounds on `t - 1` workers
and the caller, `pump=continuous` attached to `t` workers (none at t=1, where the caller pumps
every group). The app's lock manager is shared at every `t`, as `mt.groups.locks.isolated` sets it,
so t=1 measures the same lock path. Each group has its intrinsics in a context chrooted at
`bench.gl.g<k>` and a `bench-work` native running `lock.cross_thread`'s calibrated burn (its
xorshift rounds, calibrated to `section_ns` on the driver thread once a point) on a state of its
own, and runs `work_ms * 10^6 / section_ns` sections of `(with-lock "k" (bench-work))`: each group
locks a key of its own (`bench.gl.g<k>.k`), so the keys are disjoint.

Each rep runs the same loops first with `begin` in place of `with-lock` (the same steps on the
uncontended fast path), then locked, metered, so `ratio_to_nolock` (the no-lock run's time over
the locked run's) comes from one rep. Sizes: `t` 1, 2, 4, 8; `section_ns` 300, 3000, 30000;
`work_ms` 20; both pumps (24 points). Smoke: `t` 1 and 2, 2 groups, `section_ns` 3000, `work_ms`
1.

Records `extra.ratio_to_nolock`, `extra.sections_per_s` (the locked run's) and
`nolock_sections_per_s`, `ns_per_lock` (the time the locks added, times the pumping threads, over
the sections), `locked_ns`, `nolock_ns`, `nolock_steps`, `steps_per_lock`, `sections_per_group`,
`section_rounds`, `burn_ns_per_round`, `section_cal_ns` and `pumping_threads`; the manager's
`grants`, `fast_grants`, `waits`, `posts`, `mutex_waits`, `mutex_wait_ns` and
`mutex_wait_ns_per_lock`; `pool_threads`, the pool's `pumps`, `worker_pumps`, `helper_wakes` and
`effective_threads`, `rounds` and `caller_cpu`. Continuous points add the pool's Stage 2 counters,
as `mt.groups`' do. `steps_total` is the locked run's. A rep fails unless every section was granted
once, no request waited, and nothing is left held or queued.

Not built: td 6.3's second half, one shared `/` key, and the cross-group handoff latency
(`lock.cross_thread`'s and `mt.groups.locks.isolated`'s `keys=hot` time handoffs). Recorded, not
gated (S2c's decision D1): S2c changes nothing on the lock path, so the ratio measures L1's
per-lock cost, and td 6.3's 5% gate on disjoint keys moved to the sharding question
([`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 14.2 question 9).

### mt.groups.flood (async)

`n` (2000) tiny programs, flood.small's (`(+ 1 2)` and a 10-iteration loop, alternating, as
source text read inside the process), on the app's `exec_pool` with `t - 1` workers (`t` 1, 4):

- `mode=reuse`: `t` groups, one per pumping thread, built for the point and kept from rep to rep;
  the region submits every program at once, program i to group i mod t, and pumps every group in
  `pump_all` rounds until all have ended;
- `mode=fresh`: a group per program, built inside the region, `t` at a time: the batch's groups are
  built, each given its program, pumped until done, and destroyed. A fresh group has no last pump,
  so the adaptive helper wake (under 100 us of last pumps in all, td 4.4) pumps every batch on the
  caller.

Completion is read from process info after each round, as in mt.groups. `programs_per_s` is the
throughput; `extra.group_setup_ns` the mean time to build one group (for `reuse`, the point's `t`
groups, built outside the region; for `fresh`, the region's), `extra.group_teardown_ns` (`fresh`)
the mean time to destroy one, `extra.groups_built`, and the pool's `pumps`, `helper_wakes`,
`effective_threads` and `rounds`. td 4.12's `ExecPool` twin, a pycvc script beside
`mt_pycvc_threads.py`, is not written yet.

### mt.state_tree (async)

`groups` (1, 2, 4, 8) groups on the app's `exec_pool` with `groups - 1` workers (a pumping thread
per group), each running one program of `n` (20000) calls, `op=get` (`state-get`) or `op=set`
(`state-set ... i`), of a node `depth` (1, 4) levels down, set to 7 beforehand:

- `subtree=disjoint`: each group its own node; `subtree=shared`: one node for all;
- `chroot=1` (native.state_get's chroot sweep): each group's intrinsics chrooted at
  `bench.doc.g<k>` (disjoint, like isolated documents) or all at `bench.doc` (shared), the path
  relative (`bench.d1...`); `chroot=0`: unchrooted, from `bench` (shared) or `g<k>` (disjoint).

Each group has an intrinsics context of its own, its intrinsics in a scope over the frozen
builtins. The groups are kept from rep to rep. `ns_per_iter` and `extra.ns_per_op` are the region
over every group's calls; `extra.group_ns_per_op` the region over one group's, flat as `groups`
grows while the groups do not contend (td 6.3: disjoint chrooted subtrees about 2-3x at 8 groups,
shared or unchrooted about 1x). Plus the pool's `pumps`, `helper_wakes`, `effective_threads` and
`rounds`.

### mt.ariadne_docs (async)

Threaded execution's Stage 1b (td 4.12, 6.3; S1.md S1.14): `docs` (1, 2, 4, 8) Ariadne documents on
one app, each an `AppRuntime` at a prefix of its own (`bench.ari.d<k>`), all loading one document
written for the point to the temporary directory, with `ariadne.exec.isolate_documents` set to 1.
The document is eligible for a group of its own (S1-Q6): a non-empty prefix, a `channels:` block
(enforced in strict lint mode, the default), no `global:` channel, no oidc and no `link:` hole. A
frame is a Stage 1 host's loop: every document's `drain_begin()`, then `app.exec_pump_frame()`,
then every document's `drain_end()`. `t` (0, 1, 2, 4, 8) is the app's `exec_pool` workers
(`app::exec_pool(pool_options{threads = t})`; the caller pumps as well, so unlike mt.groups' `t`
it does not count the caller). The pool is built first, before anything builds group 0 or the lock
manager (S1-Q1: threads above 0 make the manager shared, so the workers may pump), under
`unpinned_scope`, with the pool scenarios' placement (mt.groups, "Placement").

- `frame=heavy`: each document's `on_tick:` runs a 500-iteration loop, about 8000 steps (0.5 to 1
  ms a document on the machine this was written on), so a frame's pumps total well over the pool's
  `inline_below` (100 us): frames the pool spreads over its workers once the documents are
  isolated.
- `frame=small`: `on_tick:` is one `state-incr`, a few steps, so a frame's pumps total under it:
  frames the pool pumps on the caller without waking a helper (td 4.4). The margin is not wide. A
  whole small frame (both drain halves and the pump) took, at the median, about 6 us at `docs=1`,
  12 us at 2, 22 us at 4 and 43 us at 8 (58 us at the 99th percentile), on the machine this was
  written on with other work running: about 2x under 100 us at `docs=8`. The wake follows the
  groups' last pump times, so one pump the OS deschedules for 100 us wakes a helper in the next
  frame; slow frames up to about 0.5 ms were seen. Hence the gate's median of five reps below.

Each tick counts itself (`state-incr "ticks"` under the document's prefix). A rep fails when a
document did not tick, or ticked more than once a frame. A rep is `frames` (200; smoke 4) frames;
two frames before the reps start the residents. No backend is set and nothing is rendered, so the
region holds only the three calls: `ns_per_iter` is ns per frame, `latency_ns` each frame's time,
and `steps_total` the steps of the schedulers the documents run on (their groups', and group 0's
while a document is in it). Extras:

- `ns_per_frame`: as `ns_per_iter`;
- `helper_wakes`, `pumps` and `skipped`: the pool's counters over the region (`pool_stats`), and
  `wakes_per_frame`, `helper_wakes` over the frames; `worker_pumps`, the pool's group pumps on
  a worker (`pool_stats::worker_pumps`);
- `isolated` and `any_groups`: the documents in a group of their own, and in an `any`-affinity one,
  read after each rep from `Runtime::current_group()` (a rep in which a document moved fails). The
  caller pumps group 0 and host-affinity groups itself, so documents outside `any` groups wake no
  helper. Where fewer than `docs` documents got an `any` group at load, the point prints one
  `note:` line, with the first `isolation_reason()` when a document stayed in group 0, and passes;
- `wakeable`: the most helpers a frame could wake, as `exec_pool`'s adaptive wake counts them once
  the last pumps total `inline_below`: `min(any_groups - caller_takes, effective_threads)`, where
  `caller_takes` is 1 unless a host-affinity group or group 0 (while a process lives in it) joins
  `exec_pump_frame`'s `pump_all`, the caller then taking that and leaving every `any` group to the
  list. 0 at `t=0` and, with every document isolated, at `docs=1`;
- `effective_threads`, `ticks_per_frame` (1 when every document took every frame's tick) and
  `caller_cpu`;
- `action_groups`: the action groups beside the documents' own (threaded Stage 3, S3d), 0 unless
  `CVC_BENCH_PARALLEL_ACTIONS` is set;
- `spawn_groups`: the groups of the documents' spawn sets (threaded Stage 3, S3b;
  `Runtime::spawn_groups()`), 0 unless `CVC_BENCH_SPAWN_GROUPS` is set.

Where libcvc was built without yaml-cpp (no `.ari` loader) every point is skipped.

**`CVC_BENCH_PARALLEL_ACTIONS=k`** (S3d; S3.md section 6) sets `ariadne.exec.parallel_actions: k`,
so each isolated `any` document gets k action groups. They stay idle (the `on_tick:` residents
remain in each document's group), so the point records what the idle action groups cost a frame,
not parallel actions themselves. It is an environment variable, not a size, so the point keeps the
parameters master's binary records and `compare` matches the two: keep such runs in a file of their
own, and tell them apart by `extra.action_groups`. `any_groups` and `wakeable` leave the action
groups out (the small-frames gate reads them as without the knob). Unset: nothing is written, as
before S3d.

**`CVC_BENCH_SPAWN_GROUPS=k`** (S3b; S3.md sections 6 and 8) sets `ariadne.exec.spawn_groups: k`
the same way, so each isolated `any` document gets a spawn set of k groups, pumped every frame
beside its own. The documents spawn nothing, so the groups stay idle and the point records what
idle spawn groups cost a frame; recorded, never gated. Tell such runs apart by
`extra.spawn_groups`, and keep them in a file of their own. `any_groups` and `wakeable` leave the
spawn groups out too. Unset: nothing is written, as before S3b.

### Threaded execution's Stage 1 gates

td 6.3 and S1.md section 6, on Windows (MSVC, Release) in recorded quiet windows with `--pin
auto`, base and candidate interleaved, two rounds of 5 reps or more ("Getting stable numbers"):

- **Regression** (base: master at the cut; candidate: the branch): `steps_total` unchanged on
  `eval.*`, `sched.single.*`, `flood.small` sync, `native.*`, `data.*` and `limits.*`
  (`compare --metric steps_total --threshold 0 --fail-on-change`); `sched.single.*`, `flood.*`,
  `limits.*`, `msg.*` and `async.*` within 3 % (`compare --fail-on-worse --max-noise 3
  --same-pin`). A base binary's points match the candidate's default ones (`driver=spin`,
  `base=own`). Both binaries' `--pin auto` take the same CPU (LP10 on the machine this was written
  on); `--same-pin` refuses a compare whose sides did not, as an explicit `--pin N` for both would
  also rule out.
- **The pump scope** (paired, one binary): `sched.single.*` `driver=group` within 3 % of
  `driver=spin`, over two runs in reverse order; and `base=frozen` against `base=own` recorded:

  ```sh
  B=tools/bench/state_exec_bench.py
  python3 $B run --scenario 'sched.single.*' --executor async --size driver=spin,group \
      --reps 5 --out pump.jsonl
  python3 $B run --scenario 'sched.single.*' --executor async --size driver=group,spin \
      --reps 5 --out pump.jsonl
  python3 $B compare pump.jsonl pump.jsonl --pair driver=spin:group --threshold 3 \
      --max-noise 3 --fail-on-worse
  python3 $B run --scenario 'sched.single.*' --executor async --size driver=group \
      --size base=own,frozen --reps 5 --out base.jsonl
  python3 $B run --scenario 'sched.single.*' --executor async --size driver=group \
      --size base=frozen,own --reps 5 --out base.jsonl
  python3 $B compare base.jsonl base.jsonl --pair base=own:frozen --threshold 3
  ```

  (`--pair base=own:frozen` over a run that also holds `driver=spin` points would count those
  `only in base`, hence `--size driver=group`.)
- **Scaling**: `mt.groups` fib at `t=8` at least 0.9 of mt.independent's speedup in the same rep,
  for each `groups` size:

  ```sh
  python3 tools/bench/state_exec_bench.py run --scenario mt.groups --size t=8 \
      --size pump=fork_join --size shape=even --reps 5 --out groups.jsonl
  python3 tools/bench/state_exec_bench.py gate groups.jsonl --scenario mt.groups --where t=8 \
      --where prog=fib --where pump=fork_join --metric extra.of_ceiling --min 0.9 --max-noise 10
  ```

  Since S2a, mt.groups' default sweep holds continuous points too, so Stage 1's gate names
  `--where pump=fork_join` (an implicit default, so a record from before S2a matches it); without
  it the gate judges continuous points as well.

- **Small frames wake no helper** (S1b): `mt.ariadne_docs` `frame=small` wakes no helper in the
  median rep of a `--reps 5` (or more) run in the quiet window, at every point that could wake
  one. It is never judged on `--smoke`, whose single 4-frame rep fails on one descheduled pump,
  and it is not a CTest gate, since a wake follows the pumps' measured times:

  ```sh
  python3 tools/bench/state_exec_bench.py run --scenario mt.ariadne_docs --reps 5 \
      --out docs.jsonl
  python3 tools/bench/state_exec_bench.py gate docs.jsonl --scenario mt.ariadne_docs \
      --where frame=small --metric extra.helper_wakes --max 0
  ```

  `GATE_GUARDS` keeps it from passing without judging anything ("Runner options"). A point whose
  documents are not all in `any` groups of their own fails as vacuous (`FAIL (vacuous:
  extra.any_groups 2 below docs 4)`): the caller pumps them, and they never wake a helper. A point
  that can wake no helper (`extra.wakeable` 0: `t=0`, or `docs=1`, whose lone group the caller
  takes) prints `n/a`, so of the default sweep's 20 small points the 12 at `t>=1` and `docs>=2`
  are judged. The run's heavy points that could wake a helper are its control: each must show
  `extra.worker_pumps` at least 1 in the median rep, else the gate fails, since a pool whose
  helpers never pump passes small frames too; the run must therefore hold heavy points (the
  default sizes do). The margin at `docs=8` is thin (the small frames above), so even the median
  has failed there on a busy machine, with one wake in 200 frames in three reps of five: the gate
  needs the quiet window. `--stat max`, a wake in no rep, is more load-sensitive still: one
  descheduled pump in 1000 frames fails it, and it failed 3 of 20 points in one of two runs on a
  busy machine. `--metric extra.wakes_per_frame --max 0.02` reads the same rule as a rate (a
  helper woken every frame, the rule broken, is 1) and holds through such stalls; it is recorded,
  not the gate, which S1.md section 6 states as no wake.
- **S1b's A/B** (base: master with S1a, the cut of S1b; candidate: the S1b branch):
  - the regression family above, `msg.*` and `async.*` included (S1b changed the ingress and
    completion posts), at the same pin (`--same-pin`);
  - the small-frames gate, on the candidate alone: the base binary has no `mt.ariadne_docs`;
  - `mt.ariadne_docs` heavy, recorded;
  - the pump scope and scaling gates, optional: their code is S1a's, unchanged.
- **Recorded, not gated**: `mt.groups` exceptions and cycle, `mt.groups.flood`, `mt.state_tree`,
  `mt.ariadne_docs` heavy and its `wakes_per_frame`, `mt.independent` and `mt.multi_exec`.
- **In CTest and CI**: `state_exec_bench_gates` pins `sched.single.*`'s `steps_total` through a
  group too ("Gates in CTest"), and the sanitizer jobs run `mt.groups` under gcc's TSan, clang's
  TSan and ASan with UBSan (docs/TESTING.md, "The Sanitizer Jobs").

### Threaded execution's Stage S gates

Stage S lets one pick of the async scheduler run up to `slice_steps` steps of its process
(threaded-impl/S2.md, S2-Q12 and section 6). The method is Stage 1's: Windows (MSVC, Release),
recorded quiet windows, `--pin auto`, base and candidate interleaved, two rounds of 5 reps or more.

- **Regression** (base: master at the cut; candidate: the branch, at its default `slice_steps`
  1): `steps_total` unchanged on `eval.*`, `sched.single.*`, `flood.small` sync, `native.*`,
  `data.*` and `limits.*` (`compare --metric steps_total --threshold 0 --fail-on-change`, and the
  CTest pins); `sched.single.*`, `flood.*` and `limits.*` within 3 % (`compare --fail-on-worse
  --max-noise 3 --same-pin`): the run path must not cost the default one. A base binary's points
  match the candidate's at `slice_steps=1`, the implicit default.
- **Runs** (paired, one binary): `sched.single.*` at `slice_steps` 256 at least 20 % fewer
  `ns_per_step` than at 1, as a geomean over the programs (td 6.3: or the stage is dropped). Two
  runs with the values in reverse order, pooled in one file:

  ```sh
  B=tools/bench/state_exec_bench.py
  python3 $B run --scenario 'sched.single.*' --executor async --size slice_steps=1,256 \
      --reps 5 --out pooled.jsonl
  python3 $B run --scenario 'sched.single.*' --executor async --size slice_steps=256,1 \
      --reps 5 --out pooled.jsonl
  python3 $B compare pooled.jsonl pooled.jsonl --pair slice_steps=1:256 --geomean-better 20
  ```

  It prints, per metric (`wall_ns` and `ns_per_step`), the geomean of 256's median over 1's and
  the count of pairs, and exits 0 when both are at most 0.800, 1 when not (or when a point failed
  or is missing at 256), and 2 (`INCONCLUSIVE`) when a `--max-noise` given finds a pair too noisy.
  An `INCONCLUSIVE` gate is recorded, never claimed as a pass. The file must hold only these runs:
  a sync point, or another scenario's, has no `slice_steps`, counts as 1, and so is `only in base`
  or unpaired, which fails the gate (hence `--executor async`).
- **Recorded, not gated**: 16, 64 and 1024; `sched.slice_fair`'s fairness; `limits.ariadne` and
  the `max_step_time` points (`limits.max_step_time`, and `sched.slice_fair` at `step_time=on`):

  ```sh
  python3 $B run --scenario 'sched.single.*' --executor async \
      --size slice_steps=1,16,64,256,1024 --reps 5 --out sweep.jsonl
  python3 $B compare sweep.jsonl sweep.jsonl --pair slice_steps=1:64 --geomean-better 0
  python3 $B run --scenario sched.slice_fair --scenario limits.ariadne \
      --scenario limits.max_step_time --executor async --size slice_steps=1,256 --reps 5 \
      --out points.jsonl
  python3 $B compare points.jsonl points.jsonl --pair slice_steps=1:256
  python3 $B gate points.jsonl --scenario sched.slice_fair --where step_time=on \
      --metric extra.process_steps_spread --max 1
  ```

  (`--geomean-better 0` prints the geomean for any pair of values, and passes when it did not
  rise; a `--pair` names one pair, so 16 and 1024 take a compare each.)
- **In CTest**: `state_exec_bench_gates` pins `sched.single.arith_loop`'s and
  `sched.single.tail_rec`'s `steps_total` at `slice_steps` 256 to the numbers at 1 ("Gates in
  CTest").

### Threaded execution's Stage 2a gates

S2a is the continuous pool (td 4.4; threaded-impl/S2.md section 6). The method is Stage 1's:
Windows (MSVC, Release), recorded quiet windows, `--pin auto` with `--same-pin`, base (master at
the cut) and candidate interleaved, two rounds of 5 reps or more, the 3 %-gated families ABBA per
scenario.

- **Regression**: `steps_total` unchanged on `eval.*`, `sched.single.*`, `flood.small` sync,
  `native.*`, `data.*` and `limits.*` (`compare --metric steps_total --threshold 0
  --fail-on-change`, and the CTest pins); `sched.single.*`, `flood.*`, `limits.*`, `msg.*` and
  `async.*` at threads 0 within 3 % (`compare --fail-on-worse --max-noise 3 --same-pin`): with
  nothing attached, no notifier and no workers S2a must cost nothing (td 5); and `mt.groups`
  fork-join within 3 % of the base (the candidate run at `--size pump=fork_join`, which a base
  record matches through the implicit default).
- **Continuous scaling**: `mt.groups` `pump=continuous` fib at `t=8` at least 0.9 of
  mt.independent's speedup in the same rep, even groups only (`GATE_GUARDS` makes an uneven point
  `n/a`):

  ```sh
  B=tools/bench/state_exec_bench.py
  python3 $B run --scenario mt.groups --size t=8 --size pump=continuous --size shape=even \
      --reps 5 --out s2a_groups.jsonl
  python3 $B gate s2a_groups.jsonl --scenario mt.groups --where pump=continuous --where t=8 \
      --where prog=fib --metric extra.of_ceiling --min 0.9 --max-noise 10
  ```

- **A group's move** under 5 us (5000 ns), judged where `force_move` added moves (`GATE_GUARDS`:
  `extra.moves` 0 fails as vacuous). It means the migration only with more runnable groups than
  workers, which the default sizes are (16 groups on at most 8 workers); with as many workers as
  groups a forced move measures the OS's wake latency (mt.groups.move):

  ```sh
  python3 $B run --scenario mt.groups.move --reps 5 --out move.jsonl
  python3 $B gate move.jsonl --scenario mt.groups.move --metric extra.ns_per_move --max 5000
  ```

- **Recorded, not gated**: `mt.groups.async` in both modes and with both kernels; and continuous
  against fork-join on uneven groups, S2-Q6's evidence (a continuous `ExecPool` is a follow-up
  only if continuous is more than 10 % faster there), paired in one binary over two runs in reverse
  order:

  ```sh
  python3 $B run --scenario mt.groups --size shape=uneven --size pump=fork_join,continuous \
      --reps 5 --out uneven.jsonl
  python3 $B run --scenario mt.groups --size shape=uneven --size pump=continuous,fork_join \
      --reps 5 --out uneven.jsonl
  python3 $B compare uneven.jsonl uneven.jsonl --pair pump=fork_join:continuous --threshold 10
  python3 $B run --scenario mt.groups.async --reps 5 --out async_groups.jsonl
  ```

- **In CTest and CI**: `state_exec_bench_gates` runs mt.groups' smoke points in both modes and
  pins continuous mode's `steps_total` to fork-join's, point by point ("Gates in CTest"); the
  sanitizer jobs run mt.groups' `t=8 groups=8` points in both modes under gcc's TSan, clang's TSan
  and ASan with UBSan, and require the continuous points' lines too (`SAN_REQUIRED_S2A`;
  docs/TESTING.md, "The Sanitizer Jobs").

### Threaded execution's Stage 2b gates

S2b is the router and process control across groups (td 4.5, 4.6; threaded-impl/S2.md section 6).
The method is Stage 2a's.

- **Regression**: `steps_total` unchanged on `msg.*` and `sched.single.*`, and `msg.*` (one
  group) within 3 % (as Stage 2a's): RT-1's fast path, with the ordered ingress every async
  scheduler now has.
- **Wake latency** across groups under 50 us at p50, one pair's pingpong (`GATE_GUARDS` makes the
  other points n/a):

  ```sh
  python3 $B run --scenario mt.cross_group_msg --size pattern=pingpong --size span=cross \
      --size k=1 --reps 5 --out s2b_cross.jsonl
  python3 $B gate s2b_cross.jsonl --scenario mt.cross_group_msg --metric extra.wake_p50_ns \
      --max 50000
  ```

- **Recorded**: fan-out, broadcast and several pairs, in one group and across groups.
- **In CTest and CI**: `state_exec_bench_gates` pins the one:cross `steps_total` pairs ("Gates in
  CTest"); the sanitizer legs run `mt.cross_group_msg --size t=4 --size k=4 --size m=20` in both
  pump modes (12 points) and require its six cross-group points (`SAN_REQUIRED_S2B`;
  docs/TESTING.md, "The Sanitizer Jobs").

### Threaded execution's Stage 2c gates

S2c is priority across groups, merged `ps` and `inspect`, the home's `msg-pending` count, the
weights, `worker_class` and the coordinator on the pool (td 4.4, 4.5, 4.12; threaded-impl/S2.md
section 6). The method is Stage 2a's.

- **Weights**: `prio.groups_weighted` at `weights=on`, `extra.share_over_expected` within 20% of 1
  (`GATE_GUARDS` makes `weights=off` n/a, and fails as vacuous a point with no more runnable groups
  than threads pumping them). The weights ship off (`pool_options::priority_weights` false) until
  this passes in a quiet window:

  ```sh
  python3 $B run --scenario prio.groups_weighted --reps 5 --out s2c_weights.jsonl
  python3 $B gate s2c_weights.jsonl --scenario prio.groups_weighted \
      --metric extra.share_over_expected --min 0.8 --max 1.2
  ```

- **Recorded**: `mt.groups.locks` (disjoint keys only), by thread count and section length (S2c's
  decision D1: its 5% gate moved to the sharding question); `prio.groups_weighted` at
  `weights=off`, the unweighted shares beside the weighted ones.
- **Unchanged**: `pump_all`'s order with the weights off. Its tie-break by `best_runnable` is
  behind `priority_weights` (td 9.2's S2c decision D0), so `mt.groups` fork-join needs no new gate.
- **In CTest and CI**: no new pin; `state_exec_bench_smoke` runs both scenarios' smoke points. The
  sanitizer legs require S2c's cases (`SAN_REQUIRED_S2C`; docs/TESTING.md, "The Sanitizer Jobs").

### Threaded execution's Stage 3b gates

S3b is isolated spawns (td 4.12, 4.15; threaded-impl/S3.md section 6). The method is Stage 2a's.

- **Regression**: `steps_total` unchanged on the regression family against master (`compare
  --metric steps_total --threshold 0 --fail-on-change`), and `msg.*` with no spawn set within 3 %
  (as Stage 2b's): RT-1's fast path, the router never consulted without a spawn set, an action
  group or a prefix.
- **Isolated spawns' speedup**: `mt.isolated_spawn` at `t=8`, children of at least 1 ms of work,
  `extra.of_groups` at least 0.8 (`GATE_GUARDS` judges `spawn=isolated` only, and fails as
  vacuous a point whose children ran on fewer than two threads or did under 1 ms of work each):

  ```sh
  python3 $B run --scenario mt.isolated_spawn --size t=8 --reps 5 --out s3b_isolated.jsonl
  python3 $B gate s3b_isolated.jsonl --scenario mt.isolated_spawn --where t=8 \
      --metric extra.of_groups --min 0.8 --max-noise 10
  ```

- **Recorded**: `mt.isolated_spawn` at the other `t`; `mt.ariadne_docs` with spawn groups on
  (`CVC_BENCH_SPAWN_GROUPS`, above: what idle spawn groups cost a frame).
- **In CTest and CI**: `state_exec_bench_gates` pins isolated children's `steps_total` to plain
  spawn's, point by point at t=1 and t=2 ("Gates in CTest"); the sanitizer legs run
  `mt.isolated_spawn --size t=4 --size k=8 --size fib=14` and require its isolated point
  (`SAN_REQUIRED_S3B`; docs/TESTING.md, "The Sanitizer Jobs").

### Threaded execution's Stage 3c gates

S3c is moves between groups (td 4.13, 4.15, 4.19; threaded-impl/S3.md section 6). The method is
Stage 2a's.

- **Regression**: `steps_total` unchanged on the regression family against master, as Stage 3b's.
- **Group moves**: `mt.groups.move`'s group metric unchanged, Stage 2a's gate (`--max 5000`) at
  `heap=0`; the process points are n/a there (`GATE_GUARDS`).
- **Recorded**: `extra.ns_per_process_move` at heaps of 100, 10^4 and 10^5 nodes;
  `mt.groups.locks.isolated` (td 6.3); and `mt.isolated_spawn` with uneven children, forced moves
  off and on, S3-Q9's evidence for a rebalancer:

  ```sh
  python3 $B run --scenario mt.groups.move --reps 5 --out s3c_move.jsonl
  python3 $B gate s3c_move.jsonl --scenario mt.groups.move --where heap=0 \
      --metric extra.ns_per_move --max 5000
  python3 $B run --scenario mt.groups.locks.isolated --reps 5 --out s3c_locks.jsonl
  python3 $B run --scenario mt.isolated_spawn --size shape=even,uneven \
      --size force_process_move=off,on --size pump_steps=20000 --reps 5 --out s3c_uneven.jsonl
  ```

  Each `force_process_move=on` point is read against its `off` twin at the same `pump_steps`; a
  forced point whose children moved nothing fails.
- **In CTest and CI**: `state_exec_bench_gates`' `mt.isolated_spawn` pin now pairs plain and
  isolated with forced process moves on too, at `t=2` in pumps of 256 steps, where the isolated
  children move ("Gates in CTest"); the sanitizer legs keep `mt.isolated_spawn`'s one point,
  pinned to `shape=even`, `force_process_move=off` and `pump_steps=slice`.

### mt.pycvc_threads (pycvc)

td 6.3's other Stage 0 scenario: `t` Python threads (1, 2, 4, 8), each with a `pycvc.Exec` of its
own over one app, calling `Exec.run` on mt.independent's programs `runs` (5) times from a barrier.
`Exec.run` releases the GIL around its slices, so the programs overlap; the GIL around each call
and the interpreter's threads are what it adds to mt.multi_exec. It is a script,
`tools/bench/mt_pycvc_threads.py` (standard library only, besides pycvc), not a scenario of the
executable. It writes the executable's records (scenario `mt.pycvc_threads`, executor `pycvc`), so
`table` and `compare` read them:

```sh
python3 tools/bench/mt_pycvc_threads.py --pycvc-dir build/bindings/pycvc --json run.jsonl
python3 tools/bench/mt_pycvc_threads.py --smoke --pycvc-dir build/bindings/pycvc
```

On Windows, add a `--dll-dir` for each directory of DLLs pycvc needs (the deps' `bin`, the build's
`bin`), or name them in `CVC_DLL_DIRS` as for pycvc's tests. `--t`, `--prog`, `--runs`, `--reps`
and `--warmup` take the sizes; `--smoke` is t 1 and 2,
one run, one rep, no warmup, fib 10 and 50 raises. Extras: `speedup` (t x one thread's time,
measured in the same rep, over the wall time from the barrier to the last join),
`single_thread_ns_per_iter`, `thread_ns_per_iter`. Recorded, not gated: td's Stage 0 gates don't
include it.

### parse.small, parse.large

`parse()` of a small program (a `fib` defun) `r` times, and of a generated ~`kb` KiB program
(defuns with strings, floats, nesting and dict calls) `r` times. `extra.ns_per_byte` and
`extra.mb_per_s`. No executor.

### lock.* (sync, async)

The state_exec locks (docs/STATE_EXEC_LOCKS.md, section 11.2). Every world these scenarios build
gets a single-mode lock manager of its own through `set_lock_manager` before anything runs, as
`locks=private` gives the scenarios that take the `locks` key, so no lock request pays for making
the scheduler's lock home. Two exceptions: `lock.uncontended`'s `threading=shared` points give
each world a shared-mode manager of its own instead (`locks=shared`), and `lock.cross_thread`'s
schedulers share one shared-mode manager. Several scenarios time with natives they register
(`bench-req`, `bench-got`, ...), which run on the driver thread (on the worker threads in
`lock.cross_thread`). A wait or a section counts only when it began after the region did, so none
of them carries the meter's probes at the region's start.

#### lock.uncontended

`(with-lock K (set s (+ s 1)))` in the arithmetic loop against `(begin (set s (+ s 1)))` in the
same loop, by the `native.*` method: `rounds` (3) runs of each, alternated within every rep, each
in a fresh world with its own manager, the fastest of each kept. The record is the fastest run with
the lock. The sweep:

- `depth` (1, 2, 4): K's segments as written (`k1`, `k1.k2`, `k1.k2.k3.k4`);
- `mode`: `x` (no option: exclusive) or `s` (`:shared`);
- `chroot`: 1 runs the process under the chroot `bench.doc` (`apply_chroot`), so the manager sees
  `bench.doc.K` and every request resolves its scope;
- `form`: `single`, the one-form body above, or `nested`: `(with-lock K (with-lock K (set s (+ s
  1))))` against `(begin (begin (set s (+ s 1))))`. The inner section is covered by the outer
  hold, so it never reaches the manager;
- `owner`: the process's `execute_options::owner`, `short` (`""`) or `long` (40 characters, an
  Ariadne owner's length, past `std::string`'s small buffer);
- `threading`: `single` (a single-mode manager, `locks=private`) or `shared` (a shared-mode one,
  `locks=shared`: every manager operation, the fast path's included, takes the manager's mutex;
  design 8.3). One thread locks either way: `shared` measures the mutex's uncontended cost, which
  `lock.cross_thread` measures under contention;
- `n` (10000): sections per loop.

Extras:

- `ns_per_lock`: the two fastest walls' difference over n, per section (a nested section's two
  forms count as one section);
- `steps_per_lock`: the two runs' difference in steps over n;
- `allocs_per_lock`: the driver's allocations in runs of n and 2n sections with the lock, less the
  same difference with `begin`, over n: `((lock 2n - lock n) - (begin 2n - begin n)) / n`, from
  `allocs_lock_n`, `allocs_lock_2n`, `allocs_begin_n` and `allocs_begin_2n`, which the record
  keeps. These four runs come after the timed ones, so the evaluator's per-thread vector pools are
  as warm in each run as in its pair. Every run makes its process's first lock and its key's
  first use (the lock record, the key's cache entry and trie node) once, whatever its length, so
  they cancel out of the difference: what is left is the steady state design 8.8 promises;
- `baseline_wall_ns`, `baseline_steps`, `rounds`.

Every run with the lock is checked: n grants, all on the fast path, no wait, nothing held at the
end.

The gates (design 11.2) are on the `form=single` points; the `form=nested` points are recorded.
The two counts hold at every depth, mode, chroot, owner, threading and executor, and CTest runs
them ("Gates in CTest"). The times need a Release build and 5 reps or more: at most 450 ns over
`begin` single (phase L1) and 550 ns shared (phase L3), for the flat key on the sync scheduler.
They were restated on 2026-11-12 from the measured architecture (docs/STATE_EXEC_LOCKS.md 11.3);
they were first 60 and 120 ns.

```sh
python3 tools/bench/state_exec_bench.py gate run.jsonl --scenario lock.uncontended \
    --where form=single --metric extra.steps_per_lock --max 0
python3 tools/bench/state_exec_bench.py gate run.jsonl --scenario lock.uncontended \
    --where form=single --metric extra.allocs_per_lock --max 0
python3 tools/bench/state_exec_bench.py gate run.jsonl --scenario lock.uncontended \
    --executor sync --where threading=single --where depth=1 --where chroot=0 \
    --where form=single --where owner=short --metric extra.ns_per_lock --max 450 --max-noise 10
python3 tools/bench/state_exec_bench.py gate run.jsonl --scenario lock.uncontended \
    --executor sync --where threading=shared --where depth=1 --where chroot=0 \
    --where form=single --metric extra.ns_per_lock --max 550 --max-noise 10
```

The single gate names `threading=single`: records from before phase L3 carry it too (the key
existed with that one value), so it matches them. The shared gate covers every mode and owner of
the flat unchrooted key, single form only, like the other gates. L3's plan first named every
form. The owner confined it to the single form on 2026-11-18 (docs/STATE_EXEC_LOCKS.md 11.3),
because the 550 ns figure was set from single-form numbers. A nested section's inner `with-lock`
is covered by the outer hold and never reaches the manager. Even so, the evaluator spends about
270-300 ns on it: in the quiet windows of 2026-11-17, the shared nested points measured 708-776 ns
and the single-form ones 428-475 ns.

#### lock.handoff

`p` (2, 8, 64) processes, each looping for ever on `(bench-req j)`, then
`(with-lock "bench.h" (bench-got j) (sleep 0))`. The `(sleep 0)` parks the holder until the
scheduler's next timer check, so the others queue behind it, and each release hands the lock to
the waiter that queued first. After a warm-up of 2 x p grants the region runs until `per` (200) x p
more (the drive checks between slices of 1000 steps, so a few more may land). Extras:

- `handoffs`: grants in the region (also `iterations`, so `ns_per_iter` is per handoff), and
  `handoffs_per_s`;
- `grants_min`, `grants_max` and `fairness_spread`, the most grants one process got in the region
  less the fewest;
- `wait_ns`: p50/p90/p99/max of each grant's wait, from `bench-req` to `bench-got`. The request
  is two of the process's steps after `bench-req`, so a wait also holds the turns of the other
  runnable processes in between.

`workers` is `host` (the bench submits the p processes) or `spawn`: the world's context installs
`make_spawn_context` and one host-submitted parent spawns the p workers. Each child then runs with
a context and an environment of its own (`docs/STATE_EXEC_DEVELOPER_GUIDE.md`, "What a spawned
child sees"), so the two settings compare the lock path under the spawn context with the host's.

Every process must still be running at the end; then they are killed. Gate: `gate RUN --scenario
lock.handoff --metric extra.fairness_spread --max 1` (the queue hands the lock round in order).

#### lock.rw

`rw` readers/writers: `8/1`, `64/1`, `8/8`. A reader loops on
`(with-lock "bench.rw" :shared (bench-rin j) (sleep 0) (bench-rout j))`, a writer on
`(bench-wq j) (with-lock "bench.rw" (bench-win j) (sleep 0))`. The readers hold the key nearly all
the time. A reader that asks while a writer is queued waits behind it (the queue is FIFO among
conflicting requests), so a writer waits for the sections in progress when it asked, not for the
readers to stop. After a warm-up of 2 sections a writer, the region runs until the writers made
`sections` (100) sections each. Extras:

- `writer_wait_ns`: p50/p90/p99/max, `bench-wq` to `bench-win`;
- `reader_section_ns`: p50/p90/p99/max, `bench-rin` to `bench-rout`, and `reader_section_max_ns`;
- `writer_wait_p99_over_reader_max`: the gate's ratio;
- `readers`, `writers`, `writer_sections` (also `iterations`), `reader_sections`.

Gate (design 11.2, made an L1 exit): at 64/1 the writers' wait p99 is at most twice the longest
reader section:

```sh
python3 tools/bench/state_exec_bench.py gate run.jsonl --scenario lock.rw --where rw=64/1 \
    --metric extra.writer_wait_p99_over_reader_max --max 2
```

Both sides are timed by DSL calls. A writer's `bench-wq` runs two of its steps before its request,
with the runnable readers stepping in between, and a reader's section runs from its body's first
form to its last, about two turns of the runnable processes as well.

#### lock.many_keys

Uncontended locks on keys drawn at random (a fixed seed per `k`) out of `k` (10, 1000, 100000)
keys `mk.<j>` under one parent: `req=single` asks for one key, `req=pair` for a list of two
different ones in one request. `(set kk (bench-key i)) (with-lock kk (set s (+ s 1)))` against the
same loop with `(begin ...)`, by the `native.*` method (`n` 10000, `rounds` 3). `bench-key` hands
out the i-th key drawn (a shared list, or a string within the small buffer), the same in both
loops, and a symbol KEY is read inline, so it adds no step. Past the home's key cache (1024
entries, CLOCK eviction; design 8.4) keys miss: an entry is evicted and the key's trie node made
again. Extras: `ns_per_lock`, `steps_per_lock`, `trie_nodes` (`lock_manager::stats()` after the
last run with the lock: the root, `mk`, and the keys the cache still references),
`cache_entries` and `cache_capacity` (`lock_home::cache_size()`, `cache_capacity()`),
`baseline_wall_ns`, `baseline_steps`, `rounds`. The home keeps no count of hits and misses, so
the record has no hit rate: at k 10 and 1000 every key fits the cache (every lookup after a key's
first use hits), at k 100000 at most about 1 % of lookups can (1024 / 100000).

#### lock.bystanders

`sched.single.arith_loop`'s program (`n` 40000) beside one holder parked in
`(with-lock "bench.by" (msg-recv "bench.never"))` and `b` (0, 100, 1000) waiters
`(with-lock "bench.by" 1)` queued behind it, all parked before the region. A lock waiter is not in
the run queue and has no timer, so the loop's `ns_per_step` should not move with `b`. Checked: the
loop's result, and after it b + 1 processes parked, one hold and b queued requests
(`extra.queued`). Gate (a paired one): at b = 1000 within 3 % (and the noise) of b = 0:

```sh
build/bin/state_exec_bench --scenario lock.bystanders --size b=0,100,1000 --json pooled.jsonl
build/bin/state_exec_bench --scenario lock.bystanders --size b=1000,100,0 --json pooled.jsonl
python3 tools/bench/state_exec_bench.py compare pooled.jsonl pooled.jsonl --pair b=0:1000 \
    --metric ns_per_step --max-noise 3 --fail-on-worse
```

#### lock.timeout

`p` (10, 1000) waiters, each
`(try (with-lock "bench.to" :timeout 0.001 0) (catch (TimeoutError e) (bench-expired j)))`, behind
a holder parked in its section. The region submits them one at a time, and steps the scheduler one
step at a time until that waiter's request queues (the manager's `waits` count goes up), then notes
the time: the request's deadline is 1 ms after it, to within the rest of that step. Waiters that
time out meanwhile step too. Then it drives every waiter to its end. Extras: `lateness_ns`
(p50/p90/p99/max of `bench-expired`'s time less the deadline: the scheduler noticing the expiry, the
cancel, and the waiter's steps to its catch) and `timeouts` (checked: p). `latency_ns` is each
waiter's submit to end. Recorded, no gate. The drivers add to it: the spin driver yields when
nothing is runnable, and the sync scheduler's idle wait sleeps until the next deadline.

#### lock.deadlock

`n` (2, 8) processes in a cycle, formed `cycles` (200) times, beside `q` (0, 1000) unrelated
waiters queued on `bench.dlq` behind a parked holder. Member j holds `bench.dl.k<j>`, sends to
`bench.dl.ready`, waits on `bench.dl.go<j>`, then asks for `bench.dl.k<j+1 mod n>`. A coordinator
sends the go messages once all n are ready, so each round forms exactly one cycle. Whichever member
asks last closes it and catches the `DeadlockError`; leaving its section lets the others finish in
turn. The region steps the scheduler one step at a time and times each step. Extras:

- `ns_per_detection`: the median of `detection_step_ns`, the steps in which the manager's
  `deadlocks` count went up: the with-lock entry, the busy path, `block`'s search and the failure
  collected into the frame (raising it is the next step);
- `queue_step_ns`: the steps in which a request queued without a cycle, its search included;
- `ns_per_cycle`: the region over the cycles; `deadlocks`.

Checked: the members' caught errors add up to `cycles`, the manager counted as many, the
coordinator returned `cycles`, and q requests are still queued at the end. Each step reads the clock
and the lock stats around it: the per-step times leave that out, the region's wall includes it.

#### lock.inherit (async)

Priority inversion under `priority_rr` (docs/STATE_EXEC_LOCKS.md 6.2), `samples` (20) times a rep.
A low holder (priority 10) takes `bench.pi.k` and parks in its section on `bench.pi.go`; then `m`
(0, 1, 8) medium spinners (0) loop on `(bench-spinning)`, and a high waiter (-10) queues for the
key. The bench delivers `bench.pi.go`, and the holder runs its section, `section` (2000) loop
iterations between `(bench-sec 0)` and `(bench-sec 1)`, and releases; the waiter's grant runs
`(bench-got)`. The spinners stop 50 ms after the release, and the next sample starts once
everything has ended. The drive checks between slices of 200 steps. Extras:

- `wait_ns`: p50/p90/p99/max from the release to `bench-got`. The time the holder sat parked
  before the release is left out: only what the holder does once it can run is the inversion;
- `section_ns`: p50/p90/p99/max of the holder's section, `bench-sec 0` to `bench-sec 1`;
- `wait_p99_over_section`: the `wait_ns` p99 over the `section_ns` p50, the gate's ratio;
- `starved`: the waits that lasted the 50 ms window or more;
- `relevels`: the manager's `lock_stats::relevels` over the rep.

`inherit` is `on`, or `off`: the private manager is built with
`lock_manager::options::inheritance` false, a test-only switch. With inheritance the waiter boosts
the holder to -10, so the holder runs its section ahead of the spinners and the ratio stays near 1.
Without it the spinners, strictly better than the holder, run until their window ends, and every
wait with `m` above 0 is starved. At `m=0` both settings measure the section alone.

Gate (design 11.2): `gate RUN --scenario lock.inherit --where inherit=on --metric
extra.wait_p99_over_section --max 2`.

#### lock.cross_thread (async)

Locks across threads on one shared-mode manager (docs/STATE_EXEC_LOCKS.md 3.3, 8.3, 11.2, 14.2
question 9). `t` (1, 2, 4, 8) `async_scheduler`s, each in a world of its own over the point's app,
their homes attached to one shared-mode manager with `lock_attach{cross_thread}`, each pumped on a
thread of its own as pycvc's `Exec::run` pumps its scheduler: `drain_ingress()` (which applies the
lock port's posts first), `wake_awaiting()`, a `sync_run_steps(2000000, 0.05)` slice while
anything is runnable, else `wait_for_work(now + 50 ms)`, which a post from another home's thread
ends. Each thread runs one loop of sections. A section's work is `(bench-work)`, a native that runs
a dependent xorshift64 chain for `section_ns` (300, 3000, 30000) of CPU time: the chain's length is
calibrated once per point on the driver thread (the fastest of 5 runs of 2^20 rounds). It is
neither a sleep nor a spin on the clock, so a section that is preempted or lands on a slower core
takes longer.

- `keys=disjoint`: thread j loops on `(with-lock "bench.ct.k<j>" (bench-work))`, `work_ms` (20) of
  sections each (`work_ms` / `section_ns` sections). The keys share their parent `bench.ct` and the
  manager's mutex, and no request waits (checked).
- `keys=hot`: every thread loops on
  `(with-lock "bench.ct.hot" (bench-got) (bench-work) (bench-end))`, `handoffs` (2000) sections in
  all, `handoffs` / t a thread.

A rep runs two loops on the same t schedulers and threads, each released from a barrier: first
every thread's loop of `(begin (bench-work))`, the disjoint workload without the lock (a `begin`
in place of `with-lock`, as `lock.uncontended` compares them, so the two loops take the same steps
when every grant is on the fast path), then the point's loop with it. The region (`wall_ns` and
the meter's other fields) is the locked run. A run's span runs from the barrier's release to the
last thread's end, read from the threads' own clocks. Extras:

- `ratio_to_nolock`: the unlocked span over the locked one, which is the locked throughput over the
  unlocked one (both runs make the same sections), from one rep. A hot point's ratio also carries
  its two timing natives;
- `locked_ns`, `nolock_ns`: the two spans; `sections_per_s`, `nolock_sections_per_s`;
- `ns_per_lock`: the spans' difference over a thread's sections, the wall time a lock adds to a
  thread's section. At t = 1 it is the uncontended shared-mode cost on the async scheduler; above
  it, it adds the waits for the manager's mutex and the transfers of its cache lines (and on the
  hot key, the serialization of the sections);
- `sections_per_thread`, `section_rounds`, `burn_ns_per_round`, `section_cal_ns` (the calibrated
  section on the driver's core), `nolock_thread_ns_per_section` (the median over the threads of
  their unlocked loop's time per section, the loop's own steps included, on the cores they ran on);
- `nolock_steps`: the unlocked run's steps (`steps_total` is the locked run's), and
  `steps_per_lock`, their difference over the sections: 0 on disjoint keys; on the hot key the two
  timing natives' steps, and above t = 1 each wait's park and resume;
- `grants`, `waits`, `posts`: the manager's `lock_stats` over the locked run. Checked: one grant a
  section; on disjoint keys all on the fast path and no wait; nothing held or queued at the end;
  one timed handoff a post (below);
- `threads_on_lower_efficiency_class` (Windows): the threads that ended the locked run on a slower
  core class than another thread;
- `mutex_waits`, `mutex_wait_ns`, `mutex_wait_ns_per_lock`: the manager mutex's contended
  acquisitions in the locked run and the time they blocked, from `lock_stats` fields of those
  names. Shared mode counts them: an operation that finds the mutex held reads the clock around
  its wait, so an uncontended one pays only its `try_lock`;
- hot, t at least 2: `handoffs` (the grants that reached their thread through its port),
  `handoff_ns` (p50/p90/p99/max/n) and `handoff_p50_ns` (its p50, the gate's figure), and
  `post_to_grant_ns`.

How a handoff is timed. The hot key orders every section after the one before it.
`(bench-end)`, a section's last form, stores the time in a clock the threads share, and the
holder's lock frame releases the key on its next steps. When the release grants the key to a
waiter of another home, the releasing thread hands that home a wake (`lock_home::deliver`, after
the release returned from under the manager's mutex, before the post and its notify). The bench
sees it through `lock_test_hooks::cross_home_note`, a test hook the library exports, installed
only while a hot point's locked run runs, and notes the time against that home. The waiter's thread
wakes from `wait_for_work`, applies the post in its next `drain_ingress()`, and steps the waiter;
the section's first form, `(bench-got)`, finds the noted post and clears it, and records
`handoff_ns` (now less the previous section's `bench-end`) and `post_to_grant_ns` (now less the
post's note). A grant that needed no post (the key was free when asked) is no handoff and is not
recorded; at t = 1 there is none. Every post is one waiter's wake, so the rep checks that it
timed one handoff for each post the manager counted. So `handoff_ns` covers the holder's release
(its steps and the operation under the mutex), the post and its notify, the other thread's wake
from `wait_for_work`, its drain, and the waiter's resume steps up to its body's first form.

Step counts: each thread's loops are pre-parsed ASTs of its own, and `keys=disjoint` takes only
fast-path grants, so its `steps_total` equals its `nolock_steps` and both are the same in every
rep at every t, as are hot's at t = 1. At hot t of 2 or more, a request that finds the key held
parks and resumes, which takes a few more steps, and how many requests do depends on timing:
those counts vary.

#### The phase L3 gates

Phase L3 (one app, several threads) has three gates of its own (docs/STATE_EXEC_LOCKS.md 11.2 and
12; the L3 plan, section 4), measured on Windows (MSVC, Release) in recorded quiet windows with the
driver pinned (`--pin auto`), 5 reps or more:

- `lock.uncontended`, shared: at most 550 ns over `begin` (first 120 ns), the `threading=shared`
  gate above (single form, since 2026-11-18).
- `lock.cross_thread`: on disjoint keys with 3 us sections at t = 4, at least 0.9 of the no-lock
  throughput; the hot key's handoff p50 at most 50 us, at each t that hands off (a point without
  `handoff_p50_ns`, t = 1, would fail a gate, so the gate names t); the mutex wait time recorded:

  ```sh
  python3 tools/bench/state_exec_bench.py gate run.jsonl --scenario lock.cross_thread \
      --where keys=disjoint --where section_ns=3000 --where t=4 \
      --metric extra.ratio_to_nolock --min 0.9 --max-noise 10
  for t in 2 4 8; do
    python3 tools/bench/state_exec_bench.py gate run.jsonl --scenario lock.cross_thread \
        --where keys=hot --where t=$t --metric extra.handoff_p50_ns --max 50000
  done
  ```

  On Linux the same figures come from `locks-deep.yml`'s Release run, on a hosted runner: they are
  recorded, with the design's 20 us handoff p50 beside them, and not gated, since there is no Linux
  bench host. `lock.cross_thread` decides whether the manager needs sharding (design 3.3, 14.2
  question 9), from at least two rounds in recorded quiet windows with every point under its noise
  limit: a miss on Windows, or a Linux figure far outside the design's even on a hosted runner,
  opens the subtree-sharding design, with its own review and model check, outside phase L3.
- `sched.single.*`, `flood.small` and `msg.*` at `locks=shared` within 3 % (and the noise) of
  `locks=none` in the same run, a paired gate over two runs in reverse order. Its async points are
  the hosts' shape (`locks`, under `sched.single.*`):

  ```sh
  python3 tools/bench/state_exec_bench.py run --scenario 'sched.single.*' --scenario flood.small \
      --scenario 'msg.*' --size locks=none,shared --reps 5 --out pooled.jsonl
  python3 tools/bench/state_exec_bench.py run --scenario 'sched.single.*' --scenario flood.small \
      --scenario 'msg.*' --size locks=shared,none --reps 5 --out pooled.jsonl
  python3 tools/bench/state_exec_bench.py compare pooled.jsonl pooled.jsonl \
      --pair locks=none:shared --max-noise 3 --fail-on-worse
  ```

The regression gates at `locks=none` against the tag after phases L1b and L2 run as for every
phase ("Runner options").

### prio.* (sync, async)

Priority changes (docs/STATE_EXEC_LOCKS.md 7).

#### prio.set

`n` (1, 1000) processes submitted parked on a channel no one sends to, so they stay ready and in
the run queue, and nothing steps. Process j's priority is 0 when `levels` is 1, or -20 + j mod
`levels` when it is 40 (a point whose n is below `levels` is skipped). The region flips the first
process's priority `changes` (100000) times between its own level and the next one down, through
the scheduler's `set_priority_checked` with the process as its own caller. That is what
`set-priority` calls once it has read its arguments: the permission check, the base, the re-level
in the run queue. Extras:

- `ns_per_change`: the region over the changes. Checked: every change applied, the process back at
  its own level, and the scheduler's `check_tables()`;
- `ns_per_pick`: `changes` picks on a `process_table` of the same shape (the schedulers' own is
  private), timed after the region: `pick_first` under `priority`, the round-robin pick under `rr`.

Under `rr` the table has one level, so a change re-levels nothing and the pick never scans levels.
Gate (design 11.2): `gate RUN --scenario prio.set --where n=1000 --where policy=priority --metric
extra.ns_per_change --max 500 --max-noise 10`.

#### prio.groups_weighted (async)

Threaded execution's Stage 2 (td 6.3's row, 4.4's weights; S2c, S2-Q13;
[`docs/STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md) 7.5). `2t` `exec_group`s under the `priority`
policy, each running one busy process (`(while #t nil)`), `t` of them at priority 0 and `t` at 10,
attached to the app's pool built with `t` workers and `priority_weights` as `weights` says (`on`,
`off`), in continuous mode on the pool's own pump budget (20000 steps, 2 ms): at t=1 two groups on
one worker, at t=2 four (0, 0, 10, 10) on two. Each group's pump hook counts, at each pump's start,
its steps so far and its pumps, which the driver reads before and after a window of `window_ms`
(1000; smoke 100), touching no group; every group is pumped twice before the first window. Every
group runs the same loop, so a step is the same work.

Records `extra.share_ratio` (the 0 groups' steps over the 10 groups'), `extra.expected` (the CFS
ratio `weight_of(0) / weight_of(10)`, 1024 / 110, about 9.31; the two kinds are as many, so the
counts cancel), `extra.share_over_expected`, `weight_0`, `weight_10`, `steps_0`, `steps_10`,
`pumps_0`, `pumps_10`, `steps_per_group`, `pumps_per_group`, `groups`, `runnable_groups` (those
whose last run loop published a runnable process at their priority), `workers`, `excess_groups`
(the runnable groups less the threads pumping them: the workers, or the caller with none),
`pumps`, `worker_pumps`, `effective_threads`, `caller_cpu`, and the pool's Stage 2 counters. It
records no `steps_total`: a time window's counts vary from run to run. A rep fails if a group's
pump failed or a group's published `best_runnable` is not its priority at the window's end; 10
groups starved in the window give a share of 0, which the gate fails.

Gate (S2c): `gate RUN --scenario prio.groups_weighted --metric extra.share_over_expected --min 0.8
--max 1.2`, `weights=on` only ("Threaded execution's Stage 2c gates").

## Known pathologies the suite exposes

Each names the scenario that shows it; the file:line references are to the runtime at the time this
suite was written.

- **No run queue.** Both schedulers keep processes in an `unordered_map` and, on every step,
  rebuild a vector of the runnable ones by scanning all processes, sort it by pid and index it
  (`scheduler.cpp:234-281`, `async_scheduler.cpp:102-146`), on top of wake scans
  (`scheduler.cpp:547-563`; twice per step on the async scheduler, `async_scheduler.cpp:314, 542`)
  and a `has_runnable()` scan per `run()` iteration (`scheduler.cpp:462, 477-489`). A step costs
  O(P log P) in the processes it holds: `sched.scaling` `ns_per_step` against `p`, and
  `sched.bystanders` against parked processes. Since fixed: both schedulers pick from a run queue
  (the same pick order) and wake from a timer heap and a receiver index (`process_table.h`).
- **The sync scheduler never forgets a process.** It has no reap, so finished processes stay in
  every scan: `flood.stream` batch time against the batch index on `sync` (and `async reap=0`),
  `flood.small` `extra.processes_left`. First run: the 20th batch of 500 took 16 times the first
  on `sync`, 14 times on `async reap=0`, and the same as the first with `reap=1`. Since fixed:
  finished processes leave every per-step structure (they stay readable until reaped), and the
  sync scheduler has `reap()`. What is left grows with the finished processes kept: `run()` and
  `sync_run()` return a map with one entry per finished process not yet reaped, built on every
  call; `run_steps()` and `sync_run_steps()` don't build it, and the drivers use them.
- **The sync scheduler busy-spins while everything waits.** Its `has_runnable()` counts processes
  waiting on a message or a sleep as runnable (`scheduler.cpp:477-489`), so `run()` keeps calling
  `step()`, which finds nothing to run, at 100 % CPU: `sched.sleepers` on `sync`
  (`extra.driver_cpu_per_wall` about 1.0), and the cost of parked processes in `msg.pingpong
  bystanders=...` on `sync`. First run: 1000 processes sleeping 1 ms 20 times took 13 s on
  `sync` (21 s on `async` with `driver=spin`, whose wake scans walk every process too). Since
  fixed: `run()` waits for the earliest deadline (within its `max_time`) instead of spinning.
- **Async scheduler step overhead.** Every step drains the ingress under a mutex even when it is
  empty (`async_scheduler.cpp:313, 523-543`) and runs through two heap-allocated coroutine frames
  consumed at once by `sync_wait` (`async_scheduler.cpp:229, 310`;
  `async_stackless_evaluator.cpp:40-44`): `sched.single.*` async against sync, and their
  `allocs_per_step`. Since fixed: one drain a step, no lock when the ingress is empty, and the
  evaluator step called directly.
- **In-flight async calls tax every step.** Each step copies the list of in-flight calls and, for
  each started one, charges it, reading `limits.async_steps_per_cpu_ms` from the state tree unless
  the process set it (`async_scheduler.cpp:590-618, 638-650`): `async.inflight_tax` `rate=tree`
  against `rate=opt`. First run: with 8 calls in flight an unrelated step cost ~25 us with the
  tree read and ~1 us without it. Since fixed: the list is walked in place and the tree read again
  only when something under the watch root changed.
- **The background async executor started an OS thread per call and never forgot it** (fixed:
  persistent workers). Up to the baseline (a7b966f0) `app::startThreadPooled` created a
  `boost::thread` per task, kept the entry in `_threads` until `~app`, found a unique key by
  probing `state_exec.async.<fn>0`, `1`, ... under a mutex and rebuilt the key map on every start;
  `async_host` submitted with `wait=false`. Anonymous tasks (`wait=false`, `app::submitPooled`,
  which `async_host`, `compute_async` and `launch_pool_task` use) now run on at most
  `getThreadPoolSize()` persistent workers, FIFO within a priority, with no key and no thread-map
  entry, and are destroyed on the worker as soon as they end. `extra.kernel_threads`,
  `threads_created` and `app_threads_after` in `async.flood.*` `where=background` against `lane`;
  the cost of a call against the calls the app has made in `async.pool_aging` (`last_over_first`)
  and `async.pool_batches`. Baseline: the last 10 % of 3000 sequential calls took about 3 to 17
  times as long each as the first 10 %, depending on load (median 12 in the final A/B; a lane:
  flat), and `async.pool_retention` kept ~1 MiB per call, every call's result, until the app
  went. Now: `last_over_first` ~1.0 at k=3000 (4.9 s -> 0.09 s for the 3000 calls), a few hundred
  bytes per call left after `pool_retention` (105 MB -> 41 KB for 100 calls), `app_threads_after`
  0. A burst starts as many workers as it has tasks, up to the pool size, at once (each worker
  once per app): a burst of 10 `sleep1ms` calls on a fresh app runs on 10 threads (min 9), as the
  baseline's thread per call did, where starting one worker at a time ran it on 1-8. Idle
  workers wait on a `std::condition_variable_any`, signalled after the pool's mutex is released:
  `boost::condition_variable` makes and closes a semaphore per wait on Windows, and its
  `notify_one` was ~17 % of the driver's samples in `async.pool_aging` k=5000 `where=background`;
  the wake is now ~4 %, and `async_host::call` fell from ~19 % to ~7 % inclusive.
- **The background pool stalled, then hung, past its size** (fixed). `uniqueThreadKey` only saw
  threads that had started, so calls queued while the pool was full got the same key. A worker
  that finished started the next queued task from its own thread (`threadPoolWorker` calling
  `tryStartWorker`), and `app::threads(key, ...)` interrupted and waited up to 5 s for the thread
  already holding that key; two workers doing that to each other each waited the full 5 s ("did
  not stop in 5s" in the log). Found by this suite: on a 22-thread machine,
  `async.flood.noop --size n=100` on the background pool logged eight such stalls and then hung
  for good. Cause, confirmed with a probe: `tryStartWorker` unlocked `_threadPoolMutex` by hand
  around `threads(key, ...)`, whose interruption points (its top, `hasThread`, the `timed_join`)
  threw `thread_interrupted` in a worker another worker had just interrupted; the caller's
  `scoped_lock` then unlocked the mutex a second time, which on Windows leaves `boost::mutex`
  locked with no owner, and every later locker blocks forever. The pool no longer gives anonymous
  tasks keys, never unlocks a mutex it doesn't own through RAII, and runs its bookkeeping with
  interruption disabled. `AppTest.ThreadPoolFloodPastPoolSizeCompletes` floods 1000 tasks onto 4
  workers (before: hung, or 14 of 1000 done after 10 s); `--bg-oversubscribe` n=100 now finishes
  in ~3.6 ms (18 of 18 reps), where the baseline stalls or hangs intermittently (in the final
  A/B 3 of its 6 reps failed, the others took ~9 ms; how often depends on the driver and load).
- **Concurrent compute-pool fan-outs serialized** (fixed). `thread_pool::parallel_for` held one
  job slot and woke every worker on each post. Jobs now go on a list that free workers join,
  oldest first, and a post wakes only as many idle workers as it can enlist:
  `async.compute_fanout_narrow` `extra.fanout_stretch` against `m` (m=4: ~2.4-3.6 -> ~1.07), and
  `async.compute_fanout_herd` (stretch ~5.5-6.7 -> ~1.7-2.9). Fan-outs that each saturate the pool
  (`async.compute_fanout`) now share it: all `m` of them finish 23-25 % sooner (m=4, m=16), and
  a single one's stretch at m=4 moves with load (3.1 -> 3.5 in one A/B, 2.1 -> 4.1 in another),
  since it now runs beside the others instead of after them.
- **Per-call overhead of an async function.** About 30 allocations and 10 lock acquisitions before
  a kernel ran, even a no-op one, and two state-tree reads of the step rate on the inline path:
  `async.flood.noop`, `allocs_driver`. Now the error-field vectors are built only on a throw, the
  reply channel only for a call that parks or returns a future, the inline path reads the rate
  once (at its charge) unless a step budget needs it during the kernel, the progress channel's
  key is built on the first post, the host-open check is an atomic, and a call leaves the host's
  cancel list in O(1): -15 to -23 % `allocs_driver` on the inline points (`async.flood.noop`,
  `async.futures` `where=inline`), about -22 % on the background pool with `driver=poll1ms`.
  Quote allocation savings from inline points or normalized by `driver_cpu_ns`: a `driver=spin`
  threaded point mostly counts idle pump iterations, so its `allocs_driver` follows whether the
  pinned driver spun or yielded, not the per-call cost. The schedulers read the rate from the tree
  again only once a setting may have changed.
- **Polling hosts sleep a timer tick.** The async scheduler has no wakeup signal, so a host that
  sleeps when idle (pycvc: `sleep_for(1 ms)`) waits for the OS timer; on Windows that is ~15.6 ms
  unless something raised the timer resolution (the header's `sleep_for(1ms) takes` line).
  `driver=poll1ms` against `driver=spin` in `async.flood.*`, `async.futures` and
  `sched.sleepers` (`extra.lateness_ns`). Since fixed in the runtime: `wait_for_work()` blocks an
  idle host until a post, a settled call or the next deadline, and pycvc's `Exec` uses it (the
  bench's drivers still poll, so their numbers stay comparable).
- **Per-form argument copies and string dispatch.** Each call form copies its argument ASTs into a
  fresh vector (`stackless_evaluator.cpp:912`, `evaluator.cpp:248`) and finds special forms by up
  to 19-21 sequential string compares (`stackless_evaluator.cpp:921-1172`,
  `evaluator.cpp:251-284`); environment lookups hash the name again at every scope
  (`types.cpp:413-420`): `eval.lookup_depth`; every step does an atomic increment of the step count
  (`evaluator.h:82-87`). This is the floor under every `eval.*` `ns_per_step` and
  `allocs_per_step`. Since fixed: special forms are found by a switch on the name
  (`special_forms.h`). The stackless evaluator reads a call's arguments in place and takes the
  vectors a frame needs from ones kept per thread; the recursive one copies them into a vector it
  keeps; neither allocates for them. A lookup hashes the name once and skips empty scopes, call
  scopes are recycled per thread, and a call looks its function up once, at its init. The
  recursive and stackless evaluators count their own eval steps with a plain load and store of a
  counter only they write (`count_eval_step()`). Every other count is still a locked add, of
  another counter: `increment_step()` from any thread, which also counts the stackless
  evaluator's read and data steps, and `add_steps()`.
- **Function bodies and try forms rebuilt per use.** A closure body of more than one form is
  rebuilt as a `(begin ...)` list on every call (`stackless_evaluator.cpp:1679-1691`):
  `eval.closure_body` `forms=3` against `forms=1`. A `try` is re-parsed on entry
  (`stackless_evaluator.cpp:1148-1157`): `eval.try_noraise`. Since fixed for bodies: a closure
  keeps its body's `(begin ...)`, made once and shared by the closures one lambda form makes
  (`closure_body.h`); a generator gets one of its own. A `try` is still parsed on entry, but its
  clauses are moved into its frame, not copied.
- **Exceptions in the recursive evaluator.** `return` and `raise` are C++ throws, and the first
  unwinding trail guard copies up to 64 traceback values (`evaluator.cpp:162-172, 426-433`):
  `eval.exceptions` and `eval.raise_depth` recursive against stackless.
- **Linear dicts.** A dict is a vector of pairs searched by string compare
  (`builtins.cpp:575-599`): `eval.dict_ops` `k` 4, 64, 512.
- **Guards cost clock reads.** With `max_time` armed a step reads the clock 6-8 times instead of 3
  (`scheduler.cpp:335, 346, 355, 399, 420`), and past half of `max_time` adds two thread-CPU reads
  per step (`process.cpp:46-53`): `limits.max_time` and `limits.max_time_ariadne`. Since fixed in
  the schedulers: one steady-clock reading starts a step and serves all its budgets (the step
  deadline's own `time_budget` still reads once), and the thread-CPU reading is chained. With
  `max_memory` armed, an allocation guard per step and a heap measurement every
  `heap_check_steps`, one O(reachable) step re-run near the budget (`process.cpp:76-84`,
  `heap.cpp:265-281, 516-554`): `limits.max_memory_bigheap`. A deadline also adds a clock read per
  node in the deep-data walks (`data_job.cpp:272, 373, 572, 593`): `data.*` `deadline=1`.
- **An environment per process.** A default environment is 124 bindings and about 150 allocations
  to build (`builtins.cpp:851-938`); Ariadne builds one per action (`ariadne.cpp:1657-1658`):
  `flood.small` `env=own` against `env=extend`.
- **`range` builds a whole evaluator.** Each `(range ...)` makes a generator holding a
  `stackless_evaluator`, state and environment (`builtins.cpp:772-811`): `eval.range_create`.
- **No tail calls.** A self call in tail position still pushes a frame: `eval.tail_rec` and
  `sched.single.tail_rec` `heap_delta_bytes` against `n`.
- **An uncontended with-lock allocates.** A lock frame's body hands its value up into the frame's
  `results`, which the lock form never reserves (`begin` does, `make_room(frame.results, ...)` in
  `stackless_evaluator.cpp`'s `step_init`; `lock_body_begins` doesn't), so every lock form, a
  covered one included, allocates that vector: `lock.uncontended` `extra.allocs_per_lock` is 1 at
  every `form=single` point and 2 at every `form=nested` one, on both schedulers, against the 0 of
  design 8.8, so `state_exec_bench_gates` fails. Steps per lock are 0, as designed. A body of two
  forms makes 3: the results vector grows twice, and the frame's `extra_vals` (7 slots and the
  body) passes the 8 values the per-thread vector pools keep.

## Adding a scenario

Add it to `make_scenarios()` in `state_exec_bench.cpp` (an `eval.*` program goes in
`eval_programs()`, which also makes its `sched.single.*` twin when `sched` is set): a name
(`group.what`), the executors, the default and smoke sizes (each key a list: a sweep),
`async_only` or `varies_for` for keys only some executors vary, `bg_calls_key` for a count of
concurrent background-pool calls, `spawns_threads` when the driver starts threads inside the
region, and a `run` that builds what the point needs, then calls `pc.reps` with a function that
does one rep: set up, `m.begin()`, the work, `m.end()`, then check the results with `o.fail(...)`
and fill `rep_out`. `run_flood`, `run_single`, `run_batch` and `park_bystanders` submit, drive,
reap and check programs for the scheduler scenarios. Keep a default-size rep under ~10 s and the
whole `--smoke` run near ~10 s; `--smoke` runs in CTest.
