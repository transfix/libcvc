"""state_exec DSL execution + Python-authored DSL functions.

pycvc.Exec(app) runs DSL programs over app's state root (singleton-free — the
Exec is a handle bound to that app). register_fn(name, callable) makes a Python
callable invokable from DSL source: args arrive converted to Python
(int/float/bool/str/None/list/dict), the return converts back, and a Python
exception is contained (surfaced as a run() error, not a crash). Because the
Exec shares the app's state tree, DSL <-> Python <-> state all interoperate.
"""

import contextlib
import io
import sys
import threading
import time

import pycvc


# ── core DSL evaluation ─────────────────────────────────────────────────


def test_arithmetic_and_forms():
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    assert ex.run("(+ 2 3)") == "5"
    assert ex.run("(* 6 7)") == "42"
    assert ex.run("(begin (set x 5) x)") == "5"
    assert ex.run('(str-concat "ab" "cd")') == "abcd"
    assert ex.run("(< 1 2)") == "#t"
    assert ex.run("(> 1 2)") == "#f"


def test_parse_error_raises():
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    try:
        ex.run("(begin (set x")  # unbalanced
    except Exception:
        pass
    else:
        raise AssertionError("a parse error must raise")


def _run_error(ex, src):
    """run(src) must raise; return the message."""
    try:
        ex.run(src)
    except Exception as e:  # noqa: BLE001 - pycvc surfaces C++ errors as RuntimeError
        return str(e)
    raise AssertionError(f"{src!r} must raise")


def test_parse_error_names_the_problem():
    # Exec uses the same state_exec defaults as the app's exec scheduler: the script
    # is read inside its process, so a syntax error comes back as the process's exit
    # error. run() raises with the parse error's own message, as it did when the
    # script was parsed at submit.
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    assert "unclosed parenthesis" in _run_error(ex, "(begin (set x")


def test_run_reads_clew_when_asked():
    # dialect="clew" reads the program as clew (docs/CLEW.md): lines and indented blocks.
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    src = "defun twice (x)\n  * 2 x\nn <- twice 20\n+ n 2\n"
    assert ex.run(src, dialect="clew") == "42"
    assert ex.run("+ 1 2", "clew") == "3"
    assert ex.run("(+ 1 2)", dialect="sexp") == "3"
    # Read as s-expressions (the default), the same text doesn't run.
    _run_error(ex, src)
    # A clew error is a parse error with where it is, read at submit or inside the process.
    try:
        ex.run("f\n  g\n h\n", dialect="clew")
    except pycvc.parse_error as e:
        assert "matches no open block" in str(e), str(e)
    else:
        raise AssertionError("a bad dedent must raise")
    # A dialect that isn't one raises ValueError, and runs nothing.
    try:
        ex.run('(state-set "ran" "yes")', dialect="lisp")
    except ValueError as e:
        assert "sexp" in str(e) and "clew" in str(e), str(e)
    else:
        raise AssertionError("an unknown dialect must raise ValueError")
    assert ex.run('(state-get "ran")') == ""


def test_parser_settings_come_from_the_app_tree():
    # Exec's scheduler watches the app's state tree, so state_exec.defaults.parser.*
    # configures it exactly as it configures the app's exec scheduler
    # (docs/STATE_EXEC_GRAMMAR.md).
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    deep = "(+ 1 (+ 2 (+ 3 (+ 4 5))))"  # four levels of nesting
    assert ex.run(deep) == "15"

    pycvc.state_set(app, "state_exec.defaults.parser.max_depth", "3")
    assert "nesting deeper than 3" in _run_error(ex, deep)
    assert ex.run("(+ 1 (+ 2 3))") == "6"  # three levels still parse

    # Parsing at submit (step_tokens 0) gives the same results and the same errors.
    pycvc.state_set(app, "state_exec.defaults.parser.step_tokens", "0")
    assert "nesting deeper than 3" in _run_error(ex, deep)
    assert "unclosed parenthesis" in _run_error(ex, "(begin (set x")
    assert ex.run("(+ 1 (+ 2 3))") == "6"

    pycvc.state_set(app, "state_exec.defaults.parser.max_depth", "256")
    assert ex.run(deep) == "15"


# ── state_exec parser settings: the C++ surface, under the C++ names ────


def test_parse_options_is_the_cpp_struct():
    o = pycvc.parse_options()
    assert (o.max_depth, o.step_tokens) == (100000, 0)  # C++ defaults
    o.max_depth = 32
    o.step_tokens = 8
    assert (o.max_depth, o.step_tokens) == (32, 8)


