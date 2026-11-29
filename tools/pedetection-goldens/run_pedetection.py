#!/usr/bin/env python3
"""Build and run legacy PEDetection on CT pulmonary angiograms, and judge each stage (V11a).

docs/roadmap/PEDETECTION-FEASIBILITY.md is the report this tool made. Subcommands:

  build     fetch transfix/volrover at volrover.sha (only src/PEDetection and inc/PEDetection), or
            use --volrover DIR, and build pedetection_legacy with this directory's CMakeLists.txt
            (never part of libcvc's build)
  prepare   convert a scan to the rawiv file the legacy code reads, and its expert mask to a label
            volume on the same grid
  run       run pedetection_legacy on a prepared scan, in that scan's directory
  judge     draw each stage's result over the scan and the mask, and count the detections' hits,
            misses and false positives

    python3 tools/pedetection-goldens/run_pedetection.py build [--work DIR] [--volrover DIR]
    python3 tools/pedetection-goldens/run_pedetection.py prepare SCAN [--mask MASK] --out DIR/NAME
    python3 tools/pedetection-goldens/run_pedetection.py run DIR/NAME_00.rawiv [--exe EXE]
    python3 tools/pedetection-goldens/run_pedetection.py judge DIR/NAME_00.rawiv --images OUTDIR

`prepare` writes what the 2006 runs read: one uchar per voxel, (HU + 1024) / 16 clipped to 0..255,
so the legacy code's fixed EM cluster indices see materials where the 2006 scans had them
(README.md). The name it writes always ends in `_00`, because PE_Detection reads a patient number
from the name's last two characters and looks up that 2006 patient's radiologist-marked spheres.

Scans: a DICOM series directory (needs pydicom), a MetaImage .mhd/.mha, a NIfTI .nii/.nii.gz (needs
nibabel), or a .npy of HU in (z, y, x) order with --spacing. Masks: the same formats, or a MATLAB
.mat (needs scipy). Nothing here downloads a scan; the report says where the ones it used came from.

Needs Python 3.8+ with numpy and Pillow; git, cmake and a C++ compiler for `build`. Research code;
not for clinical use.
"""

import argparse
import glob
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
VOLROVER_URL = "https://github.com/transfix/volrover.git"
SPARSE = ["src/PEDetection", "inc/PEDetection"]

# LungSegmented_muc's voxel classes (inc/PEDetection/FrontPlane.h), as StuffedLungs holds them.
STUFFED = {50: "outside (empty)", 100: "lung", 150: "heart", 170: "muscle / soft tissue",
           200: "stuffed lung", 230: "vessel in lung", 255: "vessel seed"}
# PE_Volume_muc's values (VesselSeg.cpp PE_Detection and MarkingPEVolume).
PEVOL = {10: "lung", 50: "muscle", 70: "heart", 150: "vein", 170: "artery", 255: "PE candidate"}


# ---------------------------------------------------------------------------------------------
# rawiv


def rawiv_header(dims, spacing):
    nx, ny, nz = dims
    mins = (0.0, 0.0, 0.0)
    maxs = tuple(spacing[i] * (dims[i] - 1) for i in range(3))
    return struct.pack(">3f3f2I3I3f3f", *mins, *maxs, nx * ny * nz,
                       (nx - 1) * (ny - 1) * (nz - 1), nx, ny, nz, *mins, *spacing)


def hu_to_uchar(hu):
    """The 2006 scale: (HU + 1024) / 16, clipped to 0..255 (so 0 is -1024 HU and 255 is 3056)."""
    return np.clip(np.floor((np.asarray(hu, np.float32) + 1024.0) / 16.0), 0, 255).astype(np.uint8)


def uchar_to_hu(v):
    return v.astype(np.float32) * 16.0 - 1024.0 + 8.0


def write_rawiv_from_hu(path, hu, spacing):
    """A (z, y, x) HU volume as the uchar rawiv file the legacy code reads."""
    nz, ny, nx = hu.shape
    with open(path, "wb") as f:
        f.write(rawiv_header((nx, ny, nz), spacing))
        f.write(hu_to_uchar(hu).tobytes())


