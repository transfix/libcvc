#!/usr/bin/env python3
"""Make (or check) cvc::mol's T1 goldens from TexMol's own PDB parser and GOABlur.

docs/roadmap/TEXMOL-F2DOCK-ARISRV-ROADMAP.md §1 item 5: each TexMol port is checked against its
TexMol original. This script:

  1. fetches transfix/TexMol at the sha in texmol.sha (only the directories the parser and GOABlur
     need), or uses --texmol DIR;
  2. builds blur_legacy and parser_legacy with this directory's CMakeLists.txt (never part of
     libcvc's build);
  3. runs blur_legacy on each case below (PDB 1GRL, and for charges from a PQR file, chain N of
     the ribosome 1PNX), and parser_legacy once, on examples/data/molecules/1grl.pdb;
  4. writes the goldens to src/cvc/tests/data/texmol-goldens/blur/ (or --out) and .../parser/ (or
     --parser-out), or, with --check, makes them in a scratch directory and compares them with
     what is committed.

The goldens:
  1grl.atoms.txt        the atoms TexMol's parser read, in its order (x y z radius, %.9g); the same
                        for every 1GRL case, so written once (1pnx_n.atoms.txt for the PQR's)
  <case>.f32            the density (float32 little-endian, x fastest)
  <case>.rgb            with colour, the grid's colours (red, green, blue a byte each, x fastest)
  <case>.grid.txt       the grid's dims, then its box's min and max (%.9g)
  <case>.json           the case, the TexMol sha, the platform and the files' SHA-256
  ses/<case>.f32        SkinRegion2's solvent-excluded surface field (ses_driver.cpp), with its
                        .grid.txt and .json
  f2d/1pnx_n.xyz        the points F2DGenerator reads (an interior or exterior point a line),
                        made from 1pnx_n.pqr by points_for_f2d() below
  f2d/1pnx_n_<role>.f2d F2DGenerator's F2Dock input for the receptor and the ligand
                        (f2d_driver.cpp), with the _f2d.pqr it writes beside it and a .json
  parser/1grl.tree.txt  the parser's group tree, a line a group, each residue with its phi and psi
                        (parser_driver.cpp), and 1grl.tree.json beside it
  skin/<case>.xyz       SkinGenerator's points from 1pnx_n.pqr and a surface made from it by
                        mesh_for_skin() below (skin_driver.cpp's mesh mode)
  skin/<case>.txt       AtomPopulator's grid, boundary cells and skin from 1pnx_n.pqr, its rand()
                        the port's generator (skin_driver.cpp's grid mode)
  skin/1pnx_n.json      the cases, the TexMol sha, the platform and the files' SHA-256
  hls/<case>.f32        HLevelSet's higher-order level set function of 1GRL's atoms
                        (hls_driver.cpp), with its .grid.txt and a .json; the atoms it read must be
                        1grl.atoms.txt's, in order, or the run fails; --check compares the field to
                        within HLS_TOLERANCE (absolute)

--check compares the atoms, grids, tree and skins exactly, each density to within 1e-5 relative,
each torsion to within 1e-6 and the colours at all but 0.1% of the points, since a compiler may
round a float sum, an exp or an acos differently.

    python3 tools/texmol-goldens/make_goldens.py            # write the goldens
    python3 tools/texmol-goldens/make_goldens.py --check    # they must not change

Needs git, cmake (with a C++ compiler; Ninja when it is on PATH) and Python 3.8+.
"""

import argparse
import array
import hashlib
import json
import os
import platform
import shutil
import stat
import struct
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
TEXMOL_URL = "https://github.com/transfix/TexMol.git"
SPARSE = ["inc/PDBParser", "src/PDBParser", "inc/Blurmaps", "src/Blurmaps", "inc/Utility",
          "inc/GOAFileTypes", "src/GOAFileTypes", "src/DPG",
          "src/Utility", "inc/UsefulMath", "src/UsefulMath", "inc/SimpleVolumeData",
          "src/SimpleVolumeData", "inc/DPG", "inc/ByteOrder", "src/ByteOrder", "inc/ColorManager",
          "src/ColorManager", "inc/TexMol", "inc/SphericalPatchIntersections",
          "src/SphericalPatchIntersections", "inc/HLevelSet", "src/HLevelSet/HLevelSet_SES.cpp",
          "inc/LBIE_lib/normalspline.h", "src/LBIE_lib/normalspline.cpp",
          "inc/Pocket", "src/Pocket", "inc/Geometry", "src/Geometry",
          "inc/GeometryFileTypes", "src/GeometryFileTypes", "inc/VolumeFileTypes",
          "src/VolumeFileTypes", "inc/Contouring", "src/Contouring",
          "inc/SignDistanceFunction_v2", "src/SignDistanceFunction_v2",
          "inc/Curvatures", "src/Curvatures", "inc/ColorSurfaceByFunction",
          "src/ColorSurfaceByFunction"]
