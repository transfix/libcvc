# Material classes (EM)

`cvc::classify_materials` splits a volume's values into materials: a mixture of Gaussians, one per
material, fitted to the volume's histogram by expectation maximization. Each material's role comes
from its own values, which on CT means its mean in Hounsfield units.

This is the classification step of Sangmin Park's PEDetection (2006, UT LGPL-2.1), ported as V11b
of [VOLROVER-TEXMOL-APPS-ROADMAP.md](roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md) §2.4. Joe,
2026-11-28: "Stop, but do V11b". PEDetection read its clusters' roles by fixed index (lungs 1–2,
muscle 4, vessels 5–6), so on current scans, which give 11 or 12 clusters, it took the wrong
materials. Here roles come from the data, and the classifier works on any volume.

The header, [`material_classes.h`](../inc/cvc/volume/material_classes.h), says what each step does
and where it differs from PEDetection. The parameters are in
[PORT_PARAMETERS.md](PORT_PARAMETERS.md#material_params).

## Running it

```cpp
cvc::material_classes m = cvc::classify_materials(ct);        // or material_job(vol, p): a stepper
m.classes[k].mean, .sigma, .weight, .lo, .hi, .role           // darkest first
m.role_ranges                                                  // {role, lo, hi}, with CT roles
*m.labels                                                      // UChar: each voxel's class
*m.role_labels                       // with CT roles, UChar: each voxel's role index (null without)
```

```bash
cvc materials ct.rawiv labels.rawiv --json materials.json --role-labels roles.rawiv
cvc materials ct_bytes.rawiv --hu-slope 16 --hu-intercept -1016   # values that are not HU
cvc materials mr.rawiv labels.rawiv --classes 4 --roles none
```

```lisp
(volume.materials "data.ct.volume")               ; the waiting form: a dict of labels, role_labels
                                                  ; (nil without CT roles) and classes
(volume.materials-start "data.ct.volume" nil "materials")   ; for an action: the job's keys
```

```python
m = pycvc.classify_materials(ct)                  # or material_job(ct, classes=4, ...)
m.classes, m.role_ranges, m.labels_array(), m.role_labels_array()
```

In Ariadne, `cvc://components/params/material_classes_panel.ari` is the parameters' panel,
generated from the table (PP1, `cvc::param_panel_ari`). Its `material_classes_panel` window, or
its `material_classes_params` widgets in a window of one's own, binds each field to
`<keys>.<field>`, `materials.<field>` by default. Those are the keys `cvc::params_from_state` reads.

The job runs a slice at a time, through these phases: range, histogram, seeds, initialise, em,
labels. It keeps no state outside itself, and it runs on wasm (the ports lane runs its test under
node).

## The demo

[`material_classes.ari`](../examples/ariadne/documents/material_classes.ari) runs it on a chest CT:
the FUMPE case PAT001, a CT pulmonary angiogram with an expert's clot mask, from the cvcpkg data
package `cvc/fumpe-pat001` (CC BY 4.0; research use, not for clinical use). The document's `data:`
block loads the package's CT and mask, so the wasm app fetches them the same way and nothing is
bundled. Once the CT is in, the classifier runs as a job (`volume.materials-start`, with
`hu_intercept -1024` since the package keeps DICOM stored values). Its role labels go back into
the CT's dataset (`data-put "ct" "roles"`), and an overlay plane draws them through one fixed
palette: lungs blue, fat yellow, soft tissue pink, contrast-filled vessels red, bone white. The
mask is drawn over both in green. `--package` takes a local copy of the package instead.

Its golden (`src/cvcGL/test/golden/material_classes.ari`) is the same document on a synthetic
chest phantom (`data/chest_phantom.py`), so no patient image is committed. The wasm gallery's card
(`material_classes_ari` in `examples/web/demos.json`) shows that phantom too, rendered by
`arigl snapshot --width 1024 --height 576` on the golden document; the demo behind it loads the
patient scan.

## Roles

With CT roles, each class is named by its mean in HU. Roles are applied when asked for (`roles ct`),
or automatically when the values reach both −900 HU or below and 0 HU or above, after `hu_slope`
and `hu_intercept`.

| Role | Mean (HU) |
|---|---|
| air | below −900 |
| lung | −900 to −400 |
| partial_volume | −400 to −150 |
| fat | −150 to −20 |
| soft_tissue | −20 to 100 (muscle, organs, unenhanced blood, clot) |
| contrast | 100 to 450 (enhanced vessels) |
| bone | 450 and up |

A class's index depends on the scan: one CT may have two lung classes and another one. The role
labels give each voxel its role's index instead, the same in every scan, so one transfer function
colours any of them: 0 air, 1 lung, 2 partial_volume, 3 fat, 4 soft_tissue, 5 contrast, 6 bone
(`material_role_name(i)`, `material_role_index(name)`).

A material may get more than one class. A role's range is the union of its classes', so the
grouping is done by the roles rather than by merging classes. With CT roles, only near-duplicate
classes are merged (`separation`, 0.5σ by default). Without roles, two neighbouring classes with
no dip between them in the histogram are merged too.

## Checked against PEDetection

The inputs were five FUMPE cases (Masoudi et al., *Scientific Data* 5:180180, 2018; CC BY 4.0),
used locally and not committed. They were prepared as PEDetection reads them: bytes,
(HU + 1024) / 16, head first (`tools/pedetection-goldens`). The comparison is with three things:
- the ranges PEDetection's own EM gave by fixed index, from its run logs;
- the ranges set by hand for its stages after the classification (lungs 1–32, fat 52–62,
  muscle 63–71, vessels 72–140);
- `cvc materials` with its defaults, `--hu-slope 16 --hu-intercept -1016`, as role ranges.

All values below are on the byte scale.

| Case | PEDetection (fixed index): lungs, muscle, vessels | air | lung | fat | soft tissue | contrast | bone |
|---|---|---|---|---|---|---|---|
| PAT001 | 3–96, 29–53, 54–67 | 0–4 | 5–51 | 52–64 | 65–70 | 71–101 | 102+ |
| PAT002 | 3–128, 36–55, 56–65 | 0–11 | 12–51 | 52–61 | 62–67 | 68–89 | 90+ |
| PAT005 | 7–92, 55–56, 57–62 | 0–11 | 12–53 | 54–61 | 62–69 | 70–88 | 89+ |
| PAT021 | 4–86, 54–59, 60–64 | 0–9 | 10–32 (partial volume 33–51) | 52–63 | 64–74 | 75–106 | 107+ |
| PAT024 | 3–77, 28–51, 52–61 | 0–10 | 11–53 | 54–60 | 61–68 | 69–97 | 98+ |
| set by hand | | | 1–32 | 52–62 | 63–71 | 72–140 | |

- **PEDetection's fixed indices** picked soft tissue as "vessels" (uchar 52–67, about −190 to
  +50 HU) and a range from air to contrast as "lungs" on every case. Its EM found 11 or 12
  clusters, and the indices assumed 8.
- **The data-driven roles** agree with the hand-set ranges for fat and soft tissue within two or
  three values (32–48 HU). The differences:
  - air (below about −840 HU) is its own role, where the hand-set "lungs" started at 1;
  - lung runs to 51–53 (about −200 HU), past the hand-set 32 (−500 HU): the denser lung and
    partial-volume voxels count as lung. On PAT021, whose right lung is collapsed by an effusion,
    they are their own class, partial_volume (33–51);
  - contrast ends at 88–106 (about 400–700 HU), and above that is bone, where the hand-set
    vessels ran to 140 (1224 HU).
- **The scale does not matter.** PAT005 in HU as floats (`cvc import --voxels rescaled`) gives
  the same roles: air to −848, lung −848 to −400, partial volume −400 to −144, fat −144 to −32,
  soft tissue −32 to 112, contrast 112 to 400, bone 400 and up.
- **Limits:**
  - the EM ran its 100 iterations on these scans without meeting the tolerance, as PEDetection's
    did;
  - PEDetection's second initialisation pass, a region grown inside the gradient vector flow's
    boundary around each seed, is not ported;
  - the role windows are fixed;
  - MR and other data get no roles: give `classes`, or read the classes in order.

Research code; not for clinical use.