def read_rawiv(path):
    """A rawiv file as a (z, y, x) array, with its dims and spacing."""
    with open(path, "rb") as f:
        h = f.read(68)
        data = f.read()
    v = struct.unpack(">3f3f2I3I3f3f", h)
    dims = v[8:11]
    spacing = v[14:17]
    n = dims[0] * dims[1] * dims[2]
    size = len(data) // n
    dtype = {1: np.uint8, 2: ">u2", 4: ">f4"}[size]
    a = np.frombuffer(data, dtype=dtype).reshape(dims[2], dims[1], dims[0])
    return a, dims, spacing


# ---------------------------------------------------------------------------------------------
# build


def run_cmd(cmd, cwd=None, quiet=False):
    print("+", " ".join(cmd), flush=True)
    r = subprocess.run(cmd, cwd=cwd, stdout=subprocess.PIPE if quiet else None,
                       stderr=subprocess.STDOUT if quiet else None, text=True)
    if r.returncode != 0:
        if quiet and r.stdout:
            sys.stdout.write(r.stdout)
        raise SystemExit("failed (%d): %s" % (r.returncode, " ".join(cmd)))
    return r


def pinned_sha():
    with open(os.path.join(HERE, "volrover.sha")) as f:
        for line in f:
            line = line.strip()
            if line and not line.startswith("#"):
                return line
    raise SystemExit("volrover.sha holds no sha")


def fetch(sha, work):
    """A sparse, shallow checkout of volrover at `sha` in work/volrover-<sha>."""
    dst = os.path.join(work, "volrover-" + sha[:12])
    stamp = os.path.join(dst, ".pedetection-goldens-sha")
    if os.path.exists(stamp):
        with open(stamp) as f:
            if f.read().split() == [sha] + SPARSE:
                return dst
        shutil.rmtree(dst)
    os.makedirs(dst, exist_ok=True)
    run_cmd(["git", "init", "-q"], cwd=dst)
    run_cmd(["git", "remote", "add", "origin", VOLROVER_URL], cwd=dst)
    run_cmd(["git", "sparse-checkout", "init", "--no-cone"], cwd=dst)
    run_cmd(["git", "sparse-checkout", "set", "--no-cone"] + ["/" + p for p in SPARSE], cwd=dst)
    run_cmd(["git", "fetch", "-q", "--depth", "1", "origin", sha], cwd=dst)
    run_cmd(["git", "checkout", "-q", "FETCH_HEAD"], cwd=dst)
    head = run_cmd(["git", "rev-parse", "HEAD"], cwd=dst, quiet=True).stdout.strip()
    if head != sha:
        raise SystemExit("fetched %s, not the pinned %s" % (head, sha))
    with open(stamp, "w") as f:
        f.write(" ".join([sha] + SPARSE))
    return dst


def build(volrover, work, config):
    bdir = os.path.join(work, "build")
    cmd = ["cmake", "-S", HERE, "-B", bdir, "-DCMAKE_BUILD_TYPE=" + config,
           "-DVOLROVER_DIR=" + volrover]
    if shutil.which("ninja") and not os.environ.get("CMAKE_GENERATOR"):
        cmd += ["-G", "Ninja"]
    run_cmd(cmd, quiet=True)
    run_cmd(["cmake", "--build", bdir, "--config", config, "--target", "pedetection_legacy"],
            quiet=True)
    for cand in (os.path.join(bdir, "pedetection_legacy"),
                 os.path.join(bdir, "pedetection_legacy.exe"),
                 os.path.join(bdir, config, "pedetection_legacy.exe")):
        if os.path.exists(cand):
            return cand
    raise SystemExit("pedetection_legacy was not built in " + bdir)


def default_work():
    return os.path.join(tempfile.gettempdir(), "pedetection-goldens")


def cmd_build(args):
    work = os.path.abspath(args.work)
    os.makedirs(work, exist_ok=True)
    volrover = os.path.abspath(args.volrover) if args.volrover else fetch(pinned_sha(), work)
    exe = build(volrover, work, args.config)
    print(exe)


# ---------------------------------------------------------------------------------------------
# prepare