MOLECULES = os.path.join(REPO, "examples", "data", "molecules")
PDB = os.path.join(MOLECULES, "1grl.pdb")
# name: (input, resolution in Å, blobbiness, blur_legacy's further arguments)
CASES = {
    "1grl_r1.5": ("1grl.pdb", 1.5, -2.3442, []),  # TexMol's default blobbiness
    "1grl_coarse": ("1grl.pdb", 2.0, -0.5, []),   # a low-resolution map, the skeleton demo's kind
    # T1 part 2: the other densities, an explicit box, and charges and colours from a PQR file.
    "1grl_atom_hydro": ("1grl.pdb", 2.0, -2.3442, ["atom_hydro"]),
    "1grl_residue_hydro": ("1grl.pdb", 2.0, -2.3442, ["residue_hydro"]),
    "1grl_charge": ("1grl.pdb", 2.0, -2.3442, ["charge"]),
    "1grl_box": ("1grl.pdb", 2.0, -2.3442, ["--box", "-20", "-20", "-60", "30", "30", "0"]),
    "1pnx_n_charge": ("1pnx_n.pqr", 1.5, -2.3442, ["charge"]),
    "1pnx_n_colors": ("1pnx_n.pqr", 1.5, -2.3442, ["--colors"]),
}
# The SES field (ses_legacy): name: (grid points a side, probe radius in Å, depth)
SES_CASES = {
    "1grl_ses48": (48, 1.4, 3),  # TexMol's probe and depth
}
# HLevelSet (hls_legacy): name: (grid points a side, iterations, weight)
HLS_CASES = {
    "1grl_hls48": (48, 2, 1e-5),  # TexMol's iterations and weight (MainWindow.cpp:1969)
}
# The largest difference --check allows between a made and a committed HLevelSet function (it lies
# within +-4.4): another libm's expf may round a last bit differently, and the flow carries it on.
HLS_TOLERANCE = 1e-4
# F2D generation (f2d_legacy): the roles, a skin atom radius of 1.1 Å (molsurf's default).
F2D_ROLES = ("receptor", "ligand")
F2D_SKIN_RADIUS = 1.1
# Skin points (skin_legacy), on 1pnx_n.pqr. From a surface (mesh_for_skin's): name: (probe radius,
# band width, clash distance), in Å. From a grid: name: (grid points along x, y, z, probe radius,
# the shuffle's seed).
SKIN_MESH_CASES = {
    "1pnx_n_mesh": (1.1, 0.6, 1.1),  # F2Dock's server's (molsurf -populateSASUsingMesh)
    "1pnx_n_mesh_wide": (1.4, 0.0, 2.0),
}
SKIN_GRID_CASES = {  # grids fine enough that a skin point's window reaches the next cells
    "1pnx_n_grid64": ((64, 64, 64), 1.4, 1),
    "1pnx_n_grid_uneven": ((56, 72, 96), 1.4, 7),  # each axis its own size
}
# mesh_for_skin's directions, in order: the axes, then the cube's corners, halved.
SKIN_DIRECTIONS = [(1, 0, 0), (-1, 0, 0), (0, 1, 0), (0, -1, 0), (0, 0, 1), (0, 0, -1)] + [
    (sx * 0.5, sy * 0.5, sz * 0.5) for sx in (1, -1) for sy in (1, -1) for sz in (1, -1)]
FUNCTIONS = {"atom_hydro": "per-atom hydrophobicity", "residue_hydro": "per-residue hydrophobicity",
             "charge": "charge (ELECTROSTATIC_POTENTIAL)"}
# Pockets (pocket_legacy): case: (the surface's name, grid points a side, the closing's distance in
# Å, whether V1 is kept). The surfaces are this file's own (write_surface): a molecule's own
# surface runs to tens of thousands of triangles, too much to keep in the repo, and what Pocket's
# chain is checked on here is the closing, not the surfacing (cvc::mol::ses and cvc::mol::surface
# have their own goldens above). `ico25` is one 25 Å ball, `pair` two of them with a 4 Å gap --
# a cleft a closing bridges, with a pocket in it.
#
# d40 is what TexMol's GUI ran (MainWindow.cpp:1772, "god knows what this is"); at that distance the
# 1.5 level set of its field stands R + 2 * 40 + 1.5 Å out, far outside a box twice the surface's
# extent, so the legacy found no triangles at all -- itself worth a golden. d4 is the distance this
# port defaults to, where the legacy chain does give a mesh: one that wraps the ball, which is the
# sign error's own signature.
# A 65^3 field is a megabyte, so V1 -- libcvc's own copy of DistanceTransform, which the chain's
# other steps run on -- is kept for one case only, the one whose grid its growth rule moves; the
# cleft's case runs at 33 points, where its 52 triangles are a few.
POCKET_CASES = {
    "ico25_d40_65": ("ico25", 65, 40.0, True),
    "ico25_d4_65": ("ico25", 65, 4.0, False),
    "pair_d4_33": ("pair", 33, 4.0, False),
}
# The largest difference --check allows between a made and a committed pocket field, in Å: a
# distance transform is a minimum over triangles, so another libm's sqrt shows up directly, without
# the accumulation HLevelSet's flow has.
POCKET_TOLERANCE = 1e-4
# Curvature and charge (curvature_legacy): the atoms and the points are this file's own
# (write_curvature_input), four atoms with charges and a ball of points around them -- a molecule's
# own surface would be tens of thousands of points, and what is checked here is the arithmetic at a
# point, not the surfacing. The numbers are TexMol's Curvatures (SumOfGaussiansCurvature) and its
# ColorSurfaceByCharge, both modes, over one input.
#
# blobbiness, divisions and maxerr are TexMol's own: -2.3442 is Grant and Pickup's (what
# BlurMapsDataManager passed), 32 divisions and 1e-6 the curvature dialog's. The reach is 5 Å, not
# molsurf's 12.5: at 12.5 every atom of a case this size is within reach of every point, so the
# average would be one number everywhere and the filter would go untested.
CURVATURE_CASE = {"blobbiness": -2.3442, "divisions": 32, "maxerr": 1e-6, "distance": 5.0}
# H and K run to a few tenths per Å, so this is the float printing, not the arithmetic; the charges
# come back out of the colours the library wrote with "%lf", which holds six decimals.
# What curvature_legacy writes beside its prefix, and what is kept of it.
# What is kept of what curvature_legacy writes beside its prefix. Its .k1.f32 and .k2.f32, the
# principal directions it solves the shape matrix for, are not: the port gives k1 and k2 as numbers
# out of H and K, TexMol's curvature glyphs being the one thing that wanted their directions. They
# stay in the driver's scratch directory, which the .json lists.
CURVATURE_FILES = (".handk.f32", ".normals.f32", ".q0.f32", ".q1.f32", ".atoms.txt",
                   ".counts.txt")
CURVATURE_TOLERANCE = 1e-5
# The charges are read back out of colours the legacy printed with "%lf" and then doubled, so a
# value carries 2e-6 of the legacy's own rounding and the last digit can differ by one between the
# platform the goldens were made on and the one checking them: 1e-5 is a few of those, and the
# values themselves run to tenths and more.
CHARGE_TOLERANCE = 1e-5
# And how far the shell's and the pockets' counts may be off (a fraction): the contourer works on a
# 256-level copy of the field, so a point sitting on a level's edge can fall either way on another
# machine and a triangle or two with it. An empty mesh has to stay empty.
POCKET_COUNT_TOLERANCE = 0.01
# A contourer's own floating point decides which cells it crosses, so a small mesh can come out a
# triangle or two different on another compiler; a mesh that is empty on one side and not on the
# other is still a failure, whatever the counts.
POCKET_COUNT_SLACK = 2
TOLERANCE = 1e-5
COLOR_TOLERANCE = 1e-3  # the fraction of grid points whose colour may differ (a near tie)
TORSION_TOLERANCE = 1e-6  # radians