def test_exec_starts_from_the_host_parser_defaults():
    # The same defaults as the app's exec scheduler:
    # async_scheduler::host_parser_defaults().
    host = pycvc.async_scheduler.host_parser_defaults()
    assert (host.max_depth, host.step_tokens) == (100000, 1024)
    ex = pycvc.Exec(pycvc.make_app())
    d = ex.parser_defaults()
    assert (d.max_depth, d.step_tokens) == (host.max_depth, host.step_tokens)


def test_parse_options_from_state_resolves_like_cpp():
    # The real C++ function: it takes the tree root, a State, as in C++.
    app = pycvc.make_app()
    root = pycvc.State.instance(app)
    # Nothing set: the C++ default.
    assert pycvc.parse_options_from_state(root).step_tokens == 0
    # What Exec reads with: its own defaults under the tree.
    ex = pycvc.Exec(app)
    effective = pycvc.parse_options_from_state(root, "", ex.parser_defaults())
    assert effective.step_tokens == 1024

    root.child("state_exec.defaults.parser.max_depth").value("40")
    root.child("state_exec.schedulers.s1.parser.max_depth").value("50")
    assert pycvc.parse_options_from_state(root).max_depth == 40
    assert pycvc.parse_options_from_state(root, "s1").max_depth == 50
    root.child("state_exec.defaults.parser.max_depth").value("nope")  # bad: skipped
    assert pycvc.parse_options_from_state(root).max_depth == 100000


def test_set_parser_defaults_changes_how_exec_parses():
    ex = pycvc.Exec(pycvc.make_app())
    o = pycvc.parse_options()
    o.max_depth = 2
    ex.set_parser_defaults(o)
    assert ex.parser_defaults().max_depth == 2
    assert ex.parser_defaults().step_tokens == 0
    assert "nesting deeper than 2" in _run_error(ex, "(+ 1 (+ 2 (+ 3 4)))")
    assert ex.run("(+ 1 (+ 2 3))") == "6"


# ── state_exec deep-data settings (docs/STATE_EXEC_GRAMMAR.md, "Deep data on
# the executor"), under the C++ names ────────────────────────────────────


def test_data_options_is_the_cpp_struct():
    o = pycvc.data_options()
    assert o.step_nodes == 0  # C++ default: deep-data work runs whole
    o.step_nodes = 64
    assert o.step_nodes == 64


def test_exec_starts_from_the_host_data_defaults():
    # The same defaults as the app's exec scheduler:
    # async_scheduler::host_data_defaults().
    host = pycvc.async_scheduler.host_data_defaults()
    assert host.step_nodes == 1024
    ex = pycvc.Exec(pycvc.make_app())
    assert ex.data_defaults().step_nodes == host.step_nodes


def test_data_options_from_state_resolves_like_cpp():
    # The real C++ function: it takes the tree root, a State, as in C++.
    app = pycvc.make_app()
    root = pycvc.State.instance(app)
    assert pycvc.data_options_from_state(root).step_nodes == 0
    ex = pycvc.Exec(app)
    assert pycvc.data_options_from_state(root, "", ex.data_defaults()).step_nodes == 1024
    root.child("state_exec.defaults.data.step_nodes").value("16")
    root.child("state_exec.schedulers.s1.data.step_nodes").value("8")
    assert pycvc.data_options_from_state(root).step_nodes == 16
    assert pycvc.data_options_from_state(root, "s1").step_nodes == 8
    root.child("state_exec.defaults.data.step_nodes").value("lots")  # bad: skipped
    assert pycvc.data_options_from_state(root).step_nodes == 0
    o = pycvc.data_options()
    o.step_nodes = 0
    ex.set_data_defaults(o)
    assert ex.data_defaults().step_nodes == 0


def test_deep_data_gives_the_same_results_however_it_is_sliced():
    # Compare and print values nested 3000 deep: whole in one step, 1024 nodes a step (the host
    # default) or 4 nodes a step.
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    prog = (
        "(begin (set a 1) (set b 1) (set i 0)"
        " (while (< i 3000) (begin (set a (list a)) (set b (list b)) (set i (+ i 1))))"
        " (list (= a b) (length (str a))))"
    )
    sliced = ex.run(prog)
    pycvc.state_set(app, "state_exec.defaults.data.step_nodes", "0")
    whole = ex.run(prog)
    pycvc.state_set(app, "state_exec.defaults.data.step_nodes", "4")
    assert ex.run(prog) == whole == sliced
    assert whole.startswith("(#t ")


# ── DSL <-> state <-> Python round trips (one shared app) ───────────────


def test_dsl_reads_and_writes_shared_state():
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    # Python writes state; DSL reads it.
    pycvc.state_set(app, "shared.x", "7")
    assert ex.run('(state-get "shared.x")') == "7"
    # DSL writes state; Python reads it.
    ex.run('(state-set "dsl.out" "wrote-from-dsl")')
    assert pycvc.state_get(app, "dsl.out") == "wrote-from-dsl"