def read_mhd(path):
    hdr = {}
    with open(path, "rb") as f:
        raw = f.read()
    text_end = raw.find(b"ElementDataFile")
    line_end = raw.find(b"\n", text_end)
    for line in raw[:line_end].decode("latin-1").splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            hdr[k.strip()] = v.strip()
    dims = [int(x) for x in hdr["DimSize"].split()]
    spacing = [float(x) for x in hdr.get("ElementSpacing", "1 1 1").split()]
    types = {"MET_UCHAR": np.uint8, "MET_CHAR": np.int8, "MET_SHORT": np.int16,
             "MET_USHORT": np.uint16, "MET_INT": np.int32, "MET_FLOAT": np.float32,
             "MET_DOUBLE": np.float64}
    dt = np.dtype(types[hdr["ElementType"]])
    if hdr.get("BinaryDataByteOrderMSB", hdr.get("ElementByteOrderMSB", "False")) == "True":
        dt = dt.newbyteorder(">")
    if hdr.get("CompressedData", "False") == "True":
        raise SystemExit(path + ": compressed MetaImage is not read here")
    if hdr["ElementDataFile"] == "LOCAL":
        data = raw[line_end + 1:]
    else:
        with open(os.path.join(os.path.dirname(path), hdr["ElementDataFile"]), "rb") as f:
            data = f.read()
    a = np.frombuffer(data, dtype=dt, count=int(np.prod(dims))).reshape(dims[::-1])
    return a, spacing[:3]


def read_dicom_series(path):
    import pydicom  # optional: only for DICOM

    files = [p for p in glob.glob(os.path.join(path, "**", "*"), recursive=True) if os.path.isfile(p)]
    slices = []
    for p in files:
        try:
            ds = pydicom.dcmread(p)
        except Exception:
            continue
        if not hasattr(ds, "PixelData") or not hasattr(ds, "ImagePositionPatient"):
            continue
        slices.append(ds)
    if not slices:
        raise SystemExit(path + ": no DICOM slices with pixel data")
    # Head first: the legacy code takes z = 0 as the top of the chest. VesselSeg.cpp's
    # Finding_Artery looks for the pulmonary trunk's bifurcation at z <= Depth/2 and takes the
    # smallest z, and ClassifyBranch calls the branch toward the heart "down" when it runs to +z and
    # to -y (anterior; DICOM rows already run anterior to posterior). DICOM +z is superior.
    slices.sort(key=lambda d: -float(d.ImagePositionPatient[2]))
    hu = np.stack([d.pixel_array.astype(np.float32) * float(getattr(d, "RescaleSlope", 1)) +
                   float(getattr(d, "RescaleIntercept", 0)) for d in slices])
    px = [float(v) for v in slices[0].PixelSpacing]
    zs = [float(d.ImagePositionPatient[2]) for d in slices]
    dz = float(np.median(np.diff(zs))) if len(zs) > 1 else float(getattr(slices[0], "SliceThickness", 1))
    # Where each of these slices falls in InstanceNumber order, the order a mask stored as one
    # array per series (FUMPE's .mat files) follows.
    by_instance = sorted(range(len(slices)), key=lambda i: int(getattr(slices[i], "InstanceNumber", 0) or 0))
    rank = [0] * len(slices)
    for r, i in enumerate(by_instance):
        rank[i] = r
    # PixelSpacing is (row, column) = (y, x)
    meta = {"slices": len(slices), "order": "head first (z = 0 superior)", "z_first": zs[0],
            "z_last": zs[-1], "instance_first": int(getattr(slices[0], "InstanceNumber", 0) or 0),
            "instance_last": int(getattr(slices[-1], "InstanceNumber", 0) or 0),
            "_instance_rank": rank}
    return hu, [px[1], px[0], abs(dz)], meta


def read_volume(path, spacing=None):
    """A scan or mask as a (z, y, x) array, its spacing (x, y, z) and notes."""
    low = path.lower()
    if os.path.isdir(path):
        return read_dicom_series(path)
    if low.endswith((".mhd", ".mha")):
        a, sp = read_mhd(path)
        return a, sp, {}
    if low.endswith((".nii", ".nii.gz")):
        import nibabel  # optional: only for NIfTI

        img = nibabel.load(path)
        a = np.asarray(img.dataobj)
        return a.transpose(2, 1, 0), [float(v) for v in img.header.get_zooms()[:3]], {}
    if low.endswith(".npy"):
        if not spacing:
            raise SystemExit(".npy needs --spacing X Y Z")
        return np.load(path), spacing, {}
    if low.endswith(".mat"):
        from scipy.io import loadmat  # optional: only for MATLAB masks

        m = loadmat(path)
        keys = [k for k in m if not k.startswith("__")]
        arrays = [m[k] for k in keys if hasattr(m[k], "ndim") and m[k].ndim == 3]
        if len(arrays) != 1:
            raise SystemExit("%s: expected one 3D array, found %s" % (path, keys))
        # MATLAB's (row, col, slice) = (y, x, z)
        return arrays[0].transpose(2, 0, 1), spacing, {"mat_key": keys[0]}
    raise SystemExit(path + ": unknown format")


