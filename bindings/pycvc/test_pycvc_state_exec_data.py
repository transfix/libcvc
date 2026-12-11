"""state_exec parity, part 4: deep-data jobs, the heap, and the stdlib registry.

The deep-data jobs (data_job.h, #658/#665), the heap share and reference-cycle collector
(heap.h, #667) and stdlib_registry, under the C++ names. The value conversion itself has no
depth limit and keeps sharing (test_pycvc_state_exec.py). docs/PYCVC_STATE_EXEC_PARITY.md has
the inventory.
"""

import pycvc
from pycvc import symbol


def _raises(exc, fn, *args):
    try:
        fn(*args)
    except exc as e:
        return e
    raise AssertionError(f"{fn.__name__}{args!r} did not raise {exc.__name__}")


def _builtins():
    return pycvc.builtins.make_default_environment()


# ── deep-data jobs ──────────────────────────────────────────────────────


def test_a_job_runs_a_slice_at_a_time():
    job = pycvc.make_copy_job([1, [2, [3, [4]]]])
    assert isinstance(job, pycvc.data_job)
    slices = 1
    while not job.step(1):
        slices += 1
    assert slices > 1 and job.nodes() > 0
    assert job.result() == [1, [2, [3, [4]]]]


def test_the_job_factories():
    run = pycvc.run_to_completion
    assert run(pycvc.make_equal_job([1, [2]], [1, [2]])) is True
    assert run(pycvc.make_equal_job([1], [2])) is False
    assert run(pycvc.make_print_job([symbol("a"), 1])) == pycvc.to_string([symbol("a"), 1])
    assert run(pycvc.make_concat_job(["a", 1, "b"], "-", "py-join")) == "a-1-b"
    tmpl = [symbol("+"), symbol("x"), [symbol("x")]]
    assert run(pycvc.make_substitute_job(tmpl, {"x": 41})) == [symbol("+"), 41, [41]]
    assert pycvc.is_compound([1]) and not pycvc.is_compound([]) and not pycvc.is_compound(5)
    assert pycvc.kDataNodeBytes == 256
    pycvc.count_data_nodes(3)  # no call's context: nothing to count against


def test_the_json_jobs():
    run = pycvc.run_to_completion
    v = run(pycvc.make_json_parse_job('{"a": [1, 2.5, "\\u00e9", null, true], "b": {}}'))
    assert v == {"a": [1, 2.5, "é", None, True], "b": {}}
    assert run(pycvc.make_json_encode_job(v)) == '{"a":[1,2.5,"é",null,true],"b":{}}'
    assert run(pycvc.make_json_encode_job([1.0, {}], 2)) == "[\n  1.0,\n  {}\n]"
    assert pycvc.kJsonMaxDepth == 512 and pycvc.kJsonMaxIndent == 10
    job = pycvc.make_json_parse_job("[" * 3 + "]" * 3)
    slices = 1
    while not job.step(1):
        slices += 1
    assert slices >= 3 and job.result() == [[[]]]
    e = _raises(pycvc.dsl_class("ValueError"), run, pycvc.make_json_parse_job("[1,"))
    assert "json-parse: line 1, column 4: expected a value" in str(e)
    e = _raises(pycvc.dsl_class("TypeError"), run, pycvc.make_json_encode_job(symbol("x")))
    assert "has no JSON form" in str(e)


def test_json_in_a_program():
    ev = pycvc.stackless_evaluator(_builtins())
    script = '(json-encode (get-attr (json-parse "{\\"k\\": [1, {\\"x\\": null}]}") "k"))'
    assert ev.evaluate_script(script) == '[1,{"x":null}]'
    caught = '(try (json-parse "{") (catch (ValueError e) (get-attr e "line")))'
    assert ev.evaluate_script(caught) == 1


