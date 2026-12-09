"""Direct state access on a given app's root + real PUSH callbacks.

Every op takes the app explicitly (no module-global): state_set/get/has/
children/remove(app, ...) and observer.watch(app). Change notification is a SWIG
director — subclass pycvc.state_observer, override on_changed(path), call
watch(app); C++ then calls the Python override synchronously on every mutation
of THAT app's tree, carrying the full dotted path (real push).
"""

import gc
import os
import threading
import time

import pycvc


# ── direct access: set / get / has / children / remove ──────────────────


def test_set_get_roundtrip():
    app = pycvc.make_app()
    pycvc.state_set(app, "app.title", "cvc")
    assert pycvc.state_get(app, "app.title") == "cvc"


def test_set_creates_intermediates_and_has():
    app = pycvc.make_app()
    assert not pycvc.state_has(app, "a.b.c")
    pycvc.state_set(app, "a.b.c", "deep")
    assert pycvc.state_has(app, "a.b.c")
    assert pycvc.state_has(app, "a.b")  # intermediate created
    assert pycvc.state_has(app, "a")
    assert not pycvc.state_has(app, "a.b.missing")


def test_get_missing_raises():
    app = pycvc.make_app()
    try:
        pycvc.state_get(app, "nope.not.here")
    except Exception:
        pass
    else:
        raise AssertionError("state_get on a missing path must raise")


def test_children_are_immediate_names():
    app = pycvc.make_app()
    pycvc.state_set(app, "root.x", "1")
    pycvc.state_set(app, "root.y", "2")
    pycvc.state_set(app, "root.y.deeper", "3")
    kids = sorted(pycvc.state_children(app, "root"))
    assert kids == ["x", "y"], kids  # immediate only, not "y.deeper"


def test_remove_is_idempotent_and_prunes_subtree():
    app = pycvc.make_app()
    pycvc.state_set(app, "gone.child", "v")
    assert pycvc.state_has(app, "gone.child")
    pycvc.state_remove(app, "gone")
    assert not pycvc.state_has(app, "gone")
    assert not pycvc.state_has(app, "gone.child")
    pycvc.state_remove(app, "gone")  # idempotent — no raise


# ── push callbacks via the state_observer director ──────────────────────


class _Recorder(pycvc.state_observer):
    """Python subclass overriding the C++ virtual on_changed()."""

    def __init__(self):
        super().__init__()
        self.paths = []

    def on_changed(self, path):
        self.paths.append(path)


def test_observer_push_receives_full_path():
    app = pycvc.make_app()
    obs = _Recorder()
    obs.watch(app)
    assert obs.watching()

    pycvc.state_set(app, "push.alpha", "1")
    pycvc.state_set(app, "push.beta.gamma", "2")

    assert "push.alpha" in obs.paths, obs.paths
    assert "push.beta.gamma" in obs.paths, obs.paths
    obs.unwatch()


def test_observer_only_sees_its_own_app():
    a, b = pycvc.make_app(), pycvc.make_app()
    obs = _Recorder()
    obs.watch(a)  # watching a only
    pycvc.state_set(b, "other.app", "x")  # write to b
    assert not any(p == "other.app" for p in obs.paths), "must not see another app's changes"
    pycvc.state_set(a, "mine", "y")
    assert any(p == "mine" for p in obs.paths)
    obs.unwatch()


def test_unwatch_stops_notifications():
    app = pycvc.make_app()
    obs = _Recorder()
    obs.watch(app)
    pycvc.state_set(app, "live.x", "1")
    assert any(p == "live.x" for p in obs.paths)

    obs.unwatch()
    assert not obs.watching()
    before = len(obs.paths)
    pycvc.state_set(app, "live.y", "2")
    assert len(obs.paths) == before  # no further callbacks after unwatch


def test_dead_observer_is_disconnected_safely():
    app = pycvc.make_app()
    obs = _Recorder()
    obs.watch(app)
    pycvc.state_set(app, "dead.x", "1")
    assert obs.paths

    # Drop the only reference; its scoped_connection must disconnect in the
    # C++ dtor so a later write does NOT call into a freed Python object.
    del obs
    gc.collect()
    pycvc.state_set(app, "dead.y", "2")  # must not crash / call a stale director
    pycvc.state_set(app, "dead.z", "3")