def cmd_prepare(args):
    hu, spacing, meta = read_volume(args.scan, args.spacing)
    instance_rank = meta.pop("_instance_rank", None)
    hu = np.asarray(hu, np.float32)
    if args.flip_z:
        hu = hu[::-1]
    out = args.out
    if not out.endswith("_00"):
        out += "_00"
    os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
    write_rawiv_from_hu(out + ".rawiv", hu, spacing)
    info = {"scan": os.path.basename(os.path.normpath(args.scan)), "dims": list(hu.shape[::-1]),
            "spacing": [round(float(s), 6) for s in spacing], "hu_min": float(hu.min()),
            "hu_max": float(hu.max()), "flip_z": bool(args.flip_z), "scale": "(HU+1024)/16 uchar",
            "notes": meta}
    if args.mask:
        m, _, mmeta = read_volume(args.mask, spacing)
        mmeta.pop("_instance_rank", None)
        m = np.asarray(m)
        if args.mask_flip_z:
            m = m[::-1]
        if instance_rank is not None and not os.path.isdir(args.mask):
            # A mask array over a DICOM series has its slices in InstanceNumber order.
            if len(instance_rank) != m.shape[0]:
                raise SystemExit("mask %s has %d slices, the series %d" % (args.mask, m.shape[0],
                                                                          len(instance_rank)))
            m = m[instance_rank]
            mmeta["slice_order"] = "InstanceNumber, reordered to the scan's"
        if args.flip_z:
            m = m[::-1]
        if m.shape != hu.shape:
            raise SystemExit("mask %s is %s, the scan %s" % (args.mask, m.shape, hu.shape))
        (m > 0).astype(np.uint8).tofile(out + ".mask.u8")
        info["mask"] = os.path.basename(args.mask)
        info["mask_voxels"] = int((m > 0).sum())
        info["mask_notes"] = mmeta
    with open(out + ".json", "w", newline="\n") as f:
        json.dump(info, f, indent=2)
        f.write("\n")
    print("wrote %s.rawiv %s spacing %s" % (out, info["dims"], info["spacing"]))


# ---------------------------------------------------------------------------------------------
# run


def cmd_run(args):
    exe = os.path.abspath(args.exe or os.path.join(default_work(), "build", "pedetection_legacy"))
    if os.name == "nt" and not exe.endswith(".exe"):
        exe += ".exe"
    rawiv = os.path.abspath(args.rawiv)
    d = os.path.dirname(rawiv)
    log = os.path.join(d, "run.log")
    env = dict(os.environ)
    env.pop("PEDETECTION_RANGES", None)
    if args.ranges:
        if len(args.ranges.split()) != 8:
            raise SystemExit("--ranges needs eight values: lungs, soft tissue, muscle, vessels")
        env["PEDETECTION_RANGES"] = args.ranges
    t0 = time.time()
    with open(log, "w") as f:
        r = subprocess.run([exe, os.path.basename(rawiv)], cwd=d, stdout=f, stderr=subprocess.STDOUT,
                           env=env)
    secs = time.time() - t0
    with open(log, "a") as f:
        f.write("\nrun_pedetection: exit %d after %.0f s\n" % (r.returncode, secs))
    print("exit %d after %.0f s; log %s" % (r.returncode, secs, log))


# ---------------------------------------------------------------------------------------------
# judge


