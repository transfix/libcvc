"""pycvc.find_secondary_structures, select_secondary_structures, secondary_params and
find_secondary_structures_job (pycvc_secondary_structures.i, pycvc_jobs.i): the SecondaryStructures
port's T11 rows (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §3, T5b;
VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.7): keywords, the result's parts (helices with their axes,
sheets with their areas, the geometries), select on the kept skeleton, a bad input's ValueError,
another Python thread running during the call (the GIL released), and a job's steps and cancel."""

import math
import os
import threading
import time

import pycvc

app = pycvc.make_app()
HERE = os.path.dirname(os.path.abspath(__file__))
INPUT = os.path.join(HERE, "..", "..", "tools", "volrover-goldens", "inputs", "secondary",
                     "helices_and_sheet.pts")


def helices_and_sheet():
    """The committed input: three capsules of a helix's radius (2.5) and a slab 2.5 thick."""
    g = pycvc.geometry(app)
    xyz = []
    with open(INPUT) as f:
        for line in f:
            xyz += [float(v) for v in line.split()]
    g.add_vertices(xyz)
    return g


def sphere(n=600, r=1.0):
    golden = math.pi * (3.0 - math.sqrt(5.0))
    xyz = []
    for i in range(n):
        z = 1.0 - 2.0 * (i + 0.5) / n
        s = math.sqrt(1.0 - z * z)
        a = golden * i + 0.1 * math.sin(7.0 * i)
        xyz += [r * s * math.cos(a), r * s * math.sin(a), r * z]
    g = pycvc.geometry(app)
    g.add_vertices(xyz)
    return g


def test_three_helices_and_a_sheet():
    s = pycvc.find_secondary_structures(app, helices_and_sheet())
    h = s.helices
    assert len(h) == 3 and len(s.sheets) == 1, s
    assert [x.length for x in h] == sorted([x.length for x in h], reverse=True)
    for x in h:
        assert 12.0 < x.length < 26.0, x  # the capsules are 16 to 20 long
        assert x.radius == 1.8
        d = math.dist(x.start, x.end)
        assert abs(d - x.length) < 1e-9, (d, x.length)
        assert len(x.points) % 3 == 0 and len(x.points) >= 6
    sh = s.sheets[0]
    assert 0.8 * 20 * 14 < sh.area < 1.2 * 20 * 14, sh  # the slab is 20 x 14
    assert sh.polygons > 0
    assert s.helix_geometry.num_triangles() == 3 * 400  # a closed 100-sided cylinder each
    assert len(s.helix_of_tri) == 1200 and set(s.helix_of_tri) == {0, 1, 2}
    assert s.sheet_geometry.num_triangles() == len(s.sheet_of_tri) > 0
    assert s.skeleton_geometry.num_lines() == s.skeleton.num_edges()
    assert s.skeleton.num_points() > 0 and s.skeleton.num_faces() > 0
    assert len(s.skeleton.component_areas()) > 0
    assert len(s.helix_widths) > 0 and len(s.sheet_widths) > 0
    assert s.helix_candidates == 3 and s.sheet_candidates >= 1
    assert list(s.warnings) == [], list(s.warnings)
    assert "helices" in repr(s) and "length" in repr(h[0]) and "area" in repr(sh)


def test_select_is_a_run_with_those_parameters():
    g = helices_and_sheet()
    s = pycvc.find_secondary_structures(app, g)
    t = pycvc.select_secondary_structures(app, s.skeleton, helix_count=1, sheet_count=0,
                                          helix_radius=2.2)
    u = pycvc.find_secondary_structures(app, g, helix_count=1, sheet_count=0, helix_radius=2.2)
    assert len(t.helices) == 1 and len(t.sheets) == 0
    assert t.helices[0].radius == 2.2
    assert t.helices[0].start == u.helices[0].start and t.helices[0].end == u.helices[0].end
    assert t.helix_geometry.num_triangles() == u.helix_geometry.num_triangles() == 400
    # The defaults again: the run's own choice.
    d = pycvc.select_secondary_structures(app, s.skeleton)
    assert [x.length for x in d.helices] == [x.length for x in s.helices]
    assert [x.area for x in d.sheets] == [x.area for x in s.sheets]


