"""pycvc_gl.meshes: the small meshes the example hosts draw with ``Lab.add_mesh``: a box, a car's
body and cabin, and several merged into one. Each is ``(vertices, triangles)``: a flat list of
x, y, z floats and a flat list of vertex indices, three a triangle, wound outward.

    host.lab.add_mesh("post", *box(-0.1, -0.1, 0.1, 0.1, 0.0, 2.0), color=(0.95, 0.8, 0.1))
    host.lab.add_mesh("ghost", *car_mesh(4.84, 2.18, 1.9), color=(0.2, 0.5, 0.9))
"""

from __future__ import annotations


def box(x0, y0, x1, y1, z0, z1):
    """An axis-aligned box from (x0, y0, z0) to (x1, y1, z1)."""
    v = [x0, y0, z0, x1, y0, z0, x1, y1, z0, x0, y1, z0,
         x0, y0, z1, x1, y0, z1, x1, y1, z1, x0, y1, z1]  # fmt: skip
    t = [4, 5, 6, 4, 6, 7, 0, 1, 5, 0, 5, 4, 1, 2, 6, 1, 6, 5, 2, 3, 7, 2, 7, 6, 3, 0, 4, 3, 4, 7]
    return [float(a) for a in v], t


def merge(meshes):
    """Several meshes as one."""
    verts, tris = [], []
    for v, t in meshes:
        b = len(verts) // 3
        verts += v
        tris += [b + k for k in t]
    return verts, tris


def car_mesh(length, width, height):
    """A body and a cabin set back from its nose, +X forward, base at z = 0, centred."""
    hl, hw = 0.5 * length, 0.5 * width
    return merge([box(-hl, -hw, hl, hw, 0.12 * height, 0.55 * height),
                  box(-0.6 * hl, -0.85 * hw, 0.25 * hl, 0.85 * hw, 0.55 * height, height)])  # fmt: skip