def parse_log(path):
    out = {"materials": {}, "ranges": {}, "timers": [], "exit": None, "crash": None}
    if not os.path.exists(path):
        return out
    with open(path, "r", errors="replace") as f:
        text = f.read()
    for m in re.finditer(r"Ith Material = (\d+) Min & Max =\s*(-?\d+)\s+(-?\d+)", text):
        out["materials"][int(m.group(1))] = (int(m.group(2)), int(m.group(3)))
    for name in ("Two Lungs", "Soft Tissue", "Muscles", "Blood Vessels"):
        m = re.search(re.escape(name) + r"\s*:\s*(-?\d+)\s+(-?\d+)", text)
        if m:
            out["ranges"][name] = (int(m.group(1)), int(m.group(2)))
    for m in re.finditer(r"(Timer: [^\n:]+?) : Total CPU time = (\d+) Sec", text):
        out["timers"].append((m.group(1), int(m.group(2))))
    m = re.search(r"run_pedetection: exit (-?\d+) after (\d+) s", text)
    if m:
        out["exit"] = int(m.group(1))
        out["seconds"] = int(m.group(2))
    m = re.search(r"pedetection_legacy: exception (0x[0-9a-f]+)[^\n]*\n((?:  #[^\n]*\n)*)", text)
    if m:
        out["crash"] = m.group(1) + "\n" + m.group(2)
    out["ranges_from"] = ("PEDETECTION_RANGES" if "material ranges from PEDETECTION_RANGES" in text
                          else "EM clusters by fixed index")
    m = re.search(r"PED Volume File Name = (SB_\d+)", text)
    out["pe_volume"] = m.group(1) if m else None
    m = re.search(r"Num Seed Pts = (\d+)", text)
    out["seed_points"] = int(m.group(1)) if m else None
    return out


def components(mask):
    """26-connected components of a sparse boolean (z, y, x) volume: a label volume and count."""
    idx = np.argwhere(mask)
    labels = np.zeros(mask.shape, np.int32)
    if len(idx) == 0:
        return labels, 0
    lookup = {tuple(p): i for i, p in enumerate(map(tuple, idx))}
    lab = np.zeros(len(idx), np.int32)
    n = 0
    offs = [(a, b, c) for a in (-1, 0, 1) for b in (-1, 0, 1) for c in (-1, 0, 1) if (a, b, c) != (0, 0, 0)]
    for i in range(len(idx)):
        if lab[i]:
            continue
        n += 1
        lab[i] = n
        stack = [i]
        while stack:
            j = stack.pop()
            z, y, x = idx[j]
            for a, b, c in offs:
                k = lookup.get((z + a, y + b, x + c))
                if k is not None and not lab[k]:
                    lab[k] = n
                    stack.append(k)
    labels[tuple(idx.T)] = lab
    return labels, n


def dilate(mask, r):
    out = mask.copy()
    for _ in range(r):
        m = out.copy()
        for ax in range(3):
            m |= np.roll(out, 1, ax) | np.roll(out, -1, ax)
        out = m
    return out


def gray(hu, level, width):
    lo = level - width / 2.0
    return np.clip((hu - lo) / width * 255.0, 0, 255).astype(np.uint8)


def overlay(base, layers):
    """base: (h, w) uint8; layers: [(mask, (r, g, b), alpha)]. An (h, w, 3) uint8 image."""
    img = np.repeat(base[..., None], 3, -1).astype(np.float32)
    for mask, rgb, alpha in layers:
        img[mask] = img[mask] * (1 - alpha) + np.asarray(rgb, np.float32) * alpha
    return img.astype(np.uint8)


def outline(mask):
    m = mask.astype(bool)
    inner = m.copy()
    for ax in range(m.ndim):
        inner &= np.roll(m, 1, ax) & np.roll(m, -1, ax)
    return m & ~inner


def save_panels(path, panels, titles, scale=1):
    from PIL import Image, ImageDraw

    h = max(p.shape[0] for p in panels)
    w = sum(p.shape[1] for p in panels) + 8 * (len(panels) - 1)
    canvas = Image.new("RGB", (w, h + 18), (255, 255, 255))
    x = 0
    draw = ImageDraw.Draw(canvas)
    for p, t in zip(panels, titles):
        im = Image.fromarray(p if p.ndim == 3 else np.repeat(p[..., None], 3, -1))
        canvas.paste(im, (x, 18))
        draw.text((x + 2, 3), t, fill=(0, 0, 0))
        x += p.shape[1] + 8
    if scale != 1:
        canvas = canvas.resize((int(canvas.width * scale), int(canvas.height * scale)))
    canvas.save(path)


CLASS_COLORS = [(40, 40, 40), (30, 90, 200), (90, 170, 255), (255, 200, 120), (210, 110, 60),
                (230, 40, 40), (255, 130, 160), (250, 250, 250), (120, 255, 120), (180, 120, 255),
                (255, 255, 0), (0, 200, 200)]