def icosphere(radius, centre, divisions):
    """An icosahedron's vertices and triangles, each edge halved `divisions` times over and every
    vertex pushed out to `radius` about `centre`: a closed surface facing out, the same on any
    machine."""
    t = (1.0 + 5.0 ** 0.5) / 2.0
    verts = [[-1, t, 0], [1, t, 0], [-1, -t, 0], [1, -t, 0], [0, -1, t], [0, 1, t], [0, -1, -t],
             [0, 1, -t], [t, 0, -1], [t, 0, 1], [-t, 0, -1], [-t, 0, 1]]
    tris = [(0, 11, 5), (0, 5, 1), (0, 1, 7), (0, 7, 10), (0, 10, 11), (1, 5, 9), (5, 11, 4),
            (11, 10, 2), (10, 7, 6), (7, 1, 8), (3, 9, 4), (3, 4, 2), (3, 2, 6), (3, 6, 8),
            (3, 8, 9), (4, 9, 5), (2, 4, 11), (6, 2, 10), (8, 6, 7), (9, 8, 1)]
    for _ in range(divisions):
        middle, out = {}, []
        for a, b, c in tris:
            m = []
            for x, y in ((a, b), (b, c), (c, a)):
                key = (min(x, y), max(x, y))
                if key not in middle:
                    middle[key] = len(verts)
                    verts.append([(verts[x][i] + verts[y][i]) / 2.0 for i in range(3)])
                m.append(middle[key])
            out += [(a, m[0], m[2]), (b, m[1], m[0]), (c, m[2], m[1]), (m[0], m[1], m[2])]
        tris = out
    points = []
    for v in verts:
        n = (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]) ** 0.5
        points.append([centre[i] + radius * v[i] / n for i in range(3)])
    return points, tris


def write_surface(name, path):
    """One of POCKET_CASES' surfaces, in TexMol's .raw (the vertex and triangle counts, then the
    vertices, then the triangles), which its Geom3DParser reads and so does libcvc. Two decimals, so
    the file is the same text on every machine and the A/B's two sides read one surface."""
    if name == "ico25":
        points, tris = icosphere(25.0, (0.0, 0.0, 0.0), 2)
    elif name == "pair":
        a_pts, a_tris = icosphere(25.0, (-27.0, 0.0, 0.0), 2)
        b_pts, b_tris = icosphere(25.0, (27.0, 0.0, 0.0), 2)
        points, tris = a_pts + b_pts, list(a_tris) + [tuple(i + len(a_pts) for i in t)
                                                      for t in b_tris]
    else:
        raise SystemExit("no such pocket surface: " + name)
    with open(path, "w", newline="\n") as f:
        f.write("%d %d\n" % (len(points), len(tris)))
        for q in points:
            f.write("%.2f %.2f %.2f\n" % (q[0], q[1], q[2]))
        for tri in tris:
            f.write("%d %d %d\n" % (tri[0], tri[1], tri[2]))
    return len(points), len(tris)


def write_curvature_input(pqr, rawn):
    """curvature_legacy's input: four charged atoms in a .pqr, and a ball of points around them in a
    .rawn (the format ColorSurfaceByCharge reads: counts, then x y z nx ny nz a vertex, then the
    triangles -- there are none here, the points are all it reads). Both are this file's own text,
    the same on every machine, and libcvc reads the same two files for its side of the A/B."""
    # x, y, z, radius, charge: a line of atoms far enough apart to have their own neighbourhoods,
    # with charges of both signs and one at zero.
    atoms = [(-4.0, 0.0, 0.0, 1.8, +0.5), (0.0, 0.0, 0.0, 1.6, -0.75), (4.0, 0.0, 0.0, 2.0, 0.0),
             (0.0, 3.5, 0.0, 1.4, +1.25)]
    with open(pqr, "w", newline="\n") as f:
        f.write("REMARK  curvature_legacy's atoms (tools/texmol-goldens/make_goldens.py)\n")
        for i, (x, y, z, r, q) in enumerate(atoms):
            # PQR: the PDB columns with the charge and the radius in place of occupancy and B.
            f.write("ATOM  %5d  C   UNK A   1    %8.3f%8.3f%8.3f %7.4f %7.4f\n" %
                    (i + 1, x, y, z, q, r))
        f.write("END\n")
    # A ball of 3 Å about the atoms' own centre: near enough that the charge density is a number
    # "%lf" can carry (further out the Gaussians fall below 1e-6 and the colours round to white),
    # and near enough to be the sort of surface a molecule has.
    points, _tris = icosphere(3.0, (0.0, 1.0, 0.0), 2)
    with open(rawn, "w", newline="\n") as f:
        f.write("%d 0\n" % len(points))
        for q in points:
            n = (q[0] * q[0] + q[1] * q[1] + q[2] * q[2]) ** 0.5 or 1.0
            f.write("%.2f %.2f %.2f %.6f %.6f %.6f\n" %
                    (q[0], q[1], q[2], q[0] / n, q[1] / n, q[2] / n))
    return len(atoms), len(points)


def pinned_sha():
    with open(os.path.join(HERE, "texmol.sha")) as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#"):
                return line
    raise SystemExit("texmol.sha holds no sha")


def run(cmd, cwd=None, quiet=False):
    print("+", " ".join(cmd), flush=True)
    r = subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE if quiet else None,
                       stderr=subprocess.STDOUT if quiet else None, text=True)
    if r.returncode != 0:
        if quiet and r.stdout:
            sys.stdout.write(r.stdout)
        raise SystemExit("failed (%d): %s" % (r.returncode, " ".join(cmd)))
    return r


def remove_tree(path):
    """shutil.rmtree, with the read-only bit taken off first: git marks a pack file read-only, and
    Windows refuses to unlink one (the checkout below is thrown away whenever SPARSE changes)."""
    def writable(func, name, _exc):
        os.chmod(name, stat.S_IWRITE)
        func(name)
    shutil.rmtree(path, onerror=writable)


