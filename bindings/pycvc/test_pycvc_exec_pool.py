"""pycvc.ExecPool and the per-Exec groups of threaded execution, Stage 1
(docs/STATE_EXEC_THREADED.md 4.12; S1-Q4, S1-Q5).

ExecPool(app, threads=None, size=None, prefix="exec_pool", fresh_env=False,
idle_timeout=60.0, spawn_groups=0, mode=None) runs many programs at once on the
app's exec_pool (run_all, run, register_fn, register_async_fn, threads, mode,
close). The cases are S1.md section 4's pycvc ones: GR-5, IS-2, AR-4, FF-3 and
PO-1, then Stage 2's, Stage 3's, and the continuous mode's (S2-Q6's follow-up,
the cm cases). The sanitizer jobs run this script (ci.yml's SAN_PY_TESTS) and
require each case's "ok:" line.
"""

import contextlib
import os
import re
import sys
import threading
import time

import pycvc

# A case's outcome must come within this many seconds (a hang fails it); the times are printed.
WAIT = 10.0
# The sanitizer jobs' sizes: their builds run 5-15x slower.
SANITIZER = os.environ.get("CVC_LOCKS_SANITIZER") == "1"
# What a pump-thread-only call raises while another thread pumps (S1-Q4: kPumpedElsewhereError).
PUMPING = "scheduler: another thread is pumping it"
# What awaiting another scheduler's threaded future raises (S1-Q2: kForeignFutureError).
FOREIGN = "await: the future belongs to another scheduler"


def _in_thread(name, fn, *args, start=None):
    """Start fn(*args) on a thread, once every party has reached `start` (a threading.Barrier), if
    given. The dict it returns gets "value" or "error", and "t" (the time it ended)."""
    out = {}

    def body():
        try:
            if start is not None:
                start.wait(WAIT)
            out["value"] = fn(*args)
        except BaseException as e:  # noqa: BLE001 - the case reads it
            out["error"] = e
        out["t"] = time.monotonic()

    t = threading.Thread(target=body, name=name)
    t.start()
    return t, out


def _join(t, seconds=6 * WAIT):
    t.join(seconds)
    assert not t.is_alive(), f"{t.name} did not end within {seconds} s"


def _error(fn, *args):
    """What fn(*args) raised, as text, or None when it returned."""
    try:
        fn(*args)
    except Exception as e:  # noqa: BLE001 - pycvc raises RuntimeError or pycvc.dsl_error
        return str(e)
    return None


def _fib(n):
    a, b = 0, 1
    for _ in range(n):
        a, b = b, a + b
    return a


# ── ExecPool (S1-Q5) ───────────────────────────────────────────────────


def test_ar04_run_all():
    # AR-4 (docs/STATE_EXEC_THREADED.md 8.6): ExecPool(app, threads=8).run_all of 64 fib programs
    # gives the right results, in program order. With a Python native, the results are right and
    # the native never runs twice at once: it takes the GIL for each call. (The switch interval is
    # raised for that part, so the interpreter does not hand the GIL over inside a native's few
    # bytecodes.) fresh_env=True gives each program a fresh env; by default top-level definitions
    # persist. Scaling is the bench's to record, not asserted here.
    app = pycvc.make_app()
    pool = pycvc.ExecPool(app, threads=8)
    n = 16 if SANITIZER else 64
    try:
        print(f"  ExecPool.threads {pool.threads}")
        progs = [
            "(begin (defun fib (n) (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2))))) "
            f"(fib {10 + i % 8}))"
            for i in range(n)
        ]
        t0 = time.monotonic()
        out = pool.run_all(progs)
        print(f"  {n} fib programs: {time.monotonic() - t0:.3f} s")
        assert out == [str(_fib(10 + i % 8)) for i in range(n)], out

        state = {"active": 0, "peak": 0, "calls": 0}

        def pyadd(a, b):
            state["active"] += 1
            state["peak"] = max(state["peak"], state["active"])
            state["calls"] += 1
            try:
                return a + b
            finally:
                state["active"] -= 1

        pool.register_fn("pyadd", pyadd)
        old = sys.getswitchinterval()
        sys.setswitchinterval(1.0)
        try:
            out = pool.run_all(
                [f"(begin (set s 0) (for i (range 20) (set s (pyadd s i))) (+ s {i}))"
                 for i in range(n)]
            )
        finally:
            sys.setswitchinterval(old)
        assert out == [str(190 + i) for i in range(n)], out
        assert state["calls"] == 20 * n, state
        assert state["peak"] == 1, state
    finally:
        pool.close()

    kept = pycvc.ExecPool(app, size=1, prefix="ar04kept")
    fresh = pycvc.ExecPool(app, size=1, prefix="ar04fresh", fresh_env=True)
    try:
        assert kept.run_all(["(begin (set x 5) x)"]) == ["5"]
        assert kept.run_all(["x"]) == ["5"]
        assert fresh.run_all(["(begin (set x 5) x)"]) == ["5"]
        msg = _error(fresh.run_all, ["x"])
        assert msg is not None and "undefined symbol" in msg, msg
    finally:
        kept.close()
        fresh.close()
    msg = _error(kept.run_all, ["1"])
    assert msg is not None and "the pool is closed" in msg, msg


def test_is02_in_a_pooled_exec():
    # IS-2 (docs/STATE_EXEC_THREADED.md 8.5) in a pooled Exec, test_pycvc_exec.py's case on an
    # ExecPool of one: a spawned child calls the pool's registered function, the parent's
    # top-level definitions persist into the next run_all, and the child's write lands under the
    # pooled Exec's chroot ("<prefix>.0").
    app = pycvc.make_app()
    pool = pycvc.ExecPool(app, threads=2, size=1, prefix="is02pool")
    seen = []
    try:
        pool.register_fn("note", lambda x: seen.append(x) or x)
        pool.run_all(["(defun twice (x) (* 2 x))"])
        out = pool.run_all(
            ['(begin (spawn "(begin (note 21) (state-set \\"is02\\" \\"child\\"))") '
             "(sleep 0.05) (twice 21))"]
        )
        assert out == ["42"], out
        assert seen == [21], seen
        assert pool.run_all(['(state-get "is02")']) == ["child"]
    finally:
        pool.close()
    assert pycvc.Exec(app).run('(state-get "is02pool.0.is02")') == "child"


# ── Per-Exec registries (td 4.7) ───────────────────────────────────────


def test_gr05_exec_from_short_lived_threads():
    # GR-5 (docs/STATE_EXEC_THREADED.md 8.2): an Exec run from 100 short-lived Python threads in
    # turn, each program leaving a live cycle in the Exec's env (keep<i>) and making 200 garbage
    # ones. The Exec's registry holds every live one, whichever thread made it, and stays bounded
    # (collected as it goes, never the 20000 garbage cycles); the ASan leg finds no leak.
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    base = ex.tracked_objects()
    threads = 20 if SANITIZER else 100
    garbage = 200
    peak = base
    t0 = time.monotonic()
    for i in range(threads):
        prog = (
            f"(begin (set keep{i} (let ((h nil)) (set h (lambda () h)) h)) (set j 0) "
            f"(while (< j {garbage}) (begin (let ((g nil)) (set g (lambda () g))) "
            f"(set j (+ j 1)))) {i})"
        )
        t, out = _in_thread(f"gr05-{i}", ex.run, prog)
        _join(t)
        assert out.get("value") == str(i), out
        peak = max(peak, ex.tracked_objects())
    after = ex.tracked_objects()
    print(f"  {threads} threads: {time.monotonic() - t0:.2f} s; tracked {base} -> {after}, "
          f"peak {peak}")
    assert after - base >= threads, "a thread's live cycle is not in the Exec's registry"
    assert peak - base <= threads + 4 * 256 + garbage, "the Exec's registry was not collected"


# ── Futures across Execs (S1-Q2) ───────────────────────────────────────