def test_run_data_job_outside_an_evaluator_runs_it_whole():
    assert pycvc.run_data_job(pycvc.make_copy_job([1, 2])) == [1, 2]
    assert pycvc.run_data_job(pycvc.make_copy_job([1, 2]), len) == 2  # `then` maps the result
    job = pycvc.make_copy_job([1])
    pycvc.run_data_job(job)  # the job is given up to C++
    assert not job.thisown


def test_a_python_function_calls_dsl_functions():
    # call_function from a Python function a program calls, in the call's context: a native
    # function is called there; a lambda runs as the process's own frames, and the call returns
    # its result.
    held = []

    def apply_one(ctx, fn, arg):
        assert ctx.active()
        held.append(ctx)
        return pycvc.call_function(fn, [arg], "py-apply", None, ctx)

    env = _builtins()
    pycvc.builtins.register_fn(env, "apply-one", apply_one, True)
    for sched in (pycvc.scheduler(), pycvc.async_scheduler()):
        run = sched.run if isinstance(sched, pycvc.scheduler) else sched.sync_run
        o = pycvc.execute_options()
        o.env = env
        native = sched.execute("(apply-one string.length \"four\")", o)
        closure = sched.execute("(apply-one (lambda (x) (* x 2)) 21)", o)
        results = run()
        assert results[native] == 4 and results[closure] == 42
    # Outside a running program a lambda can't be called: with no context, or one whose call is
    # over.
    lam = pycvc.stackless_evaluator(_builtins()).evaluate_script("(lambda (x) x)")
    e = _raises(RuntimeError, pycvc.call_function, lam, [1], "py-outside")
    assert "py-outside" in str(e)
    assert held and not held[0].active()
    e = _raises(RuntimeError, pycvc.call_function, lam, [1], "py-stale", None, held[0])
    assert "py-stale" in str(e)


def test_call_function_with_a_continuation():
    # The #683 overload: `then` gets the call's value once the function has run, however the
    # evaluator ran it (a lambda runs as frames, so `then` comes after them).
    def apply_then(ctx, fn, arg):
        return pycvc.call_function(fn, [arg], "py-then", lambda v: v + 1, ctx)

    env = _builtins()
    pycvc.builtins.register_fn(env, "apply-then", apply_then, True)
    s = pycvc.scheduler()
    o = pycvc.execute_options()
    o.env = env
    pid = s.execute("(apply-then (lambda (x) (* x 2)) 20)", o)
    assert s.run()[pid] == 41


def test_generator_jobs_and_nesting_limits():
    ev = pycvc.stackless_evaluator(_builtins())
    gen = ev.evaluate_script(
        "(generator (lambda () (begin (yield 1) (yield 2) (yield 3))))")
    assert isinstance(gen, pycvc.value) and gen.type_name() == "generator"
    assert pycvc.run_to_completion(pycvc.make_generator_job(gen)) == [1]  # the next value
    assert pycvc.run_to_completion(pycvc.make_generator_job(gen, True)) == [2, 3]  # the rest
    assert pycvc.run_to_completion(pycvc.make_generator_job(gen)) == []  # exhausted
    _raises(RuntimeError, pycvc.make_generator_job, 5)
    assert pycvc.kMaxNativeNesting == 256
    assert pycvc.kNativeStackReserve in (128 << 10, 32 << 10)  # Windows, elsewhere


# ── the heap ────────────────────────────────────────────────────────────


def test_heap_settings_and_fields():
    app = pycvc.make_app()
    root = pycvc.State.instance(app)
    assert pycvc.heap_options().check_steps == 4096
    root.child("state_exec.defaults.limits.heap_check_steps").value("100")
    root.child("state_exec.schedulers.s1.limits.heap_check_steps").value("50")
    assert pycvc.heap_options_from_state(root).check_steps == 100
    assert pycvc.heap_options_from_state(root, "s1").check_steps == 50
    assert pycvc.heap_remeasure_bytes(0) == 64 << 10
    assert pycvc.heap_remeasure_bytes(1 << 20) == 1 << 19  # half the last measurement
    p = pycvc.make_process()
    assert (p.heap_bytes, p.heap_measurements, p.heap_check_steps) == (0, 0, 4096)
    assert not p.heap_measuring and not p.heap_measure_due(0)  # no memory budget
    assert isinstance(pycvc.measure_heap_share(p), int)
    assert pycvc.run_to_completion(pycvc.make_heap_share_job(p)) == pycvc.measure_heap_share(p)
    p.release_state()
    assert p.state.heap_measured is None
    pycvc.eval_alloc_note(10)  # no call's context: nothing armed to note it