def fetch(sha, work):
    """A sparse, shallow checkout of TexMol at `sha` in work/texmol-<sha>."""
    dst = os.path.join(work, "texmol-" + sha[:12])
    stamp = os.path.join(dst, ".texmol-goldens-sha")
    if os.path.exists(stamp):
        with open(stamp) as f:
            if f.read().split() == [sha] + SPARSE:
                return dst
        remove_tree(dst)
    os.makedirs(dst, exist_ok=True)
    run(["git", "init", "-q"], cwd=dst)
    run(["git", "remote", "add", "origin", TEXMOL_URL], cwd=dst)
    run(["git", "sparse-checkout", "init", "--no-cone"], cwd=dst)
    run(["git", "sparse-checkout", "set", "--no-cone"] + ["/" + p for p in SPARSE], cwd=dst)
    run(["git", "fetch", "-q", "--depth", "1", "origin", sha], cwd=dst)
    run(["git", "checkout", "-q", "FETCH_HEAD"], cwd=dst)
    head = run(["git", "rev-parse", "HEAD"], cwd=dst, quiet=True).stdout.strip()
    if head != sha:
        raise SystemExit("fetched %s, not the pinned %s" % (head, sha))
    with open(stamp, "w") as f:
        f.write(" ".join([sha] + SPARSE))
    return dst


def build(texmol, work, target="blur_legacy"):
    bdir = os.path.join(work, "build")
    cmd = ["cmake", "-S", HERE, "-B", bdir, "-DCMAKE_BUILD_TYPE=Release", "-DTEXMOL_DIR=" + texmol]
    if shutil.which("ninja") and not os.environ.get("CMAKE_GENERATOR"):
        cmd += ["-G", "Ninja"]
    run(cmd, quiet=True)
    run(["cmake", "--build", bdir, "--config", "Release", "--target", target], quiet=True)
    for cand in (os.path.join(bdir, target), os.path.join(bdir, target + ".exe"),
                 os.path.join(bdir, "Release", target + ".exe")):
        if os.path.exists(cand):
            return cand
    raise SystemExit(target + " was not built in " + bdir)


def trees_differ(made, kept):
    """Why two parser trees (parser_driver.cpp's) differ, or None: every line the same but a
    residue's phi and psi, which may differ by TORSION_TOLERANCE (another compiler's acos)."""
    with open(made) as f, open(kept) as g:
        a, b = f.read().splitlines(), g.read().splitlines()
    if len(a) != len(b):
        return "%d lines, not %d" % (len(a), len(b))
    for i, (x, y) in enumerate(zip(a, b)):
        if x == y:
            continue
        xs, ys = x.split(), y.split()
        if (len(xs) != len(ys) or not xs or xs[0] != "residue" or xs[:-2] != ys[:-2] or
                x[:len(x) - len(x.lstrip())] != y[:len(y) - len(y.lstrip())]):
            return "line %d: %r, not %r" % (i + 1, x, y)
        for u, v in zip(xs[-2:], ys[-2:]):
            if u == "-" or v == "-":
                if u != v:
                    return "line %d: %r, not %r" % (i + 1, x, y)
            elif abs(float(u) - float(v)) > TORSION_TOLERANCE:
                return "line %d: a torsion %s, not %s" % (i + 1, u, v)
    return None


def counts_differ(made, kept, where):
    """What is wrong with a made <case>.counts.txt against the committed one, as a list: the same
    lines in the same order, each count within POCKET_COUNT_TOLERANCE or POCKET_COUNT_SLACK of the
    other, whichever is the wider, and empty exactly where the other is empty."""
    with open(made) as f, open(kept) as g:
        a, b = f.read().split("\n"), g.read().split("\n")
    if len(a) != len(b):
        return ["%s.counts.txt: %d lines, not %d" % (where, len(a), len(b))]
    out = []
    for x, y in zip(a, b):
        xs, ys = x.split(), y.split()
        if len(xs) != len(ys) or (xs and xs[0] != ys[0]):
            out.append("%s.counts.txt: %r, not %r" % (where, x, y))
            continue
        for u, v in zip(xs[1:], ys[1:]):
            n, m = int(u), int(v)
            allowed = max(POCKET_COUNT_TOLERANCE * abs(m), POCKET_COUNT_SLACK)
            if (n == 0) != (m == 0) or abs(n - m) > allowed:
                out.append("%s.counts.txt: %s %s, not %s" % (where, xs[0], u, v))
    return out


def sha256(path, text=False):
    """The file's SHA-256; a text file's with CRLF read as LF, as git checks it out on Windows."""
    h = hashlib.sha256()
    with open(path, "rb") as f:
        data = f.read()
    h.update(data.replace(b"\r\n", b"\n") if text else data)
    return h.hexdigest()


def describe_platform():
    return "%s %s, %s, Python %s" % (platform.system(), platform.machine(),
                                    platform.platform(terse=True), platform.python_version())


def read_f32(path):
    a = array.array("f")
    with open(path, "rb") as f:
        a.frombytes(f.read())
    if sys.byteorder != "little":
        a.byteswap()
    return a


def densities_differ(made, kept):
    """Why two densities differ by more than TOLERANCE, or None."""
    a, b = read_f32(made), read_f32(kept)
    if len(a) != len(b):
        return "%d voxels, not %d" % (len(a), len(b))
    worst = 0.0
    for x, y in zip(a, b):
        if x != y:
            worst = max(worst, abs(x - y) / max(1e-30, abs(y)))
    return None if worst <= TOLERANCE else "a voxel %.3g off (relative)" % worst


def points_for_f2d(pqr, out):
    """F2DGenerator's points from a PQR file, by a fixed rule: every atom but each third is an
    interior point (I) at its centre as the file writes it; each tenth atom also gives an exterior
    point (E) 2.5 Å along x from its centre. TexMol made these with SkinGenerator or molsurf's
    -surfaceAtoms; any points serve to compare the generators."""
    atoms = []
    with open(pqr) as f:
        for line in f:
            if line.startswith(("ATOM", "HETATM")):
                t = line.split()
                atoms.append((t[-5], t[-4], t[-3]))
    lines = []
    for i, (x, y, z) in enumerate(atoms):
        if i % 3 != 2:
            lines.append("I %s %s %s 0.0" % (x, y, z))
        if i % 10 == 0:
            lines.append("E %.3f %s %s 0.0" % (float(x) + 2.5, y, z))
    with open(out, "w", newline="\n") as f:
        f.write("%d\n" % len(lines))
        f.write("\n".join(lines) + "\n")