def test_ff03_future_across_execs_raises():
    # FF-3 (S1.md section 4), pycvc's half: Exec A's threaded future, handed to Exec B through
    # Python, awaited in B: B raises "await: the future belongs to another scheduler" at once,
    # rather than waiting out its idle limit (20 s) for a completion that goes to A. A's own await
    # still gets the value.
    app = pycvc.make_app()
    a = pycvc.Exec(app)
    b = pycvc.Exec(app, idle_timeout=20.0)
    gate = threading.Event()
    stashed = threading.Event()
    box = {}

    def stash(f):
        box["f"] = f
        stashed.set()
        return True

    a.register_async_fn("gate", lambda: gate.wait(60.0) and 7)
    a.register_fn("stash", stash)
    b.register_fn("fetch", lambda: box["f"])
    t, out = _in_thread("ff03-a", a.run, "(begin (set f (gate-async)) (stash f) (await f))")
    try:
        assert stashed.wait(WAIT), "A never stashed its future"
        t0 = time.monotonic()
        msg = _error(b.run, "(begin (await (fetch)))")
        took = time.monotonic() - t0
        print(f"  B's await ended after {took:.3f} s")
        assert msg is not None and FOREIGN in msg, msg
        assert took < WAIT, took
    finally:
        gate.set()
        _join(t)
    assert out.get("value") == "7", out


# ── The pump owner (S1-Q4) ─────────────────────────────────────────────


def test_po01_raw_call_while_another_thread_pumps():
    # PO-1 (S1.md section 4): while Exec.run pumps on thread A (its program parked on msg-recv),
    # a raw ex.scheduler().kill(pid) from this thread raises RuntimeError "scheduler: another
    # thread is pumping it", and so does ex.register_fn; stop() and is_running() work throughout;
    # a monitor thread's ex.set_priority calls, made across run()'s quiesce, are answered (or told
    # "Exec.run ended"), never refused. Once run() has returned, the raw call and register_fn work.
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    sched = ex.scheduler()
    box = {}
    started = threading.Event()

    def on_start():
        box["pid"] = ex.scheduler().current_pid()  # run()'s own thread: no owner but it
        started.set()
        return True

    ex.register_fn("started", on_start)
    halt = threading.Event()
    answers = []

    def monitor():
        pid = box["pid"]
        while not halt.is_set():
            try:
                answers.append(ex.set_priority(pid, 5))
            except RuntimeError as e:
                answers.append(str(e))

    t, out = _in_thread(
        "po01-run", ex.run, '(begin (started) (msg-recv "po01.go") (for i (range 5) (sleep 0)) 1)'
    )
    mon = None
    try:
        assert started.wait(WAIT), "the program never started"
        pid = box["pid"]
        mon = threading.Thread(target=monitor, name="po01-monitor")
        mon.start()
        sched.is_running()
        sched.stop()
        msg = _error(ex.register_fn, "late", lambda: 41)
        assert msg is not None and PUMPING in msg, msg
        msg = _error(sched.kill, pid)
        assert msg is not None and PUMPING in msg, msg
        sched.is_running()
        sched.stop()
    finally:
        sched.post_message("po01.go", "go")
        _join(t)
        time.sleep(0.05)  # the monitor runs on past run()'s return
        halt.set()
        if mon is not None:
            _join(mon)
    assert out.get("value") == "1", out
    assert answers, "the monitor made no call"
    for a in answers:
        assert a in (True, False) or a == "Exec.run ended", a
    assert sched.kill(pid) is False  # run() reaped it
    ex.register_fn("late", lambda: 41)
    assert ex.run("(+ (late) 1)") == "42"

    # run() still releases the GIL: this thread runs Python while another's run() steps a loop.
    ex2 = pycvc.Exec(app)
    begun = threading.Event()
    ending = threading.Event()
    ex2.register_fn("begun", lambda: begun.set() or True)
    ex2.register_fn("ending", lambda: ending.set() or True)
    n = 30000 if SANITIZER else 300000
    t, out = _in_thread(
        "po01-gil", ex2.run,
        f"(begin (begun) (set i 0) (while (< i {n}) (set i (+ i 1))) (ending) i)"
    )
    assert begun.wait(WAIT), "the long run never began"
    spins = 0
    t0 = time.monotonic()
    while not ending.is_set() and t.is_alive():
        spins += 1
    took = time.monotonic() - t0
    _join(t)
    print(f"  this thread ran {spins} iterations in {took:.3f} s of another thread's run()")
    assert out.get("value") == str(n), out
    assert spins > 100, spins


# ── run_all's batch wait (S2-Q6) ───────────────────────────────────────


def test_bw01_a_post_is_consumed_before_a_sleeper_wakes():
    # S2a.8 (S2-Q6): between rounds run_all waits once for the whole batch, until the earliest of
    # its groups' deadlines or a post to any of them. Pooled Exec 0's program is the sleeper: a
    # timed wait (await g 20) on a Python async function's future, whose kernel finishes only once
    # the test has seen "posted". Pooled Exec 1's starts a Python async function whose kernel waits
    # for a Python thread, and awaits it. Once the batch is waiting (stats()'s batch_waits), the
    # thread lets that kernel finish: its completion, a post to group 1, ends the batch wait, and
    # program 1 resumes and notes "posted" while the sleeper still sleeps, which then wakes and
    # notes "sleeper" (an order, which no load can change). No wait timed out with the post
    # pending (batch_wait_timeouts 0): a wait that missed it would run out at its deadline with
    # the post queued, and be counted. Nothing here races the clock; 20 s only bounds a hang.
    app = pycvc.make_app()
    pool = pycvc.ExecPool(app, threads=2, size=2, prefix="bw01pool")
    gate = threading.Event()
    woken = threading.Event()
    started = threading.Event()
    seen = []

    def note(x):
        seen.append(x)
        if x == "posted":
            woken.set()  # the sleeper's kernel may finish now
        return x

    def opener():
        assert started.wait(WAIT), "program 1 never started its call"
        end = time.monotonic() + WAIT
        while pool.stats()["batch_waits"] < 1:
            assert time.monotonic() < end, "the batch never waited"
            time.sleep(0.001)
        gate.set()

    try:
        pool.register_async_fn("bw01gate", lambda: gate.wait(6 * WAIT) and 7)
        pool.register_async_fn("bw01wake", lambda: woken.wait(6 * WAIT) and 8)
        pool.register_fn("bw01started", lambda: started.set() or True)
        pool.register_fn("bw01note", note)
        t, out = _in_thread("bw01-open", opener)
        try:
            t0 = time.monotonic()
            res = pool.run_all([
                f'(begin (set g (bw01wake-async)) (set w (await g {2 * WAIT})) (bw01note "sleeper") '
                "w)",
                '(begin (set f (bw01gate-async)) (bw01started) (set v (await f)) (bw01note "posted") '
                "v)",
            ])
            took = time.monotonic() - t0
        finally:
            gate.set()
            woken.set()
            _join(t)
        assert "error" not in out, out
        stats = pool.stats()
        print(f"  run_all took {took:.4f} s; notes {seen}; {stats}")
        assert res == ["8", "7"], res
        assert seen == ["posted", "sleeper"], seen
        assert stats["batch_waits"] >= 1, stats
        assert stats["batch_wait_timeouts"] == 0, stats
    finally:
        gate.set()
        woken.set()
        pool.close()


# --- Stage 2a continuous pool (td 8.3, 8.11) ---


def _stat(stats, name):
    """A counter of ExecPool.stats(): a dict's entry, or an attribute."""
    return stats[name] if isinstance(stats, dict) else getattr(stats, name)


def test_ra01_a_post_ends_the_batch_wait():
    # RA-1 (S2.md section 4; S2-Q6): run_all with every pooled group parked on msg-recv, each
    # pooled Exec's program receiving a Python async function's future, whose kernel waits for an
    # event. Once both programs have parked and the batch has waited a while, a Python thread sets
    # the event: the kernels' completions are posts to the pooled groups, which end the batch wait
    # at once (its notifier, not a timeout). ExecPool.stats()'s batch_wait_timeouts (batch waits
    # that timed out with work posted meanwhile) stays 0, and the batch did wait (batch_waits).
    # The time from the post to run_all's return is printed.
    app = pycvc.make_app()
    pool = pycvc.ExecPool(app, threads=2, size=2, prefix="ra01pool", idle_timeout=60.0)
    gate = threading.Event()
    parked = threading.Semaphore(0)
    box = {}

    def opener():
        for _ in range(2):
            assert parked.acquire(timeout=WAIT), "a program never reached its msg-recv"
        time.sleep(0.05)  # the batch waits meanwhile
        box["t"] = time.monotonic()
        gate.set()

    try:
        pool.register_async_fn("ra01gate", lambda: gate.wait(6 * WAIT) and 7)
        pool.register_fn("ra01parked", lambda: parked.release() or True)
        t, out = _in_thread("ra01-open", opener)
        try:
            res = pool.run_all(["(begin (ra01parked) (msg-recv (ra01gate-async)))"] * 2)
            ended = time.monotonic()
        finally:
            gate.set()
            _join(t)
        assert "error" not in out, out
        print(f"  run_all returned {ended - box['t']:.4f} s after the post")
        assert res == ["7", "7"], res
        stats = pool.stats()
        print(f"  ExecPool.stats(): {stats}")
        assert _stat(stats, "batch_waits") >= 1, stats
        assert _stat(stats, "batch_wait_timeouts") == 0, stats
    finally:
        gate.set()
        pool.close()