def test_multiple_observers_all_fire():
    app = pycvc.make_app()
    a, b = _Recorder(), _Recorder()
    a.watch(app)
    b.watch(app)
    pycvc.state_set(app, "multi.k", "v")
    assert any(p == "multi.k" for p in a.paths)
    assert any(p == "multi.k" for p in b.paths)
    a.unwatch()
    b.unwatch()


# ── whole-tree persistence: save/restore + json round-trip ──────────────


def test_state_json_round_trip():
    src = pycvc.make_app()
    pycvc.state_set(src, "sim.seed", "42")
    pycvc.state_set(src, "sim.agent.speed", "3.5")
    js = pycvc.state_json(src)
    assert isinstance(js, str) and len(js) > 0
    # A fresh app reloads the whole tree from the JSON snapshot — no disk.
    dst = pycvc.make_app()
    assert not pycvc.state_has(dst, "sim.seed")
    pycvc.state_from_json(dst, js)
    assert pycvc.state_get(dst, "sim.seed") == "42"
    assert pycvc.state_get(dst, "sim.agent.speed") == "3.5"
    print("  ok: state_json/state_from_json round-trip the whole tree")


def test_state_save_restore_file():
    import os
    import tempfile

    src = pycvc.make_app()
    pycvc.state_set(src, "scenario.name", "alpha")
    fd, path = tempfile.mkstemp(suffix=".cvcstate", prefix="pycvc_state_")
    os.close(fd)
    try:
        pycvc.state_save(src, path)
        assert os.path.exists(path) and os.path.getsize(path) > 0
        dst = pycvc.make_app()
        pycvc.state_restore(dst, path)
        assert pycvc.state_get(dst, "scenario.name") == "alpha"
    finally:
        try:
            os.remove(path)
        except OSError:
            pass
    print("  ok: state_save/state_restore persist and reload the tree")


def test_state_persistence_guards_null_app():
    for fn in (
        lambda: pycvc.state_json(None),
        lambda: pycvc.state_save(None, "x"),
        lambda: pycvc.state_from_json(None, "{}"),
    ):
        try:
            fn()
        except Exception:
            pass
        else:
            raise AssertionError("persistence op on a null app should raise")
    print("  ok: persistence ops reject a null app handle")


# ── direct wrap of the REAL cvc::state class (full surface, no facade) ───
# pycvc.State is the actual C++ tree node: value/data channels, tree
# navigation, and the Phase 8 link surface. instance(app) is the app root;
# child(path) navigates/creates like state::operator().


def test_state_class_value_channel():
    app = pycvc.make_app()
    root = pycvc.State.instance(app)
    n = root.child("demo.x")
    n.value("hello")
    assert n.value() == "hello"
    # Same node reached again by path sees the write (one shared tree).
    assert root.child("demo.x").value() == "hello"
    # Tree metadata.
    assert n.name() == "x"
    assert n.fullName() == "demo.x"
    assert root.child("demo").numChildren() == 1
    print("  ok: State value channel + tree navigation")


def test_state_class_data_channel_roundtrips_scalars():
    # The boost::any data() channel marshals Python scalars both ways
    # (bool/int/float/str/None) via the typemap, keeping the exact type.
    app = pycvc.make_app()
    d = pycvc.State.instance(app).child("d")
    for v in [42, 3.5, "str-val", True, None]:
        d.data(v)
        got = d.data()
        assert got == v and type(got) is type(v), (v, got, type(got))
    print("  ok: State.data() boost::any round-trip (int/float/str/bool/None)")


def test_state_class_writable_transparent_link_routes_value():
    app = pycvc.make_app()
    root = pycvc.State.instance(app)
    root.child("target").value("tval")
    lnk = root.child("alpha")
    lnk.linkTo("target", pycvc.State.link_mode_transparent)
    lnk.setLinkWritable(True)
    assert lnk.isLink() and lnk.linkTarget() == "target"
    assert lnk.linkMode() == pycvc.State.link_mode_transparent
    lnk.value("newval")  # routes through the writable transparent link
    assert root.child("target").value() == "newval"
    assert lnk.resolvedValue() == "newval"  # read-through
    print("  ok: writable transparent link value write-through + resolvedValue")


