#!/usr/bin/env python3
"""Writes the two inputs world_identity_golden_test's specs name, into this directory (or DIR):

  world_identity_buildings.glb  a tiny building library: four archetypes (a house with a gable
                                roof, a shop, a block, a tower), each a mesh or two named
                                bldg_<id>_<part> as load_building_library groups them, Z up, metres
  world_identity_dem.npy        a tiny elevation model: 33 x 33 int16 samples, two hills and a
                                valley, made with integer arithmetic only

The bytes are a function of this script alone (no timestamps, fixed little-endian layouts), so
running it again gives the same files and the same SHA-256s. Usage:

    python3 world_identity_inputs.py [DIR]
"""

import json
import struct
import sys


def box(x0, y0, z0, x1, y1, z1):
    """A closed box: 8 corners, 12 triangles wound outward."""
    pts = [(x, y, z) for x in (x0, x1) for y in (y0, y1) for z in (z0, z1)]

    def c(ix, iy, iz):
        return ix << 2 | iy << 1 | iz

    quads = [
        (c(0, 0, 0), c(0, 0, 1), c(0, 1, 1), c(0, 1, 0)),  # -x
        (c(1, 0, 0), c(1, 1, 0), c(1, 1, 1), c(1, 0, 1)),  # +x
        (c(0, 0, 0), c(1, 0, 0), c(1, 0, 1), c(0, 0, 1)),  # -y
        (c(0, 1, 0), c(0, 1, 1), c(1, 1, 1), c(1, 1, 0)),  # +y
        (c(0, 0, 0), c(0, 1, 0), c(1, 1, 0), c(1, 0, 0)),  # -z
        (c(0, 0, 1), c(1, 0, 1), c(1, 1, 1), c(0, 1, 1)),  # +z
    ]
    tris = []
    for a, b, d, e in quads:
        tris += [(a, b, d), (a, d, e)]
    return pts, tris


def gable(x0, y0, x1, y1, z0, ridge):
    """A gable roof over [x0, x1] x [y0, y1] from z0, its ridge along x at height ridge."""
    ym = 0.5 * (y0 + y1)
    pts = [(x0, y0, z0), (x1, y0, z0), (x1, y1, z0), (x0, y1, z0), (x0, ym, ridge), (x1, ym, ridge)]
    tris = [(0, 1, 5), (0, 5, 4), (2, 3, 4), (2, 4, 5), (0, 4, 3), (1, 2, 5), (0, 3, 2), (0, 2, 1)]
    return pts, tris


MESHES = [
    ("bldg_000001_walls",) + box(-4.0, -5.0, 0.0, 4.0, 5.0, 6.0),
    ("bldg_000001_roof",) + gable(-4.0, -5.0, 4.0, 5.0, 6.0, 9.0),
    ("bldg_000002_walls",) + box(-6.0, -4.5, 0.0, 6.0, 4.5, 7.5),
    ("bldg_000003_walls",) + box(-8.0, -6.0, 0.0, 8.0, 6.0, 12.0),
    ("bldg_000004_walls",) + box(-3.5, -3.5, 0.0, 3.5, 3.5, 24.0),
]


def glb():
    binary = b""
    accessors, views, meshes, nodes = [], [], [], []
    for name, pts, tris in MESHES:
        pos = b"".join(struct.pack("<3f", *p) for p in pts)
        idx = b"".join(struct.pack("<3I", *t) for t in tris)
        for data, count, kind, ctype in ((pos, len(pts), "VEC3", 5126), (idx, 3 * len(tris), "SCALAR", 5125)):
            views.append({"buffer": 0, "byteOffset": len(binary), "byteLength": len(data)})
            acc = {"bufferView": len(views) - 1, "componentType": ctype, "count": count, "type": kind}
            if kind == "VEC3":
                acc["min"] = [min(p[k] for p in pts) for k in range(3)]
                acc["max"] = [max(p[k] for p in pts) for k in range(3)]
            accessors.append(acc)
            binary += data
        meshes.append({"name": name, "primitives": [{"attributes": {"POSITION": len(accessors) - 2},
                                                      "indices": len(accessors) - 1}]})
        nodes.append({"name": name, "mesh": len(meshes) - 1})
    doc = {"asset": {"version": "2.0", "generator": "world_identity_buildings.py"},
           "scene": 0, "scenes": [{"nodes": list(range(len(nodes)))}], "nodes": nodes,
           "meshes": meshes, "accessors": accessors, "bufferViews": views,
           "buffers": [{"byteLength": len(binary)}]}
    js = json.dumps(doc, separators=(",", ":"), sort_keys=True).encode()
    js += b" " * (-len(js) % 4)
    binary += b"\0" * (-len(binary) % 4)
    chunks = struct.pack("<II", len(js), 0x4E4F534A) + js + struct.pack("<II", len(binary), 0x004E4942) + binary
    return struct.pack("<III", 0x46546C67, 2, 12 + len(chunks)) + chunks


def dem(n=33):
    """Heights in decimetres: two round hills and a valley across, integers throughout."""
    rows = []
    for r in range(n):
        for c in range(n):
            h = 40 * r + 15 * c
            for (hr, hc, peak, rad2) in ((9, 10, 900, 60), (22, 24, 650, 45)):
                d2 = (r - hr) ** 2 + (c - hc) ** 2
                if d2 < rad2:
                    h += peak * (rad2 - d2) // rad2
            if abs(r - c - 3) <= 1:
                h -= 220
            rows.append(h)
    header = "{'descr': '<i2', 'fortran_order': False, 'shape': (%d, %d), }" % (n, n)
    header += " " * (-(10 + len(header) + 1) % 64) + "\n"
    body = b"".join(struct.pack("<h", h) for h in rows)
    return b"\x93NUMPY" + bytes([1, 0]) + struct.pack("<H", len(header)) + header.encode() + body


if __name__ == "__main__":
    out = sys.argv[1] if len(sys.argv) > 1 else "."
    with open(out + "/world_identity_buildings.glb", "wb") as f:
        f.write(glb())
    with open(out + "/world_identity_dem.npy", "wb") as f:
        f.write(dem())