# --- Stage 2b (S2b.7) ---

# The pool's workers for this block's cases (the first ExecPool of each case's app sets them): run
# them at 1 and 2 too, as the S2b rules ask of a concurrent case.
S2B_THREADS = int(os.environ.get("CVC_PYCVC_S2B_THREADS", "2"))


def test_ow01_pooled_execs_have_owners():
    # OW-1 (S2.md section 4; S2-Q7): a plain Exec's programs have owner "" (process_info.owner);
    # each pooled Exec's run with its tag, "pycvc:<prefix>.<i>", read from the rows its group
    # publishes (ExecPool.info). Pooled Exec 1's program notes its pid and parks on a Python async
    # function gated by an event. Pooled Exec 0's program gets that pid: (kill pid) gives #f (one
    # pooled Exec cannot kill another's process) and (inspect pid) nil; inside a with-lock its
    # (lock-query) lists its own hold with its pid. Then both programs' rows are read (program 1's
    # once its group has published it: a status awaited, not a time), and the gate opens: program
    # 1 runs on to its result. The rows need the directory and the publication (S2b.2, S2b.3).
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    ex.register_fn(
        "ow01owner", lambda: ex.scheduler().get_process_info(ex.scheduler().current_pid()).owner
    )
    assert ex.run("(ow01owner)") == ""

    pool = pycvc.ExecPool(app, threads=S2B_THREADS, size=2, prefix="ow01pool")
    gate = threading.Event()
    noted = threading.Event()
    box = {}

    def note(i, pid):
        box[i] = pid
        if i == 1:
            noted.set()
        return pid

    def check(pid, killed, inspected, held):
        try:
            box.update(killed=killed, inspected=inspected, held=held)
            end = time.monotonic() + WAIT
            while pool.info(pid) is None and time.monotonic() < end:
                time.sleep(0.001)
            box["rows"] = [pool.info(box[i]) for i in (0, 1)]
        finally:
            gate.set()
        return True

    try:
        pool.register_fn("ow01note", note)
        pool.register_fn("ow01check", check)
        pool.register_async_fn("ow01target", lambda: noted.wait(6 * WAIT) and box[1])
        pool.register_async_fn("ow01gate", lambda: gate.wait(6 * WAIT) and 7)
        res = pool.run_all([
            '(begin (ow01note 0 (self-pid)) (set p (ow01target)) '
            '(with-lock "k" (ow01check p (kill p) (inspect p) (lock-query "k"))) "done")',
            '(begin (ow01note 1 (self-pid)) (ow01gate) "alive")',
        ])
    finally:
        gate.set()
        noted.set()
        pool.close()
    print(f"  pids {box.get(0)}, {box.get(1)}; rows {box.get('rows')}")
    assert res == ["done", "alive"], res
    assert box["killed"] is False, box
    assert box["inspected"] is None, box
    held = box["held"]["held"]
    assert len(held) == 1 and held[0]["key"] == "k" and held[0]["pids"] == [box[0]], held
    for i, row in enumerate(box["rows"]):
        assert row is not None, f"program {i} (pid {box[i]}): no published row (ExecPool.info)"
        assert row["pid"] == box[i], row
        assert row["owner"] == f"pycvc:ow01pool.{i}", row


def test_s2b7_post_message_returns_bool():
    # S2b.7 (S2-Q10): async_scheduler.post_message returns whether the scheduler queued the post
    # (False at its ingress cap), and a queued post is delivered as before.
    ex = pycvc.Exec(pycvc.make_app())
    assert ex.scheduler().post_message("s2b7.x", 1) is True
    assert ex.run('(msg-recv "s2b7.x")') == "1"


def test_s2b7_a_global_key_meets_across_pooled_execs():
    # S2b.7 (exec_router.h's homes): pooled programs meet on an app-global key. "/s2b7.jobs" is
    # homed at group 0, the app's exec scheduler, which run_all drains between rounds: pooled Exec
    # 0's program receives what pooled Exec 1's sends there (msg-recv gives the envelope; its
    # "payload" is the string sent). Its reply goes to the key Exec 1's (msg-recv "reply") waits on,
    # "/s2b7pool.1.channels.reply" (a relative channel resolves under its chroot's "channels"),
    # homed at Exec 1's group. Needs the router (S2b.4); without it each key stays in its sender's
    # group and the receiver is killed at its idle limit.
    app = pycvc.make_app()
    pool = pycvc.ExecPool(app, threads=S2B_THREADS, size=2, prefix="s2b7pool",
                          idle_timeout=3 * WAIT)
    try:
        res = pool.run_all([
            '(begin (set m (get-attr (msg-recv "/s2b7.jobs") "payload")) '
            '(msg-send "/s2b7pool.1.channels.reply" (str-concat m "+1")) m)',
            '(begin (msg-send "/s2b7.jobs" "41") (get-attr (msg-recv "reply") "payload"))',
        ])
    finally:
        pool.close()
    assert res == ["41", "41+1"], res


def test_s2b7_one_prefix_per_pool():
    # R2b's S-M2: two pools of one app with one prefix would register one channel prefix, homed at
    # the first pool's groups, which only the first pool's run_all pumps, so the second pool's own
    # channels would hang. Two default pools take exec_pool and exec_pool_2 (ExecPool.prefix), and
    # the second's program messages itself on its own channel. An explicit prefix a live pool uses
    # raises ValueError; once that pool is closed, the prefix is free again.
    app = pycvc.make_app()
    first = pycvc.ExecPool(app, threads=S2B_THREADS, size=1, idle_timeout=WAIT)
    second = pycvc.ExecPool(app, threads=S2B_THREADS, size=1, idle_timeout=WAIT)
    try:
        assert (first.prefix, second.prefix) == ("exec_pool", "exec_pool_2")
        res = second.run_all(['(begin (msg-send "k" "self") (get-attr (msg-recv "k") "payload"))'])
        assert res == ["self"], res
        try:
            pycvc.ExecPool(app, size=1, prefix="exec_pool_2")
        except ValueError as e:
            assert "in use" in str(e), e
        else:
            raise AssertionError("a pool took a prefix another live pool uses")
    finally:
        second.close()
        first.close()
    again = pycvc.ExecPool(app, size=1, prefix="exec_pool_2")
    try:
        assert again.prefix == "exec_pool_2"
        res = again.run_all(['(begin (msg-send "k" "again") (get-attr (msg-recv "k") "payload"))'])
        assert res == ["again"], res
    finally:
        again.close()


# --- S3b (Y) ---
# S3b.5 (S3.md S3-Q13): ExecPool(..., spawn_groups=k) gives each pooled Exec a spawn set of k groups
# for its owner tag, in which its programs' spawn-isolated children run; ExecPool.run runs one
# program on pooled Exec 0 as run_all does. A plain Exec, and a pool with spawn_groups=0, keep the
# fallback (S3-Q4): the children run in the caller's own scheduler.


def _lit(src):
    """`src` as a DSL string literal."""
    return '"' + src.replace("\\", "\\\\").replace('"', '\\"') + '"'


def _here_has(key):
    """DSL: 1 when the caller's own scheduler holds a message on the `#` key `key`, else 0. A `#`
    key is never routed (docs/STATE_EXEC_THREADED.md 4.6): its message stays in the scheduler that
    sent it, so this tells whether the sender runs in the caller's scheduler. ((ps) can't: since
    S2c it lists the caller's owner's processes in its other groups too.)"""
    return f'(if (> (msg-pending "{key}") 0) 1 0)'


def _ps_others(pid):
    """DSL: the number of rows the caller's (ps) lists, other than the pid `pid` evaluates to."""
    return (f'(begin (set n 0) (for r (ps) (if (= (get-attr r "pid") {pid}) nil (set n (+ n 1)))) '
            "n)")


