# pedetection-goldens: legacy PEDetection, built and run for V11a

Sangmin Park's pulmonary-embolism detection (PEDetection, 2006, advisor Chandrajit Bajaj) is V11
of docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4. Its first step, V11a, asks whether the legacy
code can be made to run and gives sensible results, before anything is ported. This directory
builds that code and runs it. Its findings are in
[docs/roadmap/PEDETECTION-FEASIBILITY.md](../../docs/roadmap/PEDETECTION-FEASIBILITY.md).

**Research code; not for clinical use.** It was never validated for diagnosis, and neither is
anything here.

PEDetection is UT LGPL-2.1, as libcvc is. Nothing built here is linked into libcvc, cvcGL or
pycvc, and nothing here is installed or packaged. No patient data is committed; the report says
where the scans it used came from.

```bash
PY=~/ped-py/bin/python3.12   # the cvcpkg prefix below
$PY -I tools/pedetection-goldens/run_pedetection.py build              # fetch and build
$PY -I tools/pedetection-goldens/run_pedetection.py prepare SERIES_DIR --mask MASK.mat --out DIR/NAME
$PY -I tools/pedetection-goldens/run_pedetection.py run DIR/NAME_00.rawiv
$PY -I tools/pedetection-goldens/run_pedetection.py run DIR2/NAME_00.rawiv --ranges "1 32 52 62 63 71 72 140"
$PY -I tools/pedetection-goldens/run_pedetection.py judge DIR/NAME_00.rawiv --images DIR/img
$PY -I tools/pedetection-goldens/make_phantom.py /tmp/ped/phantom      # a synthetic scan
```

Give each run its own directory: the legacy code reuses the intermediate files it finds beside the
input (below). `--ranges` gives the vessel stages fixed material ranges instead of the EM clusters
(below); the report says why and which.

You need git, cmake and a C++ compiler. Ninja is used when it is on PATH. `build --work DIR` says
where the checkout and the build go (default: the system temp directory); `--volrover DIR` uses an
existing checkout instead of fetching one.

The Python comes from cvcpkg, nothing from PyPI: an interpreter and the packages the scripts
import (numpy and Pillow; pydicom for DICOM series; scipy for MATLAB masks), each built from source
by cvcpkg. Linux x86_64 and Windows x86_64 have all of them (scipy-cp312 has no macOS build):

```bash
cvcpkg install python312 numpy-cp312 pillow-cp312 pydicom-cp312 scipy-cp312 --prefix ~/ped-py --config release
~/ped-py/bin/python3.12 -I tools/pedetection-goldens/run_pedetection.py ...   # Linux
~/ped-py/python.exe -I tools/pedetection-goldens/run_pedetection.py ...       # Windows
```

`-I` keeps the user's site-packages and `PYTHON*` variables out, so only the prefix's packages
import.

## What is built

- **The library:** the 20 files that `src/PEDetection/CMakeLists.txt` compiles, as they are at
  the pinned commit (`volrover.sha`), with `inc/PEDetection/CompileOptions.h` as it is: the
  anisotropic diffusion, gradients and their diffusion, GVF seed points, automatic
  initialisation, second derivatives, the EM classification, and `VESSELSEG` with
  `PE_DETECTION`. Warnings are off and there is no floating-point contraction.
- **The driver:** `pedetection_driver.cpp` calls `PEDetection(const char*)` in `main.cpp`, the entry
  VolumeRover would have called. It sets stdout unbuffered, opens files in binary mode on Windows
  (the legacy code uses POSIX `open`/`read`/`write` without `O_BINARY`), and on Windows prints a
  stack when the legacy code crashes.

## Every change to the legacy code

None of these changes what the code computes, unless you set `PEDETECTION_RANGES` (below).

- **Shimmed headers** (`shim/`): the pre-standard `<map.h>`, `<deque.h>`, `<stack.h>`,
  `<iostream.h>`, `<fstream.h>`, `<stream.h>` and `<streambuf.h>` include the standard header and
  `using namespace std;`, as the old headers did. `<VolMagick/VolMagick.h>` is a `VolumeFileInfo`
  that reads a rawiv header, infers the voxel type from the file size and scans the value range, as
  the real one does; `<VolMagick/endians.h>` is `big_endian()`.
- **Windows only** (`shim-win32/`): `<unistd.h>` maps to the CRT's `<io.h>` and defines the
  `S_I*` permission bits; it is force-included, because `GVF.cpp` calls `open` and `read` with its
  `<unistd.h>` behind `#ifndef _WIN32`. `<sys/time.h>` is empty (the Timer uses `time()`).
