"""pycvc.pocket_tunnel, pocket_tunnel_params and pocket_tunnel_job (pycvc_pocket_tunnel.i,
pycvc_jobs.i): the PocketTunnel port's T11 rows (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §3,
T5b; VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.7): keywords, the result's parts (every feature with its
kind, mouths and volume; the coloured facets), a bad input's ValueError, another Python thread
running during the call (the GIL released), and a job's steps and cancel."""

import math
import os
import threading
import time

import pycvc

app = pycvc.make_app()
HERE = os.path.dirname(os.path.abspath(__file__))
INPUTS = os.path.join(HERE, "..", "..", "tools", "volrover-goldens", "inputs", "pockettunnel")


def read_case(name):
    """A committed input (a ball with chambers and necks cut out) as [x, y, z, ...]."""
    xyz = []
    with open(os.path.join(INPUTS, name + ".pts")) as f:
        for line in f:
            xyz += [float(v) for v in line.split()]
    return xyz


def geometry(xyz):
    g = pycvc.geometry(app)
    g.add_vertices(xyz)
    return g


def sphere(n=600, r=1.0):
    """n points on a sphere (a Fibonacci spiral, a little off its lattice), as [x, y, z, ...]."""
    golden = math.pi * (3.0 - math.sqrt(5.0))
    xyz = []
    for i in range(n):
        z = 1.0 - 2.0 * (i + 0.5) / n
        s = math.sqrt(1.0 - z * z)
        a = golden * i + 0.1 * math.sin(7.0 * i)
        xyz += [r * s * math.cos(a), r * s * math.sin(a), r * z]
    return xyz


def test_a_ball_with_a_tunnel():
    xyz = read_case("tunnel")
    r = pycvc.pocket_tunnel(geometry(xyz))
    f = r.features
    assert len(f) > 0 and f[0].kind == "tunnel" and f[0].mouths == 2, r
    chamber = 4.0 / 3.0 * math.pi * 1.4 ** 3
    assert 0.5 * chamber < f[0].volume < 1.5 * chamber, f[0]
    assert f[0].shown == 0 and f[0].cells > 0 and f[0].maxima > 0
    assert [x.volume for x in f] == sorted([x.volume for x in f], reverse=True)
    assert r.tunnels + r.pockets + r.voids == len(f)
    assert r.points == len(xyz) // 3
    s = r.surface
    assert s.num_vertices() == r.points and s.num_triangles() > 0
    assert len(r.feature_of_tri) == s.num_triangles() == len(r.tri_on_surface)
    assert set(r.feature_of_tri) <= {i for i, x in enumerate(f) if x.shown >= 0}
    assert set(r.tri_on_surface) <= {0, 1} and 1 in r.tri_on_surface and 0 in r.tri_on_surface
    # One tunnel and no void: fewer than the 3 shown by default, which the core says.
    assert len(r.warnings) == 1 and "fewer than the 3 asked for" in r.warnings[0], list(r.warnings)
    assert "tunnels" in repr(r) and "tunnel" in repr(f[0])


def test_keywords_and_params():
    p = pycvc.pocket_tunnel_params(pockets=0, tunnels=1)
    assert p.pockets == 0 and p.tunnels == 1
    d = pycvc.pocket_tunnel_params().to_dict()
    assert d["pockets"] == 3 and d["tunnels"] == 3
    assert abs(d["cocone_phi"] - math.pi / 8) < 1e-15
    try:
        pycvc.pocket_tunnel_params(no_such_field=1)
        raise AssertionError("an unknown keyword should raise")
    except TypeError as e:
        assert "pockets" in str(e), e  # the valid keywords are listed
    g = geometry(read_case("tunnel"))
    r1 = pycvc.pocket_tunnel(g, pockets=0, tunnels=1)
    r2 = pycvc.pocket_tunnel(g, p)
    assert r1.surface.num_triangles() == r2.surface.num_triangles()
    assert sum(1 for x in r1.features if x.shown >= 0) == 1
    # None shown: no facets, the same features.
    none = pycvc.pocket_tunnel(g, pockets=0, tunnels=0)
    assert none.surface.num_triangles() == 0
    assert [x.volume for x in none.features] == [x.volume for x in r1.features]
    try:
        pycvc.pocket_tunnel(g, p, pockets=1)
        raise AssertionError("params and keywords together should raise")
    except TypeError:
        pass


def test_bad_input_raises_value_error():
    try:
        pycvc.pocket_tunnel(geometry([0, 0, 0, 1, 0, 0, 0, 1, 0]))
        raise AssertionError("three points should raise")
    except ValueError as e:
        assert "3" in str(e), e
    plane = []
    for i in range(30):
        plane += [i % 6, i // 6, 1.0]
    try:
        pycvc.pocket_tunnel(geometry(plane))
        raise AssertionError("points in one plane should raise")
    except ValueError as e:
        assert "one plane" in str(e), e
    try:
        pycvc.pocket_tunnel(geometry(sphere()), cocone_phi=5.0)
        raise AssertionError("a parameter out of range should raise")
    except (ValueError, TypeError) as e:
        assert "cocone_phi" in str(e), e


def test_other_threads_run_during_the_call():
    ticks = []
    stop = threading.Event()

    def ticker():
        while not stop.is_set():
            ticks.append(time.perf_counter())
            time.sleep(0.001)

    t = threading.Thread(target=ticker)
    t.start()
    try:
        before = len(ticks)
        pycvc.pocket_tunnel(geometry(sphere(8000)))
        during = len(ticks) - before
    finally:
        stop.set()
        t.join()
    assert during > 0, "the GIL was held through the call"


def test_the_job_steps_to_the_blocking_result_and_cancels():
    g = geometry(read_case("tunnel"))
    ref = pycvc.pocket_tunnel(g)
    job = pycvc.pocket_tunnel_job(g)
    phases, last = [], 0.0
    while not job.step(256):
        assert job.progress() >= last
        last = job.progress()
        if not phases or phases[-1] != job.phase():
            phases.append(job.phase())
    assert "tight cocone" in phases and "mouths" in phases, phases
    r = job.result()
    assert r.surface.num_triangles() == ref.surface.num_triangles()
    assert [x.volume for x in r.features] == [x.volume for x in ref.features]
    job = pycvc.pocket_tunnel_job(g, tunnels=1)
    for _ in range(20):
        job.step(64)
    job.cancel()
    assert job.step(64) and job.cancelled() and not job.has_result()


def built_without_shewchuk():
    """libcvc without CVC_WITH_SHEWCHUK has no triangulation."""
    try:
        pycvc.pocket_tunnel(geometry(sphere(40)))
    except ValueError as e:
        return "without Shewchuk" in str(e)
    return False


if __name__ == "__main__":
    if built_without_shewchuk():
        print("skipped: libcvc built without Shewchuk's predicates (CVC_WITH_SHEWCHUK)")
        raise SystemExit(0)
    if not os.path.isdir(INPUTS):
        print("skipped: tools/volrover-goldens/inputs not found")
        raise SystemExit(0)
    for name, fn in sorted(globals().items()):
        if name.startswith("test_") and callable(fn):
            fn()
            print("ok", name)