def pqr_atoms(pqr):
    """A PQR file's atoms, in file order: (x, y, z, radius) as the file writes them."""
    atoms = []
    with open(pqr) as f:
        for line in f:
            if line.startswith(("ATOM", "HETATM")):
                t = line.split()
                atoms.append((t[-5], t[-4], t[-3], t[-1]))
    return atoms


def f32(text):
    """A number as a float (float32), held as a Python float."""
    return struct.unpack("<f", struct.pack("<f", float(text)))[0]


def mesh_for_skin(pqr, out):
    """SkinGenerator's surface (a .rawn: vertices and normals, no triangles) by a fixed rule: a
    vertex for each atom, in file order, and each direction d of SKIN_DIRECTIONS, in order, at the
    atom's centre plus its radius times d (centre and radius as floats), with d as its normal. Each
    product is exact (d's parts are 0, 0.5 and 1), so a compiler that fuses a multiply and an add
    makes the same mesh. skin_test makes it the same way from libcvc's molecule."""
    lines = []
    for x, y, z, r in pqr_atoms(pqr):
        c, rr = (f32(x), f32(y), f32(z)), f32(r)
        for d in SKIN_DIRECTIONS:
            v = [c[k] + rr * d[k] for k in range(3)]
            lines.append(" ".join(repr(float(u)) for u in v + list(d)))
    with open(out, "w", newline="\n") as f:
        f.write("%d 0\n" % len(lines))
        f.write("\n".join(lines) + "\n")