def _y_parent(key, where=None):
    """A program that spawn-isolates one child with args (list <its pid> 21) and returns
    "<same|diff>|<parent holds child's>|<child's report>|<where>|<child pid>|<parent pid>". The
    parent first sends on the `#` key "<key>#p", the child on "<key>#c" (each kept by the
    sender's scheduler: _here_has). The child reports its ready (its pid) on "<key>.ready", waits
    for "<key>.go", then sends "<pid> <it holds the parent's> go 42" on "<key>.out". `where`, a
    registered function, is called with the child's pid once it is ready."""
    child = (f'(begin (msg-send "{key}#c" "c") (msg-send "{key}.ready" (str (self-pid))) '
             f'(set go (get-attr (msg-recv "{key}.go") "payload")) '
             f'(msg-send "{key}.out" (str-concat (str (self-pid)) " " '
             f'(str {_here_has(key + "#p")}) " " go " " (str (* 2 (nth args 1))))) "child")')
    w = f"({where} c)" if where else '""'
    return (f'(begin (set me (self-pid)) (msg-send "{key}#p" "p") '
            f"(set c (spawn-isolated {_lit(child)} \"{key}c\" 0 "
            f'(list me 21))) (set ready (get-attr (msg-recv "{key}.ready") "payload")) '
            f'(set w {w}) (set mine {_here_has(key + "#c")}) (msg-send "{key}.go" "go") '
            f'(set out (get-attr (msg-recv "{key}.out") "payload")) '
            '(str-concat (if (= ready (str c)) "same" "diff") "|" (str mine) "|" out "|" w "|" '
            '(str c) "|" (str me)))')


def _y_check(res, isolated, owner=None):
    """_y_parent's result: the child's pid is the one spawn-isolated returned and it got its args
    and the go; isolated, neither scheduler holds the other's `#` message (the child ran in a spawn
    group), else both do (it ran in the caller's); `owner`: the child's published row has that
    owner and the parent as its parent."""
    ready, mine, out, w, c, me = res.split("|")
    child, child_sees_parent, go, v = out.split(" ")
    assert ready == "same" and child == c and go == "go" and v == "42", res
    seen = "0" if isolated else "1"
    assert mine == seen and child_sees_parent == seen, res
    if owner is not None:
        assert w == f"{owner} {me}", res


def _y_where(pool, pid):
    """ExecPool.info(pid)'s owner and parent_pid, once its group has published the row."""
    end = time.monotonic() + WAIT
    row = pool.info(pid)
    while row is None and time.monotonic() < end:
        time.sleep(0.001)
        row = pool.info(pid)
    return "none" if row is None else f'{row["owner"]} {row["parent_pid"]}'


def test_s3by_isolated_children_run_in_the_spawn_groups():
    # ExecPool(app, threads=t, size=1, spawn_groups=2), t 0 and 2: a program's spawn-isolated child
    # runs in one of its pooled Exec's spawn groups, not in the Exec's own group (neither's
    # scheduler holds the other's `#` message; ExecPool.info has its row, owned by the Exec's tag,
    # parented by the program), reports by message, and ExecPool.run returns the parent's result;
    # run_all too. An ExecPool of two, each pooled Exec with its own set (2 x 2 groups), runs one
    # such program on each in one run_all.
    for threads in (0, 2):
        app = pycvc.make_app()
        pool = pycvc.ExecPool(app, threads=threads, size=1, spawn_groups=2, prefix="y1pool")
        try:
            pool.register_fn("y1where", lambda pid: _y_where(pool, pid))
            _y_check(pool.run(_y_parent("y1", "y1where")), True, "pycvc:y1pool.0")
            [res] = pool.run_all([_y_parent("y1", "y1where")])
            _y_check(res, True, "pycvc:y1pool.0")
        finally:
            pool.close()
        two = pycvc.ExecPool(app, size=2, spawn_groups=2, prefix="y1two")
        try:
            two.register_fn("y1where", lambda pid: _y_where(two, pid))
            res = two.run_all([_y_parent("y1", "y1where")] * 2)
            for i, r in enumerate(res):
                _y_check(r, True, f"pycvc:y1two.{i}")
        finally:
            two.close()


def test_s3by_without_a_spawn_set_the_child_runs_here():
    # The fallback (S3-Q4): a plain Exec's spawn-isolated child, and a pooled one's with
    # spawn_groups=0 (the default), runs in the caller's own scheduler, with the same results (its
    # args, its report by message) as a set's child.
    app = pycvc.make_app()
    _y_check(pycvc.Exec(app).run(_y_parent("y2")), False)
    pool = pycvc.ExecPool(app, threads=2, size=1, prefix="y2pool")
    try:
        _y_check(pool.run(_y_parent("y2")), False)
        [res] = pool.run_all([_y_parent("y2")])
        _y_check(res, False)
    finally:
        pool.close()


def test_s3by_registered_functions_in_an_isolated_child():
    # A spawn-isolated child in a spawn group calls the pool's registered functions: a sync one
    # (pyadd, which takes the GIL on the child's thread), an async one called and awaited through
    # its future (pytwice, whose kernel posts to the child's group), and one registered after the
    # pool's first run (late). The kernel takes 50 ms, so the batch waits for it: its result, a post
    # to the child's group, ends the wait (the group carries the batch's notifier), and no batch
    # wait runs out with it posted (batch_wait_timeouts 0). A plain Exec's child (the fallback)
    # gets the same results.
    child = ('(msg-send "y3.out" (str-concat (str (pyadd 1 2)) " " (str (pytwice 21)) " " '
             '(str (await (pytwice-async 4))) " " (str (late 5))))')
    prog = f'(begin (spawn-isolated {_lit(child)}) (get-attr (msg-recv "y3.out") "payload"))'
    app = pycvc.make_app()
    pool = pycvc.ExecPool(app, threads=2, size=1, spawn_groups=2, prefix="y3pool")
    try:
        pool.register_fn("pyadd", lambda a, b: a + b)
        pool.register_async_fn("pytwice", lambda x: time.sleep(0.05) or 2 * x)
        assert pool.run("(pyadd 0 0)") == "0"
        pool.register_fn("late", lambda x: x + 1)
        assert pool.run(prog) == "3 42 8 6"
        assert pool.run_all([prog]) == ["3 42 8 6"]
        stats = pool.stats()
        print(f"  ExecPool.stats(): {stats}")
        assert stats["batch_wait_timeouts"] == 0, stats
    finally:
        pool.close()
    ex = pycvc.Exec(app)
    ex.register_fn("pyadd", lambda a, b: a + b)
    ex.register_async_fn("pytwice", lambda x: 2 * x)
    ex.register_fn("late", lambda x: x + 1)
    assert ex.run(prog) == "3 42 8 6"


def test_s3by_busy_children_keep_their_parent_alive():
    # idle_timeout 0.2: a program waits in msg-recv for two spawn-isolated children that each work
    # for 1 s (a loop on the wall clock, so they outlast its idle limit however fast the steps go).
    # Its own group has nothing pending meanwhile, but its idle rule counts its spawn set's busy
    # children: it is not killed, through run and through run_all. A child parked with nothing
    # pending does not keep it alive: waiting on a channel nobody sends to, it is killed at its
    # idle limit (and the pool goes on working).
    child = ('(begin (set t0 (now)) (set n 0) '
             "(while (< (- (now) t0) 1.0) (for i (range 200) (set n (+ n 1)))) "
             '(msg-send "y4.done" (if (> n 0) "ok" "no")))')
    prog = (f"(begin (spawn-isolated {_lit(child)}) (spawn-isolated {_lit(child)}) "
            '(str-concat (get-attr (msg-recv "y4.done") "payload") '
            '(get-attr (msg-recv "y4.done") "payload")))')
    app = pycvc.make_app()
    pool = pycvc.ExecPool(app, threads=2, size=1, spawn_groups=2, prefix="y4pool",
                          idle_timeout=0.2)
    try:
        pool.register_fn("now", time.monotonic)
        assert pool.run(prog) == "okok"
        assert pool.run_all([prog]) == ["okok"]
        idle = _lit('(msg-recv "y4.nobody")')
        stuck = f'(begin (spawn-isolated {idle}) (msg-recv "y4.never"))'
        msg = _error(pool.run, stuck)
        assert msg is not None and "parked with no pending work" in msg, msg
        assert pool.run("(+ 1 2)") == "3"
    finally:
        pool.close()


