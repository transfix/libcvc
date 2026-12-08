"""pycvc.surface_curation, surface_curation_params and surface_curation_job
(pycvc_surface_curation.i, pycvc_jobs.i): the Curation port's T11 rows
(docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V2; VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.7):
keywords, the result's parts (every feature with its kind, mouths, volume and whether it was
kept; the curated surface, a new geometry), a bad input's ValueError, another Python thread running
during the call (the GIL released), and a job's steps and cancel."""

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
    g = geometry(xyz)
    kept = pycvc.surface_curation(g)
    f = kept.features
    assert len(f) > 0 and f[0].kind == "tunnel" and f[0].mouths == 2, kept
    chamber = 4.0 / 3.0 * math.pi * 1.4 ** 3
    assert 0.5 * chamber < f[0].volume < 1.5 * chamber, f[0]
    assert f[0].kept and f[0].cells > 0 and f[0].maxima > 0
    assert [x.volume for x in f] == sorted([x.volume for x in f], reverse=True)
    assert kept.tunnels + kept.pockets + kept.voids == len(f)
    assert kept.filled == sum(1 for x in f if not x.kept)
    assert kept.points == len(xyz) // 3
    s = kept.surface
    assert s.num_triangles() > 0 and s.num_vertices() == len(kept.point_index)
    assert all(0 <= i < kept.points for i in kept.point_index)
    # The input is not changed: still a point cloud.
    assert g.num_triangles() == 0 and g.num_vertices() == kept.points
    # The tunnel filled: its walls go, so fewer triangles over fewer points.
    filled = pycvc.surface_curation(g, tunnels=0, pockets=0)
    assert not filled.features[0].kept and filled.filled == len(filled.features)
    assert 0 < filled.filled_cells <= sum(x.cells for x in filled.features)
    assert filled.surface.num_triangles() < s.num_triangles()
    assert len(filled.point_index) < len(kept.point_index)
    assert "filled" in repr(filled) and "tunnel" in repr(filled.features[0])


def test_keywords_and_params():
    p = pycvc.surface_curation_params(pockets=0, tunnels=1, merge_ratio=2.5)
    assert p.pockets == 0 and p.tunnels == 1 and p.merge_ratio == 2.5
    d = pycvc.surface_curation_params().to_dict()
    assert d["pockets"] == 3 and d["tunnels"] == 3 and d["merge_ratio"] == 9999.0
    assert abs(d["cocone_phi"] - math.pi / 8) < 1e-15
    try:
        pycvc.surface_curation_params(no_such_field=1)
        raise AssertionError("an unknown keyword should raise")
    except TypeError as e:
        assert "merge_ratio" in str(e), e  # the valid keywords are listed
    g = geometry(read_case("three_chambers"))
    r1 = pycvc.surface_curation(g, pockets=0, tunnels=1)
    r2 = pycvc.surface_curation(g, pycvc.surface_curation_params(pockets=0, tunnels=1))
    assert r1.surface.num_triangles() == r2.surface.num_triangles()
    assert sum(1 for x in r1.features if x.kept) == 1
    # A merge ratio of 0 merges no clusters: at least as many features as the default's.
    apart = pycvc.surface_curation(g, merge_ratio=0.0)
    assert len(apart.features) >= len(r1.features)
    try:
        pycvc.surface_curation(g, p, pockets=1)
        raise AssertionError("params and keywords together should raise")
    except TypeError:
        pass


def test_bad_input_raises_value_error():
    try:
        pycvc.surface_curation(geometry([0, 0, 0, 1, 0, 0, 0, 1, 0]))
        raise AssertionError("three points should raise")
    except ValueError as e:
        assert "3" in str(e), e
    plane = []
    for i in range(30):
        plane += [i % 6, i // 6, 1.0]
    try:
        pycvc.surface_curation(geometry(plane))
        raise AssertionError("points in one plane should raise")
    except ValueError as e:
        assert "one plane" in str(e), e
    try:
        pycvc.surface_curation(geometry(sphere()), merge_ratio=-1.0)
        raise AssertionError("a parameter out of range should raise")
    except (ValueError, TypeError) as e:
        assert "merge_ratio" in str(e), e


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
        pycvc.surface_curation(geometry(sphere(8000)))
        during = len(ticks) - before
    finally:
        stop.set()
        t.join()
    assert during > 0, "the GIL was held through the call"


def test_the_job_steps_to_the_blocking_result_and_cancels():
    g = geometry(read_case("tunnel"))
    ref = pycvc.surface_curation(g, tunnels=0)
    job = pycvc.surface_curation_job(g, tunnels=0)
    phases, last = [], 0.0
    while not job.step(256):
        assert job.progress() >= last
        last = job.progress()
        if not phases or phases[-1] != job.phase():
            phases.append(job.phase())
    assert "tight cocone" in phases and "curation" in phases, phases
    r = job.result()
    assert r.surface.num_triangles() == ref.surface.num_triangles()
    assert [x.volume for x in r.features] == [x.volume for x in ref.features]
    job = pycvc.surface_curation_job(g)
    for _ in range(20):
        job.step(64)
    job.cancel()
    assert job.step(64) and job.cancelled() and not job.has_result()


def built_without_shewchuk():
    """libcvc without CVC_WITH_SHEWCHUK has no triangulation."""
    try:
        pycvc.surface_curation(geometry(sphere(40)))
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
