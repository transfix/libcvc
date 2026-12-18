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
          "inc/LBIE_lib/normalspline.h", "src/LBIE_lib/normalspline.cpp"]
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
TOLERANCE = 1e-5
COLOR_TOLERANCE = 1e-3  # the fraction of grid points whose colour may differ (a near tie)
TORSION_TOLERANCE = 1e-6  # radians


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


def fetch(sha, work):
    """A sparse, shallow checkout of TexMol at `sha` in work/texmol-<sha>."""
    dst = os.path.join(work, "texmol-" + sha[:12])
    stamp = os.path.join(dst, ".texmol-goldens-sha")
    if os.path.exists(stamp):
        with open(stamp) as f:
            if f.read().split() == [sha] + SPARSE:
                return dst
        shutil.rmtree(dst)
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

    out = os.path.join(work, "check") if args.check else args.out
    parser_out = os.path.join(work, "check-parser") if args.check else args.parser_out
    ses_out = os.path.join(work, "check-ses") if args.check else args.ses_out
    f2d_out = os.path.join(work, "check-f2d") if args.check else args.f2d_out
    skin_out = os.path.join(work, "check-skin") if args.check else args.skin_out
    hls_out = os.path.abspath(os.path.join(work, "check-hls") if args.check else args.hls_out)
    for d in (out, parser_out, ses_out, f2d_out, skin_out, hls_out):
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

    if not args.check:
        print("wrote the goldens to " + out + ", " + parser_out + ", " + ses_out + ", " +
              f2d_out + ", " + skin_out + " and " + hls_out)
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
    if problems:
        raise SystemExit("the goldens changed (the new ones are in %s):\n  %s" %
                         (out, "\n  ".join(problems)))
    print("the goldens match")


if __name__ == "__main__":
    main()