def test_s3by_close_from_an_isolated_child_raises():
    # ExecPool.close() from inside the batch, through spawn-isolated children in spawn groups,
    # raises "called from inside its run_all" each time instead of waiting for the batch that waits
    # for it: from a function four children call on the threads pumping their groups (a worker's or
    # the batch's own, after some work so the round spreads), and from an async function's kernel
    # (a pool thread's, which always waits otherwise: the child's call keeps its parent busy and
    # the batch alive). The batch ends and the pool goes on working.
    app = pycvc.make_app()
    pool = pycvc.ExecPool(app, threads=2, size=1, spawn_groups=2, prefix="y5pool")
    errors = []

    def close_me():
        errors.append(_error(pool.close))
        return "tried"

    child = _lit('(begin (set i 0) (while (< i 20000) (set i (+ i 1))) '
                 '(msg-send "y5.r" (close-me)))')
    kernel_child = _lit('(msg-send "y5.r" (close-async))')
    prog = (f"(begin (for i (range 4) (spawn-isolated {child})) (spawn-isolated {kernel_child}) "
            '(for i (range 5) (msg-recv "y5.r")) "done")')
    try:
        pool.register_fn("close-me", close_me)
        pool.register_async_fn("close-async", close_me)
        t, out = _in_thread("y5-batch", pool.run, prog)
        _join(t)
        assert out.get("value") == "done", out
        assert len(errors) == 5, errors
        for e in errors:
            assert e is not None and "from inside its run_all" in e, errors
        assert pool.run("(+ 1 1)") == "2"
    finally:
        pool.close()


def test_s3by_spawn_groups_argument():
    # spawn_groups is None or an int, 0 or more; anything else raises ValueError.
    app = pycvc.make_app()
    for bad in (-1, 1.5, True, "2"):
        try:
            pycvc.ExecPool(app, size=1, prefix="y6pool", spawn_groups=bad)
        except ValueError as e:
            assert "spawn_groups" in str(e), e
        else:
            raise AssertionError(f"spawn_groups={bad!r} was taken")
    for ok in (None, 0, 1):
        pool = pycvc.ExecPool(app, size=1, prefix="y6pool", spawn_groups=ok)
        try:
            assert pool.run("(+ 2 2)") == "4"
        finally:
            pool.close()


def test_s3by_ended_children_are_reaped():
    # A long-lived pool keeps no ended spawn-isolated child (R3a F4): ExecPool(spawn_groups=2).run of
    # a program whose 100 children each send a message and end, then a second run (whose round
    # pumps a child that had not quite ended), leaves none of them in the spawn groups: every one's
    # ExecPool.info is None (its directory entry goes with its reap), and a child placed afterwards
    # finds only itself in (ps), with its parent left out (since S2c, (ps) lists the owner's
    # processes in its other groups too: the parent, and any ended child not reaped). Kept, each
    # would hold its env (the intrinsics and the
    # pool's functions), its context, a directory entry and a published row until close().
    child = _lit('(msg-send "y7.done" (str (self-pid)))')
    prog = (f'(begin (set acc "") (for i (range 100) (set acc (str-concat acc (str (spawn-isolated '
            f'{child})) " "))) (for i (range 100) (msg-recv "y7.done")) acc)')
    reporter = _lit(f'(msg-send "y7.n" (str {_ps_others("(nth args 0)")}))')
    app = pycvc.make_app()
    pool = pycvc.ExecPool(app, threads=2, size=1, spawn_groups=2, prefix="y7pool")
    try:
        pids = [int(p) for p in pool.run(prog).split()]
        assert len(pids) == 100, pids
        assert pool.run("(+ 1 1)") == "2"
        kept = [p for p in pids if pool.info(p) is not None]
        assert not kept, f"{len(kept)} of the 100 ended children are still in the spawn groups"
        assert pool.run(f'(begin (spawn-isolated {reporter} "rep" 0 (list (self-pid))) '
                        '(get-attr (msg-recv "y7.n") "payload"))') == "1"
    finally:
        pool.close()


def test_s3by_ended_children_are_reaped_as_the_batch_ends():
    # The batch's last reap takes every ended child, whatever spawn entry is still queued beside it
    # (the R3 skeptic's Y-1). At threads 0 each group is pumped once a round, in creation order: the
    # program's first child A goes to spawn group 0 and ends there; its second, C, goes to group 1
    # and places a grandchild in group 0, which was pumped already, so that entry is still queued
    # (and counted live) there when the program, and the batch, end. A is reaped all the same: its
    # ExecPool.info is None once run returns.
    c = _lit('(spawn-isolated "(+ 2 2)")')
    prog = f'(begin (set a (spawn-isolated {_lit("(+ 1 1)")})) (spawn-isolated {c}) (str a))'
    app = pycvc.make_app()
    pool = pycvc.ExecPool(app, threads=0, size=1, spawn_groups=2, prefix="y8pool")
    try:
        a = int(pool.run(prog))
        assert pool.info(a) is None, pool.info(a)
    finally:
        pool.close()


# --- S3b: isolated spawns (S3.md 4) ---
# K's AR-6 (S3b.7), against S3b.5's spawn sets for pooled Execs: ExecPool.run is S3.md's "pooled
# Exec.run" (row 20; Y's ExecPool.run(program), pooled Exec 0 through run_all's batch).


def _ar06_call(fn, *args):
    """fn(*args) on a daemon thread, joined with a hang guard (a hang fails the case, and leaves no
    thread that keeps the interpreter from exiting): its value, or what it raised, re-raised."""
    out = {}

    def body():
        try:
            out["value"] = fn(*args)
        except BaseException as e:  # noqa: BLE001 - re-raised below
            out["error"] = e

    t = threading.Thread(target=body, name="ar06-batch", daemon=True)
    t.start()
    t.join(6 * WAIT)
    assert not t.is_alive(), f"the batch did not end within {6 * WAIT} s"
    if "error" in out:
        raise out["error"]
    return out["value"]


def test_ar06_isolated_children():
    # AR-6 (td 8.6; S3-Q13): an ExecPool of two pooled Execs with spawn_groups=4 and idle_timeout
    # 0.2. A program spawn-isolates 8 children (args: its index k), each working on the wall clock
    # for 0.05 * (k + 1) s (most outlast the idle limit), calling a registered function that notes
    # the thread it runs on at every turn of its loop, then reporting "<k>:<k*k>" by message on a
    # relative channel. The parent takes the 8 reports one msg-recv at a time, counting those that
    # found nothing pending (it parked, and a child's message from a spawn group woke it), notes
    # each report, and returns "8 <parks>". Through ExecPool.run and through run_all (one program
    # on each pooled Exec): the results are right, every report arrived, the parent parked and was
    # woken at least once, no idle-timeout kill (the idle rule counts busy children), and no batch
    # wait ran out with work posted (batch_wait_timeouts 0). At threads 2, in each batch, the
    # children ran on at least two threads: the batch's own and a worker (thread idents counted per
    # batch; the cell is skipped at threads 0, and the app's lock manager is shared, as S3.md's
    # thread-counting cells set it).
    child = ("(begin (set k (nth args 0)) (set t0 (now)) (set n 0) "
             "(while (< (- (now) t0) (* 0.05 (+ k 1))) "
             "(begin (ar06where) (for j (range 200) (set n (+ n 1))))) "
             '(msg-send "ar06.out" (str-concat (str k) ":" (str (* k k)))))')
    prog = (f"(begin (for i (range 8) (spawn-isolated {_lit(child)} "
            '(str-concat "ar06c" (str i)) 0 (list i))) (set parks 0) (for i (range 8) (begin '
            '(if (= (msg-pending "ar06.out") 0) (set parks (+ parks 1)) nil) '
            '(ar06got (get-attr (msg-recv "ar06.out") "payload")))) (str-concat "8 " (str parks)))')
    reports = sorted(f"{k}:{k * k}" for k in range(8))

    def parks_of(res):
        n, parks = res.split(" ")
        assert n == "8", res
        return int(parks)

    for threads in (0, 2):
        app = pycvc.make_app()
        if threads:
            pycvc.state_set(app, "state_exec.locks.threading", "shared")
        pool = pycvc.ExecPool(app, threads=threads, size=2, spawn_groups=4, prefix="ar06pool",
                              idle_timeout=0.2)
        idents = set()
        got = []

        def where():
            idents.add(threading.get_ident())
            return True

        try:
            pool.register_fn("now", time.monotonic)
            pool.register_fn("ar06where", where)
            pool.register_fn("ar06got", lambda m: got.append(m) or True)
            for how, call, programs in (("run", pool.run, prog), ("run_all", pool.run_all,
                                                                   [prog, prog])):
                idents.clear()  # counted per batch: each batch runs on a thread of its own
                del got[:]
                res = _ar06_call(call, programs)
                res = res if isinstance(res, list) else [res]
                print(f"  threads {threads} (pool {pool.threads}), {how}: results {res}; the "
                      f"children ran on {len(idents)} thread(s)")
                assert len(res) == (len(programs) if how == "run_all" else 1), res
                assert all(parks_of(r) >= 1 for r in res), res
                assert sorted(got) == sorted(reports * len(res)), got
                if threads:
                    assert len(idents) >= 2, f"{how}: the children ran on {len(idents)} thread(s)"
            stats = pool.stats()
            print(f"  ExecPool.stats(): {stats}")
            assert stats["batch_wait_timeouts"] == 0, stats
        finally:
            pool.close()


