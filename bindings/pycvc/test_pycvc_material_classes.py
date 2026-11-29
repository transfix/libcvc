"""pycvc's EM material classification (pycvc_material_classes.i, inc/cvc/volume/
material_classes.h; V11b): keywords and the params class, CT roles and role ranges, the labels as a
numpy view, bad input as ValueError, and the resumable job."""
import random

import pycvc

app = pycvc.make_app()


def slabs(means, noise=20.0, n=12, seed=3):
    """A float volume of slabs along x, slab s holding means[s] plus Gaussian noise."""
    rng = random.Random(seed)
    nx = n * len(means)
    vals = []
    for k in range(n):
        for j in range(n):
            for i in range(nx):
                vals.append(means[i // n] + rng.gauss(0.0, noise))
    vol = pycvc.volume(app)
    vol.set_float_grid(vals, nx, n, n, 0, 0, 0, nx - 1, n - 1, n - 1)
    return vol


def test_ct_roles_and_the_labels():
    vol = slabs([-1000.0, -800.0, 40.0, 300.0])
    m = pycvc.classify_materials(vol)
    assert m.roles == "ct"
    assert [r["role"] for r in m.role_ranges] == ["air", "lung", "soft_tissue", "contrast"]
    labels = m.labels_array()
    assert labels.shape == (12, 12, 48) and labels.dtype.name == "uint8"
    # numpy's order is z, y, x: each slab's voxels have its role
    roles = [c["role"] for c in m.classes]
    assert roles[labels[6, 6, 6]] == "air" and roles[labels[6, 6, 42]] == "contrast"
    # role indices are fixed (0 air .. 6 bone), so one palette colours any scan
    role_labels = m.role_labels_array()
    assert role_labels.shape == (12, 12, 48) and role_labels.dtype.name == "uint8"
    assert pycvc.material_role_name(int(role_labels[6, 6, 6])) == "air"
    assert pycvc.material_role_name(int(role_labels[6, 6, 42])) == "contrast"
    assert pycvc.material_role_index("bone") == 6 and pycvc.material_role_count == 7
    assert m.role_labels.xdim() == 48
    assert sum(c["voxels"] for c in m.classes) == 12 * 12 * 48
    assert m.labels.xdim() == 48
    assert len(m.histogram) == 256 and m.iterations >= 1


def test_keywords_params_and_forced_classes():
    vol = slabs([100.0, 400.0, 700.0])
    m = pycvc.classify_materials(vol, classes=3, roles="none", mixing="global")
    assert len(m.classes) == 3 and m.roles == "" and m.role_labels is None
    means = [c["mean"] for c in m.classes]
    assert abs(means[1] - 400.0) < 15.0
    p = pycvc.material_params(classes=3)
    p.set_text("roles", "none")
    assert p.validate() == []
    m2 = pycvc.classify_materials(vol, p)
    assert len(m2.classes) == 3


def test_bad_input_raises():
    vol = slabs([0.0, 100.0])
    try:
        pycvc.classify_materials(vol, bins=4)
    except ValueError as e:
        assert "bins" in str(e)
    else:
        raise AssertionError("bins=4 was accepted")
    try:
        pycvc.classify_materials(vol, no_such_field=1)
    except TypeError:
        pass
    else:
        raise AssertionError("an unknown keyword was accepted")


def test_the_job():
    vol = slabs([-1000.0, 40.0, 300.0])
    job = pycvc.material_job(vol, classes=3)
    steps = 0
    while not job.step(2000):
        steps += 1
    assert steps > 3
    m = job.result()
    assert len(m.classes) == 3
    assert m.class_at(300.0) == 2


if __name__ == "__main__":
    test_ct_roles_and_the_labels()
    test_keywords_params_and_forced_classes()
    test_bad_input_raises()
    test_the_job()
    print("ok")
