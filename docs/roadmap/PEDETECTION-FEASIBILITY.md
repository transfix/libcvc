# PEDetection feasibility (V11a)

V11 in [VOLROVER-TEXMOL-APPS-ROADMAP.md](VOLROVER-TEXMOL-APPS-ROADMAP.md) §2.4 asks whether Sangmin
Park's legacy pulmonary-embolism detection (PEDetection, 2006, UT LGPL-2.1) can be made to run and
gives sensible results, before anything is ported. This is V11a's answer. The tool that made it is
[tools/pedetection-goldens](../../tools/pedetection-goldens/README.md).

**Research code; not for clinical use.** Neither the legacy code nor anything here was validated
for diagnosis. The numbers below come from five scans and say nothing about clinical performance.

**Status: decided.** Joe, 2026-11-28, asked "Stop PEDetection at V11a, as the report recommends?",
answered "Stop, but do V11b". V11c and V11d are stopped. V11b, the data-driven EM material
classifier, goes ahead. If PE detection is wanted later, it starts from a current method with a
public benchmark, not from this code.

## Summary

- **It builds and runs.** The 20 compiled files build with MSVC 2022, unchanged except for a header
  shim, two patches for GNU extensions and an opt-in hook. A full run takes 4–6 minutes and
  1.5–1.8 GB on one core.
- **As written, it fails on all five public scans.** Its EM step finds 11 or 12 clusters where the
  code expects 8 and reads them by fixed index. So its "blood vessel" range lands on soft tissue
  (uchar 52–67, about −190 to +50 HU) on every scan, and its stack array of ranges overflows.
  Three runs then crash on legacy bugs. The other two finish with soft tissue labelled as vessels
  and find nothing.
- **With the material ranges set by hand**, as the 2006 runs did (Control.cpp keeps their calls,
  commented out), all five runs finish. The lungs are good. The "heart" label takes in every
  contrast-filled great vessel. The artery tree mostly fails: two scans get no artery voxels at all.
  Detection finds 1 of 8 expert clot regions, with 12 false positives over the five scans, 9 of
  them on the scan without PE.
- **Ten legacy defects** turned up: memory errors, unchecked failure paths, a mirrored gradient
  field, and implicit orientation assumptions. They are listed below.
- **Recommendation: stop V11c and V11d as a port.** Porting VesselSeg's 26.8k lines would reproduce
  a detector that misses most clots on current scans; making it work is new research, not a port.
  V11b, an EM material classifier whose cluster roles come from the data, is a small, separable
  piece that is useful beyond CT, if it is wanted on its own merits.

## What ran