def colors_differ(made, kept):
    """Why two colour grids (.rgb) differ at more than COLOR_TOLERANCE of their points, or None:
    another compiler's exp() may tip two atoms' nearly equal blobs the other way."""
    with open(made, "rb") as f, open(kept, "rb") as g:
        a, b = f.read(), g.read()
    if len(a) != len(b):
        return "%d bytes, not %d" % (len(a), len(b))
    points = len(a) // 3
    off = sum(1 for i in range(points) if a[3 * i:3 * i + 3] != b[3 * i:3 * i + 3])
    return None if off <= COLOR_TOLERANCE * points else "%d of %d points" % (off, points)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--work", default=os.path.join(tempfile.gettempdir(), "texmol-goldens"),
                    help="where the TexMol checkout and the build go")
    ap.add_argument("--texmol", help="an existing TexMol checkout (must be at the pinned sha)")
    ap.add_argument("--out", default=os.path.join(REPO, "src", "cvc", "tests", "data",
                                                   "texmol-goldens", "blur"))
    ap.add_argument("--parser-out", default=os.path.join(REPO, "src", "cvc", "tests", "data",
                                                          "texmol-goldens", "parser"))
    ap.add_argument("--ses-out", default=os.path.join(REPO, "src", "cvc", "tests", "data",
                                                       "texmol-goldens", "ses"))
    ap.add_argument("--f2d-out", default=os.path.join(REPO, "src", "cvc", "tests", "data",
                                                       "texmol-goldens", "f2d"))
    ap.add_argument("--skin-out", default=os.path.join(REPO, "src", "cvc", "tests", "data",
                                                        "texmol-goldens", "skin"))
    ap.add_argument("--hls-out", default=os.path.join(REPO, "src", "cvc", "tests", "data",
                                                       "texmol-goldens", "hls"))
    ap.add_argument("--pockets-out", default=os.path.join(REPO, "src", "cvc", "tests", "data",
                                                           "texmol-goldens", "pockets"))
    ap.add_argument("--curvature-out", default=os.path.join(REPO, "src", "cvc", "tests", "data",
                                                             "texmol-goldens", "curvature"))
    ap.add_argument("--check", action="store_true",
                    help="make the goldens in a scratch directory and compare them with --out")
    args = ap.parse_args()

    sha = pinned_sha()
    work = os.path.abspath(args.work)
    os.makedirs(work, exist_ok=True)
    texmol = os.path.abspath(args.texmol) if args.texmol else fetch(sha, work)
    exe = build(texmol, work)
    parser_exe = build(texmol, work, "parser_legacy")
    ses_exe = build(texmol, work, "ses_legacy")
    f2d_exe = build(texmol, work, "f2d_legacy")
    skin_exe = build(texmol, work, "skin_legacy")
    hls_exe = build(texmol, work, "hls_legacy")
    pocket_exe = build(texmol, work, "pocket_legacy")
    curvature_exe = build(texmol, work, "curvature_legacy")

    out = os.path.join(work, "check") if args.check else args.out
    parser_out = os.path.join(work, "check-parser") if args.check else args.parser_out
    ses_out = os.path.join(work, "check-ses") if args.check else args.ses_out
    f2d_out = os.path.join(work, "check-f2d") if args.check else args.f2d_out
    skin_out = os.path.join(work, "check-skin") if args.check else args.skin_out
    hls_out = os.path.abspath(os.path.join(work, "check-hls") if args.check else args.hls_out)
    pockets_out = os.path.abspath(os.path.join(work, "check-pockets") if args.check
                                  else args.pockets_out)
    curvature_out = os.path.abspath(os.path.join(work, "check-curvature") if args.check
                                    else args.curvature_out)
    for d in (out, parser_out, ses_out, f2d_out, skin_out, hls_out, pockets_out, curvature_out):
        if args.check and os.path.exists(d):
            shutil.rmtree(d)
        os.makedirs(d, exist_ok=True)

    # The parser's group tree and torsions (parser_driver.cpp).
    tree = os.path.join(parser_out, "1grl.tree.txt")
    run([parser_exe, PDB, tree])
    with open(os.path.join(parser_out, "1grl.tree.json"), "w", newline="\n") as f:
        json.dump({
            "library": "TexMol PDBParser (group tree, protein torsions)",
            "texmol": sha,
            "input": "examples/data/molecules/1grl.pdb",
            "input_sha256": sha256(PDB, text=True),
            "tree_sha256": sha256(tree, text=True),
            "made_by": "tools/texmol-goldens/make_goldens.py",
            "platform": describe_platform(),
        }, f, indent=2)
        f.write("\n")
    atoms = {}  # input: the atoms the first of its cases read
    for case, (source, resolution, blobbiness, extra) in sorted(CASES.items()):
        prefix = os.path.join(out, case)
        path = os.path.join(MOLECULES, source)
        run([exe, path, repr(resolution), repr(blobbiness), prefix] + extra)
        with open(prefix + ".atoms.txt", "rb") as f:
            these = f.read()
        os.remove(prefix + ".atoms.txt")
        stem = os.path.splitext(source)[0]
        atoms_file = os.path.join(out, stem + ".atoms.txt")
        if stem not in atoms:
            atoms[stem] = these
            with open(atoms_file, "wb") as f:
                f.write(these)
        elif these != atoms[stem]:
            raise SystemExit(case + ": the parser read other atoms than the first case")
        what = [FUNCTIONS[a] for a in extra if a in FUNCTIONS] or ["electron density"]
        if "--box" in extra:
            what.append("an explicit box")
        if "--colors" in extra:
            what.append("with colour")
        golden = {
            "library": "TexMol PDBParser + Blurmaps GOABlur (%s, van der Waals radii)" %
                       ", ".join(what),
            "texmol": sha,
            "case": case,
            "input": "examples/data/molecules/" + source,
            "input_sha256": sha256(path, text=True),
            "resolution": resolution,
            "blobbiness": blobbiness,
            "arguments": extra,
            "density_sha256": sha256(prefix + ".f32"),
            "grid_sha256": sha256(prefix + ".grid.txt", text=True),
            "atoms_sha256": sha256(atoms_file, text=True),
            "made_by": "tools/texmol-goldens/make_goldens.py",
            "platform": describe_platform(),
        }
        if "--colors" in extra:
            golden["colors_sha256"] = sha256(prefix + ".rgb")
        with open(prefix + ".json", "w", newline="\n") as f:
            json.dump(golden, f, indent=2)
            f.write("\n")

    for case, (dim, probe, depth) in sorted(SES_CASES.items()):
        prefix = os.path.join(ses_out, case)
        run([ses_exe, PDB, str(dim), repr(probe), str(depth), prefix])
        with open(prefix + ".json", "w", newline="\n") as f:
            json.dump({
                "library": "TexMol PDBParser + Blurmaps SkinRegion2 + SphericalPatch (the SES "
                           "field, van der Waals radii)",
                "texmol": sha,
                "case": case,
                "input": "examples/data/molecules/1grl.pdb",
                "input_sha256": sha256(PDB, text=True),
                "dims": [dim, dim, dim],
                "probe_radius": probe,
                "depth": depth,
                "field_sha256": sha256(prefix + ".f32"),
                "grid_sha256": sha256(prefix + ".grid.txt", text=True),
                "made_by": "tools/texmol-goldens/make_goldens.py",
                "platform": describe_platform(),
            }, f, indent=2)
            f.write("\n")

    pqr = os.path.join(MOLECULES, "1pnx_n.pqr")
    xyz = os.path.join(f2d_out, "1pnx_n.xyz")
    points_for_f2d(pqr, xyz)
    side = xyz[:-4] + "_f2d.pqr"  # F2DGenerator's own name for it
    for role in F2D_ROLES:
        f2d = os.path.join(f2d_out, "1pnx_n_%s.f2d" % role)
        run([f2d_exe, pqr, xyz, role, repr(F2D_SKIN_RADIUS), f2d])
        os.replace(side, os.path.join(f2d_out, "1pnx_n_%s_f2d.pqr" % role))
    with open(os.path.join(f2d_out, "1pnx_n.json"), "w", newline="\n") as f:
        json.dump({
            "library": "TexMol GOAFileTypes (PQR) + Blurmaps F2DGenerator + DPG",
            "texmol": sha,
            "input": "examples/data/molecules/1pnx_n.pqr",
            "input_sha256": sha256(pqr, text=True),
            "points_sha256": sha256(xyz, text=True),
            "skin_atom_radius": F2D_SKIN_RADIUS,
            "f2d_sha256": {r: sha256(os.path.join(f2d_out, "1pnx_n_%s.f2d" % r), text=True)
                           for r in F2D_ROLES},
            "made_by": "tools/texmol-goldens/make_goldens.py",
            "platform": describe_platform(),
        }, f, indent=2)
        f.write("\n")

    # Skin points (skin_driver.cpp): SkinGenerator on a surface made by a fixed rule, and
    # AtomPopulator with the port's generator for rand().
    mesh = os.path.join(work, "1pnx_n_skin.rawn")
    mesh_for_skin(pqr, mesh)
    skin_files = []
    for case, (probe, band, clash) in sorted(SKIN_MESH_CASES.items()):
        xyz = os.path.join(skin_out, case + ".xyz")
        run([skin_exe, "mesh", pqr, mesh, repr(probe), repr(band), repr(clash), xyz])
        os.remove(xyz + "r")  # the .xyzr SkinGenerator writes beside it: the same points, radii
        skin_files.append(case + ".xyz")
    for case, (dims, probe, seed) in sorted(SKIN_GRID_CASES.items()):
        txt = os.path.join(skin_out, case + ".txt")
        run([skin_exe, "grid", pqr] + [str(n) for n in dims] + [repr(probe), str(seed), txt])
        skin_files.append(case + ".txt")
    with open(os.path.join(skin_out, "1pnx_n.json"), "w", newline="\n") as f:
        json.dump({
            "library": "TexMol GOAFileTypes (PQR) + Blurmaps SkinGenerator (DPG) and "
                       "AtomPopulator (rand() replaced by std::mt19937, skin_rand.h)",
            "texmol": sha,
            "input": "examples/data/molecules/1pnx_n.pqr",
            "input_sha256": sha256(pqr, text=True),
            "mesh_sha256": sha256(mesh, text=True),
            "mesh_cases": {c: {"probe_radius": v[0], "band_width": v[1], "clash_distance": v[2]}
                           for c, v in sorted(SKIN_MESH_CASES.items())},
            "grid_cases": {c: {"dims": list(v[0]), "probe_radius": v[1], "seed": v[2]}
                           for c, v in sorted(SKIN_GRID_CASES.items())},
            "sha256": {n: sha256(os.path.join(skin_out, n), text=True) for n in skin_files},
            "made_by": "tools/texmol-goldens/make_goldens.py",
            "platform": describe_platform(),
        }, f, indent=2)
        f.write("\n")

    os.makedirs(hls_out, exist_ok=True)
    for case, (dim, iterations, weight) in sorted(HLS_CASES.items()):
        prefix = os.path.join(hls_out, case)
        with tempfile.TemporaryDirectory(prefix="hls-") as tmp:
            run([hls_exe, PDB, str(dim), str(iterations), repr(weight), prefix], cwd=tmp)
            debug = sorted(os.listdir(tmp))
        # HLevelSet reads the atoms as GOABlur does (FlattenGOA, van der Waals radii): the blur
        # goldens' 1grl.atoms.txt holds them, so they are not stored twice. The parser driver
        # writes that file in text mode (CRLF on Windows), this one in binary.
        with open(prefix + ".atoms.txt", "rb") as f, \
                open(os.path.join(out, "1grl.atoms.txt"), "rb") as g:
            if f.read().replace(b"\r\n", b"\n") != g.read().replace(b"\r\n", b"\n"):
                raise SystemExit("hls/%s: the atoms HLevelSet read are not 1grl.atoms.txt's" % case)
        os.remove(prefix + ".atoms.txt")
        with open(prefix + ".json", "w", newline="\n") as f:
            json.dump({
                "library": "TexMol PDBParser + HLevelSet (HLevelSet_SES.cpp, "
                           "getHigherOrderLevelSetSurface)",
                "texmol": sha,
                "case": case,
                "input": "examples/data/molecules/1grl.pdb",
                "input_sha256": sha256(PDB, text=True),
                "dims": [dim, dim, dim],
                "iterations": iterations,
                "weight": weight,
                "field_sha256": sha256(prefix + ".f32"),
                "grid_sha256": sha256(prefix + ".grid.txt", text=True),
                "atoms": "blur/1grl.atoms.txt",
                "debug_files": debug,
                "made_by": "tools/texmol-goldens/make_goldens.py",
                "platform": describe_platform(),
            }, f, indent=2)
            f.write("\n")

    # Pockets (pocket_driver.cpp): the whole legacy chain on a surface of this file's own. Pocket
    # writes the files it works through beside the prefix it is given (the surface, both fields as
    # .rawiv, the shell), and v2.rawiv in the directory it runs in, so each case runs on a prefix
    # in a scratch directory and only the driver's own four files are kept.
    os.makedirs(pockets_out, exist_ok=True)
    for case, (surface, dim, distance, keep_v1) in sorted(POCKET_CASES.items()):
        prefix = os.path.join(pockets_out, case)
        raw = os.path.join(pockets_out, surface + ".surface.raw")
        points, tris = write_surface(surface, raw)
        with tempfile.TemporaryDirectory(prefix="pocket-") as tmp:
            run([pocket_exe, raw, str(dim), repr(distance), os.path.join(tmp, case)], cwd=tmp)
            debug = sorted(os.listdir(tmp))
            kept = [".f32", ".grid.txt", ".counts.txt"] + ([".v1.f32"] if keep_v1 else [])
            for ext in kept:
                shutil.move(os.path.join(tmp, case + ext), prefix + ext)
        with open(prefix + ".json", "w", newline="\n") as f:
            json.dump({
                "library": "TexMol Pocket (Pocket.cpp, constructPockets) over DistanceTransform "
                           "(SignDistanceFunction_v2) and MultiContour (Contouring)",
                "texmol": sha,
                "case": case,
                "input": "pockets/" + surface + ".surface.raw",
                "input_sha256": sha256(raw, text=True),
                "input_points": points,
                "input_triangles": tris,
                "dims": [dim, dim, dim],
                "distance": distance,
                "field_sha256": sha256(prefix + ".f32"),
                "v1_sha256": sha256(prefix + ".v1.f32") if keep_v1 else None,
                "grid_sha256": sha256(prefix + ".grid.txt", text=True),
                "counts_sha256": sha256(prefix + ".counts.txt", text=True),
                "debug_files": debug,
                "made_by": "tools/texmol-goldens/make_goldens.py",
                "platform": describe_platform(),
            }, f, indent=2)
            f.write("\n")

    # Curvature and charge (curvature_driver.cpp): TexMol's Curvatures and ColorSurfaceByCharge
    # over the atoms and points above. The library writes a coloured surface of its own beside the
    # prefix, which the driver reads the charges back out of; only its .f32 files are kept.
    os.makedirs(curvature_out, exist_ok=True)
    pqr = os.path.join(curvature_out, "atoms.pqr")
    rawn = os.path.join(curvature_out, "points.rawn")
    n_atoms, n_points = write_curvature_input(pqr, rawn)
    c = CURVATURE_CASE
    with tempfile.TemporaryDirectory(prefix="curvature-") as tmp:
        run([curvature_exe, pqr, rawn, repr(c["blobbiness"]), str(c["divisions"]),
             repr(c["maxerr"]), repr(c["distance"]), os.path.join(tmp, "case")], cwd=tmp)
        debug = sorted(os.listdir(tmp))
        for ext in CURVATURE_FILES:
            shutil.move(os.path.join(tmp, "case" + ext),
                        os.path.join(curvature_out, "case" + ext))
    # The parameters the legacy ran under, for the port's side of the A/B to read rather than
    # keep its own copy of (a case's reach and blobbiness are this file's to choose).
    with open(os.path.join(curvature_out, "case.params.txt"), "w", newline="\n") as f:
        f.write("blobbiness %.10g\ndistance %.10g\n" % (c["blobbiness"], c["distance"]))
    with open(os.path.join(curvature_out, "case.json"), "w", newline="\n") as f:
        json.dump({
            "library": "TexMol Curvatures (SumOfGaussiansCurvature) and ColorSurfaceByFunction "
                       "(ColorSurfaceByCharge, both modes)",
            "texmol": sha,
            "atoms": "curvature/atoms.pqr",
            "atoms_sha256": sha256(pqr, text=True),
            "points": "curvature/points.rawn",
            "points_sha256": sha256(rawn, text=True),
            "n_atoms": n_atoms,
            "n_points": n_points,
            "blobbiness": c["blobbiness"],
            "divisions": c["divisions"],
            "max_function_error": c["maxerr"],
            "distance": c["distance"],
            "files": {e: sha256(os.path.join(curvature_out, "case" + e))
                      for e in CURVATURE_FILES if e.endswith(".f32")},
            "counts_sha256": sha256(os.path.join(curvature_out, "case.counts.txt"), text=True),
            "atoms_read_sha256": sha256(os.path.join(curvature_out, "case.atoms.txt"), text=True),
            "debug_files": debug,
            "made_by": "tools/texmol-goldens/make_goldens.py",
            "platform": describe_platform(),
        }, f, indent=2)
        f.write("\n")

    if not args.check:
        print("wrote the goldens to " + out + ", " + parser_out + ", " + ses_out + ", " +
              f2d_out + ", " + skin_out + ", " + hls_out + ", " + pockets_out + " and " +
              curvature_out)
        return
    problems = []
    why = trees_differ(tree, os.path.join(args.parser_out, "1grl.tree.txt"))
    if why:
        problems.append("1grl.tree.txt: " + why)
    names = sorted(set(os.path.splitext(c[0])[0] + ".atoms.txt" for c in CASES.values()))
    names += [c + ".grid.txt" for c in sorted(CASES)]
    for name in names:
        with open(os.path.join(out, name), "rb") as f, open(os.path.join(args.out, name), "rb") as g:
            if f.read().replace(b"\r\n", b"\n") != g.read().replace(b"\r\n", b"\n"):
                problems.append(name + " differs")
    for case in sorted(CASES):
        why = densities_differ(os.path.join(out, case + ".f32"), os.path.join(args.out, case + ".f32"))
        if why:
            problems.append(case + ".f32: " + why)
        if "--colors" in CASES[case][3]:
            why = colors_differ(os.path.join(out, case + ".rgb"),
                                os.path.join(args.out, case + ".rgb"))
            if why:
                problems.append(case + ".rgb: " + why)
    for case in sorted(SES_CASES):
        made, kept = os.path.join(ses_out, case), os.path.join(args.ses_out, case)
        with open(made + ".grid.txt", "rb") as f, open(kept + ".grid.txt", "rb") as g:
            if f.read().replace(b"\r\n", b"\n") != g.read().replace(b"\r\n", b"\n"):
                problems.append("ses/" + case + ".grid.txt differs")
        why = densities_differ(made + ".f32", kept + ".f32")
        if why:
            problems.append("ses/" + case + ".f32: " + why)
    for name in ["1pnx_n.xyz"] + ["1pnx_n_%s%s" % (r, e) for r in F2D_ROLES
                                  for e in (".f2d", "_f2d.pqr")]:
        with open(os.path.join(f2d_out, name), "rb") as f, \
                open(os.path.join(args.f2d_out, name), "rb") as g:
            if f.read().replace(b"\r\n", b"\n") != g.read().replace(b"\r\n", b"\n"):
                problems.append("f2d/" + name + " differs")
    for name in skin_files:
        with open(os.path.join(skin_out, name), "rb") as f, \
                open(os.path.join(args.skin_out, name), "rb") as g:
            if f.read().replace(b"\r\n", b"\n") != g.read().replace(b"\r\n", b"\n"):
                problems.append("skin/" + name + " differs")
    for case in sorted(HLS_CASES):
        made, kept = os.path.join(hls_out, case), os.path.join(args.hls_out, case)
        with open(made + ".grid.txt", "rb") as f, open(kept + ".grid.txt", "rb") as g:
            if f.read().replace(b"\r\n", b"\n") != g.read().replace(b"\r\n", b"\n"):
                problems.append("hls/" + case + ".grid.txt differs")
        a, b = read_f32(made + ".f32"), read_f32(kept + ".f32")
        if len(a) != len(b):
            problems.append("hls/%s.f32: %d voxels, not %d" % (case, len(a), len(b)))
        else:
            worst = max((abs(x - y) for x, y in zip(a, b)), default=0.0)
            if worst > HLS_TOLERANCE:
                problems.append("hls/%s.f32: a voxel %.3g off" % (case, worst))
    for case in sorted(POCKET_CASES):
        made, kept = os.path.join(pockets_out, case), os.path.join(args.pockets_out, case)
        with open(made + ".grid.txt", "rb") as f, open(kept + ".grid.txt", "rb") as g:
            if f.read().replace(b"\r\n", b"\n") != g.read().replace(b"\r\n", b"\n"):
                problems.append("pockets/" + case + ".grid.txt differs")
        problems += counts_differ(made + ".counts.txt", kept + ".counts.txt", "pockets/" + case)
        for name in ([".f32", ".v1.f32"] if POCKET_CASES[case][3] else [".f32"]):
            a_f, b_f = read_f32(made + name), read_f32(kept + name)
            if len(a_f) != len(b_f):
                problems.append("pockets/%s%s: %d voxels, not %d" % (case, name, len(a_f),
                                                                     len(b_f)))
                continue
            worst = max((abs(x - y) for x, y in zip(a_f, b_f)), default=0.0)
            if worst > POCKET_TOLERANCE:
                problems.append("pockets/%s%s: a voxel %.3g off" % (case, name, worst))
    for name in ("atoms.pqr", "points.rawn", "case.counts.txt", "case.atoms.txt",
                 "case.params.txt"):
        with open(os.path.join(curvature_out, name), "rb") as f, \
                open(os.path.join(args.curvature_out, name), "rb") as g:
            if f.read().replace(b"\r\n", b"\n") != g.read().replace(b"\r\n", b"\n"):
                problems.append("curvature/" + name + " differs")
    for ext in CURVATURE_FILES:
        if not ext.endswith(".f32"):
            continue
        a_f = read_f32(os.path.join(curvature_out, "case" + ext))
        b_f = read_f32(os.path.join(args.curvature_out, "case" + ext))
        if len(a_f) != len(b_f):
            problems.append("curvature/case%s: %d values, not %d" % (ext, len(a_f), len(b_f)))
            continue
        allowed = CHARGE_TOLERANCE if ext.startswith(".q") else CURVATURE_TOLERANCE
        worst = max((abs(x - y) for x, y in zip(a_f, b_f)), default=0.0)
        if worst > allowed:
            problems.append("curvature/case%s: a value %.3g off" % (ext, worst))
    for surface in sorted(set(c[0] for c in POCKET_CASES.values())):
        name = surface + ".surface.raw"
        with open(os.path.join(pockets_out, name), "rb") as f, \
                open(os.path.join(args.pockets_out, name), "rb") as g:
            if f.read().replace(b"\r\n", b"\n") != g.read().replace(b"\r\n", b"\n"):
                problems.append("pockets/" + name + " differs")
    if problems:
        raise SystemExit("the goldens changed (the new ones are in %s):\n  %s" %
                         (out, "\n  ".join(problems)))
    print("the goldens match")


if __name__ == "__main__":
    main()