# ── Python functions callable from DSL (the headline) ───────────────────


def test_python_function_called_from_dsl():
    app = pycvc.make_app()
    ex = pycvc.Exec(app)

    ex.register_fn("py-double", lambda x: x * 2)
    ex.register_fn("py-add", lambda a, b: a + b)
    ex.register_fn("py-greet", lambda name: "hi " + name)

    assert ex.run("(py-double 21)") == "42"
    assert ex.run("(py-add 40 2)") == "42"
    assert ex.run('(py-greet "cvc")') == "hi cvc"
    # composes with builtins: (+ 1 (py-double 20)) = 41
    assert ex.run("(+ 1 (py-double 20))") == "41"


def test_python_dsl_function_touches_state():
    app = pycvc.make_app()
    ex = pycvc.Exec(app)

    # A Python DSL function that writes state on the shared app.
    def stash(key, value):
        pycvc.state_set(app, key, value)
        return "ok"

    ex.register_fn("stash", stash)
    assert ex.run('(stash "py.k" "py.v")') == "ok"
    assert pycvc.state_get(app, "py.k") == "py.v"  # visible outside the DSL

    # And one that reads state back.
    ex.register_fn("fetch", lambda k: pycvc.state_get(app, k))
    assert ex.run('(fetch "py.k")') == "py.v"


def test_python_exception_is_contained():
    app = pycvc.make_app()
    ex = pycvc.Exec(app)

    def boom(*_):
        raise ValueError("kaboom")

    ex.register_fn("boom", boom)
    try:
        ex.run("(boom)")
    except Exception as e:
        assert "boom" in str(e) or "kaboom" in str(e), str(e)
    else:
        raise AssertionError("a raising Python DSL fn must surface an error, not crash")

    # The Exec still works afterward — the interpreter did not die.
    assert ex.run("(+ 2 2)") == "4"


def test_value_marshaling_types():
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    seen = {}

    def capture(x):
        seen["type"] = type(x).__name__
        seen["val"] = x
        return x

    ex.register_fn("capture", capture)
    assert ex.run("(capture 5)") == "5"
    assert seen["type"] == "int" and seen["val"] == 5
    assert ex.run('(capture "text")') == "text"
    assert seen["type"] == "str"
    ex.run("(capture #t)")
    assert seen["type"] == "bool" and seen["val"] is True


def test_bytes_marshaling_round_trip():
    # A binary payload crosses Python -> DSL -> Python as native `bytes`, with no
    # lossy UTF-8 coercion. Exercises both directions of the value_t marshaling:
    # py_to_value (make-bytes return) and value_to_py (capture arg). The payload
    # carries a NUL and a 0xFF byte so a str() round-trip (the pre-fix behavior)
    # would corrupt it.
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    blob = b"\x00\x01\xffhello\x00"
    seen = {}

    ex.register_fn("make-bytes", lambda: blob)

    def capture(x):
        seen["type"] = type(x).__name__
        seen["val"] = x
        return x

    ex.register_fn("capture", capture)

    ex.run("(capture (make-bytes))")
    assert seen["type"] == "bytes", seen["type"]
    assert seen["val"] == blob, seen["val"]


# ── the stdlib modules (string, bytes, math, collections) ───────────────


def test_stdlib_modules_are_always_loaded():
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    assert ex.run('(string.length "café")') == "4"  # codepoints, not bytes
    assert ex.run('(string.upper "go")') == "GO"
    assert ex.run('(bytes.length (string.encode "café"))') == "5"
    assert ex.run("(math.floor 3.7)") == "3"
    assert ex.run("(collections.reduce (list 1 2 3) + 0)") == "6"
    # A program's own binding shadows a stdlib name without touching other programs.
    assert ex.run("(begin (set string.length 7) string.length)") == "7"
    assert pycvc.Exec(app).run('(string.length "ab")') == "2"


def test_stdlib_allocation_limit_comes_from_the_app_tree():
    app = pycvc.make_app()
    ex = pycvc.Exec(app)

    def run_error(src):
        try:
            ex.run(src)
        except Exception as e:  # noqa: BLE001 - any surfaced DSL error
            return str(e)
        return ""

    # The 16 MiB default stops a huge one-call allocation.
    assert "allocation limit" in run_error("(collections.range 1000000000)")
    # limits.max_alloc_bytes on the app tree is read on every run.
    pycvc.state_set(app, "state_exec.defaults.limits.max_alloc_bytes", "1024")
    assert "collections.range" in run_error("(collections.range 1000)")
    pycvc.state_set(app, "state_exec.defaults.limits.max_alloc_bytes", "1048576")
    assert ex.run("(length (collections.range 1000))") == "1000"