def test_keywords_and_params():
    p = pycvc.secondary_params(helix_count=2, sheet_min_area=5.0)
    assert p.helix_count == 2 and p.sheet_min_area == 5.0
    d = pycvc.secondary_params().to_dict()
    assert d["helix_count"] == 20 and d["sheet_count"] == 2 and d["helix_max_width"] == 3.0
    try:
        pycvc.secondary_params(no_such_field=1)
        raise AssertionError("an unknown keyword should raise")
    except TypeError as e:
        assert "helix_count" in str(e), e
    g = helices_and_sheet()
    assert len(pycvc.find_secondary_structures(app, g, p).helices) == 2
    try:
        pycvc.find_secondary_structures(app, g, p, helix_count=1)
        raise AssertionError("params and keywords together should raise")
    except TypeError:
        pass


def test_bad_input_raises_value_error():
    g = pycvc.geometry(app)
    g.add_vertices([0, 0, 0, 1, 0, 0, 0, 1, 0])
    try:
        pycvc.find_secondary_structures(app, g)
        raise AssertionError("three points should raise")
    except ValueError as e:
        assert "3" in str(e), e
    plane = pycvc.geometry(app)
    xyz = []
    for i in range(30):
        xyz += [i % 6, i // 6, 1.0]
    plane.add_vertices(xyz)
    try:
        pycvc.find_secondary_structures(app, plane)
        raise AssertionError("points in one plane should raise")
    except ValueError as e:
        assert "one plane" in str(e), e
    try:
        pycvc.find_secondary_structures(app, sphere(), helix_min_width=4.0, helix_max_width=3.0)
        raise AssertionError("crossed widths should raise")
    except (ValueError, TypeError) as e:
        assert "helix_min_width" in str(e), e
    try:
        pycvc.find_secondary_structures(None, sphere())
        raise AssertionError("no app should raise")
    except ValueError as e:
        assert "app is None" in str(e), e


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
        pycvc.find_secondary_structures(app, sphere(8000, 10.0))
        during = len(ticks) - before
    finally:
        stop.set()
        t.join()
    assert during > 0, "the GIL was held through the call"


def test_the_job_steps_to_the_blocking_result_and_cancels():
    g = helices_and_sheet()
    ref = pycvc.find_secondary_structures(app, g)
    job = pycvc.find_secondary_structures_job(app, g)
    phases, last = [], 0.0
    while not job.step(512):
        assert job.progress() >= last
        last = job.progress()
        if not phases or phases[-1] != job.phase():
            phases.append(job.phase())
    assert "medial axis" in phases and "helices" in phases, phases
    r = job.result()
    assert [x.length for x in r.helices] == [x.length for x in ref.helices]
    assert r.sheet_geometry.num_triangles() == ref.sheet_geometry.num_triangles()
    job = pycvc.find_secondary_structures_job(app, g, helix_count=1)
    for _ in range(20):
        job.step(64)
    job.cancel()
    assert job.step(64) and job.cancelled() and not job.has_result()


def built_without_shewchuk():
    """libcvc without CVC_WITH_SHEWCHUK has no triangulation."""
    try:
        pycvc.find_secondary_structures(app, sphere(40))
    except ValueError as e:
        return "without Shewchuk" in str(e)
    return False


if __name__ == "__main__":
    if built_without_shewchuk():
        print("skipped: libcvc built without Shewchuk's predicates (CVC_WITH_SHEWCHUK)")
        raise SystemExit(0)
    if not os.path.isfile(INPUT):
        print("skipped: tools/volrover-goldens/inputs not found")
        raise SystemExit(0)
    for name, fn in sorted(globals().items()):
        if name.startswith("test_") and callable(fn):
            fn()
            print("ok", name)