def test_a_budgeted_process_is_measured():
    for sched in (pycvc.scheduler(), pycvc.async_scheduler()):
        run = sched.run if isinstance(sched, pycvc.scheduler) else sched.sync_run
        o = pycvc.execute_options()
        o.max_memory = 64 << 20
        pid = sched.execute("(begin (set big (collections.range 50000)) (length big))", o)
        assert run()[pid] == 50000
        info = sched.get_process_info(pid)
        assert info.heap_measurements >= 1 and info.heap_memory > 0


def test_cycles_are_collected_in_the_evaluators_registry():
    ev = pycvc.stackless_evaluator(_builtins())
    other = pycvc.stackless_evaluator(_builtins())
    ev.evaluate_script(
        "(begin (set i 0) (while (< i 300) (begin (let ((h nil)) (set h (lambda () h)))"
        " (set i (+ i 1)))) 0)")
    assert ev.tracked_objects() > 0
    assert other.tracked_objects() == 0  # each evaluator has its own registry
    stats = ev.collect_cycles()
    assert isinstance(stats, pycvc.cycle_stats) and stats.freed > 0
    assert isinstance(ev.cycle_collection_due(), bool)
    ev.note_process_exit()


def test_evaluator_global_env():
    env = _builtins()
    ev = pycvc.stackless_evaluator(env)
    assert ev.global_env().lookup("+") is not None


# ── stdlib_registry ─────────────────────────────────────────────────────


def test_the_standard_registry():
    reg = pycvc.stdlib_registry()  # a new one, holding the built-in modules
    assert {"string", "bytes", "math", "collections"} <= set(reg.list_modules())
    assert "string.length" in reg.list_functions("string")
    assert isinstance(reg.lookup_qualified("string.length"), pycvc.value)
    assert _raises(KeyError, reg.lookup_qualified, "string.nope").args == ("string.nope",)
    scope = pycvc.stdlib_registry.make_scope()
    assert scope.frozen and isinstance(scope.lookup("string.length"), pycvc.value)
    # Adding to one registry leaves every other alone: none is shared.
    reg.register_function("py", "py.twice", lambda x: 2 * x)
    assert "py" in reg.list_modules()
    assert "py" not in pycvc.stdlib_registry().list_modules()


def test_a_registry_of_ones_own():
    reg = pycvc.stdlib_registry()
    reg.register_function("py", "py.twice", lambda x: 2 * x)
    reg.register_function("py", "py.len", reg.lookup_qualified("string.length"))  # a native
    env = pycvc.environment.extend(_builtins())
    reg.import_module("py", env)
    ev = pycvc.stackless_evaluator(_builtins())
    assert ev.evaluate_script('(list (py.twice 21) (py.len "abc"))', env) == [42, 3]
    only = pycvc.environment()
    reg.import_module("math", only, ["math.sqrt"])
    assert list(only.bindings) == ["math.sqrt"]
    _raises(RuntimeError, reg.import_module, "nope", only)
    _raises(RuntimeError, reg.import_module, "py", None)


# --- Stage 0 hazards (td 8.1) ---