def test_stdlib_collections_take_dsl_and_python_functions():
    # map/filter/reduce call a lambda as the program's own steps, and a registered Python
    # function like any native one. The list comes first, then the function.
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    assert ex.run("(collections.map (list 1 2 3) (lambda (x) (* x x)))") == "(1 4 9)"
    assert ex.run("(collections.filter (collections.range 10) (lambda (x) (= (% x 3) 0)))") == (
        "(0 3 6 9)"
    )
    assert ex.run("(collections.reduce (list 1 2 3 4) (lambda (acc x) (+ acc (* x x))) 0)") == "30"
    ex.register_fn("twice", lambda x: x * 2)
    assert ex.run("(collections.map (list 1 2) twice)") == "(2 4)"
    # The builtins that call a function, apply and send, take a DSL function too.
    assert ex.run("(apply (lambda (a b) (* a b)) (list 6 7))") == "42"
    assert ex.run("(apply twice (list 21))") == "42"
    assert (
        ex.run(
            '(begin (set o (dict "__class__" (dict "inc" (lambda (self x) (+ x 1)))))'
            ' (send o "inc" 41))'
        )
        == "42"
    )


def test_stdlib_materializers_run_as_data_steps():
    # Exec slices deep-data work 1024 nodes a step (the host default): a big join and split
    # spread over data steps, and the answer is the same however the work is sliced.
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    prog = (
        '(begin (set parts (string.split (string.join (collections.map (collections.range 20000)'
        ' str) ",") ","))'
        " (list (length parts) (nth parts 12345) (get-attr (budget-usage) \"data_steps\")))"
    )

    def data_steps(step_nodes=None):
        if step_nodes is not None:
            pycvc.state_set(app, "state_exec.defaults.data.step_nodes", str(step_nodes))
        out = ex.run(prog)
        assert out.startswith('(20000 "12345" '), out
        return int(out.rsplit(" ", 1)[1].rstrip(")"))

    host = data_steps()
    assert host > 100  # map, join and split, a slice a step
    assert data_steps(16) > host
    assert data_steps(0) < 10  # whole, in the steps that need it


# ── reference cycles ────────────────────────────────────────────────────


def test_exec_functions_survive_cycle_collection():
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    ex.run("(defun twice (x) (* 2 x))")
    # Each iteration leaks a let scope (a closure bound in the scope it captured). That many make
    # the scheduler collect cycles between steps, and Exec's own environment, held by Exec, must
    # come through intact.
    ex.run(
        "(begin (set i 0) (while (< i 1000) (begin (let ((h nil)) (set h (lambda () h))) "
        "(set i (+ i 1)))) i)"
    )
    assert ex.run("(twice 21)") == "42"


def test_exec_collect_cycles_collects_its_registry():
    # An Exec's programs track into its own registry (td 4.7), whichever thread runs them:
    # another registry's collection (a bare evaluator's) frees none of their garbage, and
    # Exec.collect_cycles() frees it (R1-mid S-m9). The first collection makes the run's own idle
    # collection wait out the due rule's 1 s throttle, so the garbage is still there after it.
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    ex.collect_cycles()
    ex.run(
        "(begin (set j 0) (while (< j 50) (begin (let ((g nil)) (set g (lambda () g))) "
        "(set j (+ j 1)))) j)"
    )
    before = ex.tracked_objects()
    pycvc.stackless_evaluator(pycvc.builtins.make_default_environment()).collect_cycles()
    assert ex.tracked_objects() == before, "another registry's collection reached the Exec's"
    stats = ex.collect_cycles()
    after = ex.tracked_objects()
    print(f"  tracked {before} -> {after}; freed {stats.freed} of {stats.candidates}")
    assert stats.freed >= 50 and before - after >= 50, (before, after, stats.freed)


def test_is02_spawned_child_calls_registered_function():
    # IS-2 (docs/STATE_EXEC_THREADED.md 8.5): a spawned child sees the Exec's registered functions
    # (and its intrinsics); the parent's top-level definitions persist into the next run().
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    seen = []
    ex.register_fn("note", lambda x: seen.append(x) or x)
    ex.run("(defun twice (x) (* 2 x))")
    out = ex.run('(begin (spawn "(begin (note 21) (state-set \\"is02\\" \\"child\\"))") '
                 "(sleep 0.05) (twice 21))")
    assert out == "42", out
    assert seen == [21], seen
    assert ex.run('(state-get "is02")') == "child"


# ── ExecPool (S1-Q5): what test_pycvc_exec_pool.py's AR-4 and IS-2 leave out ──


def _pool_error(fn, *args):
    try:
        fn(*args)
    except Exception as e:  # noqa: BLE001 - RuntimeError, pycvc.dsl_error or parse_error
        return str(e)
    return None


