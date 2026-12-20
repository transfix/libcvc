"""pycvc.hls_surface, hls_surface_params and hls_surface_job (pycvc_hls_surface.i, pycvc_jobs.i):
the HLevelSet port's Python rows (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V4): a point
cloud's and a molecule's surface as a volume, against the legacy goldens the C++ test checks
(tools/volrover-goldens, tools/texmol-goldens); keywords and the parameter table; a bad input's
ValueError; another Python thread running during the call (the GIL released); and a job's steps,
cancel and the app it keeps alive."""

import gc
import json
import math
import os
import threading
import time

import numpy as np

import pycvc

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.join(HERE, "..", "..")
GRL = os.path.join(REPO, "examples", "data", "molecules", "1grl.pdb")
VOLROVER = os.path.join(REPO, "src", "cvc", "tests", "data", "volrover-goldens", "hls")
TEXMOL = os.path.join(REPO, "src", "cvc", "tests", "data", "texmol-goldens", "hls")

app = pycvc.make_app()


def sphere(n=500, r=5.0):
    """n points on a sphere (a Fibonacci spiral, a little off its lattice), as [x, y, z, ...]."""
    golden = math.pi * (3.0 - math.sqrt(5.0))
    xyz = []
    for i in range(n):
        z = 1.0 - 2.0 * (i + 0.5) / n
        s = math.sqrt(1.0 - z * z)
        a = golden * i + 0.1 * math.sin(7.0 * i)
        xyz += [r * s * math.cos(a), r * s * math.sin(a), r * z]
    return xyz


def geometry(xyz):
    g = pycvc.geometry(app)
    g.add_vertices(xyz)
    return g


def grid(vol):
    return np.asarray(vol.grid(), dtype=np.float32).copy()


def texmol_1grl():
    """1GRL as TexMol's parser read it (an atom its table lacks gets radius 1)."""
    return pycvc.read_molecule(app, GRL, unknown_radius=1.0)


def legacy_field(directory, case):
    """A golden's field, x fastest as the legacy wrote it, and its dims."""
    with open(os.path.join(directory, case + ".json")) as f:
        meta = json.load(f)
    dims = meta["dims"]
    with open(os.path.join(directory, case + ".f32"), "rb") as f:
        values = np.frombuffer(f.read(), dtype="<f4")
    return values, dims, meta


def test_a_sphere_of_points():
    r = pycvc.hls_surface(app, geometry(sphere()), edge_length=0.8, max_dim=24)
    assert r.source == "points" and r.inputs == 500 and r.iterations == 1, r
    f = r.field
    assert min(f.XDim(), f.YDim(), f.ZDim()) > 8 and max(f.XDim(), f.YDim(), f.ZDim()) <= 24
    v = grid(f)
    assert 0.0 <= v.min() < r.isovalue < v.max() <= 1.0, (v.min(), r.isovalue, v.max())
    assert "points" in repr(r)


def golden_points(meta):
    xyz = []
    with open(os.path.join(REPO, meta["input"])) as f:
        for line in f:
            t = line.split()
            if len(t) >= 3:
                xyz += [float(t[0]), float(t[1]), float(t[2])]
    return geometry(xyz)


def test_the_points_method_is_volume_rovers():
    """The ellipsoid golden (the dialog scheme) and the torus's (MMHLS's multi_domain, its enum
    and lists as keywords' text): their points, their parameters, and the field within the C++
    test's tolerance (bit for bit where the legacy was built by the same compiler)."""
    for case in ("ellipsoid", "torus_md"):
        want, dims, meta = legacy_field(VOLROVER, case)
        p = meta["parameters"]
        keywords = {"iterations": p["iterations"], "edge_length": p["edge_length"],
                    "volrover_quirks": True}
        if p["scheme"] == "dialog":
            keywords["max_dim"] = p["max_dim"]
        else:
            keywords.update(scheme=p["scheme"], box=json.dumps(p["box"]),
                            dims=json.dumps(p["dims"]))
        r = pycvc.hls_surface(app, golden_points(meta), **keywords)
        f = r.field
        assert [f.XDim(), f.YDim(), f.ZDim()] == dims, (case, [f.XDim(), f.YDim(), f.ZDim()])
        # grid() is indexed [z][y][x]; the golden is x fastest, the same order flattened.
        got = np.asarray(f.grid(), dtype=np.float32).reshape(-1)
        assert np.abs(got - want).max() <= 1e-4, case  # across libms (hls_surface_test)
        if "isovalue" in meta:
            assert abs(r.isovalue - meta["isovalue"]) <= 1e-4, (case, r.isovalue)