# --- Continuous mode (S2-Q6's follow-up) ---
# S2a's A/B (transfix/libcvc#1404) recorded continuous pumping 10.3% ahead of fork-join on uneven
# groups, over S2-Q6's 10% bar, so ExecPool takes mode="continuous": a batch attaches its pooled
# groups (and their spawn sets' groups) to the app's pool, whose workers pump each whenever it has
# work, with no rounds. run_all's thread is their attaching thread: it services their host queue
# and starts, reads, kills and reaps a program only under its group's token. run_all and run keep
# their results, errors and close() rules; fork-join stays the default.

# CVC_PYCVC_TEST_POOL_BEAT_MS at an hour (read when a pool is made): a continuous batch's backstop
# wait, and the longest gap between its looks at a program it is not woken for, are both an hour
# instead of 50 ms and 1 s, so the batch learns of a program's end or of close() only by its wake,
# and finds an idle program only by the looks its idle rule schedules (every idle_timeout / 4). A
# case that relies on a wake hangs, and its guard fails it, if that wake is lost.
HOUR_MS = 3600 * 1000


@contextlib.contextmanager
def _beat_ms(ms):
    """CVC_PYCVC_TEST_POOL_BEAT_MS set to `ms` for the pools made inside."""
    key = "CVC_PYCVC_TEST_POOL_BEAT_MS"
    old = os.environ.get(key)
    os.environ[key] = str(ms)
    try:
        yield
    finally:
        if old is None:
            del os.environ[key]
        else:
            os.environ[key] = old


def _outcome(fn, *args):
    """fn(*args)'s value, or what it raised: its type's name and its text with pids masked."""
    try:
        return fn(*args)
    except Exception as e:  # noqa: BLE001 - RuntimeError, pycvc.dsl_error or pycvc.parse_error
        return type(e).__name__, re.sub(r"pid \d+", "pid N", str(e))


def test_cm01_mode_argument():
    # mode is None (the default), "fork_join" or "continuous"; ExecPool.mode reports it. Anything
    # else raises ValueError naming mode, and the refused pool keeps no prefix. Each mode runs a
    # program and a batch.
    app = pycvc.make_app()
    for given, want in ((None, "fork_join"), ("fork_join", "fork_join"),
                        ("continuous", "continuous")):
        pool = pycvc.ExecPool(app, size=1, prefix="cm01pool", mode=given)
        try:
            assert pool.mode == want, (given, pool.mode)
            assert pool.run("(+ 2 3)") == "5"
            assert pool.run_all(["(+ 1 1)", "(+ 2 2)"]) == ["2", "4"]
        finally:
            pool.close()
    default = pycvc.ExecPool(app, size=1, prefix="cm01pool")
    try:
        assert default.mode == "fork_join", default.mode
    finally:
        default.close()
    for bad in ("", "fork-join", "Continuous", "rounds", 1, True, b"continuous"):
        try:
            pycvc.ExecPool(app, size=1, prefix="cm01pool", mode=bad)
        except ValueError as e:
            assert "mode" in str(e), e
        else:
            raise AssertionError(f"mode={bad!r} was taken")
    again = pycvc.ExecPool(app, size=1, prefix="cm01pool", mode="continuous")
    try:
        assert again.prefix == "cm01pool", again.prefix
    finally:
        again.close()


def test_cm02_results_in_program_order():
    # Continuous run_all at threads 0 and 2, size 3: 11 programs of uneven work (pooled Exec 0's
    # loops 40 times longer), program i on pooled Exec i % 3. The results come back in program
    # order, and each pooled Exec ran its programs one at a time, in order, over its own top-level
    # definitions (each program appends its index to its Exec's log), which a later run_all and run
    # (pooled Exec 0) see. With fresh_env each program gets a fresh scope.
    def prog(i):
        reps = 4000 if i % 3 == 0 else 100
        start = '(set log "")' if i < 3 else "nil"
        return (f"(begin {start} (set n 0) (while (< n {reps}) (set n (+ n 1))) "
                f'(set log (str-concat log "{i},")) log)')

    want = ["".join(f"{j}," for j in range(i % 3, i + 1, 3)) for i in range(11)]
    for threads in (0, 2):
        app = pycvc.make_app()
        pool = pycvc.ExecPool(app, threads=threads, size=3, prefix="cm02pool", mode="continuous")
        try:
            assert _ar06_call(pool.run_all, [prog(i) for i in range(11)]) == want
            assert pool.run_all(["log", "log", "log"]) == [want[9], want[10], want[8]]
            assert pool.run('(str-concat log "x")') == want[9] + "x"
        finally:
            pool.close()
        fresh = pycvc.ExecPool(app, threads=threads, size=1, prefix="cm02fresh", fresh_env=True,
                               mode="continuous")
        try:
            assert fresh.run_all(["(begin (set x 5) x)"]) == ["5"]
            msg = _error(fresh.run_all, ["x"])
            assert msg is not None and "undefined symbol" in msg, msg
        finally:
            fresh.close()


def test_cm03_errors_surface_as_in_fork_join():
    # A failing program does not stop the others, and once all have ended run_all raises the first
    # failure in program order: the same exception, with the same text (pids masked), in both modes.
    # Each failing program alone (an uncaught raise, an undefined symbol, a syntax error, a
    # self-kill) raises the same in both modes, through run_all and run; in a batch of eight on two
    # pooled Execs, every program that could note itself did, and the first failure is program 1's.
    # The pool works afterwards. At threads 0 and 2.
    failing = ['(raise (ValueError "cm03"))', "(begin cm03_undefined)", "(+ 1",
               "(begin (kill (self-pid)) 1)"]
    batch = ["(cm03note 0)", "(begin (cm03note 1) cm03_undefined)", "(cm03note 2)",
             '(begin (cm03note 3) (raise (ValueError "cm03")))', "(cm03note 4)", "(+ 1",
             "(begin (cm03note 6) (kill (self-pid)) 6)", "(cm03note 7)"]
    for threads in (0, 2):
        app = pycvc.make_app()
        fj = pycvc.ExecPool(app, threads=threads, size=2, prefix="cm03fj")
        cm = pycvc.ExecPool(app, threads=threads, size=2, prefix="cm03cm", mode="continuous")
        notes = {"fj": [], "cm": []}
        try:
            fj.register_fn("cm03note", lambda i: notes["fj"].append(i) or i)
            cm.register_fn("cm03note", lambda i: notes["cm"].append(i) or i)
            for prog in failing:
                a = _outcome(fj.run_all, [prog])
                b = _ar06_call(_outcome, cm.run_all, [prog])
                print(f"  threads {threads}: {prog}: {b}")
                assert isinstance(a, tuple) and a == b, (prog, a, b)
                assert _ar06_call(_outcome, cm.run, prog) == _outcome(fj.run, prog), prog
            a = _outcome(fj.run_all, batch)
            b = _ar06_call(_outcome, cm.run_all, batch)
            assert isinstance(a, tuple) and a == b, (a, b)
            assert "cm03_undefined" in b[1], b
            assert sorted(notes["fj"]) == sorted(notes["cm"]) == [0, 1, 2, 3, 4, 6, 7], notes
            assert cm.run("(+ 1 1)") == "2"
        finally:
            fj.close()
            cm.close()