def test_exec_pool_order_async_and_first_failure():
    # At threads 0 every group is pumped on the caller. Program i runs on pooled Exec i % size,
    # chrooted at "<prefix>.<i>"; an async function registered on the pool parks and resumes its
    # program; a batch with failures runs every program and raises the first failure in program
    # order; the pool goes on working.
    app = pycvc.make_app()
    pool = pycvc.ExecPool(app, threads=0, size=3, prefix="poolord")
    try:
        # An explicit threads=0 is applied: CVC_EXEC_THREADS overrides only the tree's setting.
        assert pool.threads == 0, pool.threads
        assert pool.run_all(['(state-incr "n")'] * 6) == ["1", "1", "1", "2", "2", "2"]
        assert pycvc.Exec(app).run('(state-get "poolord.2.n")') == "2"
        pool.register_async_fn("twice", lambda x: 2 * x)
        assert pool.run_all([f"(+ (twice {i}) 1)" for i in range(5)]) == ["1", "3", "5", "7", "9"]
        seen = []
        pool.register_fn("note", lambda x: seen.append(x) or x)
        msg = _pool_error(pool.run_all,
                          ["(note 1)", '(error "first")', "(note 3)", "(car 1)", "(note 5)"])
        assert msg is not None and "first" in msg, msg
        assert sorted(seen) == [1, 3, 5], seen
        assert pool.run_all(["(+ 2 2)"]) == ["4"]
        assert _pool_error(pool.run_all, ["(+ 1"]) is not None  # a syntax error raises too
    finally:
        pool.close()


def test_exec_pool_frame_yields_keep_a_program_alive():
    # A program yielding a frame at a time ((await v)) for longer than idle_timeout makes progress
    # every round: Exec.run completes it, and so does run_all, at threads 0 and 2 (R1-mid S-M2).
    # It loops on the wall clock, so it outlasts idle_timeout however fast the rounds go.
    prog = '(begin (set t0 (now)) (while (< (- (now) t0) 0.3) (await 0)) "done")'
    ex = pycvc.Exec(pycvc.make_app(), idle_timeout=0.1)
    ex.register_fn("now", time.monotonic)
    assert ex.run(prog) == "done"
    for threads in (0, 2):
        pool = pycvc.ExecPool(pycvc.make_app(), threads=threads, size=1, idle_timeout=0.1)
        try:
            pool.register_fn("now", time.monotonic)
            assert pool.run_all([prog]) == ["done"], threads
        finally:
            pool.close()


def test_exec_pool_frame_waiters_wait_for_the_frame():
    # A program yielding a frame at a time waits for each next frame, at most about 1 ms, as
    # Exec.run makes it, instead of being pumped again at once (the R1 skeptic's N2): over a fixed
    # wall time its frame count stays far below a busy loop's (about 200000 a second here), at
    # threads 0 and 2. The ceiling allows one frame each 0.2 ms; the beat gives about 300.
    prog = ('(begin (set n 0) (set t0 (now)) (while (< (- (now) t0) 0.3) (begin (await 0) '
            "(set n (+ n 1)))) n)")
    ex = pycvc.Exec(pycvc.make_app())
    ex.register_fn("now", time.monotonic)
    print(f"  Exec.run: {ex.run(prog)} frames in 0.3 s")
    for threads in (0, 2):
        pool = pycvc.ExecPool(pycvc.make_app(), threads=threads, size=1)
        try:
            pool.register_fn("now", time.monotonic)
            frames = int(pool.run_all([prog])[0])
            print(f"  ExecPool(threads={threads}): {frames} frames in 0.3 s")
            assert 0 < frames <= 1500, (threads, frames)
        finally:
            pool.close()


def test_exec_pool_size_follows_the_pools_threads():
    # size defaults to the app pool's real thread count, at least 1, not to a request the pool
    # did not apply (R1-mid S-m11): here the pool was built at 0, so a later threads=4 gets one
    # pooled Exec, which runs both programs.
    app = pycvc.make_app()
    first = pycvc.ExecPool(app, threads=0, size=1, prefix="sizefirst")
    later = pycvc.ExecPool(app, threads=4, prefix="sizelater")
    try:
        assert later.threads == 0, later.threads
        assert later.run_all(['(state-incr "n")'] * 2) == ["1", "2"]
    finally:
        later.close()
        first.close()


def test_exec_pool_idle_limit():
    # A pooled program parked with nothing pending is killed at the pool's idle_timeout, as in
    # Exec.run; the pooled Exec goes on working.
    app = pycvc.make_app()
    pool = pycvc.ExecPool(app, threads=2, size=2, idle_timeout=0.2)
    try:
        t0 = time.monotonic()
        msg = _pool_error(pool.run_all, ['(begin (msg-recv "nobody"))', "(+ 1 1)"])
        took = time.monotonic() - t0
        print(f"  killed after {took:.3f} s")
        assert msg is not None and "parked with no pending work" in msg, msg
        assert took < 10.0, took
        assert pool.run_all(["(+ 1 2)", "(+ 2 2)"]) == ["3", "4"]
    finally:
        pool.close()