- **Two patches to `VesselSeg.cpp`**, applied to a copy in the build tree; each must apply or the
  configure stops:
  - two empty arrays of radiologist-marked spheres (`P41_PESpIDs_i[] = { }` and
    `PAl_PESpIDs_i[] = { }`), which GCC takes as zero-length arrays and MSVC rejects: each gets one
    unused element, and the count read from it is 0, as before;
  - `int LastZ_i[WtimesH_mi]`, a variable-length array (a GCC extension) of 512 × 512 ints on the
    stack in `LungBinarySegment2`, is allocated with `new` instead.
- **One opt-in hook in `Control.cpp`**, also applied to a copy: just before `VesselExtraction`,
  if `PEDETECTION_RANGES` is set, the driver's `pedetection_override_ranges` replaces the eight
  material ranges the EM clusters gave by fixed index (lungs, soft tissue, muscle, vessels, each a
  minimum and maximum on the 0..255 scale). Unset, the hook does nothing and the code computes
  what it did. The 2006 runs set these ranges by hand for each patient; the calls they used are
  commented out after the live one. The hook lets the stages after the classification be judged on
  their own.
- **Compiler flags:** C++14 (the code uses `register` and passes string literals as `char*`);
  `-fpermissive` with GCC; `/permissive /bigobj` with MSVC, and `/wd4716`, because
  `PEDetection.cpp`'s `FindBranches` and `VesselTracking_Auto`, two stubs that nothing calls, end
  without returning their `double`; a 256 MB stack, as the 2006 runs raised theirs.

## Inputs

`prepare` writes what the 2006 runs read: one `uchar` per voxel, `(HU + 1024) / 16` clipped to
0..255, as a big-endian rawiv file named `<name>_00.rawiv`, with the head at z = 0. A DICOM series
is read head first and its mask (an array in InstanceNumber order) reordered to match; other
formats need `--flip-z` if they are stored feet first. These choices matter:

- The legacy code takes z = 0 as the top of the chest and y = 0 as anterior, without saying so:
  `Finding_Artery` looks for the pulmonary trunk's bifurcation at z ≤ Depth/2, and `ClassifyBranch`
  calls the branch toward the heart "down" when it runs to +z and −y.
- `PEDetection(const char*)` stretches the file's own minimum and maximum to 0..255, and
  `Control.cpp` then reads the eight EM clusters by fixed index (lungs 1–2, soft tissue 3, muscle
  4, vessels 5–6). The 2006 patients' ranges, commented after that call, are where these materials
  fall on this scale: lungs up to 14–54, muscle within 49–73, vessels from 61–92 up to 104–255. A
  `uchar` file is taken as it is, so the scale does not depend on a scan's extremes.
- `PE_Detection` reads a patient number from the name's last two characters and looks up that 2006
  patient's radiologist-marked spheres, for the sensitivity it prints. `_00` matches none of them.

The legacy code writes its intermediate files beside the input and reuses them on the next run
(`*.Init`, `*_DiffusionR03.second`, `*_GradientVectors.GVF`, `*_StuffedLungs.rawiv`,
`*_DistanceBloodVessels.rawiv`, `*_2ndD_NoFragments.rawiv`), so give each scan its own directory
and delete them to start again.

`make_phantom.py` draws a cartoon chest CT angiogram with one clot, for running the code without
patient data. Its labels say where the clot is. The legacy code does not get through it yet: it
crashes in the heart boundary search as written, and at the artery root with `--ranges` (the
report's defects 3 and 4).

## What `judge` draws

For one axial slice (through the expert mask's largest clot, or `--slice`) and a coronal maximum
projection:

1. `_1_classes.png`: the EM clusters, by the ranges the log printed;
2. `_2_lungs_heart.png`: `*_StuffedLungs.rawiv`, the lungs, heart, soft tissue and lung vessels;
3. `_3_artery_tree.png`: the arteries and veins of the final `*_SB_NN.rawiv`;
4. `_4_pe.png`: its PE candidates (value 255) over the expert mask's outline.

`_judge.json` holds the log's ranges and timings, the classes' voxel counts, and the hits, misses
and false positives by 26-connected component, with a tolerance of `--tolerance` voxels (default
2) around each clot. The vessel stages work on a copy of the volume mirrored in x
(`cVesselSeg::setData(data, ..., true)`). The `SB_NN` volumes are saved with `FlipX`, which mirrors
them back to the scan's frame; `*_StuffedLungs.rawiv` is saved without it, so `judge` mirrors that
one back.