def test_hz03_state_data_set_copies():
    # HZ-3 (S0.2): state-data-set stores a copy, so a list the program changes afterwards, at any
    # depth, doesn't change what state-data-get returns.
    ex = pycvc.Exec(pycvc.make_app())
    assert ex.run('(begin (set l (list 1 2)) (state-data-set "k" l) (set-nth l 0 9) '
                  '(state-data-get "k"))') == "(1 2)"
    assert ex.run('(begin (set l (list 1 (list 2))) (state-data-set "k" l) (append (nth l 1) 3) '
                  '(state-data-get "k"))') == "(1 (2))"


def test_hz04_state_data_set_refuses_nested_callables():
    # HZ-4's twin (S0.2, S0-Q4): each kind state-data-set can't copy, at the root, in a list and in
    # a dict, is refused with a RuntimeError naming it, and the node keeps what it had. (A lock
    # wait has no DSL form; the C++ case covers it.) A built-in exception is stored, its class
    # shared, and read back it is stored again. A user-class instance is stored by its class's
    # chain of names, and read back as an instance of the reader's class (DI-1..DI-3).
    ex = pycvc.Exec(pycvc.make_app())
    ex.register_async_fn("triple", lambda n: n * 3)
    ex.run('(begin (defclass Box) (state-data-set "k" (list 7)))')
    kinds = (
        ("a closure", "(lambda (x) x)"),
        ("a native function", "state-get"),
        ("a generator", "(generator (lambda () (yield 1)))"),
        ("a future", "(triple-async 1)"),
        ("a lock form", "with-lock"),
    )
    places = (("{}", ""), ("(list 1 {})", " (nested in a list)"),
              ('(dict "a" 1 "f" {})', " (nested in a dict)"))
    for kind, expr in kinds:
        for place, where in places:
            prog = f'(state-data-set "k" {place.format(expr)})'
            e = _raises(RuntimeError, ex.run, prog)
            assert str(e) == f"RuntimeError: state-data-set: cannot store {kind}{where}", str(e)
            assert ex.run('(state-data-get "k")') == "(7)", prog
    assert ex.run('(begin (state-data-set "e" (list (ValueError "v"))) '
                  '(set got (nth (state-data-get "e") 0)) (state-data-set "e2" got) '
                  '(set again (state-data-get "e2")) '
                  '(list (get-attr again "message") (isinstance again ValueError)))') == '("v" #t)'
    assert ex.run('(begin (state-data-set "b" (list (Box))) '
                  '(isinstance (nth (state-data-get "b") 0) Box))') == "#t"


def test_two_execs_each_rebuild_an_instance_with_their_own_class():
    # DI-1..DI-5 across two pycvc Execs on one app (S0-Q4's case): B reads A's stored Point as its
    # own Point, whose methods run in B's environment; A's other method never reaches B, and B's
    # change is its copy's. C has no Point and gets a plain dict, the class's names as a list.
    app = pycvc.make_app()
    a, b, c = pycvc.Exec(app), pycvc.Exec(app), pycvc.Exec(app)
    a.run('(begin (defclass Point (init (self x) (set-attr self "x" x) self) '
          '(describe (self) "a") (secret (self) "only a")) '
          '(state-data-set "p" (Point 1)))')
    b.run('(defclass Point (init (self x) (state-set "b.init" "ran") self) (describe (self) "b"))')
    got = b.run('(begin (set p (state-data-get "p")) (set-attr p "x" 9) '
                '(list (send p "describe") (get-attr p "x") (isinstance p Point) '
                '(try (send p "secret") (catch (KeyError e) "no secret")) '
                '(get-attr (state-data-get "p") "x") (state-exists "b.init")))')
    assert got == '("b" 9 #t "no secret" 1 #f)', got
    assert c.run('(state-data-get "p")') == '{"__class__": ("Point"), "x": 1}'
    assert a.run('(send (state-data-get "p") "describe")') == "a"


if __name__ == "__main__":
    tests = [v for k, v in sorted(globals().items()) if k.startswith("test_") and callable(v)]
    for t in tests:
        t()
        print("  ok:", t.__name__)
    print("pycvc state_exec data/heap/stdlib parity tests: OK")