def test_state_class_data_through_links():
    app = pycvc.make_app()
    root = pycvc.State.instance(app)
    tgt = root.child("target")
    lnk = root.child("alpha")
    lnk.linkTo("target", pycvc.State.link_mode_transparent)
    lnk.setLinkWritable(True)
    tgt.data(11)
    assert lnk.resolvedData() == 11  # read-through follows the link
    lnk.data(99)  # writable transparent link routes the data write to target
    assert root.child("target").data() == 99
    assert lnk.resolvedData() == 99
    print("  ok: State.data() through links (resolvedData + writable write-through)")


def test_state_class_opaque_link_ignores_writable():
    app = pycvc.make_app()
    root = pycvc.State.instance(app)
    root.child("otarget").value("otv")
    op = root.child("op")
    op.linkTo("otarget", pycvc.State.link_mode_opaque)
    op.setLinkWritable(True)  # ignored for opaque links
    op.value("own")
    assert root.child("otarget").value() == "otv"  # target untouched
    assert op.value() == "own"  # write landed on the link node itself
    print("  ok: opaque link ignores the writable flag (write stays local)")


def test_state_class_shares_tree_with_free_functions():
    # The direct class wrap and the legacy free functions act on ONE tree.
    app = pycvc.make_app()
    pycvc.state_set(app, "bridge.k", "v1")
    assert pycvc.State.instance(app).child("bridge.k").value() == "v1"
    pycvc.State.instance(app).child("bridge.k").value("v2")
    assert pycvc.state_get(app, "bridge.k") == "v2"
    print("  ok: State class and free functions share the same state tree")


def test_compare_and_set_value():
    app = pycvc.make_app()
    node = pycvc.State.instance(app).child("cas")
    node.value("a")
    assert node.compareAndSetValue("a", "b") is True
    assert node.value() == "b"
    assert node.compareAndSetValue("a", "c") is False
    assert node.value() == "b"


def test_exchange_value():
    app = pycvc.make_app()
    node = pycvc.State.instance(app).child("swap")
    assert node.exchangeValue("one") == ""
    assert node.exchangeValue("two") == "one"
    assert node.value() == "two"


def test_update_value_not_wrapped():
    # Its std::function parameter has no Python form (pycvc.i ignores it).
    app = pycvc.make_app()
    assert not hasattr(pycvc.State.instance(app).child("u"), "updateValue")


# ── the accessors against another thread's deletes (threaded execution, Stage 0) ──
# The sanitizer jobs set CVC_LOCKS_SANITIZER=1 and run the smaller size, as
# test_pycvc_state_exec_locks.py does; LONG is a whole run's ceiling.
SANITIZER = os.environ.get("CVC_LOCKS_SANITIZER") == "1"
LONG = 600.0


def test_hz06_accessors_against_deletes():
    # HZ-6's twin for the free accessors (td 4.8, 4.12; S0.4; Linux TSan and ASan). Exec A
    # deletes p.x and makes p.x.y again, round after round, on a thread of its own (its run
    # releases the GIL while it steps), while this thread reads p, its children and p.x.y and
    # removes p.x.y and p.x. Each accessor holds the nodes it walks, so a read gives a value or
    # "no node", p's sibling never changes, and nothing crashes.
    n = 2000 if SANITIZER else 20000
    app = pycvc.make_app()
    pycvc.state_set(app, "p.s1", "one")
    pycvc.state_set(app, "p.x.y", "0")
    a = pycvc.Exec(app)
    prog = (f'(begin (set i 0) (while (< i {n}) (begin (state-delete "p.x") '
            '(state-set "p.x.y" (str i)) (set i (+ i 1)))) i)')
    out = {}

    def run_a():
        try:
            out["value"] = a.run(prog)
        except BaseException as e:  # noqa: BLE001 - the case reads it
            out["error"] = e

    counts = {"values": 0, "misses": 0}

    def read(fn, *args):
        # A value, or None for a node another thread deleted first.
        try:
            v = fn(app, *args)
        except RuntimeError as e:
            assert "no node at path" in str(e), e
            counts["misses"] += 1
            return None
        counts["values"] += 1
        return v

    t = threading.Thread(target=run_a, name="hz06-a")
    t0 = time.monotonic()
    t.start()
    rounds = 0
    while rounds < n and (t.is_alive() or rounds < 10):
        rounds += 1
        v = read(pycvc.state_get, "p.x.y")
        assert v is None or isinstance(v, str), v
        assert pycvc.state_has(app, "p.x.y") in (True, False)
        assert "s1" in pycvc.state_children(app, "p")
        assert read(pycvc.state_comment, "p.x.y") in (None, "")
        assert read(pycvc.state_property, "p.x", "k") in (None, "")
        read(pycvc.state_property_keys, "p.x.y")
        if rounds % 3 == 0:
            pycvc.state_remove(app, "p.x.y")
        if rounds % 7 == 0:
            pycvc.state_remove(app, "p.x")
        assert pycvc.state_get(app, "p.s1") == "one"
    t.join(LONG)
    assert not t.is_alive(), f"Exec A did not finish within {LONG} s"
    assert "error" not in out, out["error"]
    assert out["value"] == str(n), out["value"]
    print(f"  {rounds} rounds of reads ({counts['values']} values, {counts['misses']} misses) "
          f"beside {n} deletes: {time.monotonic() - t0:.2f} s")
    assert pycvc.state_get(app, "p.s1") == "one"


