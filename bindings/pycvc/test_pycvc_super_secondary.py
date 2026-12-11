"""pycvc.super_secondary_structures, super_secondary_params and super_secondary_job
(pycvc_super_secondary.i, pycvc_jobs.i): the SuperSecondaryStructures port's T11 rows
(docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V3; VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.7):
keywords, the result's parts (every segment with its volume, cells, maxima and colour; the shown
segments and the watertight surface as new geometries), a bad input's ValueError, another Python
thread running during the call (the GIL released), and a job's steps and cancel."""

import math
import os
import threading
import time

import pycvc

app = pycvc.make_app()
HERE = os.path.dirname(os.path.abspath(__file__))
INPUTS = os.path.join(HERE, "..", "..", "tools", "volrover-goldens", "inputs")


def read_case(rel):
    """A committed input (inputs/<rel>, a point a line) as [x, y, z, ...]."""
    xyz = []
    with open(os.path.join(INPUTS, rel)) as f:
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


def test_a_dumbbell():
    xyz = read_case("skeleton/dumbbell.pts")
    g = geometry(xyz)
    r = pycvc.super_secondary_structures(g)
    f = r.features
    assert len(f) >= 2, r
    # The two balls are the two largest segments, of about the same size.
    assert abs(f[0].volume - f[1].volume) < 0.15 * f[0].volume, (f[0], f[1])
    assert [x.volume for x in f] == sorted([x.volume for x in f], reverse=True)
    assert r.points == len(xyz) // 3
    segs = r.segments
    assert len(segs) == min(10, len(f))
    for k, s in enumerate(segs):
        assert s.num_triangles() > 0 and f[k].shown == k
        assert len(r.segment_point_index_of(k)) == s.num_vertices()
        assert len(f[k].color) == 3
    assert all(x.shown == -1 for x in f[len(segs):])
    assert r.surface.num_triangles() > 0 and r.surface.num_vertices() == len(r.point_index)
    assert r.segmented_cells <= r.inside_cells <= r.cells
    # The input is not changed: still a point cloud.
    assert g.num_triangles() == 0 and g.num_vertices() == r.points
    assert "segments" in repr(r) and "volume" in repr(f[0])


def test_keywords_and_params():
    p = pycvc.super_secondary_params(segments=2, merge_ratio=0.5)
    assert p.segments == 2 and p.merge_ratio == 0.5
    d = pycvc.super_secondary_params().to_dict()
    assert d["segments"] == 10 and d["merge_ratio"] == 1.2 and not d["robust"]
    assert abs(d["cocone_phi"] - math.pi / 8) < 1e-15
    try:
        pycvc.super_secondary_params(no_such_field=1)
        raise AssertionError("an unknown keyword should raise")
    except TypeError as e:
        assert "merge_ratio" in str(e), e  # the valid keywords are listed
    g = geometry(read_case("secondary/helices_and_sheet.pts"))
    r1 = pycvc.super_secondary_structures(g, segments=2)
    r2 = pycvc.super_secondary_structures(g, pycvc.super_secondary_params(segments=2))
    assert len(r1.segments) == len(r2.segments) == min(2, len(r1.features))
    assert [x.volume for x in r1.features] == [x.volume for x in r2.features]
    # A merge ratio of 0 merges nothing: every segment is one maximum's.
    apart = pycvc.super_secondary_structures(g, merge_ratio=0.0)
    assert all(x.maxima == 1 for x in apart.features)
    assert len(apart.features) > len(r1.features)
    try:
        pycvc.super_secondary_structures(g, p, segments=1)
        raise AssertionError("params and keywords together should raise")
    except TypeError:
        pass


def test_bad_input_raises_value_error():
    try:
        pycvc.super_secondary_structures(geometry([0, 0, 0, 1, 0, 0, 0, 1, 0]))
        raise AssertionError("three points should raise")
    except ValueError as e:
        assert "3" in str(e), e
    plane = []
    for i in range(30):
        plane += [i % 6, i // 6, 1.0]
    try:
        pycvc.super_secondary_structures(geometry(plane))
        raise AssertionError("points in one plane should raise")
    except ValueError as e:
        assert "one plane" in str(e), e
    try:
        pycvc.super_secondary_structures(geometry(sphere()), segments=-1)
        raise AssertionError("a parameter out of range should raise")
    except (ValueError, TypeError) as e:
        assert "segments" in str(e), e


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
        pycvc.super_secondary_structures(geometry(sphere(8000)))
        during = len(ticks) - before
    finally:
        stop.set()
        t.join()
    assert during > 0, "the GIL was held through the call"


def test_the_job_steps_to_the_blocking_result_and_cancels():
    g = geometry(read_case("skeleton/dumbbell.pts"))
    ref = pycvc.super_secondary_structures(g)
    job = pycvc.super_secondary_job(g)
    phases, last = [], 0.0
    while not job.step(256):
        assert job.progress() >= last
        last = job.progress()
        if not phases or phases[-1] != job.phase():
            phases.append(job.phase())
    assert "tight cocone" in phases and "segments" in phases, phases
    r = job.result()
    assert [x.volume for x in r.features] == [x.volume for x in ref.features]
    assert r.surface.num_triangles() == ref.surface.num_triangles()
    job = pycvc.super_secondary_job(g, segments=1)
    for _ in range(20):
        job.step(64)
    job.cancel()
    assert job.step(64) and job.cancelled() and not job.has_result()


def built_without_shewchuk():
    """libcvc without CVC_WITH_SHEWCHUK has no triangulation."""
    try:
        pycvc.super_secondary_structures(geometry(sphere(40)))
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