def test_a_molecules_atoms_are_texmols():
    want, dims, meta = legacy_field(TEXMOL, "1grl_hls48")
    m = texmol_1grl()
    r = pycvc.hls_surface(app, m, dim=meta["dims"][0], iterations=meta["iterations"],
                          weight=meta["weight"])
    assert r.source == "atoms" and r.inputs == len(m.atoms) == 4186, r
    assert r.isovalue == -1.4
    got = np.asarray(r.field.grid(), dtype=np.float32).reshape(-1)
    assert np.abs(got - want).max() <= 1e-4


def test_keywords_and_params():
    p = pycvc.hls_surface_params(iterations=2, edge_length=0.5, max_dim=32)
    assert p.iterations == 2 and abs(p.edge_length - 0.5) < 1e-15
    d = p.to_dict()
    assert d["max_dim"] == 32 and d["volrover_quirks"] is False, d
    assert p.get_text("scheme") == "dialog"
    p.set_text("scheme", "multi_domain")
    p.set_text("box", "[-6, -6, -2.4, 6, 6, 2.4]")
    p.set_text("dims", "[31, 31, 13]")
    assert p.get_text("scheme") == "multi_domain" and list(p.dims) == [31, 31, 13]
    q = pycvc.hls_surface_params(scheme=pycvc.hls_scheme_multi_domain)
    assert q.get_text("scheme") == "multi_domain"
    assert pycvc.hls_surface_params().dim == 64
    try:
        pycvc.hls_surface_params(no_such_field=1)
        raise AssertionError("an unknown keyword should raise")
    except TypeError as e:
        assert "edge_length" in str(e), e  # the valid keywords are listed
    g = geometry(sphere())
    r1 = pycvc.hls_surface(app, g, edge_length=0.8, max_dim=24)
    r2 = pycvc.hls_surface(app, g, pycvc.hls_surface_params(edge_length=0.8, max_dim=24))
    assert np.array_equal(grid(r1.field), grid(r2.field))
    try:
        pycvc.hls_surface(app, g, p, max_dim=24)
        raise AssertionError("params and keywords together should raise")
    except TypeError:
        pass


def test_bad_input_raises_value_error():
    try:
        pycvc.hls_surface(app, pycvc.geometry(app))
        raise AssertionError("no points should raise")
    except ValueError as e:
        assert "no points" in str(e), e
    ring = []
    for i in range(40):
        ring += [math.cos(i * 0.157), math.sin(i * 0.157), 0.0]
    try:
        pycvc.hls_surface(app, geometry(ring))
        raise AssertionError("a flat cloud should raise")
    except ValueError as e:
        assert "the points" in str(e), e
    try:
        pycvc.hls_surface(app, geometry(sphere()), max_dim=5)
        raise AssertionError("a parameter out of range should raise")
    except (ValueError, TypeError) as e:
        assert "max_dim" in str(e), e
    try:
        pycvc.hls_surface(None, geometry(sphere()))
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
        pycvc.hls_surface(app, geometry(sphere(4000, 10.0)), edge_length=0.5, max_dim=96)
        during = len(ticks) - before
    finally:
        stop.set()
        t.join()
    assert during > 0, "the GIL was held through the call"


def test_the_job_steps_to_the_blocking_result_and_cancels():
    g = geometry(sphere())
    ref = pycvc.hls_surface(app, g, edge_length=0.8, max_dim=24)
    job = pycvc.hls_surface_job(app, g, edge_length=0.8, max_dim=24)
    phases, last = [], 0.0
    while not job.step(64):
        assert job.progress() >= last
        last = job.progress()
        if not phases or phases[-1] != job.phase():
            phases.append(job.phase())
    assert "distance" in phases and "flow" in phases, phases
    r = job.result()
    assert np.array_equal(grid(r.field), grid(ref.field)) and r.isovalue == ref.isovalue
    m = texmol_1grl()
    job = pycvc.hls_surface_job(app, m, dim=16, iterations=1)
    assert np.array_equal(grid(job.run(budget=256).field),
                          grid(pycvc.hls_surface(app, m, dim=16, iterations=1).field))
    job = pycvc.hls_surface_job(app, g, edge_length=0.8, max_dim=64)
    for _ in range(20):
        job.step(16)
    job.cancel()
    assert job.step(16) and job.cancelled() and not job.has_result()

    # A job keeps its app: none other holds it here.
    def job_of_its_own_app():
        own = pycvc.make_app()
        return pycvc.hls_surface_job(own, g, edge_length=0.8, max_dim=24)

    job = job_of_its_own_app()
    gc.collect()
    assert np.array_equal(grid(job.run().field), grid(ref.field))


if __name__ == "__main__":
    for name, fn in sorted(globals().items()):
        if name.startswith("test_") and callable(fn):
            fn()
            print("ok", name)
