#!/usr/bin/env python3
"""A synthetic chest CT angiogram, for running legacy PEDetection without patient data.

It is a cartoon, not anatomy: an elliptic body of fat and muscle, a spine, two lungs, a heart full
of contrast, a pulmonary trunk that splits into left and right arteries, each branching twice into
the lung, an aorta, and one clot (a soft-tissue plug) in the right artery's first branch. Values are
Hounsfield units with Gaussian noise. It writes the scan as run_pedetection.py's `prepare` writes a real one, and
a label volume:

  <out>.rawiv         the scan (uchar, (HU + 1024) / 16, head at z = 0, as `prepare` writes it)
  <out>.labels.u8     0 background, 1 lung, 2 heart blood, 3 artery, 4 clot, 5 aorta, 6 bone
                      (uint8, x fastest)
  <out>.json          the dimensions, spacing and the clot's centre, in voxels

    python3 tools/pedetection-goldens/make_phantom.py OUT [--dims 512 512 120] [--seed 1]

Part of tools/pedetection-goldens (README.md). Research code; not for clinical use.
"""

import argparse
import json
import os
import sys

import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from run_pedetection import write_rawiv_from_hu  # noqa: E402


def tube(shape, p0, p1, r):
    """A capsule from p0 to p1 (voxels, x y z) of radius r: a boolean volume (z, y, x)."""
    z, y, x = np.ogrid[: shape[0], : shape[1], : shape[2]]
    p0 = np.asarray(p0, float)
    p1 = np.asarray(p1, float)
    lo = np.floor(np.minimum(p0, p1) - r - 1).astype(int)
    hi = np.ceil(np.maximum(p0, p1) + r + 2).astype(int)
    lo = np.maximum(lo, 0)
    hi = np.minimum(hi, [shape[2], shape[1], shape[0]])
    out = np.zeros(shape, bool)
    xs, ys, zs = (np.arange(lo[i], hi[i]) for i in range(3))
    X, Y, Z = np.meshgrid(xs, ys, zs, indexing="xy")
    P = np.stack([X, Y, Z], -1).astype(float)
    d = p1 - p0
    L2 = max(float(d @ d), 1e-9)
    t = np.clip(((P - p0) @ d) / L2, 0, 1)
    near = p0 + t[..., None] * d
    inside = ((P - near) ** 2).sum(-1) <= r * r
    # meshgrid "xy" gives (y, x, z); put it back to (z, y, x)
    out[lo[2] : hi[2], lo[1] : hi[1], lo[0] : hi[0]] = inside.transpose(2, 0, 1)
    return out