class _CountingObserver(pycvc.state_observer):
    """Counts its calls. A call on an observer that is not a whole, live one (a dropped one, or a
    new object at a freed one's address before its __init__ ran) is counted in `stale`."""

    stale = 0

    def __init__(self):
        super().__init__()
        self.n = 0

    def on_changed(self, path):
        if "n" not in self.__dict__:
            _CountingObserver.stale += 1
            return
        self.n += 1


def test_observer_dropped_mid_callback_is_never_called():
    # R0a-mem-1 (td 4.12; Linux TSan and ASan): an Exec writes the tree on a thread of its own
    # (its run releases the GIL while it steps), so each write's slot waits for the GIL that this
    # thread holds while it makes observers, watches the app with each and drops it. signals2 does
    # not wait for a slot already called, so a dropped observer used to be called through a freed
    # pointer; the slot now checks, once it has the GIL, that its observer was not dropped.
    seconds = 2.0 if SANITIZER else 10.0
    app = pycvc.make_app()
    ex = pycvc.Exec(app)
    prog = ('(begin (set i 0) (while (< i 2000) (begin (state-set "obs.x" (str i)) '
            '(set i (+ i 1)))) 1)')
    stop = threading.Event()
    out = {"runs": 0}

    def writer():
        try:
            while not stop.is_set():
                ex.run(prog)
                out["runs"] += 1
        except BaseException as e:  # noqa: BLE001 - the case reads it
            out["error"] = e

    _CountingObserver.stale = 0
    t = threading.Thread(target=writer, name="r0a-mem-1")
    made = 0
    t0 = time.monotonic()
    t.start()
    try:
        while time.monotonic() - t0 < seconds:
            o = _CountingObserver()
            o.watch(app)
            for _ in range(200):  # let the writer reach the slot
                pass
            del o
            made += 1
    finally:
        stop.set()
        t.join(LONG)
    assert not t.is_alive(), f"the writer did not finish within {LONG} s"
    assert "error" not in out, out["error"]
    print(f"  {made} observers made and dropped beside {out['runs']} writer runs")
    assert out["runs"] > 0
    assert _CountingObserver.stale == 0, f"on_changed ran on {_CountingObserver.stale} dropped observers"


# ── the state inspector's reads and write-back (SDK-8, state_inspect.h) ──
# state_info and state_set_typed are the DSL's (state-info PATH) and (state-set-typed PATH TEXT):
# the same record and the same rules, on a pycvc.State.


def test_state_info_is_the_dsl_record():
    app = pycvc.make_app()
    root = pycvc.State.instance(app)
    n = root.child("inspect.gain")
    n.value("1.5")
    n.comment("the amplifier's gain")
    n.property("min", "0")
    n.property("max", "10")
    root.child("inspect.gain.unit").value("dB")
    info = pycvc.state_info(root, "inspect.gain")
    assert info["path"] == "inspect.gain" and info["name"] == "gain", info
    assert info["value"] == "1.5" and info["type"] == "std::string", info
    assert info["comment"] == "the amplifier's gain"
    assert info["properties"] == {"min": "0", "max": "10"}, info["properties"]
    assert info["children"] == 1 and info["read_only"] is False and info["hidden"] is False
    assert info["modified"] > 1.6e9, info["modified"]  # seconds since 1970, written just now
    assert info["link"] == "" and info["link_mode"] == "" and info["expires"] is None
    assert info["data_type"] == ""
    # The same record the DSL gives (run gives the printed value).
    ex = pycvc.Exec(app)
    assert ex.run('(get-attr (get-attr (state-info "inspect.gain") "properties") "max")') == "10"
    assert ex.run('(get-attr (state-info "inspect.gain") "comment")') == info["comment"]
    assert ex.run('(string.join (state-child-names "inspect") ",")') == "gain"
    assert pycvc.state_info(root, "inspect.missing") is None