def test_exec_pool_close_and_calls_during_a_batch():
    # While a batch runs on another thread, run_all and register_fn raise; close() kills what the
    # batch runs, waits for it, and the batch raises; afterwards the calls raise "closed". From a
    # function the batch calls, close() and run_all raise instead of waiting for themselves.
    app = pycvc.make_app()
    pool = pycvc.ExecPool(app, threads=2, size=2)
    started = threading.Event()
    pool.register_fn("started", lambda: started.set() or True)
    box = {}

    def batch():
        box["error"] = _pool_error(pool.run_all, ['(begin (started) (msg-recv "never"))', "1"])

    t = threading.Thread(target=batch, name="pool-batch")
    t.start()
    try:
        assert started.wait(10.0), "the batch never started"
        busy = "in progress"
        assert busy in (_pool_error(pool.run_all, ["1"]) or ""), "a second run_all ran"
        assert busy in (_pool_error(pool.register_fn, "x", lambda: 1) or ""), "registered"
    finally:
        pool.close()
        t.join(10.0)
    assert not t.is_alive(), "close() did not end the batch"
    assert "the pool was closed" in (box.get("error") or ""), box
    assert "the pool is closed" in (_pool_error(pool.run_all, ["1"]) or "")
    pool.close()  # idempotent

    inner = pycvc.ExecPool(app, size=1, prefix="poolinner")
    try:
        inner.register_fn("close-me", lambda: inner.close() or True)
        inner.register_fn("again", lambda: inner.run_all(["1"]) or True)
        msg = _pool_error(inner.run_all, ["(close-me)"])
        assert msg is not None and "from inside its run_all" in msg, msg
        msg = _pool_error(inner.run_all, ["(again)"])
        assert msg is not None and "in progress" in msg, msg
        assert inner.run_all(["(+ 1 1)"]) == ["2"]
    finally:
        inner.close()


# ── stdin, stdout and stderr (IO-2c, docs/roadmap/ARIADNE_STDIO.md 5.2) ──


def test_print_goes_to_sys_stdout():
    ex = pycvc.Exec(pycvc.make_app())
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        assert ex.run('(begin (print "hello") (print 42) 1)') == "1"
    assert buf.getvalue() == '"hello"\n42\n'  # print shows a string quoted, as it always has


def test_print_to_a_callback():
    ex = pycvc.Exec(pycvc.make_app())
    got = []
    assert ex.run('(begin (print "a") (msg-send "stdout" "raw") 2)', stdout=got.append) == "2"
    assert got == ['"a"\n', "raw"]


def test_eprint_to_sys_stderr():
    ex = pycvc.Exec(pycvc.make_app())
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        ex.run('(begin (print "to out") (eprint "to err") 0)')
    assert out.getvalue() == '"to out"\n'
    assert err.getvalue() == '"to err"\n'


def test_bytes_go_to_a_streams_buffer():
    ex = pycvc.Exec(pycvc.make_app())
    ex.register_fn("raw", lambda: b"\x00\xff\n")
    raw = io.BytesIO()
    text = io.TextIOWrapper(raw, encoding="utf-8", newline="")
    ex.run('(begin (print "text") (msg-send "stdout" (raw)) 0)', stdout=text)
    text.flush()
    assert raw.getvalue() == b'"text"\n\x00\xff\n'
    # A stream with no .buffer gets the bytes as text, each byte UTF-8 can't take escaped.
    plain = io.StringIO()
    ex.run('(msg-send "stdout" (raw))', stdout=plain)
    assert plain.getvalue().encode("utf-8", "surrogateescape") == b"\x00\xff\n"


def test_stdin_iterable_feeds_read_line_then_nil():
    ex = pycvc.Exec(pycvc.make_app())
    got = ex.run("(json-encode (list (read-line) (read-line) (read-line)))", stdin=["one\n", "two\n"])
    assert got == '["one\\n","two\\n",null]', got


def test_stdin_str_is_read_as_lines():
    ex = pycvc.Exec(pycvc.make_app())
    got = ex.run("(json-encode (list (read-line) (read-line) (read-line)))", stdin="a\nb")
    assert got == '["a\\n","b",null]', got


def test_no_stdin_is_at_its_end():
    ex = pycvc.Exec(pycvc.make_app())
    assert ex.run("(json-encode (list (read-line)))") == "[null]"


def test_stdin_is_asked_only_as_the_program_reads():
    ex = pycvc.Exec(pycvc.make_app())
    asked = []

    def lines():
        for i in range(1000):
            asked.append(i)
            yield "line %d\n" % i

    assert ex.run("(begin (read-line) (read-line))", stdin=lines()) == "line 1\n"
    assert asked == [0, 1], asked  # what it read: none ahead, none after its last read