def test_cm04_a_parked_program_is_killed_at_its_idle_limit():
    # idle_timeout 0.2 and the backstop beat an hour, at threads 0 and 2: only the batch's looks at
    # its programs (every idle_timeout / 4) can find one idle. A program parked on a channel nobody
    # sends to is killed with "parked with no pending work", through run and in a batch whose other
    # program awaits a Python async function; a program whose call takes 0.6 s (three idle limits)
    # is not, since its kernel is pending work.
    for threads in (0, 2):
        app = pycvc.make_app()
        with _beat_ms(HOUR_MS):
            pool = pycvc.ExecPool(app, threads=threads, size=2, prefix="cm04pool",
                                  idle_timeout=0.2, mode="continuous")
        try:
            pool.register_async_fn("cm04slow", lambda: time.sleep(0.6) or 6)
            msg = _ar06_call(_error, pool.run, '(begin (msg-recv "cm04.never"))')
            assert msg is not None and "parked with no pending work" in msg, msg
            assert _ar06_call(pool.run_all, ["(cm04slow)", "(cm04slow)"]) == ["6", "6"]
            msg = _ar06_call(_error, pool.run_all,
                             ["(cm04slow)", '(begin (msg-recv "cm04.never"))'])
            assert msg is not None and "parked with no pending work" in msg, msg
            assert pool.run("(+ 2 2)") == "4"
        finally:
            pool.close()


def test_cm05_every_end_wakes_the_batch():
    # The backstop beat an hour and idle_timeout an hour (looks every 15 minutes), at threads 0 and
    # 2: the batch learns of a program's end only by its wake, which every end gives (the program's
    # on_end queues a host entry for run_all's thread): a normal end, an uncaught raise, a syntax
    # error, a self-kill, an end after a sync Python function, and one after an async kernel's
    # result. One at a time through run, and three of each in one run_all on two pooled Execs. A
    # lost wake hangs the batch, which the guard fails.
    progs = ["(+ 1 1)", '(raise (ValueError "cm05"))', "(+ 1", "(begin (kill (self-pid)) 1)",
             "(cm05add 40 2)", "(await (cm05twice-async 2))"]
    for threads in (0, 2):
        app = pycvc.make_app()
        with _beat_ms(HOUR_MS):
            pool = pycvc.ExecPool(app, threads=threads, size=2, prefix="cm05pool",
                                  idle_timeout=3600.0, mode="continuous")
        try:
            pool.register_fn("cm05add", lambda a, b: a + b)
            pool.register_async_fn("cm05twice", lambda x: time.sleep(0.02) or 2 * x)
            got = [_ar06_call(_outcome, pool.run, p) for p in progs]
            print(f"  threads {threads}: {got}")
            assert got[0] == "2" and got[4] == "42" and got[5] == "4", got
            assert got[1][0] == "ValueError" and "cm05" in got[1][1], got
            assert got[2][0] == "parse_error", got
            assert isinstance(got[3], tuple), got
            assert _ar06_call(_outcome, pool.run_all, progs * 3) == got[1]
            ok = [progs[0], progs[4], progs[5]] * 3
            assert _ar06_call(pool.run_all, ok) == ["2", "42", "4"] * 3
        finally:
            pool.close()


def test_cm06_close_from_another_thread_ends_a_continuous_batch():
    # A continuous batch on another thread, idle_timeout and the backstop beat an hour, at threads
    # 0 and 2: two programs parked on channels nobody sends to, one busy in an endless loop, and
    # one queued behind them. close() from this thread reaches the batch only by its wake (a query
    # it posts to each pooled group, which queues a host entry for the batch's thread); it kills
    # what runs, waits for the batch and destroys the pooled Execs. run_all raises "the pool was
    # closed"; later calls raise "the pool is closed".
    for threads in (0, 2):
        app = pycvc.make_app()
        with _beat_ms(HOUR_MS):
            pool = pycvc.ExecPool(app, threads=threads, size=3, prefix="cm06pool",
                                  idle_timeout=3600.0, mode="continuous")
        started = threading.Semaphore(0)
        pool.register_fn("cm06started", lambda: started.release() or True)
        t, out = _in_thread("cm06-batch", pool.run_all, [
            '(begin (cm06started) (msg-recv "cm06.never"))',
            "(begin (cm06started) (set n 0) (while (>= n 0) (set n (+ n 1))))",
            '(begin (cm06started) (msg-recv "cm06.never2"))',
            "(+ 1 1)",
        ])
        try:
            for _ in range(3):
                assert started.acquire(timeout=WAIT), "a program never started"
            _ar06_call(pool.close)
        finally:
            _join(t)
        err = out.get("error")
        print(f"  threads {threads}: the batch raised {err!r}")
        assert isinstance(err, RuntimeError) and "the pool was closed" in str(err), out
        msg = _error(pool.run_all, ["1"])
        assert msg is not None and "the pool is closed" in msg, msg


def test_cm07_close_from_inside_a_continuous_batch_raises():
    # close() from inside a continuous batch raises "called from inside its run_all" instead of
    # waiting for the batch that waits for it: from a function a program calls (on the thread
    # pumping its group: a worker, or at threads 0 the batch's own) and from an async function's
    # kernel. The batch ends and the pool goes on working.
    for threads in (0, 2):
        app = pycvc.make_app()
        pool = pycvc.ExecPool(app, threads=threads, size=2, prefix="cm07pool", mode="continuous")
        errors = []

        def close_me():
            errors.append(_error(pool.close))
            return "tried"

        try:
            pool.register_fn("close-me", close_me)
            pool.register_async_fn("close-async", close_me)
            res = _ar06_call(pool.run_all, [
                "(close-me)", "(close-async)",
                "(begin (set i 0) (while (< i 20000) (set i (+ i 1))) (close-me))"])
            assert res == ["tried"] * 3, res
            assert len(errors) == 3, errors
            for e in errors:
                assert e is not None and "from inside its run_all" in e, errors
            assert pool.run("(+ 1 1)") == "2"
        finally:
            pool.close()


def test_cm08_registered_functions_and_frames():
    # In continuous mode, at threads 0 and 2, pooled programs call the pool's Python functions: a
    # sync one, which takes the GIL for each call, so two never run at once; an async one called
    # and awaited through its future; one given its call handle (call.cancelled() is false); one
    # registered after the pool's first run. A program that yields 50 frames ((await i)) runs to
    # its end: a frame waiter is due again at the pool's 1 ms beat, never stranded.
    for threads in (0, 2):
        app = pycvc.make_app()
        pool = pycvc.ExecPool(app, threads=threads, size=2, prefix="cm08pool", mode="continuous")
        state = {"active": 0, "peak": 0}

        def pyadd(a, b):
            state["active"] += 1
            state["peak"] = max(state["peak"], state["active"])
            try:
                return a + b
            finally:
                state["active"] -= 1

        try:
            pool.register_fn("pyadd", pyadd)
            pool.register_async_fn("pytwice", lambda x: time.sleep(0.01) or 2 * x)
            pool.register_async_fn("pycall", lambda call, x: "no" if call.cancelled() else x + 1,
                                   with_call=True)
            assert pool.run("(pyadd 0 0)") == "0"
            pool.register_fn("late", lambda x: x + 1)
            old = sys.getswitchinterval()
            sys.setswitchinterval(1.0)
            try:
                res = _ar06_call(pool.run_all, [
                    f"(begin (set s 0) (for i (range 20) (set s (pyadd s i))) (+ s {i}))"
                    for i in range(6)])
            finally:
                sys.setswitchinterval(old)
            assert res == [str(190 + i) for i in range(6)], res
            assert state["peak"] == 1, state
            res = _ar06_call(pool.run_all, [
                '(str-concat (str (pytwice 21)) " " (str (await (pytwice-async 4))) " " '
                '(str (pycall 6)) " " (str (late 5)))',
                "(begin (set i 0) (while (< i 50) (begin (await i) (set i (+ i 1)))) i)"])
            assert res == ["42 8 7 6", "50"], res
        finally:
            pool.close()