def test_state_info_reports_a_link_and_reads_through_it():
    app = pycvc.make_app()
    root = pycvc.State.instance(app)
    root.child("real.x").value("7")
    hole = root.child("hole")
    hole.linkTo("real", pycvc.State.link_mode_transparent)
    info = pycvc.state_info(root, "hole")
    assert info["link"] == "real" and info["link_mode"] == "transparent", info
    assert info["children"] == 1, info  # the target's
    assert pycvc.state_info(root, "hole.x")["value"] == "7"


def test_state_set_typed_keeps_the_type():
    app = pycvc.make_app()
    root = pycvc.State.instance(app)
    ex = pycvc.Exec(app)
    # A native writes typed: value<int>, value<double>, value<bool> keep their type names.
    ex.run('(state-set "t.s" "text")')
    for path, typ in (("t.i", "int"), ("t.d", "double"), ("t.b", "bool")):
        root.child(path).value("0")
        root.child(path).valueTypeName(typ)
    assert pycvc.state_set_typed(root, "t.i", "+42") == "42"
    assert pycvc.state_set_typed(root, "t.d", "0.25") == "0.25"
    assert pycvc.state_set_typed(root, "t.b", "TRUE") == "1"
    assert pycvc.state_set_typed(root, "t.s", "1.5x") == "1.5x"
    for path, typ in (("t.i", "int"), ("t.d", "double"), ("t.b", "bool"), ("t.s", "std::string")):
        assert pycvc.state_info(root, path)["type"] == typ, path
    assert root.child("t.i").value() == "42"
    _raises_with(ValueError, "not an integer", pycvc.state_set_typed, root, "t.i", "4.5")
    _raises_with(ValueError, "out of range", pycvc.state_set_typed, root, "t.i", "99999999999")
    _raises_with(ValueError, "not a bool", pycvc.state_set_typed, root, "t.b", "maybe")
    assert root.child("t.i").value() == "42", "a refused write writes nothing"
    root.child("t.i").readOnly(True)
    _raises_with(PermissionError, "read-only", pycvc.state_set_typed, root, "t.i", "5")
    assert pycvc.typed_value_text("unsigned int", "7") == "7"
    _raises_with(ValueError, "out of range", pycvc.typed_value_text, "unsigned int", "-1")
    # A declared type: the node takes it (a document seeding an int), checked as that type.
    assert pycvc.state_set_typed(root, "t.n", "12", "int") == "12"
    assert pycvc.state_info(root, "t.n")["type"] == "int"
    _raises_with(ValueError, "not an integer", pycvc.state_set_typed, root, "t.n2", "x", "int")
    assert pycvc.state_info(root, "t.n2") is None, "a refused write makes no node"


def test_parse_runs_text_with_eval():
    # SDK-9: (parse text) is DSL text as code; with eval, "evaluate this string".
    ex = pycvc.Exec(pycvc.make_app())
    assert ex.run('(eval (parse "(+ 1 2)"))') == "3"  # run gives the printed value
    assert ex.run('(try (parse "(+ 1") (catch (ParseError e) (get-attr e "line")))') == "1"


def test_state_inspector_reads_are_per_app():
    a, b = pycvc.make_app(), pycvc.make_app()
    pycvc.State.instance(a).child("k").value("a")
    assert pycvc.state_info(pycvc.State.instance(b), "k") is None
    pycvc.state_set_typed(pycvc.State.instance(b), "k", "b")
    assert pycvc.State.instance(a).child("k").value() == "a"


def _raises_with(exc, text, fn, *args):
    try:
        fn(*args)
    except exc as e:
        assert text in str(e), (text, str(e))
        return
    raise AssertionError(f"{fn.__name__}{args!r} did not raise {exc.__name__}")


if __name__ == "__main__":
    tests = [v for k, v in sorted(globals().items()) if k.startswith("test_") and callable(v)]
    for t in tests:
        t()
        print("  ok:", t.__name__)
    print("pycvc state + push-observer tests: OK")