def test_stdin_is_not_asked_once_the_program_has_ended():
    # An item asked after the program's last read would block (a terminal, input(), a queue)
    # with the program's last prints still unwritten, and the item would be lost.
    ex = pycvc.Exec(pycvc.make_app())
    got = []

    def lines():
        yield "bob\n"
        raise AssertionError("asked after the program's last read-line")

    assert ex.run('(begin (print (read-line)) "done")', stdin=lines(), stdout=got.append) == "done"
    assert got == ['"bob\n"\n'], got


def test_a_prompt_is_written_before_stdin_is_asked():
    # An expect-style driver: its stdin waits for the prompt before it answers.
    ex = pycvc.Exec(pycvc.make_app())
    got = []

    def answers():
        assert got == ['"name?"\n'], got  # the prompt came first
        yield "bob\n"
        assert got == ['"name?"\n'], got

    out = ex.run('(begin (print "name?") (read-line))', stdin=answers(), stdout=got.append)
    assert out == "bob\n", out


def test_a_binary_stream_gets_bytes():
    # io.BytesIO, sys.stdout.buffer, a file opened 'wb': each message as its bytes.
    ex = pycvc.Exec(pycvc.make_app())
    ex.register_fn("raw", lambda: b"\x00\xff\n")
    b = io.BytesIO()
    ex.run('(begin (print "text") (msg-send "stdout" (raw)) 0)', stdout=b)
    assert b.getvalue() == b'"text"\n\x00\xff\n', b.getvalue()


class _Trickle(io.RawIOBase):
    """A raw stream that takes at most `most` bytes a call, as a Windows console's raw stream
    (python -u) or a pipe's FileIO may: its write returns how many it took, or None (it would
    block) when `most` is None."""

    def __init__(self, most):
        super().__init__()
        self.most = most
        self.data = bytearray()
        self.calls = 0

    def writable(self):
        return True

    def write(self, b):
        self.calls += 1
        if self.most is None:
            return None
        n = min(len(b), self.most)
        self.data += bytes(b[:n])
        return n


def test_a_raw_stream_that_takes_part_of_a_write_gets_the_rest():
    ex = pycvc.Exec(pycvc.make_app())
    ex.register_fn("raw", lambda: b"\x00\xff" * 20 + b"\n")
    line = "x" * 100
    raw = _Trickle(7)
    assert ex.run('(begin (print "%s") (msg-send "stdout" (raw)) 0)' % line, stdout=raw) == "0"
    assert bytes(raw.data) == b'"' + line.encode() + b'"\n' + b"\x00\xff" * 20 + b"\n", bytes(raw.data)
    assert raw.calls > 2, raw.calls

    # A text stream whose .buffer is raw (sys.stdout under python -u): its bytes messages too.
    class Text:
        def __init__(self):
            self.buffer = _Trickle(7)
            self.text = []

        def write(self, s):
            self.text.append(s)
            return len(s)

        def flush(self):
            pass

    text = Text()
    assert ex.run('(begin (print "a") (msg-send "stdout" (raw)) 0)', stdout=text) == "0"
    assert "".join(text.text) == '"a"\n', text.text
    assert bytes(text.buffer.data) == b"\x00\xff" * 20 + b"\n", bytes(text.buffer.data)


def test_a_raw_stream_that_would_block_fails_run():
    # None from a raw write means it took nothing and would block: run() raises rather than
    # losing the message, as a BufferedWriter over the same stream would.
    ex = pycvc.Exec(pycvc.make_app())
    try:
        ex.run('(begin (print "x") 1)', stdout=_Trickle(None))
    except BlockingIOError:
        pass
    else:
        raise AssertionError("a raw stream that would block must end run() with BlockingIOError")
    assert ex.run("(+ 1 1)") == "2"


def test_a_long_str_line_is_cut_between_characters():
    # 30000 euro signs are 90000 bytes, and 65536 is not a multiple of 3: a cut at 64 KiB would
    # split a character, and its pieces would be lone surrogates a strict encode refuses.
    ex = pycvc.Exec(pycvc.make_app())
    line = "\u20ac" * 30000 + "\n"
    got = []

    def strict(s):
        s.encode("utf-8")  # raises on a lone surrogate
        got.append(s)

    src = '(begin (msg-send "stdout" (read-line)) (msg-send "stdout" (read-line)) 0)'
    assert ex.run(src, stdin=line, stdout=strict) == "0"
    assert len(got) == 2 and "".join(got) == line, [len(g) for g in got]