def ellipsoid(shape, c, r):
    z, y, x = np.ogrid[: shape[0], : shape[1], : shape[2]]
    return ((x - c[0]) / r[0]) ** 2 + ((y - c[1]) / r[1]) ** 2 + ((z - c[2]) / r[2]) ** 2 <= 1.0


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("out", help="output prefix")
    ap.add_argument("--dims", type=int, nargs=3, default=[512, 512, 120], metavar=("X", "Y", "Z"))
    ap.add_argument("--spacing", type=float, nargs=3, default=[0.7, 0.7, 1.25])
    ap.add_argument("--seed", type=int, default=1)
    args = ap.parse_args()
    nx, ny, nz = args.dims
    shape = (nz, ny, nx)
    sx = nx / 512.0  # the layout is drawn for 512 x 512 and scaled
    cz = nz / 2.0
    s = lambda v: v * sx  # noqa: E731

    hu = np.full(shape, -1000.0, np.float32)
    labels = np.zeros(shape, np.uint8)
    body = ellipsoid(shape, (nx / 2, ny / 2, cz), (s(220), s(160), nz * 10))
    hu[body] = -100.0  # fat
    inner = ellipsoid(shape, (nx / 2, ny / 2, cz), (s(200), s(142), nz * 10))
    hu[inner] = 45.0  # muscle and mediastinum
    lungs = []
    for side in (-1, 1):
        lung = ellipsoid(shape, (nx / 2 + side * s(95), ny / 2 - s(5), cz), (s(80), s(105), nz * 0.62))
        hu[lung] = -850.0
        labels[lung] = 1
        lungs.append(lung)
    spine = tube(shape, (nx / 2, ny / 2 + s(115), 0), (nx / 2, ny / 2 + s(115), nz - 1), s(22))
    hu[spine] = 700.0
    labels[spine] = 6
    aorta = tube(shape, (nx / 2 + s(25), ny / 2 + s(75), 0), (nx / 2 + s(25), ny / 2 + s(75), nz - 1), s(13))
    hu[aorta] = 320.0
    labels[aorta] = 5
    heart = ellipsoid(shape, (nx / 2 - s(5), ny / 2 - s(40), nz * 0.25), (s(55), s(45), nz * 0.25))
    wall = ellipsoid(shape, (nx / 2 - s(5), ny / 2 - s(40), nz * 0.25), (s(62), s(52), nz * 0.29))
    hu[wall & ~heart] = 50.0
    hu[heart] = 330.0
    labels[heart] = 2

    # The arteries: trunk up from the heart, then left and right, each branching twice.
    arteries = np.zeros(shape, bool)
    trunk_top = (nx / 2, ny / 2 - s(30), nz * 0.55)
    segs = [((nx / 2 - s(5), ny / 2 - s(40), nz * 0.35), trunk_top, s(12))]
    clot_seg = None
    for side in (-1, 1):
        hilum = (nx / 2 + side * s(70), ny / 2 - s(15), nz * 0.58)
        segs.append((trunk_top, hilum, s(9)))
        for up in (-1, 1):
            b1 = (nx / 2 + side * s(105), ny / 2 - s(15) + up * s(30), nz * (0.58 + up * 0.18))
            segs.append((hilum, b1, s(6)))
            if side == 1 and up == -1:
                clot_seg = (hilum, b1, s(6))
            for k in (-1, 1):
                b2 = (b1[0] + side * s(30), b1[1] + k * s(25), b1[2] + up * nz * 0.08)
                segs.append((b1, b2, s(3.5)))
                for m in (-1, 1):
                    b3 = (b2[0] + side * s(18), b2[1] + m * s(16), b2[2] + up * nz * 0.04)
                    segs.append((b2, b3, s(2)))
    for p0, p1, r in segs:
        arteries |= tube(shape, p0, p1, r)
    hu[arteries] = 330.0
    labels[arteries] = 3

    # The clot: a plug that fills most of the lumen, a third of the way down the branch.
    p0, p1, r = clot_seg
    p0, p1 = np.asarray(p0), np.asarray(p1)
    c0 = p0 + 0.30 * (p1 - p0)
    c1 = p0 + 0.55 * (p1 - p0)
    clot = tube(shape, c0, c1, r * 0.8) & arteries
    hu[clot] = 40.0
    labels[clot] = 4

    rng = np.random.default_rng(args.seed)
    hu += rng.normal(0.0, 18.0, shape).astype(np.float32)
    # a light 3-tap blur along each axis, so edges are not perfectly sharp
    for ax in range(3):
        hu = (np.roll(hu, 1, ax) + 2 * hu + np.roll(hu, -1, ax)) / 4.0

    # Drawn feet first (the heart at low z); the legacy code takes z = 0 as the head.
    hu = hu[::-1]
    labels = np.ascontiguousarray(labels[::-1])
    write_rawiv_from_hu(args.out + ".rawiv", hu, args.spacing)
    span = args.spacing
    labels.tofile(args.out + ".labels.u8")
    c = (c0 + c1) / 2
    c[2] = nz - 1 - c[2]
    with open(args.out + ".json", "w", newline="\n") as f:
        json.dump({"dims": args.dims, "spacing": span, "seed": args.seed,
                   "clot_center_xyz": [round(float(v), 1) for v in c],
                   "clot_voxels": int(clot.sum()), "artery_voxels": int(arteries.sum()),
                   "labels": {"1": "lung", "2": "heart blood", "3": "artery", "4": "clot",
                              "5": "aorta", "6": "bone"}}, f, indent=2)
        f.write("\n")
    print("wrote %s.rawiv (%d x %d x %d), clot %d voxels" % (args.out, nx, ny, nz, int(clot.sum())))


if __name__ == "__main__":
    main()