def cmd_judge(args):
    rawiv = os.path.abspath(args.rawiv)
    d = os.path.dirname(rawiv)
    stem = rawiv[: -len(".rawiv")]
    name = os.path.basename(stem)
    os.makedirs(args.images, exist_ok=True)
    log = parse_log(os.path.join(d, "run.log"))
    vol, dims, spacing = read_rawiv(rawiv)
    hu = uchar_to_hu(vol)
    nz, ny, nx = vol.shape
    mask = None
    if os.path.exists(stem + ".mask.u8"):
        mask = np.fromfile(stem + ".mask.u8", np.uint8).reshape(vol.shape) > 0

    def load(suffix, flip_x):
        p = "%s_%s.rawiv" % (stem, suffix)
        if not os.path.exists(p):
            return None
        a, _, _ = read_rawiv(p)
        a = np.asarray(a)
        return a[:, :, ::-1] if flip_x else a

    # cVesselSeg::setData(data, ..., true) mirrors the volume in x, and the vessel stages work on that
    # copy. What they save with FlipX (the SB_NN volumes) is mirrored back to the scan's frame;
    # StuffedLungs is saved without, so it is drawn mirrored back here.
    stuffed = load("StuffedLungs", True)
    pevol = load(log["pe_volume"], False) if log.get("pe_volume") else None

    # The slices to draw: through the largest clot of the mask, else the middle.
    if mask is not None and mask.any():
        mlab, mn = components(mask)
        sizes = np.bincount(mlab.ravel())[1:]
        big = np.argwhere(mlab == (int(np.argmax(sizes)) + 1))
        cz, cy, cx = [int(v) for v in big.mean(0)]
    else:
        cz, cy, cx = nz // 2, ny // 2, nx // 2
    if args.slice is not None:
        cz = args.slice
    results = {"scan": name, "dims": list(dims), "spacing": [round(float(s), 4) for s in spacing],
               "exit": log.get("exit"), "seconds": log.get("seconds"), "crash": log.get("crash"),
               "materials": log["materials"], "ranges": log["ranges"],
               "ranges_from": log["ranges_from"], "slice_z": cz,
               "timers": log["timers"], "seed_points": log.get("seed_points")}

    ax_lung = gray(hu[cz], -500, 1500)
    ax_med = gray(hu[cz], 100, 700)

    # 1. The EM classification: each voxel's cluster by the ranges the log printed (applied to the
    # undiffused input, so edges differ a little from the legacy code's own).
    if log["materials"]:
        cls = np.zeros((ny, nx), np.int32) - 1
        for k, (lo, hi) in sorted(log["materials"].items()):
            cls[(vol[cz] >= lo) & (vol[cz] <= hi)] = k
        rgb = np.zeros((ny, nx, 3), np.uint8)
        for k in range(len(CLASS_COLORS)):
            rgb[cls == k] = CLASS_COLORS[k]
        legend = ", ".join("%d: %d-%d (%.0f..%.0f HU)" % (k, lo, hi, lo * 16 - 1024, hi * 16 - 1008)
                           for k, (lo, hi) in sorted(log["materials"].items()))
        results["materials_hu"] = legend
        save_panels(os.path.join(args.images, name + "_1_classes.png"), [ax_lung, rgb],
                    ["scan z=%d (lung window)" % cz, "EM clusters (colour = index)"], args.scale)

    # 2. Lungs and heart.
    if stuffed is not None:
        s = stuffed[cz]
        layers = [(s == 100, (60, 120, 255), 0.45), (s == 200, (60, 200, 255), 0.45),
                  (s == 150, (255, 40, 40), 0.5), (s == 170, (255, 170, 60), 0.35),
                  (s == 230, (255, 255, 0), 0.6), ((s >= 60) & (s <= 90), (200, 0, 255), 0.6)]
        save_panels(os.path.join(args.images, name + "_2_lungs_heart.png"),
                    [ax_lung, overlay(ax_lung, layers)],
                    ["scan z=%d" % cz, "lung blue, heart red, soft tissue orange, vessels yellow"],
                    args.scale)
        results["stuffed_classes"] = {STUFFED.get(int(v), str(int(v))): int(c) for v, c in
                                      zip(*np.unique(stuffed, return_counts=True))}

    # 3. The artery tree and 4. the PE candidates.
    if pevol is not None:
        art = pevol == 170
        vein = pevol == 150
        pe = pevol == 255
        results["pe_volume_classes"] = {PEVOL.get(int(v), str(int(v))): int(c) for v, c in
                                        zip(*np.unique(pevol, return_counts=True))}
        mip_a = art.any(1)  # coronal (z, x)
        mip_v = vein.any(1)
        mip_p = pe.any(1)
        cor = gray(hu.max(1), 300, 1200)  # a coronal MIP of the scan
        layers = [(mip_v, (60, 120, 255), 0.6), (mip_a, (255, 40, 40), 0.7)]
        tree = overlay(cor, layers)  # z = 0 is the head (prepare), so the head is up
        pe_layers = [(mip_a, (255, 40, 40), 0.35), (mip_p, (255, 0, 255), 0.9)]
        if mask is not None:
            pe_layers.append((outline(mask.any(1)), (0, 255, 0), 1.0))
        pe_img = overlay(cor, pe_layers)
        save_panels(os.path.join(args.images, name + "_3_artery_tree.png"),
                    [tree, overlay(ax_med, [(vein[cz], (60, 120, 255), 0.6),
                                            (art[cz], (255, 40, 40), 0.6)])],
                    ["coronal MIP: arteries red, veins blue", "z=%d" % cz], args.scale)
        ax_layers = [(art[cz], (255, 40, 40), 0.3), (pe[cz], (255, 0, 255), 0.8)]
        if mask is not None:
            ax_layers.append((outline(mask[cz]), (0, 255, 0), 1.0))
        save_panels(os.path.join(args.images, name + "_4_pe.png"),
                    [pe_img, overlay(ax_med, ax_layers)],
                    ["coronal MIP: candidates magenta, expert mask green", "z=%d" % cz], args.scale)

        # Hits, misses and false positives, by connected component, with a tolerance of
        # args.tolerance voxels around each clot.
        plab, pn = components(pe)
        results["candidates"] = pn
        results["candidate_voxels"] = int(pe.sum())
        if mask is not None:
            mlab, mn = components(mask)
            near = dilate(mask, args.tolerance)
            hits = sum(1 for k in range(1, mn + 1) if (pe & dilate(mlab == k, args.tolerance)).any())
            fps = sum(1 for k in range(1, pn + 1) if not (near & (plab == k)).any())
            in_tree = (dilate(art | vein, 1) & mask).sum()
            results.update({"clots": mn, "clot_voxels": int(mask.sum()), "hits": hits,
                            "misses": mn - hits, "false_positives": fps,
                            "tolerance_voxels": args.tolerance,
                            "clot_voxels_in_tree": int(in_tree)})
    with open(os.path.join(args.images, name + "_judge.json"), "w", newline="\n") as f:
        json.dump(results, f, indent=2, default=str)
        f.write("\n")
    print(json.dumps({k: v for k, v in results.items() if k != "timers"}, indent=1, default=str))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build")
    b.add_argument("--work", default=default_work())
    b.add_argument("--volrover", help="an existing volrover checkout (must be at the pinned sha)")
    b.add_argument("--config", default="RelWithDebInfo")
    p = sub.add_parser("prepare")
    p.add_argument("scan")
    p.add_argument("--mask")
    p.add_argument("--out", required=True, help="DIR/NAME; _00 is appended")
    p.add_argument("--spacing", type=float, nargs=3)
    p.add_argument("--flip-z", action="store_true",
                   help="reverse the slice order (the legacy code needs the head at z = 0; DICOM "
                        "series are already read head first)")
    p.add_argument("--mask-flip-z", action="store_true",
                   help="reverse the mask's slices before matching them to the scan")
    r = sub.add_parser("run")
    r.add_argument("rawiv")
    r.add_argument("--exe")
    r.add_argument("--ranges", metavar="'L0 L1 S0 S1 M0 M1 V0 V1'",
                   help="the material ranges VesselExtraction gets (lungs, soft tissue, muscle, "
                        "vessels, on the 0..255 scale) instead of the EM clusters' fixed indices, "
                        "as the 2006 runs set them by hand (README.md)")
    j = sub.add_parser("judge")
    j.add_argument("rawiv")
    j.add_argument("--images", required=True)
    j.add_argument("--slice", type=int)
    j.add_argument("--tolerance", type=int, default=2)
    j.add_argument("--scale", type=float, default=1.0)
    args = ap.parse_args()
    {"build": cmd_build, "prepare": cmd_prepare, "run": cmd_run, "judge": cmd_judge}[args.cmd](args)


if __name__ == "__main__":
    main()