def test_a_write_that_rebinds_sys_stdout_keeps_its_stream():
    # The stream is held for the batch: a write() that drops sys.stdout's reference to it (its
    # only one) doesn't free it under the next write.
    ex = pycvc.Exec(pycvc.make_app())
    lines = []
    saved = sys.stdout

    class Rebinds:
        def write(self, s):
            lines.append(s)
            sys.stdout = io.StringIO()

        def flush(self):
            pass

    sys.stdout = Rebinds()
    try:
        ex.run("(begin (print 1) (print 2) (print 3) 0)")
    finally:
        sys.stdout = saved
    assert lines == ["1\n", "2\n", "3\n"], lines


def test_more_than_64KiB_of_prints_parks_and_drains():
    ex = pycvc.Exec(pycvc.make_app())
    got = []
    src = """(begin
      (set line "") (set i 0)
      (while (< i 10) (begin (set line (str-concat line "0123456789")) (set i (+ i 1))))
      (set i 0)
      (while (< i 3000) (begin (print (str-concat i " " line)) (set i (+ i 1))))
      "done")"""
    assert ex.run(src, stdout=got.append) == "done"
    assert len(got) == 3000
    assert got[0].startswith('"0 ') and got[-1].startswith('"2999 ')
    assert sum(len(g) for g in got) > 3 * 65536


def test_a_raising_callback_fails_run():
    ex = pycvc.Exec(pycvc.make_app())

    def sink(text):
        raise ValueError("the sink is full")

    try:
        ex.run('(begin (print "x") (print "y") 1)', stdout=sink)
    except ValueError as e:
        assert "the sink is full" in str(e)
    else:
        raise AssertionError("a stream that raises must end run() with its exception")
    assert ex.run("(+ 1 1)") == "2"  # the Exec still works


def test_two_runs_do_not_share_a_closed_stdin():
    ex = pycvc.Exec(pycvc.make_app())
    assert ex.run('(begin (msg-close "stdin") (json-encode (list (read-line))))', stdin=["x\n"]) == "[null]"
    assert ex.run("(read-line)", stdin=["y\n"]) == "y\n"


def test_dsl_print_and_python_print_keep_their_order():
    ex = pycvc.Exec(pycvc.make_app())
    ex.register_fn("py-say", lambda s: print(s) or True)
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        ex.run('(begin (print "a") (py-say "b") (print "c") 0)')
    assert buf.getvalue() == '"a"\nb\n"c"\n', buf.getvalue()


def test_a_run_nested_in_another_execs_function_keeps_both_orders():
    # Each Exec's functions write out its own run's prints first: the outer run's "a1" before its
    # function runs the inner Exec, whose prints and function keep their order, then "a2".
    inner = pycvc.Exec(pycvc.make_app())
    inner.register_fn("py-say", lambda s: print(s) or True)
    outer = pycvc.Exec(pycvc.make_app())
    outer.register_fn("py-inner", lambda: inner.run('(begin (print "b1") (py-say "b2") (print "b3") 0)'))
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf):
        outer.run('(begin (print "a1") (py-inner) (print "a2") 0)')
    assert buf.getvalue() == '"a1"\n"b1"\nb2\n"b3"\n"a2"\n', buf.getvalue()


def test_runs_on_two_threads_each_write_their_own_output_first():
    # Two Execs run at once on two threads, each printing to a stream of its own that its
    # function writes to as well: each stream gets its own run's lines, in order, and no other's.
    n = 20
    results = {}

    def run(tag, gate):
        ex = pycvc.Exec(pycvc.make_app())
        out = io.StringIO()
        ex.register_fn("py-mark", lambda i: out.write("%s.m%d\n" % (tag, i)) and True)
        gate.wait()
        for i in range(n):
            ex.run('(begin (print "%s.p%d") (py-mark %d) (print "%s.q%d") 0)' % (tag, i, i, tag, i), stdout=out)
        results[tag] = out.getvalue()

    gate = threading.Barrier(2)
    threads = [threading.Thread(target=run, args=(t, gate)) for t in ("x", "y")]
    for t in threads:
        t.start()
    for t in threads:
        t.join()
    for tag in ("x", "y"):
        want = "".join('"%s.p%d"\n%s.m%d\n"%s.q%d"\n' % (tag, i, tag, i, tag, i) for i in range(n))
        assert results[tag] == want, (tag, results[tag][:200])


def test_stdio_values_it_cant_use_raise_type_error():
    ex = pycvc.Exec(pycvc.make_app())
    for kw in ({"stdout": 42}, {"stderr": object()}, {"stdin": 42}):
        try:
            ex.run("1", **kw)
        except TypeError:
            pass
        else:
            raise AssertionError("%r must raise TypeError" % (kw,))


if __name__ == "__main__":
    tests = [v for k, v in sorted(globals().items()) if k.startswith("test_") and callable(v)]
    for t in tests:
        t()
        print("  ok:", t.__name__)
    print("pycvc exec + python-DSL-fn tests: OK")