- **Code:** transfix/volrover at 9c9ddec, `src/PEDetection` and `inc/PEDetection`: the 20 files its
  CMakeLists.txt compiles, with `CompileOptions.h` as it is (VESSELSEG and PE_DETECTION on). The
  tool's
  [README](../../tools/pedetection-goldens/README.md#every-change-to-the-legacy-code)
  lists every change: pre-standard header shims, a VolMagick header shim, Windows `unistd.h`, two patches for GNU
  extensions MSVC rejects (zero-length arrays, a variable-length array), `/wd4716` for two uncalled
  stubs, and one opt-in hook. None of them changes what the code computes unless the hook is used.
- **Build:** Windows 11, MSVC 19.44, RelWithDebInfo, C++14, `/fp:precise`, a 256 MB stack.
- **Driver:** `pedetection_driver.cpp` calls `PEDetection(const char*)` in main.cpp, as VolumeRover
  would have, with unbuffered stdout and a stack trace on a crash.
- **Python:** reading DICOM and the masks uses pydicom and scipy from cvcpkg columns
  (`python312`, `numpy-cp312`, `pillow-cp312`, `pydicom-cp312`, `scipy-cp312`), nothing from PyPI.

### Data

[FUMPE](https://doi.org/10.6084/m9.figshare.c.4107803) (Ferdowsi University of Mashhad's PE
dataset): 35 CT pulmonary angiograms with expert PE masks, under
[CC BY 4.0](https://creativecommons.org/licenses/by/4.0/). Five patients were used, chosen to cover
central, peripheral and no PE. The figshare files were PAT001, PAT002, PAT005, PAT021, PAT024 and
`Ground Truth.rar`: 206,157,155 bytes, each matching figshare's MD5. They were kept outside the
repository and are not committed, and CI does not fetch them.

> Masoudi M., Pourreza H.-R., Saadatmand-Tarzjan M., Eftekhari N., Zargar F. S., Rad M. P. A new
> dataset of computed-tomography angiography images for computer-aided detection of pulmonary
> embolism. *Scientific Data* 5, 180180 (2018). https://doi.org/10.1038/sdata.2018.180

| Scan | Slices | Pixel, slice (mm) | FUMPE PE regions (central / peripheral) | Expert mask: 3D regions, voxels |
|---|---|---|---|---|
| PAT001 | 201 | 0.62, 1.0 | 46 / 34 | 2, 19,054 |
| PAT002 | 185 | 0.59, 1.0 | 0 / 21 | 2, 1,548 |
| PAT005 | 217 | 0.63, 1.0 | 71 / 92 | 1, 92,229 |
| PAT021 | 217 | 0.64, 1.0 | 51 / 0 | 3, 116,918 |
| PAT024 | 139 | 0.57, 1.5 | none | 0 |

"3D regions" are the mask's 26-connected components; FUMPE counts regions per slice, so its counts
are larger.

### Preprocessing

`run_pedetection.py prepare` does all of it:

1. Read the DICOM series and convert it to Hounsfield units with its rescale slope and intercept.
2. Put the slices **head first** (z = 0 at the top of the chest), with rows running anterior to
   posterior as DICOM stores them. The legacy code assumes both without saying so.
   `Finding_Artery` looks for the pulmonary trunk's bifurcation at z ≤ Depth/2 and takes the
   smallest z. `ClassifyBranch` calls the branch toward the heart "down" when it runs to +z and −y.
   FUMPE stores its series feet first. A feet-first PAT002 run crashed at "Cannot find the artery
   root".
3. Map to one byte per voxel, `(HU + 1024) / 16` clipped to 0..255, and write a big-endian rawiv
   file named `PATnnn_00.rawiv`. The 2006 per-patient ranges commented in Control.cpp fall on this
   scale: lungs up to uchar 14–54, muscle within 49–73, vessels from 61–92 up to 104–255. The
   `_00` suffix matters because `PE_Detection` reads a 2006 patient number from the name's last
   two characters.
4. Reorder the expert mask (`.mat`, slices in InstanceNumber order) to the same slices.

FUMPE's contrast is in the range the 2006 code saw. The blood pool peaks at 184–296 HU (uchar
75–82), and the commented 2006 vessel ranges start at uchar 61–92 (−50 to 450 HU).

## What broke, and why

**As written, the classification picks the wrong materials.** `cInitialValue` finds 11 to 21
initial values on these scans. The phantom gives 8, and the code's eight-entry arrays suggest the
2006 scans did too. The EM loop starts at min(12, that) clusters (11 on PAT002, 12 on the others)
and stops after the first `VesselExtraction`. Control.cpp then reads the materials by fixed index:
lungs from cluster 1 to 2, soft tissue 3, muscle 4, vessels 5 to 6. With 12 clusters, clusters 0–3
are wide and overlap, and 4–11 are narrow. The blood pool lands in clusters 8–9.

| Scan (as written) | "Lungs" | "Vessels" | Outcome |
|---|---|---|---|
| PAT001 | 3–96 | 54–67 | finished; 266k "artery" and 1.78M "vein" voxels, mostly soft tissue; no candidates |
| PAT002 | 3–128 | 56–65 | finished; 59k "artery" and 1.08M "vein"; no candidates |
| PAT005 | 7–92 | 57–62 | heap corruption in `Finding_Boundaries_Heart_BloodVessels` (defect 3) |
| PAT021 | 4–86 | 60–64 | access violation after "Cannot find the artery root" (defect 4) |
| PAT024 | 3–77 | 52–61 | heap corruption, as PAT005 |

The synthetic phantom (`make_phantom.py`) ends in defect 3 as written. With the hand-set ranges
below it ends in defect 4, because its cartoon arteries give no root. So it cannot serve as a CI
smoke test as it stands.

**The defects**, each in the legacy code at 9c9ddec:

1. **Stack overflow in the range table.** Control.cpp:1000 declares `T RangeMin[8], RangeMax[8]`
   and fills one entry per cluster, 11 or 12 on these scans.
2. **Cluster roles by fixed index** (Control.cpp:1028–1038), so the roles are wrong whenever the
   cluster count is not the 2006 one. The commented per-patient calls after it show that the 2006
   runs often set the ranges by hand.
3. **Decrementing `end()` of an empty map.** VesselSeg.cpp:23949–23955 is a `do … while` whose first
   pass takes `--CCHeartBoundary_map.end()` and erases it, even when no heart boundary component of
   100 voxels was found. The result is heap corruption ("Num CC = 000000" in the log).
4. **No failure path in `Finding_Artery`.** After "Cannot find the artery root"
   (VesselSeg.cpp:20192) it carries on with the root unset and reads element 0 of empty stacks. It
   crashes in `cStack::DoesExist` (Stack.cpp:106) from VesselSeg.cpp:20220.
5. **A read past the array in the GVF quicksort.** GVF.cpp:2045 tests `Locs[left*3 + …] <= pivot`
   before `left <= high`, so it reads one element beyond the end. AddressSanitizer reports it during
   seed-point initialisation. The normal build gets past it.
6. **A mirrored gradient field.** `cVesselSeg::setData(data, …, true)` (Control.cpp:982,
   VesselSeg.cpp:5394) mirrors the volume in x, and the vessel stages work on that copy, on purpose.
   `setGradientVectors` (VesselSeg.cpp:5493) moves the vectors to their mirrored positions but does
   not negate their x components, so every gradient's x direction is reversed.
7. **Debug saves that mirror live data.** `SaveVolumeRawivFormat(…, FlipX = true)` mirrors the array
   it saves in place. `Removing_Outside_Lung` saves the live lung labels that way twice
   (VesselSeg.cpp:23103, 23127). Between those saves the labels and the data disagree on left and
   right. Each output's frame also depends on how it was saved: the `SB_NN` volumes are in the
   scan's frame and `StuffedLungs` is mirrored.
8. **Implicit orientation.** It assumes the head is at z = 0 and anterior is at y = 0
   (preprocessing, above), and the lung seed search assumes the lungs fill z = D/4..D/2.
9. **Global state and side effects:** 207 `exit()` calls in the compiled files; parameters in
   globals; stages picked by `#define`; intermediate files written beside the input and reused on
   the next run, even when the input or the ranges changed.
10. **2006 evaluation built into detection.** `PE_Detection` reads a patient number from the
    file name to look up the 2006 radiologist spheres, and prints `Sensitivity = nan` for any other
    scan.

## Results, with the ranges set by hand

To judge the stages after the classification on their own, the hook gives `VesselExtraction` one
set of ranges for all five scans, taken from standard HU windows:

- lungs uchar 1–32 (−1008 to −496 HU);
- fat as "soft tissue" 52–62;
- muscle 63–71 (−16 to +128 HU), which holds the clots (median 60–76 HU inside the masks);
- contrast vessels 72–140 (128 to 1232 HU).

`run_pedetection.py run --ranges "1 32 52 62 63 71 72 140"` reproduces it. All five runs exited 0
in 244–352 s.

| Scan | Lungs | Heart label | Artery / vein voxels | Candidates (voxels) | Clot regions hit | False positives |
|---|---|---|---|---|---|---|
| PAT001 | good | heart and great vessels | 0 / 50,822 | 0 | 0 of 2 | 0 |
| PAT002 | good | heart and great vessels | 31,761 / 16,775 | 3 (708) | 0 of 2 | 3 |
| PAT005 | good | heart and great vessels | 4,057 / 58,028 | 2 (108) | 1 of 1 | 0 |
| PAT021 | right lung collapsed by an effusion | heart and great vessels | 0 / 10,129 | 0 | 0 of 3 | 0 |
| PAT024 | good | heart and great vessels | 9,649 / 15,577 | 9 (694) | (no PE) | 9 |

A hit means a candidate within 2 voxels of the region; a false positive is a candidate within 2
voxels of no clot.

- **Lungs:** `StuffedLungs`' lung labels overlap the air inside the body (below −512 HU) with IoU
  0.74–0.77, on every eighth slice through the middle half. That is good, apart from PAT021's
  collapsed right lung.
- **Heart:** the "heart" class (value 150 in `StuffedLungs`, 70 in the PE volume) covers the
  cardiac chambers and every contrast-filled great vessel next to them: aorta, pulmonary trunk,
  superior vena cava and descending aorta. Separating the pulmonary trunk from the aorta, which the
  artery tree needs, does not happen.
- **Artery tree:** the tracing from the trunk outward labels few or no arteries. Two scans have no
  artery voxels, and on PAT005 only 9,350 of the clot's 92,229 voxels touch the vessel labels. The
  2006 approach, chains of maximal spheres from the heart, does not find the trunk's bifurcation on
  these scans.
- **Detection:** 1 of the 8 expert clot regions is hit, with 12 false positives over five scans.
  The one hit is a small candidate in PAT005's left lower-lobe clot; PAT005's large right
  pulmonary artery clot is missed. The 9 false positives on PAT024, the scan without PE, sit in the
  right hilar arteries.

The images (`judge`'s four panels per scan: classes, lungs and heart, artery tree, candidates
against the mask) were made locally and are not committed, because they show patient scans.
FUMPE's licence would allow them with credit. `run_pedetection.py judge` remakes them from a run.

## What V11b–V11d would cost

| Phase | What it would be | Estimate | Comment |
|---|---|---|---|
| V11b | EM material classification as a `cvc::volume` job, with each cluster's role found from the data (HU windows or histogram peaks) instead of a fixed index | M (1–2 weeks) | Separable, and the step that most clearly needs replacing; useful for any CT or MR volume. Port the EM (about 2k lines with its initialisation), not the indices. |
| V11c | Lungs, heart, artery tree and detection as resumable steppers | L–XL (6–10 weeks), outcome uncertain | A faithful port reproduces defects 3–7 and the results above. Making it work means new methods for separating the trunk from the aorta, tracing arteries and rejecting false positives: research, not a port. |
| V11d | `volume/pe_detection.ari`, a demo and arirov's window | S–M (1–2 weeks) after V11c | Only worth it if V11c gives results worth showing. |

**Recommendation:** stop at V11a for detection. Do V11b only if a data-driven EM classifier is
wanted for its own sake. If PE detection is wanted later, start from a current method with a
public benchmark (FUMPE, CAD-PE) rather than from this code.

## Reproducing it

The tool's [README](../../tools/pedetection-goldens/README.md) has the commands: `build` (fetch
volrover at the pinned sha and build), `prepare` (a DICOM series and its mask), `run` (with or
without `--ranges`) and `judge`. It needs git, cmake, a C++ compiler, and the cvcpkg Python columns
above. The scans come from the FUMPE link above, once their licence is accepted.
