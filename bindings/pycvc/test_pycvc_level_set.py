"""pycvc.level_set_segmentation, level_set_params and level_set_job (pycvc_level_set.i,
pycvc_jobs.i): the level-set segmentations' Python rows (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md
§2.4, V6): a ball in noise in each mode; the legacy's own functions (tools/volrover-goldens);
keywords and the parameter table; a bad input's ValueError; another Python thread running during the
call (the GIL released); and a job's steps, cancel and the app it keeps alive."""

import gc
import json
import os
import threading

import numpy as np

import pycvc

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.join(HERE, "..", "..")
GOLDENS = os.path.join(REPO, "src", "cvc", "tests", "data", "volrover-goldens", "levelset")

app = pycvc.make_app()
SMALL = {"init_radius": 4, "init_band": 2, "init_gap": 3}


def ball(n=24, r=7.0):
    """20 with a ball of 200 about its middle, in noise: the volume, and the ball as a mask."""
    c = (n - 1) / 2.0
    z, y, x = np.mgrid[0:n, 0:n, 0:n]
    inside = (x - c) ** 2 + (y - c) ** 2 + (z - c) ** 2 < r * r
    noise = np.random.RandomState(3).rand(n, n, n) * 30.0
    values = np.where(inside, 200.0, 20.0) + noise
    return volume_of(values.astype(np.float32)), inside


def volume_of(values, owner=None):
    """A float volume of an [z][y][x] array."""
    nz, ny, nx = values.shape
    v = pycvc.volume(owner or app)
    v.set_float_grid(values.astype(float).ravel().tolist(), nx, ny, nz, 0, 0, 0,
                     nx - 1, ny - 1, nz - 1)
    return v


def grid(vol):
    return np.asarray(vol.grid()).copy()


def raises(kind, text, f):
    try:
        f()
    except kind as e:
        assert text in str(e), "%r is not in %r" % (text, str(e))
        return
    raise AssertionError("nothing raised")


def test_a_ball_in_noise():
    v, inside = ball()
    for mode in ("two_phase", "higher_order"):
        r = pycvc.level_set_segmentation(app, v, mode=mode, iterations=12, **SMALL)
        assert r.mode == mode and r.iterations == 12 and len(r.fields) == 1, r
        labels, phi = r.labels_array(), grid(r.fields[0])
        assert labels.dtype == np.uint8 and set(np.unique(labels)) == {0, 1}
        assert r.labels.xdim() == 24
        assert ((phi >= 0) == (labels == 1)).all()
        middle = labels[12, 12, 12]
        assert ((labels == middle) == inside).all()
        assert sum(r.counts) == labels.size and r.counts[middle] == inside.sum()
        assert abs(r.means[middle] - 215.0) < 3.0 and abs(r.means[1 - middle] - 35.0) < 3.0
        assert mode in repr(r)
    r = pycvc.level_set_segmentation(app, v, mode="multiphase", functions=2, iterations=3, **SMALL)
    assert len(r.fields) == 2 and len(r.counts) == 4 and sum(r.counts) == 24 ** 3
    f0, f1 = (grid(f) >= 0 for f in r.fields)
    assert (r.labels_array() == 2 * f0 + f1).all()


def test_the_functions_are_volume_rovers():
    """The legacy's functions, by level_set_test's rule (bit for bit with the same C library)."""
    for case in ("two_phase", "multiphase_2"):
        with open(os.path.join(GOLDENS, case + ".json")) as f:
            meta = json.load(f)
        with open(os.path.join(REPO, meta["input"]), "rb") as f:
            values = np.frombuffer(f.read(), dtype=np.uint8).reshape(meta["dims"])
        with open(os.path.join(GOLDENS, case + ".f32"), "rb") as f:
            want = np.frombuffer(f.read(), dtype="<f4")
        r = pycvc.level_set_segmentation(app, volume_of(values), volrover_quirks=True,
                                         **meta["parameters"])
        got = np.concatenate([grid(f).ravel() for f in r.fields])
        apart = np.abs(got - want)
        assert (apart > 1e-2).mean() <= 0.01 and apart.max() <= 1.0, (case, apart.max())
        assert [int((grid(f) >= 0).sum()) for f in r.fields] == meta["inside"], case


def test_parameters():
    p = pycvc.level_set_params()
    assert p.iterations == 15 and abs(p.mu - 32.5125) < 1e-12 and p.functions == 3
    p = pycvc.level_set_params(functions=2)
    p.set_text("mode", "multiphase")
    assert p.get_text("mode") == "multiphase" and p.to_dict()["functions"] == 2
    try:
        pycvc.level_set_params(step=1)
        raise AssertionError("an unknown keyword should raise")
    except TypeError as e:
        assert "iterations" in str(e), e  # the valid keywords are listed
    v, _ = ball()
    raises(ValueError, "functions", lambda: pycvc.level_set_segmentation(app, v, functions=9))
    raises(ValueError, "init_radius", lambda: pycvc.level_set_segmentation(app, v, init_radius=40))
    raises(ValueError, "value", lambda: pycvc.level_set_segmentation(
        app, volume_of(np.ones((24, 24, 24), np.float32)), **SMALL))


def test_another_thread_runs_meanwhile():
    v, _ = ball(40, 12.0)
    ticks, done = [0], threading.Event()

    def count():
        while not done.is_set():
            ticks[0] += 1

    t = threading.Thread(target=count)
    t.start()
    try:
        before = ticks[0]
        pycvc.level_set_segmentation(app, v, iterations=6, **SMALL)
        during = ticks[0] - before
    finally:
        done.set()
        t.join()
    assert during > 100, during


def test_a_job():
    v, _ = ball()
    want = pycvc.level_set_segmentation(app, v, iterations=4, **SMALL)
    job = pycvc.level_set_job(app, v, iterations=4, **SMALL)
    phases, last = set(), 0.0
    while not job.step(100):
        phases.add(job.phase())
        assert last <= job.progress() <= 1.0
        last = job.progress()
    r = job.result()
    assert {"reinitialising", "evolving"} <= phases, phases
    assert (r.labels_array() == want.labels_array()).all()
    assert (grid(r.fields[0]) == grid(want.fields[0])).all()
    stopped = pycvc.level_set_job(app, v, iterations=5000, **SMALL)
    assert not stopped.step(100)
    stopped.cancel()
    assert stopped.step(100) and stopped.cancelled() and not stopped.has_result()


def test_a_job_keeps_its_app():
    """The job holds its app: the one Python made can go first."""
    own = pycvc.make_app()
    cube = np.zeros((24, 24, 24))
    cube[6:18, 6:18, 6:18] = 1.0
    v = volume_of(cube, own)
    job = pycvc.level_set_job(own, v, iterations=2, **SMALL)
    del own, v
    gc.collect()
    while not job.step(4096):
        pass
    assert sum(job.result().counts) == 24 ** 3


if __name__ == "__main__":
    for name, f in sorted(globals().items()):
        if name.startswith("test_") and callable(f):
            f()
            print("ok", name)