def test_cm09_spawn_groups_in_continuous_mode():
    # spawn_groups=2 in continuous mode, at threads 0 and 2: a program's spawn-isolated child runs
    # in its pooled Exec's spawn groups (attached for the batch beside its group), owned by the
    # Exec's tag and parented by the program, and reports by message, through run and run_all, on
    # one pooled Exec and on two. Busy children keep their parent alive past idle_timeout 0.2; a
    # child parked with nothing pending does not. Ended children are reaped: each one's
    # ExecPool.info is None after the next batch, and a child placed then finds only itself in
    # (ps), with its parent left out (since S2c, (ps) lists the owner's processes in its other
    # groups too).
    busy = ('(begin (set t0 (now)) (set n 0) '
            "(while (< (- (now) t0) 1.0) (for i (range 200) (set n (+ n 1)))) "
            '(msg-send "cm09.done" (if (> n 0) "ok" "no")))')
    keep_alive = (f"(begin (spawn-isolated {_lit(busy)}) (spawn-isolated {_lit(busy)}) "
                  '(str-concat (get-attr (msg-recv "cm09.done") "payload") '
                  '(get-attr (msg-recv "cm09.done") "payload")))')
    idle = _lit('(msg-recv "cm09.nobody")')
    stuck = f'(begin (spawn-isolated {idle}) (msg-recv "cm09.never"))'
    ender = _lit('(msg-send "cm09.e" (str (self-pid)))')
    many = (f'(begin (set acc "") (for i (range 100) (set acc (str-concat acc (str (spawn-isolated '
            f'{ender})) " "))) (for i (range 100) (msg-recv "cm09.e")) acc)')
    reporter = _lit(f'(msg-send "cm09.n" (str {_ps_others("(nth args 0)")}))')
    for threads in (0, 2):
        app = pycvc.make_app()
        pool = pycvc.ExecPool(app, threads=threads, size=1, spawn_groups=2, prefix="cm09pool",
                              idle_timeout=0.2, mode="continuous")
        try:
            pool.register_fn("cm09where", lambda pid: _y_where(pool, pid))
            pool.register_fn("now", time.monotonic)
            _y_check(_ar06_call(pool.run, _y_parent("cm09", "cm09where")), True, "pycvc:cm09pool.0")
            [res] = _ar06_call(pool.run_all, [_y_parent("cm09", "cm09where")])
            _y_check(res, True, "pycvc:cm09pool.0")
            assert _ar06_call(pool.run, keep_alive) == "okok"
            msg = _ar06_call(_error, pool.run, stuck)
            assert msg is not None and "parked with no pending work" in msg, msg
            pids = [int(p) for p in _ar06_call(pool.run, many).split()]
            assert len(pids) == 100, pids
            assert pool.run("(+ 1 1)") == "2"
            kept = [p for p in pids if pool.info(p) is not None]
            assert not kept, f"{len(kept)} of the 100 ended children are still in the spawn groups"
            assert _ar06_call(pool.run, f'(begin (spawn-isolated {reporter} "rep" 0 '
                              '(list (self-pid))) (get-attr (msg-recv "cm09.n") "payload"))') == "1"
        finally:
            pool.close()
        two = pycvc.ExecPool(app, threads=threads, size=2, spawn_groups=2, prefix="cm09two",
                             mode="continuous")
        try:
            two.register_fn("cm09where", lambda pid: _y_where(two, pid))
            res = _ar06_call(two.run_all, [_y_parent("cm09", "cm09where")] * 2)
            for i, r in enumerate(res):
                _y_check(r, True, f"pycvc:cm09two.{i}")
        finally:
            two.close()


def test_cm10_a_global_key_meets_across_pooled_execs():
    # test_s2b7_a_global_key_meets_across_pooled_execs in continuous mode: "/cm10.jobs" is homed at
    # group 0, the app's exec scheduler, which the continuous batch drains on its thread (its loop
    # does, each turn). Pooled Exec 0's program receives what pooled Exec 1's sends there, and its
    # reply reaches Exec 1's own channel, homed at Exec 1's group.
    app = pycvc.make_app()
    pool = pycvc.ExecPool(app, threads=S2B_THREADS, size=2, prefix="cm10pool",
                          idle_timeout=3 * WAIT, mode="continuous")
    try:
        res = _ar06_call(pool.run_all, [
            '(begin (set m (get-attr (msg-recv "/cm10.jobs") "payload")) '
            '(msg-send "/cm10pool.1.channels.reply" (str-concat m "+1")) m)',
            '(begin (msg-send "/cm10.jobs" "41") (get-attr (msg-recv "reply") "payload"))',
        ])
    finally:
        pool.close()
    assert res == ["41", "41+1"], res


def test_cm11_stats_count_host_waits():
    # ExecPool.stats() has "host_waits": the times a continuous batch waited for work with nothing
    # else to do (exec_pool::wait_for_work), as "batch_waits" counts a fork-join batch's waits. A
    # continuous batch whose program awaits a gated Python async function waits (the gate opens only
    # once host_waits has moved), and takes no fork-join batch wait; a fork-join pool on the same
    # app counts batch waits and no host waits.
    app = pycvc.make_app()
    cm = pycvc.ExecPool(app, threads=2, size=1, prefix="cm11cm", mode="continuous")
    fj = pycvc.ExecPool(app, size=1, prefix="cm11fj")
    gate = threading.Event()

    def opener(pool, key):
        end = time.monotonic() + WAIT
        while pool.stats()[key] < 1:
            assert time.monotonic() < end, f"the batch never waited ({key})"
            time.sleep(0.001)
        gate.set()

    try:
        assert cm.stats() == {"batch_waits": 0, "batch_wait_timeouts": 0, "host_waits": 0}
        for pool, key in ((cm, "host_waits"), (fj, "batch_waits")):
            pool.register_async_fn("cm11gate", lambda: gate.wait(6 * WAIT) and 7)
            gate.clear()
            t, out = _in_thread("cm11-open", opener, pool, key)
            try:
                assert _ar06_call(pool.run, "(cm11gate)") == "7"
            finally:
                gate.set()
                _join(t)
            assert "error" not in out, out
        print(f"  continuous {cm.stats()}; fork-join {fj.stats()}")
        assert cm.stats()["host_waits"] >= 1 and cm.stats()["batch_waits"] == 0, cm.stats()
        assert fj.stats()["batch_waits"] >= 1 and fj.stats()["host_waits"] == 0, fj.stats()
    finally:
        gate.set()
        cm.close()
        fj.close()


def test_cm12_fork_join_and_continuous_pools_share_the_app_pool():
    # A fork-join pool and a continuous pool of one app share its exec_pool: their batches run at
    # once on two Python threads (the continuous groups attached to the pool's workers while the
    # fork-join rounds share them), each first program waiting, in a Python async function, for the
    # other pool's to have started, and both return the right results.
    fib = "(defun fib (n) (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2)))))"
    app = pycvc.make_app()
    fj = pycvc.ExecPool(app, threads=2, size=2, prefix="cm12fj")
    cm = pycvc.ExecPool(app, threads=2, size=2, prefix="cm12cm", mode="continuous")
    marks = {"fj": threading.Event(), "cm": threading.Event()}
    try:
        for name, pool, other in (("fj", fj, "cm"), ("cm", cm, "fj")):
            pool.register_fn("cm12mark", lambda name=name: marks[name].set() or True)
            pool.register_async_fn("cm12wait",
                                   lambda other=other: marks[other].wait(6 * WAIT) and 1)
        progs = [f"(begin {fib} (cm12mark) (cm12wait) (fib 15))"] + \
                [f"(begin {fib} (fib {12 + i}))" for i in range(5)]
        want = [str(_fib(15))] + [str(_fib(12 + i)) for i in range(5)]
        start = threading.Barrier(2)
        a, out_a = _in_thread("cm12-fj", fj.run_all, progs, start=start)
        b, out_b = _in_thread("cm12-cm", cm.run_all, progs, start=start)
        _join(a)
        _join(b)
        assert out_a.get("value") == want, out_a
        assert out_b.get("value") == want, out_b
        assert cm.run_all(progs[1:]) == want[1:]
        assert fj.run_all(progs[1:]) == want[1:]
    finally:
        for e in marks.values():
            e.set()
        fj.close()
        cm.close()


if __name__ == "__main__":
    tests = [v for k, v in sorted(globals().items()) if k.startswith("test_") and callable(v)]
    for t in tests:
        t()
        print("  ok:", t.__name__)
    print("pycvc exec_pool tests: OK")
