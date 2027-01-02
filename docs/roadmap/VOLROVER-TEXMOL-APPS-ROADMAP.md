# VolumeRover and TexMol as Ariadne Applications — Roadmap (sketch)

**Status:** 2026-12-11. Joe accepted every §9 recommendation, then moved PEDetection from "left
behind" to a port, V11 (§9). CC1, PP1, V0, V1 and M0b were built in parallel sessions, and all five
have merged: PP1 (#1620), V1 (#1625), M0b (#1622), V0 (#1621) and CC1 (#1619). CC1 (§4.2, ARIADNE.md
§6.5) came with §7.6's fixes, and lists PP1's `params/` as a collection, V1's `tight_cocone` in
`mesh/` and V0's `volume_filters` in `volume/`. V11a has started, and Joe added per-case FUMPE data
packages to it (§2.4). V11b, T5b, SDK-4, SDK-7 and DT1 have merged too. **AR1 part 1 is built**
(§5.3): arirov, its data browser and every tool window master has. On 2026-12-08 Joe moved the
apps to their legacy repos (§9 item 2): arirov is a thin layer of documents in transfix/volrover
(transfix/volrover#54), beside the legacy code until parity, and arimol will be in
transfix/TexMol; libcvc keeps the pieces arirov needed (transfix/libcvc#1755). Part 2 gives
`arigl` a `test` for its tool runs and mesh_lab and fe_lab a dataset source. V2 (#1757) and V3
(#1759) have merged. V4, the HLS surface, is built in #1816: one port for VolumeRover's Tools ›
HLS Surface and TexMol's T2 HLevelSet, which V5 can start on. **AM1 has started** (§6.3): arimol
v1 has merged in transfix/TexMol#8, with the libcvc pieces it needed beyond arirov's,
`mol/surface` and `mol/rcsb` (PDB search); its HLS window comes next, on V4's port (#1816).

**Asked for (Joe, 2026-11-27):** "surely we arent done with the porting. we need whatever is left
in volrover and texmol that we havent ported, then we need new versions of both volrover and texmol
as ariadne applications and component collections".

**Based on:**
- libcvc `origin/master @ f152617d7`;
- transfix/volrover `@ 9c9ddec`: the legacy libraries under `src/<Lib>` and `inc/<Lib>`, the legacy
  app `src/VolumeRover2`, and `volrover3/`;
- transfix/TexMol `@ e621ebc`, as read for transfix/libcvc#1090;
- cy-pca/cyconv `docs/plan/PLAN.md @ 65cd3ef7` (the arirov, arimol and aridock plan).

**Scope.** Three parts:
1. The VolumeRover libraries that the first port plan left out (§2).
2. The TexMol phases not yet built (§3).
3. Component collections (§4), and arirov and arimol as Ariadne applications built from them (§5,
   §6), with the Ariadne pieces both need (§7).

**Companions:**
- [VOLROVER-LIBRARY-PORTS-ROADMAP.md](VOLROVER-LIBRARY-PORTS-ROADMAP.md): its §1 rules govern every
  port here, and its §7 "separate items afterwards" are part of §2.
- [TEXMOL-F2DOCK-ARISRV-ROADMAP.md](TEXMOL-F2DOCK-ARISRV-ROADMAP.md): its §8 phases are §3's list.
- [ARIADNE_SHELL.md](ARIADNE_SHELL.md): the shell that runs `.ari` documents as applications.
- [ARIADNE_SCRIPTING_HOSTS.md](ARIADNE_SCRIPTING_HOSTS.md): §7's "VolRover as an Ariadne app" and
  its phase D2. This plan replaces both.
- [ARIADNE.md](../ARIADNE.md) §6: `import:`, `include:`, `load:`, `link:` holes and the component
  library.
- cyconv's PLAN.md: §7 (arirov) and §8 (arimol), which this plan replaces for these two apps (§9
  item 1); §5's dev tools and §10's SDK items, which it keeps.

---

## 0. Summary

**Where the ports stand.**
- VolumeRover: every phase of the first plan is on master.
  - P0a–P0d: the app context, the shared pieces, the permissive libraries and the shared types.
  - P1, P2: the skeleton (transfix/libcvc#1157, #1402).
  - P3a, P3b, P4: the planar module, the contour tiler and `contour_lab` (#1164, #1332, #1397).
  - P5, P6: GenSeg and its paper mode (#1248, #1292).
  - P7: the viewport pieces (#1249).
  - P8–P10: `volume_grid` with its Probe, Segmentation and Contours tabs (#1400, #1401, #1423, #1443,
    #1452, #1451).
  - P11's docs are transfix/libcvc#1604. Its last item, retiring the legacy libraries from
    volrover, moves here (§5.4).
- TexMol: M0 part 1 (`cvc::mol`, #1427), T1 part 1 (`cvc::mol::blur`, #1428) and T5 (PocketTunnel
  and SecondaryStructures, #1439 and #1440) are on master, and T5b gives them their CLI, pycvc,
  intrinsics, `mesh_lab` requests and components (#1691). So is the skeleton of PDB 1GRL
  (#1430).
  Everything else in that plan's §8 is not started.

**What is left of VolumeRover** (§2). Every menu item of VolumeRover2 was checked against libcvc.
- The four volume filters and LBIE's meshing and quality improvement are already in libcvc. V0
  gave the three that lacked it the job form an Ariadne window drives, and the window.
- Not in libcvc, with a port planned (V1–V9): Tight Cocone as a feature, surface curation,
  super-secondary structures, the HLS surface, MMHLS, the level-set segmentations, the virus-map
  segmentations, SecStruct's density-based secondary structure, and SweetMesh's hex meshes. SDF2D
  (V10) waits until someone wants it.
- Sangmin Park's pulmonary-embolism detection (PEDetection) is V11. It starts with a feasibility
  step, because it has never run in volrover's build. Its test data, five FUMPE CT angiograms with
  expert clot masks, become cvcpkg data packages that a document fetches by `cvcpkg://`.
- ET Reconstruction is reserved by its authors ("All right are reserved") and links GPL FFTW, so it
  stays behind unless they relicense it.
- Left behind: ContourFilter, SweetLBIE, the multi-tile server, the ray tracer and SegServ (§2.3).

**What is left of TexMol** (§3): M0 part 2 with the molecular scene nodes, T1 part 2, T2 (whose
HLevelSet is the same port as VolumeRover's HLS surface), T3, T4,
T6, J0, R1–R3, F0–F4 and C1, as that plan has them.

**The apps** (§4–§6).
- Every feature ends as a component in a *collection*: `cvc://components/volume/`, `mesh/`, `mol/`
  and `dev/`. The `cvc://` resolver already reaches subdirectories; the tests and the wasm build
  need small changes (§4).
- arirov and arimol are `.ari` documents that assemble those components: a menu bar, a main view of
  the app's data, windows from the collections, and a data browser. They carry no native code,
  because a document cannot bring node types or intrinsics of its own; everything native is in
  libcvc (§1).
- No converter. VolumeRover2 is Qt3/Qt4-era code that cyconv's D6 already excludes, volrover3's ten
  dialogs mostly exist as components already, and every feature needs a new window over a new
  `cvc::` API anyway. cyconv's dev tools (state inspector, exec console) and its widget items stay
  on the list, as libcvc work (§7).
- Each app runs alone in `arigl`, `ariglx` and arigl-web first, and in the shell once the shell
  draws a mounted document's scene (SH3) and gives it the main view (SH6).
- When arirov passes VolumeRover2's parity list, VolumeRover2 and the legacy libraries retire from
  volrover's master (§5.4). When arimol passes TexMol's, TexMol's Qt app does the same (§6.3).

**Order** (§8). Three tracks can run at once:
1. collections, parameter panels and the missing widgets, then arirov v1 from what exists today;
2. the VolumeRover ports, each adding its window to arirov;
3. TexMol's M0 part 2 (the molecular nodes) and T1 part 2, then arimol v1.

---

## 1. Rules

The VolumeRover plan's §1 applies to every port here, unchanged:
- no GPL code, so no CGAL algorithm packages and no FFTW;
- no singletons, with everything on `cvc::app`;
- one API shape that pycvc wraps;
- parameters and data on the state tree;
- DSL intrinsics;
- the §1.7 test matrix, with an A/B against the legacy library where one builds;
- wasm from the first PR;
- every long routine a resumable stepper;
- no XML-RPC.

This plan adds five rules.

1. **A port ends in a component.** A port is done when its window is in a collection, with a demo
   document, a golden image and an arigl-web smoke case, as P2, P4 and P8–P10 did with
   `mesh_tools`, `contour_tiler` and `volume_grid`.
2. **Components view data on the state tree.** A component never loads a file and never copies
   data. It views what the app put on the state tree and follows changes, as `volren`,
   `volume_slice` and `volume_grid` share one volume since transfix/libcvc#1446. Opening a file is
   the app's job (§7.4).
3. **Native code lives in libcvc.** A document cannot register node types, widgets or intrinsics:
   - there is no plugin or `dlopen` path in the hosts;
   - pycvc binds neither `register_scene_node_type` nor `register_widget_type`;
   - a mounted module's `python:` block does not run (ARIADNE_SCRIPTING_HOSTS.md P1b, "left");
   - sandboxed principals refuse Python outright.

   So every node type, intrinsic and job kind an app needs is registered by
   `register_cvcgl_extensions` or its like, and the apps are documents only.
4. **An app runs the same alone and mounted** (ARIADNE_SHELL.md §1). It finds its state at its own
   prefix in both cases, and it asks for what it needs beyond that (`requires:`, and SH7's grants).
5. **Python is optional in an app.** arirov keeps volrover3's scripting where `ariglx` runs it, but
   no feature depends on it, because a mounted app's Python does not run until P1b's `load:`ed
   modules land.

---

## 2. What is left of VolumeRover

### 2.1 How this was counted

- Every library under volrover's `src/` was compared with libcvc master, and every action in
  VolumeRover2's menus (`src/VolumeRover2/CVCMainWindow.cpp:397-490`) was traced to the library it
  calls.
- volrover's CI configures with `-DDISABLE_CGAL=ON` (`.github/workflows/ci.yml:136,146,165`). So CI
  has never built TightCocone, Curation, SuperSecondaryStructures, any of `src/Segmentation`,
  ContourFilter or VolumeGridRover. HLevelSet, SweetMesh and LBIE are built.
- Several dialog slots use Qt3 APIs that Qt6 lacks (`QDir::absPath`, `.ascii()`; for example
  `CVCMainWindow.cpp:2898-2901`, `ReconstructionDialog.cpp:138-200`), so those features don't run in
  today's VolumeRover2 either.

### 2.2 The inventory

"Own lines" leave out vendored code and generated tables. "Cocone copies" are the files that
libcvc's `src/cvc/geometry/cocone/` already holds, lifted for PocketTunnel and
SecondaryStructures.

| Library | What it computes | Own lines | Licence | Dependencies | VolumeRover2 menu | In libcvc |
|---|---|---:|---|---|---|---|
| TightCocone | A watertight surface from a point cloud (Tight Cocone, optionally Robust Cocone); also boundary points from a volume | about 825 unique, plus 3.3k cocone copies and 1.7k of GVF / segmentation code | UT LGPL-2.1, all 21 files | CGAL Delaunay_triangulation_3 (GPL); Boost | Tools › Tight Cocone | The core, with no public API and no surface extraction |
| Curation | Tight Cocone, then pockets and tunnels by stable manifolds, then all but N filled | about 4.4k, plus cocone copies | UT LGPL-2.1, all 29 files | As TightCocone | Tools › Surface Curation | Yes (V2, transfix/libcvc#1757): `cvc::surface_curation`, on the stable manifolds it shares with PocketTunnel |
| SuperSecondaryStructures | Tight Cocone, then the inside cells split into stable-manifold segments; the N largest kept | about 2.6k, plus cocone copies | UT LGPL on 2 files, none on 22 (Joe, 2026-11-28: LGPL-2.1 like the rest, §9 item 3) | As TightCocone | Tools › SuperSecondary Structures | Yes (V3, transfix/libcvc#1759): `cvc::super_secondary_structures` |
| HLevelSet | A cubic B-spline level-set surface from points (Xu–Li), and atoms' SES, as a volume | 10,755 compiled | UT LGPL-2.1 | VolMagick, Boost | Tools › HLS Surface | Yes (V4, transfix/libcvc#1816): `cvc::hls_surface`, points and atoms; TexMol's T2 `mol.hls` |
| MMHLS | Multi-domain meshes with gaps: per-label HLS volumes, partition surfaces, non-intersecting meshes | about 6.8k (plus 2k of case tables) | LGPL-2.1 on 19 files, none on 9 | HLevelSet, FastContouring, Qt | MMHLS › GenerateRawV, GenerateMesh | Part: `cvc::class_surfaces` (no HLS, no gaps) |
| MSLevelSet, HigherOrderSegmentation, MultiphaseSegmentation | Mumford–Shah (Chan–Vese) level-set segmentation: two-phase, with higher-order terms, and multiphase (n functions, 2^n phases); one inheritance chain | 1,623 + 1,791 + 1,270 | LGPL-2.1, © Technical University of Denmark | CUDA only (legacy cutil, texture references) | MSLevelSet, HOLevelSet and MultiPhase Segmentation | Yes (V6): `cvc::level_set_segmentation`, one family with a mode, on the CPU |
| SegCapsid, SegMonomer, SegSubunit | Virus maps: capsid layers from icosahedral symmetry, monomers, subunits by local symmetry | 8.7k + 3.8k + 11.7k | The CVC "LGPL" notice with a commercial-licence clause and no version; some Xcode "All rights reserved" stubs | XmlRpc++ for parameters | Tools › Segment Virus Map | Building blocks: gradient vector diffusion, GenSeg's critical points and fast marching |
| SecStruct | Helices and sheets from a density map (structure tensor, helix and sheet hunters, cylinder fits) | 6.2k | Mixed: the CVC notice; some files have only an author banner or nothing | CGAL kernel only (LGPL); XmlRpc++ | Secondary Structure Elucidation, tab 0 | No. `cvc::find_secondary_structures` is tab 1, the surface-based method |
| SweetMesh | A hex-mesh structure (Jacobians, normalisation, `.rawhs` I/O) and LBIE's run with aspect-ratio histograms | 2.7k | LGPL-2.1 on 12 files, none on 9 | Qt Core, Boost | Tools › LBIE Mesh Generation | Part: LBIE meshing and quality statistics; no hex-mesh structure |
| Reconstruction | Iterative B-spline electron tomography (CIMOR) from SPIDER tilt series | 16.5k | "All right are reserved by The National Key Lab of Scientific and Engineering Computing, CAS" | FFTW3 (GPL), Qt3 APIs | ET Reconstruction | Only filtered back-projection (`vol_back_project`), a different algorithm |
| SDF2D (in VolumeGridRover) | A 2D signed distance image of contour polygons | 762 | UT LGPL-2.1 | CGAL Spatial_searching and Partition_2 (GPL) | None (its callers are commented out) | No; `cvc::planar` and nanoflann are the parts it needs |
| SweetLBIE | Experimental octree hex meshing | 485 | None | SweetMesh | None | No |
| PEDetection | Pulmonary-embolism detection on contrast CT (Sangmin Park, 2006): materials, lungs, heart, arteries, clots | about 54k compiled (plus 9.6k of tables) | UT LGPL-2.1 | Pre-standard STL (`<map.h>`) | None | No |
| ContourFilter | Reconstruct `.ser` reading and spline smoothing by simulated annealing | 5.3k | None; an Eberly snippet is "All Rights Reserved" | STL | None directly | The `.ser` reader (`cvc/geometry/contours.h`) |

**Already in libcvc,** so not in the table:
- the four filters: anisotropic diffusion, bilateral, contrast enhancement and GDTV
  (`cvc/volume/voxels.h`, `src/cvc/processing/`, the CLI's `bilateral`, `contrast`, `anisotropic`
  and `gdtv`). Only bilateral had the job form (`volume_filter_kind`, `volume_filter.h:52`), and
  its header said the other three "come later". V0 gave them theirs;
- LBIE's quality improvement (`cvc::geometry::quality_improve`, the stepper in `Octree`), which the
  legacy dialog calls with `GEO_FLOW` only;
- VolMagick, LBIE, FastContouring, libcontour, the contour tree, SDF, libiso, volren, the
  skeleton, both tilers, GenSeg, PocketTunnel and SecondaryStructures.

### 2.3 Left behind

- **Reconstruction,** unless its authors relicense it. It is "All right are reserved" with no
  licence, links GPL FFTW, and blocks on `getchar()` about 31 times. Its build is off and its
  `add_subdirectory` is misspelled (`src/CMakeLists.txt:166-170`). libcvc keeps filtered
  back-projection. §9 item 4.
- **ContourFilter,** as the VolumeRover plan's §8 already says.
  - It is Justin Kinney's `reconstruct2contourtiler` (2009). It reads Reconstruct `.ser` series,
    fits splines to each contour, smooths them by simulated annealing and writes the tiler's input.
  - No VolumeRover2 dialog calls it; ContourTiler only includes one of its headers.
  - Kinney's files carry no licence, and he is not a CVC author, so §9 item 3's precedent does not
    cover them. It also keeps its settings in a `Controls::instance()` singleton and holds a
    point-to-segment distance marked "All Rights Reserved" (Eberly, `parameter.cc:46-52`).
  - libcvc already reads `.ser` (`cvc/geometry/contours.h`). If smoothing noisy traced contours is
    wanted, it would be a clean implementation of the method in P10's Contours tab, not a port.
- **SweetLBIE:** an unfinished start on Zhang and Bajaj's adaptive hex meshing, which LBIE, already
  in libcvc, implements in full.
  - `generateOctree` lays a uniform grid, and three of its four subdivision patterns
    (`dividePattern_edge`, `_face` and `_all` in `meshGeneration.cpp`) are empty.
  - VolumeRover2 includes its header but never calls it.
  - It has no licence header (§9 item 3 would cover that), and it names constructors as types,
    which modern compilers reject.
- **The multi-tile server** (XML-RPC to a display wall, §1.10), **the ray tracer** (it writes
  `test.cnf` to the current directory; `volren` and "Save image" cover the need), **SegServ** (the
  XML-RPC front of the segmentations) and the **Slice Rendering** dialog (a stub).
- **The Qt and GL code:** the Histogram widget (`tf_editor`'s histogram layer replaces it),
  QGLViewer, ColorTable2, the renderers.

### 2.4 The ports

Each one follows the VolumeRover plan's §1 and ends with its component (§1 rule 1). The numbering
continues from that plan's P11.

- **V0 Filter jobs (S). Merged in transfix/libcvc#1621.** Contrast enhancement, anisotropic
  diffusion and GDTV are `volume_filter_kind` values with their steppers and parameter tables, as
  bilateral is. A `volume/volume_filters.ari` component drives all four. VolumeRover2's defaults
  (anisotropic 20 iterations; bilateral 200, 1.5, 2; contrast 0.95; GDTV exponent 1, λ 1e-4, one
  iteration, six neighbours) are the parameter tables' defaults. What landed:
  - the three filters are fields of the one `volume_filter_params` table (`contrast.resistor`,
    `anisotropic.iterations`, `gdtv.exponent`, `gdtv.lambda`, `gdtv.iterations`,
    `gdtv.neighbours`), so `volume.filter`, `cvc filter`, `pycvc.filter_volume` and
    `pycvc.volume_filter_job` take them as they take bilateral's;
  - each stepper is VolMagick's one-shot cut into rows. `volume_filter_test` checks each against
    the one-shot byte for byte, on float, byte, unsigned short and double volumes and on volumes
    one voxel thin, at step budgets 1, 64, random and 0. Both sides are built without FMA
    contraction;
  - the GDTV exponent is the dialog's: it calls `gdtvFilter(2 - exponent, λ, iterations,
    neighbourhood - 1)`, and its field defaults to 1.0 (`GDTVFilterDialog.cpp:52`). This plan's
    first draft said 2, which is q = 0;
  - `volume_filters.ari` views `data.<data>.volume`, runs `volume.filter-start`, and puts the result
    back with `data-put` (its Apply, or `volume-filters-step` from `on_tick`). Its demo is
    `examples/ariadne/documents/volume_filters.ari` on the Visible Human CT, with a golden
    (`src/cvcGL/test/golden/volume_filters.ari`) and an arigl-web case. The golden harness waits on
    a document's `golden.wait` key, for DSL jobs no node knows of;
  - the panel is written by hand; it moves to PP1's generated `volume_filter_*_params` units
    next, now that PP1 has landed;
  - the gallery card, `volume_filters_ari` (transfix/libcvc#1678), shows the CT before and after on
    one coronal plane: the document puts the CT's volume again as a second item of the dataset,
    `original`, which no filter replaces.
- **V1 Tight Cocone (S–M). Built in transfix/libcvc#1625**, apart from the volume path. The core was
  in libcvc; what was missing:
  - a public `cvc::tight_cocone` with a parameter table (robust, big-ball ratio, the two angles,
    cocone φ, flat φ, flatness). The skeleton's defaults already match (`cvc/geometry/skeleton.h:69-79`);
  - the surface extraction, a port of `wt_to_geometry` (`src/TightCocone/op.cpp:306-397`): the facets
    whose `cocone_flag` is set, oriented by the outside cell;
  - one shared triangulation step in place of the three copies in `skeleton.cpp`,
    `pocket_tunnel.cpp` and `secondary_structures.cpp`;
  - a `result_job` stepper, `cvc cocone`, `cocone.tight`, pycvc and `mesh/tight_cocone.ari`.

  The legacy library's volume path (boundary points from a volume through GVF and fast marching)
  comes second, on libcvc's `gradient_vector_diffusion` and segmentation code. The legacy robust
  mode never resets its bounding box between its two triangulations (`tight_cocone.cpp:602-700`);
  the A/B records whether that changes results and the port resets it.

  What #1625 found: the port's surface is the legacy's, triangle for triangle, on 7 of the 11 A/B
  cases, and of the same topology on the rest (95-99% of the triangles shared; Tight Cocone's
  peeling takes close choices in the cells' order, CGAL's memory order in the legacy). The box
  changes nothing: no reader on the surface path, and Robust Cocone keeps every convex-hull vertex,
  so its points span the input's box anyway; the port keeps none (tools/volrover-goldens/README.md).
  The volume path is the follow-up.
- **V2 Surface curation (S). Built in transfix/libcvc#1757,** on V1 and PocketTunnel's stable
  manifolds:
  - the merge-ratio clubbing (`smax.cpp:139-170`), `curate_tr`, and the count of pockets and
    tunnels to keep;
  - the result is a new geometry on the state tree, and the input stays;
  - the legacy dialog stores the merge ratio as an `int` (`CurationDialog.cpp:110`), and the port
    takes a `double`.

  `cvc::surface_curation` (`cvc curate`, `curation.compute`, pycvc, the mesh_lab request
  `curation`, `mesh/curation.ari`). PocketTunnel's `grow_maximum`, `detect_handle` and the
  cluster volumes moved out of `pocket_tunnel.cpp` into `cocone/stable_manifolds.h`, one copy for
  PocketTunnel, Curation and V3, their differences as parameters; PocketTunnel's results are
  unchanged. The legacy curated at most 100 tunnels and voids and 100 pockets; the port fills
  every one beyond the counts kept. What #1757 found (tools/volrover-goldens/README.md): given
  the legacy marking, the port's stages are the legacy's feature for feature and triangle for
  triangle at the default merge ratio (9999), where every touching pair merges; at a ratio that
  keeps neighbours apart (2), a cell that flows into two maxima joins the one that grows first, in
  CGAL's cell order there and tet_complex's here, so a few cells (1%) move between neighbouring
  features, every feature keeping its kind, mouths, maxima and kept flag.
- **V3 Super-secondary structures (S). Built in transfix/libcvc#1759** (stacked on V2's #1757),
  on V1 and the same stable manifolds:
  - the segments come back as geometries on the state tree, not as `.off` and `.rawc` files in the
    current directory;
  - the legacy code reads flatness, cocone φ and flat φ but calls `tcocone` with constants
    (`supersecondary_structures.cpp:214-216, 332`). The port uses the parameters, and the A/B runs
    with the constants;
  - licence: 22 of its files have no header (§9 item 3). Joe's ruling of 2026-11-28 makes them
    LGPL-2.1 like the rest; recorded in `super_secondary.h` and tools/volrover-goldens/README.md.

  `cvc::super_secondary_structures` (`cvc supersecondary`, `super-secondary.compute`, pycvc, the
  mesh_lab request `super_secondary`, `mesh/super_secondary.ari`). The merge ratio and segment
  count default to VolumeRover2's dialog's (1.2 and 10): the legacy Parameters' 0.3², squared
  again, merges nothing. What #1759 found (tools/volrover-goldens/README.md): given the legacy
  marking the port is the legacy's segment for segment and facet for facet on the small cases; on
  1GRL, where the largest segments merge 140 and more maxima, which neighbours merge depends on
  the order club_segment meets their facets (CGAL's cell order there, tet_complex's here), so the
  same segmented cells and maxima group into 206 segments to 201. The legacy robust mode ran Robust
  Cocone before computing the cells' Voronoi vertices (supersecondary_structures.cpp:273, the
  vertices at 315), measuring its big balls from unset points; the port runs it as TightCocone
  does.
- **V4 HLS surface (M). Built in transfix/libcvc#1816.** HLevelSet, ported once for VolumeRover's
  HLS Surface and TexMol's T2 (`mol.hls`):
  - the Xu–Li surface from points and the atoms' SES, each a stepper over the narrow band, with the
    iteration count a parameter;
  - the file-scope statics (`HLevelSet_Recon2.cpp:139-143`) go into a context, the 12 MB of stack
    arrays (`HLevelSet_SES.cpp:131`) onto the heap, and the `output.txt` write goes;
  - TexMol's copy (6.5k lines in #1090's count) and volrover's (10.7k compiled) differ. The port
    starts from a diff of the two and keeps the superset;
  - VolumeRover2's dialog computes the surface and then discards it (`CVCMainWindow.cpp:2027,
    2056-2072`). In arirov the result is a volume on the state tree, with its isosurface in the view.

  As built: `cvc::hls_surface` (`inc/cvc/volume/hls_surface.h`) takes a geometry's points
  (volrover's `HLevelSet_Recon2.cpp`, with MMHLS's `multi_domain` scheme for V5) or a molecule's
  atoms (TexMol's `HLevelSet_SES.cpp`, the newer copy: its grid, iterations and weight are
  parameters; volrover's fixed-65^3 copy was called by nothing). A stepper, the blocking call and a
  job; `hls_surface_params` and its panel; `hls.surface` and `mol.hls` with `-async` and `-start`;
  `cvc hls`; `pycvc.hls_surface` and its job; and `cvc://components/volume/hls_surface.ari`, which
  puts the volume beside its input with `data-put` for a volren's isosurface, which
  `hls-surface-show` keeps at each run's level; an application opens it from its Tools menu as
  arirov opens its tools (demo `hls_surface.ari`: a scanned head's points and 1GRL's atoms at once,
  each in its dialog, checked by `arigl test`). The A/B is bit for bit on four point clouds (both
  schemes) on every platform, against goldens CI made with GCC on Linux (the legacy's `pow(d, 2)`
  is written as the square an optimizing GCC or Clang makes of it; MSVC's `powf` moved the
  sphere 1.8e-5), and on 1GRL's atoms where its golden was made, MSVC, other libms within 1e-4
  (tools/volrover-goldens, tools/texmol-goldens). The legacy points method wrote its shell list past its output array
  and its prefilter read past the distance array where the grid's x and z sizes differ; the port
  bounds each axis by its own size, and keeps the legacy bounds behind `volrover_quirks` for the
  A/B.
- **V5 Multi-domain meshes (M),** MMHLS on V4 and `cvc::class_surfaces`:
  - a label volume gives per-label HLS volumes, then non-intersecting meshes with a gap;
  - no manifest files and no `.rawiv`-suffix stripping (`generateRawV/main.cpp:192-194`); inputs and
    outputs are state-tree data;
  - licence: 9 of its files have no header (§9 item 3).
- **V6 Level-set segmentation (L).** MSLevelSet, HigherOrderSegmentation and MultiphaseSegmentation
  as one family with one parameter table and a mode:
  - two-phase, higher-order and multiphase (n functions, 2^n phases);
  - **a CPU stepper first,** sliced by subvolume block, because the wasm rule needs one and the
    legacy code is CUDA only. The CUDA kernels come back as an option on the per-device cache
    (VolumeRover plan §9 item 5), with the CPU path as their A/B;
  - the legacy run writes `tmp/*Phi.rawiv` next to the input and takes the last volume opened
    (`CVCMainWindow.cpp:2782-2789, 2896-2905`). In arirov the input is the current volume and the
    level set is live data on the state tree, drawn on the slices as it evolves, as P9's labels are.

  *As built (2027-01-01).* `cvc::level_set_segmentation` and its stepper
  ([`level_set.h`](../../inc/cvc/volume/level_set.h)), `cvc levelset`, `segment.level-set`,
  `pycvc.level_set_segmentation` and the `level_set` component. A `volume_grid` draws any label
  volume the app holds (`labels:`), and a `-start` job may publish what it has so far
  (`target.live`), which is how the boundary shows as it moves. Each legacy library had a CPU path
  beside its CUDA kernels; the goldens are those paths' (tools/volrover-goldens, LevelSet), and with
  `volrover_quirks` the port's functions are theirs bit for bit. Without it the means are summed in
  double, the volume's faces are updated like any other voxel, and the functions are re-initialised
  once more at the end (level_set.h lists every difference). Not built: the CUDA kernels.
- **V7 Virus-map segmentation (L).** SegCapsid, SegMonomer and SegSubunit on P5 and P6's parts
  (gradient vector diffusion, critical points, multi-seed fast marching):
  - the XmlRpc++ parameter and result values become parameter tables and `result_job` results;
  - outputs are label volumes on the state tree, shown on the slices and as class surfaces, as P9's
    segmentation is. The legacy outputs were never loaded back;
  - the near-copies of `diffuse`, `criticalPnts` and `inout` across the three are already libcvc
    code, so they go;
  - the build hazards go with the port: a global `XmlRpcServer` and an `int main` compiled into
    libSegCapsid (`SegCapsid.cpp:87, 627`), and two definitions of `SingleCapsidSegment`;
  - licence: the commercial-licence clause and the Xcode stubs (§9 item 3).
- **V8 SecStruct (M).** Density-based helices and sheets (structure tensor, hunters, cylinder fits),
  beside the surface-based `cvc::find_secondary_structures`:
  - the CGAL kernel and number types are replaced with libcvc's own types;
  - its four `.rawc` outputs become geometries on the state tree;
  - it shares T5's component, `mesh/secondary_structures.ari`, as a second method, which is how
    VolumeRover2's dialog shows the two (tabs 0 and 1);
  - licence: mixed headers (§9 item 3).
- **V9 Hex meshes (S–M).** SweetMesh's hex-mesh structure, with its Jacobian quality measures and
  `.rawhs` reader and writer, as a `cvc::geometry` mesh kind. LBIE's hex output and its quality
  histograms show in `fe_controls`, which gives arirov the legacy LBIE dialog. Licence: 9 files with
  no header (§9 item 3).
- **V10 SDF2D (S, optional).** A 2D signed distance of contour polygons on `cvc::planar` and
  nanoflann, as a `grid-contours.sdf` action in P10's Contours tab. Its legacy callers are commented
  out and contour curation never existed in volrover, so this is new function, not parity. It waits
  until someone needs it.
- **V11 Pulmonary-embolism detection (L, behind a feasibility step).** Sangmin Park's PEDetection
  (UT LGPL-2.1 on every file, 2006, advisor Bajaj). Joe, 2026-11-28: "it would be nice to get this
  working if possible/practical".
  - **What it does** (`src/PEDetection/main.cpp`, `Control.cpp`, `VesselSeg.cpp`):
    1. anisotropic diffusion of the CT volume;
    2. gradient vectors, and GVF seed points;
    3. second derivatives;
    4. EM classification into eight materials from the histogram, seeded by the GVF points;
    5. `VesselExtraction`: the lungs, the heart, the pulmonary arteries traced by chains of maximal
       spheres from the heart outward, seed-point vessel extraction and skeletonisation;
    6. `PE_Detection` on the thickened vessel volume: clots are darker regions inside the
       contrast-filled arteries.
  - **What libcvc already has:** anisotropic diffusion, bilateral filtering, gradient vector
    diffusion, critical points and seed generators, fast marching, the skeleton, marching cubes and
    octrees.
  - **Where the new code is.** 53.7k lines are compiled.
    - The new algorithm is the EM classification (about 2k lines with its initialisation) and
      `VesselSeg.cpp` (26.8k lines, 215 member functions).
    - `TFGeneration.cpp` (7.8k) generates transfer functions for rendering, and `Control.cpp`
      (4.3k) is mostly debug image writers.
    - About 90k more lines of backups and alternatives (`VesselSeg_backup*.cpp`, `VesselSeg2D*.cpp`,
      `Skeleton_Org.cpp` and others) are not compiled.
  - **Why it needs a feasibility step:**
    - it is off in volrover's build ("doesn't work for most compilers") and uses pre-standard
      headers (`<map.h>`, `<iostream.h>`, `<fstream.h>`);
    - its compiled code has 207 `exit()` calls, keeps every parameter in a global (`*_gi`, `*_gf`,
      `VesselSeg_g`), picks its stages with `#define`s in `CompileOptions.h`, and writes
      intermediate files beside the input;
    - it reads the eight EM clusters by fixed index (lungs 1–2, soft tissue 3, muscle 4, vessels
      5–6; `Control.cpp`, around line 1000), as tuned on the 2006 Houston scans (512×512×181,
      clipped to `uchar`), so whether it generalises is unknown;
    - those scans are not available here.
  - **V11a, the feasibility step (S–M):**
    - build the legacy library and a driver in a goldens tool, as `tools/texmol-goldens` and the
      volrover goldens do, with only the fixes it needs to compile;
    - run it on public CT pulmonary angiograms that have expert PE masks: five FUMPE cases (PAT001,
      PAT002, PAT005, PAT021 and PAT024). Joe approved the download on 2026-11-28 ("Yes,
      download"). FUMPE's figshare articles are CC BY 4.0 and state no other restriction;
    - report whether its classification, lungs, artery tree and detections are sensible, and how its
      detections compare with the masks.

    It ends in a report and Joe's go or stop. Nothing is ported before then.
  - **The FUMPE data packages (in V11a's scope).** Joe, 2026-11-28: "maybe we should make those
    scans an asset package? then we can make a PEDetection demo using that data, the wasm app can
    download it directly from cvcpkg so it doesn't need to be packaged with the demo". Asked whether
    to add them to V11a and the roadmap: "Yes, do both".
    - **One noarch data package per patient:** `cvc/fumpe-pat001`, `-pat002`, `-pat005`, `-pat021`
      and `-pat024`. A `data:` block downloads a whole archive before `path:` filters it, so
      per-case packages keep a demo to one download (31–47 MB as figshare serves the cases).
    - **Each holds three things:**
      - the CT, as a volume libcvc's `volume` decoder reads;
      - that patient's clot mask, on the same grid;
      - a PROVENANCE.md with the citation, the DOIs, CC BY 4.0, what was changed, and "research use,
        not for clinical use".
    - **The recipes go in libcvc's `cvcpkg/recipes/`,** beside `ari` and `arigl-web`, shaped like
      GRL-SNAM's `grl-snam-weights` (`kind: data`, `platform: any`). Unlike that recipe, each
      fetches its case from figshare's stable file URL, pinned by sha256; figshare publishes MD5s.
    - **Converting at pack time:**
      - each case is a RAR archive, opened with libarchive (BSD), not unrar;
      - the masks are MATLAB `.mat` files, and the scans are expected to be DICOM (no archive has
        been opened yet);
      - libcvc reads neither format today, so both readers become a `cvc` CLI import step that the
        recipe runs; V11a's goldens tool needs the same readers.
    - **How a document uses one:** it names `cvcpkg://cvc/fumpe-pat001` in its `data:` block, and
      the app, the wasm one included, fetches it from the registry (`inc/cvc/ariadne/data.h`). No
      demo bundles the data. A browser doesn't cache the download.
    - **They are useful on a stop too.** arirov gets a real CT angiogram with radiologists' clot
      masks to view, filter (V0) and segment.
    - **Order and publishing:**
      - the go/stop report doesn't wait for the packages, and the recipes can be a PR of their own;
      - publishing them to cvcpkg.org's public `cvc` org needs Joe's OK at that step, after a
        dry-run pack reports each package's size and contents.
  - **V11a result (2026-11-28):** [PEDETECTION-FEASIBILITY.md](PEDETECTION-FEASIBILITY.md).
    - It builds with MSVC and runs in 4–6 minutes per scan.
    - As written, it fails on five FUMPE scans. The EM step finds 11–12 clusters, the fixed
      indices then pick soft tissue as "vessels", and three runs crash on legacy bugs.
    - With the ranges set by hand, as the 2006 runs did, every run finishes. The lungs are good,
      the artery tree mostly fails, and detection hits 1 of 8 clot regions with 12 false
      positives.
    - The report recommends stopping V11c–V11d as a port, and doing V11b only on its own merits.
    - **Joe's answer, 2026-11-28** (asked "Stop PEDetection at V11a, as the report recommends?"):
      "Stop, but do V11b". V11c and V11d are stopped. If PE detection is wanted later, it starts
      from a current method with a public benchmark (FUMPE, CAD-PE), not from this code.
    - For the data packages:
      - the case archives open with libarchive (Windows' bsdtar);
      - the scans are uncompressed DICOM (512×512, 1–1.5 mm slices), stored feet first in
        InstanceNumber order;
      - each mask is a MATLAB v5 `Mask` array (uint8, rows × columns × slices), in the same order;
      - `tools/pedetection-goldens/run_pedetection.py prepare` reads both, with pydicom and scipy
        from cvcpkg.
  - **V11b (goes, Joe 2026-11-28):** the EM material classification as a `cvc::volume` job, useful
    beyond CT, with each cluster's role found from the data rather than by a fixed index:
    - the EM and its initialisation ported (about 2k lines), not the indices;
    - a resumable job, a `cvc` CLI command, a DSL intrinsic and a pycvc binding, on wasm too;
    - a `volume/` component once CC1 merges, or a panel from PP1's parameter table;
    - an A/B against the legacy EM (`tools/pedetection-goldens`) on the five FUMPE cases, saying
      where the data-driven roles differ from the hand-set ranges;
    - a demo (Joe 2026-11-28: "the tissue classifier is still useful, we can make a demo with
      that"). Its `data:` block loads a FUMPE case by `cvcpkg://cvc/fumpe-pat001` (or the case that
      shows best) and runs the classifier. It shows the material labels over the CT (lungs, soft
      tissue, contrast-filled vessels, bone), with the expert clot mask as an optional overlay. It
      works in the wasm app with no data bundled, and its golden image is not a patient scan
      without Joe's OK.
  - **V11c and V11d: stopped** (Joe 2026-11-28). They were the lung, heart and artery
    segmentation and the detection as resumable steppers, and `volume/pe_detection.ari` with
    arirov's window. V11b's demo takes the place of V11d's PE demo.
  - It is research code. Its component and docs say it is not for clinical use.

---

## 3. What is left of TexMol

The TexMol plan's §8 stands; this table is its status on 2026-11-27.

| Phase | Status | What is left |
|---|---|---|
| T0 decisions | Open | The library list, TexMol#7's relicensing, UT's rulings on `libmol` and `ElementInformation.h` (cyconv's D13) |
| M0 molecules | Part 1 built (#1427). Part 2 (M0b) built: the molecular scene nodes (#1622), the group tree, torsions, writers, CLI, pycvc, intrinsics and the A/B against TexMol's parser (#1626), and the `mol` collection with its `molecule_view` component (#1624) | Molecular surfaces are T1 part 2's geometry, drawn as any mesh. arimol's view builds on part 2 (§6) |
| T1 surfaces | Part 1 built (#1428, the blur density). Part 2 (T1b) started, merged with #1626: the hydrophobicity and charge densities, an explicit box and colour (#1636); the solvent-excluded surface's field, SkinRegion2 (#1642); F2D generation (#1643). The molecular surface as a job, with its area and enclosed volume from the contour spectrum (#1743); the skin points (SkinGenerator, AtomPopulator, exact against TexMol), in review | **Part 2:** review. The multilevel blur stays behind: broken in TexMol |
| T2 SES and pockets | HLevelSet built as V4 (#1816): `mol.hls`, `cvc::hls_surface` on a molecule's atoms, bit for bit against TexMol | Pocket on `cvc::sdf` and `cvc::iso`, and `mol/`'s component |
| T3 docking analysis | Not started | InterfaceStats, MolecularCharacteristics, the shared `cvc::mol` filters (needs T0's rulings) |
| T4 docking inputs and results | Built (2026-12-13, in review, #1882): `cvc::mol`'s `dock_params` (a parameter table, the legacy client's four presets), `dock_results` (the pose table best first, with the run's statistics), `apply_pose`; F2Dock's `.inp` and `.out` as the apps' handlers and the data system's `dock_input` / `dock_results` codecs; nine `mol.dock-*` intrinsics, `cvc mol-dock-input` / `mol-dock-results`, pycvc's whole run path, and the `mol/dock_results.ari` component against F2Dock's own files | None; the engine is F1/F4, the service F3 (on the arisrvx side) |
| T5 tunnels and secondary structure | Cores built (#1439, #1440). T5b built (#1691): `cvc pockets` and `cvc secondary`, `pycvc.pocket_tunnel` and `find_secondary_structures` / `select_secondary_structures`, `pocket-tunnel.compute` and `secondary-structures.compute` / `.select`, mesh_lab's `pocket_tunnel` and `secondary_structures` requests, the components `mesh/pocket_tunnel.ari` and `mesh/secondary_structures.ari`, and the 1GRL demo `protein_features_lab.ari` with its golden, in the gallery as `protein_features_lab_ari`; macOS has its own golden, `protein_features.macos.png` (its arm64 runner finds 30 pockets to llvmpipe's 29) | None |
| T6 small pieces | Not started | Curvatures, ColorSurfaceByFunction, the DX volume reader |
| J0, J1 jobs | Not started | `cvc::jobs`, then the server fronts and `jobs.ari` (the job panel, §7.5) |
| R1–R3, C1 rooms | Not started | Many rooms, room features, science scenes, cyprty's rooms |
| F0–F4 F2Dock | Not started | `libf2dock`, its A/B, the docking service, `cvc::dock` |

The arisrvx stages S0, S1, S2, S3 and S5 are built (ARIADNE_SCRIPTING_HOSTS.md's phase table).

This plan adds two things to the TexMol plan:
- each T phase ends in a component in `mol/` (§1 rule 1), which is arimol's window for it;
- T2's HLevelSet is V4, shared with arirov: built in #1816 (`mol.hls`, and the
  `volume/hls_surface` component with a molecule's atoms).

The TexMol plan's open decisions (its §9 items 1, 2, 3, 5 and 6, and T0) stay open there.

---

## 4. Component collections

### 4.1 Today

- `src/cvc/ariadne/components/` holds 42 components and `INDEX.ari` in one flat directory. It is
  installed to `share/libcvc/ariadne/components`, embedded in every wasm host, and reached as
  `cvc://components/<name>.ari`.
- The `cvc` URI handler joins the whole path after `cvc://` to each search directory
  (`src/cvc/ariadne/uri.cpp:396-404`). So `cvc://components/volume/volume_grid.ari` already
  resolves, and `cvc://worlds/` is a second tree beside `components/`.
- `INDEX.ari` is data only: a `catalog:` list with one entry per component. Its one reader is the
  test `AriadneComponents.ShippedComponentsLoadClean` (`src/cvc/tests/ariadne_loader_test.cpp:5238-5316`).
- Unit names are one namespace across all imports; a clash warns (`loader.cpp:2753-2754`).
- Components that drive a node take the node as an arg since b2f545786 (`node`, `title`, `id`).
- Domain groups exist only as name prefixes: `volume_grid*`, `nav_lab_*`, `world_*`, `swarm_*`.

### 4.2 The design

- **A collection is a subdirectory:** `cvc://components/<collection>/<name>.ari`, with its own
  `INDEX.ari`. The top `INDEX.ari` lists the collections and the components still at the top.
- **What a collection holds:**
  - its components;
  - their demo documents, listed in their `INDEX.ari` entries' `demos:` (#1604 started that);
  - their tests and goldens;
  - their gallery entries.

  Its node types and intrinsics are in libcvc (§1 rule 3); the collection's `INDEX.ari` names them
  in each entry, so a document can check them with `requires:`.
- **Old paths keep working.** A component that moves leaves a one-line document at its old path
  that imports the new one. `import:` merges the imported units, so every document that names the
  old path still gets the same units. The forwarders go in a later major release.
- **Unit names.** Existing units keep their names. New units start with their collection's name
  where the plain name could clash (`mol_surface`, not `surface`).
- **The build and test changes:**
  - `ShippedComponentsLoadClean` walks the tree recursively and keys entries by relative path;
  - the wasm relink triggers' `file(GLOB … "*.ari")` become `GLOB_RECURSE`
    (`src/arigl/CMakeLists.txt:316, 357, 379-380`);
  - `install(DIRECTORY)` and Emscripten's embed are recursive already;
  - the `cvc` handler rejects `..` and absolute paths. It doesn't today (`uri.cpp:396-413`), and
    collections make relative imports between directories common.

### 4.3 The collections

| Collection | Moves into it | Comes from the ports |
|---|---|---|
| `volume/` | `volume_grid`, `volume_grid_segmentation`, `volren_controls`, `volslice_controls`, `transfer_function` | `volume_filters` (V0), `hls_surface` (V4), `level_set` (V6), `virus_segmentation` (V7), `multi_domain_mesh` (V5), `pe_detection` (V11) |
| `mesh/` | `mesh_tools` (with the skeleton), `fe_controls` (LBIE), `contour_tiler` | `tight_cocone` (V1), `curation` (V2), `super_secondary` (V3), `pocket_tunnel` and `secondary_structures` (T5, V8), hex meshes in `fe_controls` (V9) |
| `mol/` | — | the molecule view and its styles (M0 part 2), surfaces (T1), pockets (T2), characteristics and interfaces (T3), curvature and colouring (T6), docking (F3, from aridock) |
| `dev/` | `processes`, `py_console` | the state inspector and exec console (§7.3), `jobs` (J1, §7.5) |

The shell, worlds, nav, conference and vehicle components stay where they are. The mechanism
serves them later; moving them is not part of this plan.

---

## 5. arirov

### 5.1 What it is

- **A document,** `share/arirov/main.ari` in transfix/volrover (§9 item 2), that:
  - opens with an empty main view and the File, View, Tools, Segmentation, Meshing and Help menus;
  - keeps the app's datasets on the state tree under its prefix: volumes, geometries, contour
    stacks, label volumes;
  - has a **data browser** window: each dataset with show and hide, rename, save and close, and the
    *current volume*, which every volume tool takes as its input (VolumeRover2's "Select Current
    Volume"; #1443's Source combo is the same pattern in `volume_grid`);
  - opens each tool as a window `include:`d from a collection, bound to the current dataset;
  - runs each tool as a lab request or a `-start` job, with its progress in the window and in a jobs
    window, and its result as a new dataset.
- **Running it:** `bin/arirov` (a stock `arigl`; `ariglx` with `--python`), `cvcpkg install
  arirov`, an arigl-web page served beside its documents, and the shell's catalog once SH3 and
  SH6 are built.
- **volrover3's dev tools come with it:** the state inspector, the exec console with its process
  table, and the jobs window from `dev/`, and `py_console` where Python runs.

### 5.2 Parity with VolumeRover2

| VolumeRover2 | arirov | Status |
|---|---|---|
| File › Open, Save, Close | The data browser and `file_dialog` (§7.2), reading through the app's file handlers onto the state tree (§7.4) | Built (AR1); Save asks where, in a save dialog (AR1 part 2) |
| File › Save / Load Property Map | Save and load the app's settings subtree | Built (AR1 part 2): the tools' parameters, the renderer, the transfer function, the background and the View menu's switches, as JSON |
| File › Save Image | "Save image..." in a view's right-click menu (#1533) | Built |
| File › Options | `viewer_settings`; the shell's Settings once built | Built in part |
| View › Select Current Volume | The data browser's current volume | Built (AR1) |
| View › Show Volume Grid Rover | `volume/volume_grid` with its Probe, Segmentation and Contours tabs | Built (P8–P10) |
| View › background colours, geometry view options, wire cube, clip to bounding box | `viewer_settings` (grid, axis, scene bounds, the background), `mesh_tools`, arirov's View menu | Built (AR1 part 2 added the background colour, the wire cube and clipping to the volume's box) |
| Tools › the four filters | `volume/volume_filters` | Built (V0) |
| Tools › Segment Virus Map | `volume/virus_segmentation` | V7 |
| Tools › Secondary Structure Elucidation | `mesh/secondary_structures`, both methods | The points' method built (T5); the density's is V8 |
| Tools › Show Histogram | `tf_editor`'s histogram layer | Built |
| Tools › Surface Curation | `mesh/curation` | Built (V2) |
| Tools › HLS Surface | `volume/hls_surface` | Built (V4) |
| Tools › Pocket/Tunnel Detection | `mesh/pocket_tunnel` | Built (T5) |
| Tools › Skeletonization | `mesh/mesh_tools`' Skeleton section | Built (P2), on the current geometry (AR1 part 2) |
| Tools › Tight Cocone | `mesh/tight_cocone` | Built (V1) |
| Tools › Contour Tiler | `mesh/contour_tiler` and `volume_grid`'s Contours tab | Built (P4, P10) |
| Tools › LBIE Mesh Generation, Quality Improvement | `mesh/fe_controls` | Built, on the current volume (AR1 part 2); hex meshes are V9 |
| Tools › SuperSecondary Structures | `mesh/super_secondary` | Built (V3) |
| MMHLS › GenerateRawV, GenerateMesh | `volume/multi_domain_mesh` | V5 |
| MSLevelSet, HOLevelSet, MultiPhase Segmentation | `volume/level_set` | Built (V6) |
| GenSeg (VolumeGridRover's segmentation) | `volume_grid`'s Segmentation tab, with paper mode | Built (P5, P6, P9) |
| ET Reconstruction | — | Left behind (§2.3) |
| Ray Traced Image, Sync Multi-Tile Server | — | Left behind (§2.3) |
| Help › About | A window from the app's `meta:` | Built (AR1), with arirov's version and libcvc's (AR1 part 2) |

**From volrover3** (cyconv's Appendix B): the grid, axis and bounding box; camera settings and
rigs (`camera_controls`); SDF and isosurface (the `sdf` data generator, `mesh_tools`); procedural
shapes; geometry properties; the transfer function dock; the Python console and its jobs; the
state tree, dashboard and thread monitor (§7.3); the seven example scripts under `ariglx`; and
settings as a state subtree.

### 5.3 Phases

- **AR1 arirov v1 (M):** the document from what master has today, plus V0 and T5's components:
  - the volume grid, volume rendering and slicing, the transfer function and the filters;
  - the skeleton, both tilers, LBIE and its quality improvement, GenSeg;
  - pockets, tunnels and secondary structures;
  - the data browser, File › Open and the dev tools;
  - standalone in `arigl`, `ariglx` and arigl-web, with a golden of its main window and a scripted
    run of each tool.
  *AR1 part 1, built* (ARIADNE.md §6.5, *Applications*):
  - **Where.** transfix/volrover (transfix/volrover#54), beside the legacy code it replaces (§9
    item 2, re-decided 2026-12-08), shaped like cy-pca/nicotina: `share/arirov/main.ari` with its
    icons (`meta.icons`), a launcher `bin/arirov` that runs it in a stock `arigl` (`ariglx` with
    `--python`), and a documents-only `recipes/arirov` for cvcpkg that depends on `arigl`. Its CI
    installs the released hosts from cvcpkg.org, so it runs once a libcvc release (4.0.16) has
    this part's libcvc pieces (`data-new`, `data-close`, the mesh encoder, `cvc://` loads,
    `python: optional:`, `volume/material_classes`; transfix/libcvc#1755).
  - **The document.** The File, View, Tools, Segmentation and Meshing menus, and Help through
    `contributes: menus:` (alone it is the app's own Help; mounted, it joins the shell's, SH9 and
    SH19). The main view starts empty: it shows the current volume, raycast, and each shown
    geometry (a node per dataset, `repeat:`), with the lab nodes.
  - **The data.** Datasets are `data.d<k>` under the app's prefix. File > Open is `file_dialog:`
    and `data-open`; Save asks for a name in a `message_box:` and writes through the app's encoders
    (`data-save`); Close is the new `(data-close NAME)`, which frees a picked file's or a made
    dataset's memory. A tool's result becomes a dataset of its own through the new
    `(data-new NAME)` and `data-put`. A `mesh` encoder (a geometry by its file's extension) came
    with it, so surfaces save.
  - **The data browser.** A `table` (Show, name, kind, status, current) with single selection, a
    row menu (Make current, Rename, Save, Close) and double-click to make current; combos for the
    current volume, geometry and contours (#1443's pattern); the selected dataset's outputs in a
    `tree`.
  - **The current volume** is `data.volume`, a dataset of the app's own holding the chosen volume's
    pointer, which the raycast, `volume_grid` (and GenSeg on its Segmentation tab),
    `volume_filters` and the new `volume/material_classes` component take. `data.geometry` does the
    same for `tight_cocone`, `pocket_tunnel` and `secondary_structures`, and `data.contours` for the
    contour tiler's node (`source: { state }`).
  - **The tools.** Every window is `include:`d from the collections, PP1's skeleton, tiler and
    GenSeg panels among them. Each data tool's component puts its results in an output dataset of
    its own (`data.<tool>_out`), and the app takes each into a new dataset named for the tool and
    its input; a filtered volume is made current in place of its input. A Jobs window lists every
    tool's progress with Stop; View > Dev tools has `processes` and `py_console` (a
    `python: { optional: true }` block, new: hosts without Python skip it quietly), and DT1's state
    inspector and exec console.
  - **Tests.** In libcvc, host tests for `data-new`, `data-close`, the mesh encoder, a `cvc://`
    load and an optional `python:` block. In volrover's CI, on the released hosts: `arigl check`
    (it loads with no warning), its main window as text (`arigl snapshot --terminal`) and against
    a golden image (`arigl snapshot --png`), and the launcher. Before the move, a libcvc test
    (`cvcgl_arirov`, in transfix/libcvc#1755's history) opened a volume, a surface and contours
    through the app and ran each tool on them: the filters, the material classes, Tight Cocone,
    pockets and tunnels, secondary structures, GenSeg, the contour tiler, the skeleton and LBIE.
  *AR1 part 2, built:* libcvc 4.0.25's pieces, then arirov's use of them in volrover.
  - **The labs take a dataset.** `mesh_lab` and `fe_lab` have `source: { data: NAME }` (or
    `{ state: KEY }`), followed on the state tree, and publish what they make at keys of their
    own, so the skeleton and LBIE work on the current geometry and volume and arirov takes their
    results as datasets, like every other tool's.
  - **A save dialog** on every host with the open dialog (`file_dialog:` with `save: true`):
    native, the terminal's, and a browser page's private files or a download.
  - **volren is blended into the scene** as the other two renderers are, in depth order with the
    scene's lines, where its picture was an opaque, alpha-tested quad.
  - **The skeleton's, the tiler's and the contour stacks' verbs in documents**
    (`skeleton.compute`, `tiler.tile`, `contours.info`), with their parameter tables: the property
    map saves the tables' fields, and the parity run compares with the verbs.
  - **The property map, the background colour, the wire cube, clipping to the volume's box, and
    About's version line.** `data-save` writes a program's own text, so the map is the app's.
  - **Found by the parity run:** the super-secondary window ended an ImGui host's process (a
    slider to 1e150, which ImGui asserts on). The panel generator takes such a bound for none, and
    the backend bounds every slider's ends. A Reconstruct `.ser` opened without its section files
    read as an empty stack; it is an error now, and arirov opens a `.zip` of the series.
- **AR2 arirov v2 (rolling):** each V port adds its window when it lands; V2's, V3's and V6's are
  in. The parity table above is a test, in volrover's `tests/arirov`: a scripted run (`arigl test`,
  which #1801 added) opens each tool on a fixture, runs it as its window does, and compares the dataset
  it leaves, byte for byte, with what the core makes of the same input, beside a fact the core's
  own test holds it to.
- **AR3 arirov in the shell, and the retirement (M):**
  - arirov in the shell's catalog, mounted, with its scene in the main view (SH3, SH6), its keys and
    pointer granted (SH7), and its icon (SH10);
  - *built (2027-01-01):* `share/arirov/shell.json` in volrover is a catalog of arirov, which
    `bin/arirov --shell` opens in the host's shell, and its parity run mounts arirov from it as the
    shell does. arirov has no `keys:` or `on_pointer:` of its own to ask grants for: its views take
    the pointer as any scene window's or the main view's. It asks for the main view once. In libcvc
    a mount no longer refuses a catalog document for its optional Python console's verbs (§6.8);
    the console itself stays out of a shell, which runs no application's `python:`;
  - once AR2's parity holds, VolumeRover2 and every legacy library with a libcvc port retire from
    volrover's master, with #123's VolUtils leftovers. That is P11's last item. volrover3 retires
    when arirov passes its checklist too.
  - *what parity shows (2027-01-01), for Joe's decision:* every tool in §5.2 has a test in
    arirov's parity run but V5, V7, V8 and V9, which wait for the licence ruling (§9 item 3).
    - **VolumeRover2.** Its releases are built with `DISABLE_CGAL=ON`, without MMHLS and CUDA, so no
      shipped VolumeRover2 has V5's, V7's or V8's tools. What it has that arirov lacks is V9's
      aspect-ratio histograms of a hex mesh (arirov makes the mesh), beside §2.3's list.
    - **The libraries under `src/`.** VolumeRover2 alone links them: volrover3 builds on the libcvc
      SDK. The waiting ports and the A/B goldens read them from git history (`volrover.sha`), so
      they need a tag, not a place on master.
    - **volrover3.** arirov lacks its Tools › Signed distance function, Isosurface and Generate
      (shapes), the thread monitor, and its example scripts but the L-system forest.
- **AR4 a shared scene (M):** arirov's clients in one room on an arisrvx at paladin.sublevels.net,
  every client a guest with a stable id (its verified device tag): datasets pulled from the server
  and pushed back within roles and caps, a shared view, and following one another's cameras.
  Planned in [ARIROV_SHARED_SCENE.md](ARIROV_SHARED_SCENE.md).

### 5.4 What arirov leaves out on purpose

The libraries in §2.3 and their menu items; Qt, VTK and PySide6; `vrhost.main_window()`, which has
no meaning without Qt (its two scripts are rewritten against the document, as cyconv §7 planned).

---

## 6. arimol

### 6.1 What it is

- **A document,** `share/arimol/main.ari` in transfix/TexMol beside TexMol's Qt app (§9 item 2),
  built the same way as arirov: the app's molecules, surfaces
  and volumes on the state tree, a data browser, a main view, and windows from `mol/`, `volume/`,
  `mesh/` and `dev/`.
- **Its view needs the molecular scene nodes first** (M0 part 2): ball-and-stick, impostor spheres,
  secondary-structure ribbons and molecular surfaces, as cvcGL node types in libcvc (cyconv's D10
  recommended libcvc; §1 rule 3 makes it necessary).
- **Its file formats:** molecules (`.pdb`, `.pqr`, `.xyz`, `.xyzr`; `.pdb1` and `.pts` in M0 part 2;
  `.cif` and `.mmcif`, PDBx/mmCIF, read only, since the PDB's largest entries come only in it;
  `.goa` if T0 keeps it), surfaces (libcvc's geometry formats), volumes (libcvc's, plus `.dx` from
  T6). `.c2c` stays behind (the TexMol plan's §2.4).

### 6.2 Parity with TexMol

TexMol's main window has 13 menus and 80 actions, and 14 of its dialogs are blank stubs in its Qt6
build (cyconv §2.5). arimol's parity list is what TexMol computes and shows, not its widgets:

| TexMol | arimol | Status |
|---|---|---|
| Molecule rendering: ball-and-stick, impostors, secondary structure, surfaces | `mol/molecule` styles over the molecular nodes | M0 part 2; in arimol (AM1) |
| Surfaces: blur, SAS, skin, area and volume | `mol/surface` | T1 part 2; the window, SES and blur with the area and volume, built for AM1 |
| HLS surface (SES) | `volume/hls_surface`, with an atoms input | V4 (#1816) / T2; arimol's menu item is there, disabled |
| Pockets (morphological) | `mol/pockets` | T2 |
| Pocket-Tunnel | `mesh/pocket_tunnel` | T5's component; in arimol (AM1) |
| Secondary structures | `mesh/secondary_structures` | T5's component; in arimol (AM1) |
| Molecular characteristics, interfaces, the docking filters | `mol/characteristics` | T3 |
| Curvatures, Coulomb colouring | `mol/surface` options | T6 |
| Volumes (`.rawiv`, `.mrc`, `.dx`) | `volume/` | Built, `.dx` is T6 |
| Lighting, viewing parameters, image and movie save | `stage_lighting`, `viewer_settings`, "Save image" and "Save video" (#1533) | Built |
| F2Dock (the six dialogs) | aridock's documents, written over `mol/` components in transfix/F2Dock and included (cyconv D8, D15–D17; §9 item 10) | F3, F4 |
| Download PDB | `mol/rcsb`: search the RCSB PDB and open an entry into the app's data, through the host's network allowlist | Built for AM1; opens every entry from its mmCIF file (`.cif`, read by `read_mmcif`) |
| GB and PB energy | — | Only if rewritten (TexMol plan §2.3) |
| NURBS | — | Left behind with TexMol's renderers |

### 6.3 Phases

- **AM1 arimol v1 (M–L):** molecules with their styles, surfaces, HLS, pockets, tunnels and
  secondary structures, volumes, the data browser and the dev tools; standalone first. Needs M0
  part 2, T1 part 2, V4 and T5's components.
  *Started (2026-12-11):* transfix/TexMol#8, documents only, as arirov is in
  transfix/volrover#54: `share/arimol/main.ari` with the molecule view, the molecular surface
  (`mol/surface`, added to libcvc for it: an SES or blur field, then its isosurface, put beside
  the molecule), Pocket-Tunnel and secondary structures on the surface, volumes, the data browser
  and the dev tools; `bin/arimol`, `recipes/arimol` (ariglx), and `arigl test` documents on 1GRL
  in its CI. libcvc needed nothing else beyond arirov's pieces (#1755). Not in it yet: HLS (V4,
  #1816, a disabled menu item until it merges); pockets (T2), T3, T6 and F2Dock are later phases.
- **AM2 arimol analysis and docking (M):** T3, T4 and T6's windows; aridock mounted for docking,
  locally and against the F2Dock service (F3, F4). That service is built on the `arisrvx` side as
  part of the shared world work (Joe, 2026-12-13; TEXMOL-F2DOCK-ARISRV-ROADMAP.md §3.2 F3).
  *Ready to mount (2026-12-13):* T4's window is `cvc://components/mol/dock_results.ari`, a run's
  poses over a dataset the app loaded (a `.out` decoded as `dock_results`), with the ligand under
  the pose picked put in a dataset of its own for a scene node to draw. It needs a libcvc release
  carrying T4; the arimol menu item and its scene are a TexMol PR after that.
- **AM3 arimol in the shell, and the retirement (S–M):** as AR3; then TexMol's Qt app retires from
  its master.

---

## 7. Ariadne pieces the apps need

### 7.1 The shell

Built: SH0, SH1 (`mounts:`, `app-open`, budgets, `shell.ari`), SH2, SH4 and SH8. ARIADNE_SHELL.md's
status line still says nothing is built; its next edit should fix that. Both apps need, for AR3 and
AM3:
- **SH3:** a mounted document's scene. Today a mount gets no `scene:`, `data:` or `keys:`
  (`app_runtime.cpp:1176-1184`), and both apps are scenes.
- **SH6:** the main view for the front application.
- **SH7:** grants, so a mounted app gets keys and the pointer.
- **SH9:** `contributes:`, for the apps' menus in the shell's menu bar.
- **SH10:** the catalog with icons (`meta.icons`), and the shell in place of arigl's gallery.

Standalone use needs none of them, which is why AR1 and AM1 come first.

### 7.2 Widgets

The `.ari` schema's built-in widgets include `menubar`, `menu`, `window`, `tabs`, `list`, `plot`,
`heatmap`, `tf_editor` and the inputs, and `viewport` and right-click menus exist too. The apps
also need, using cyconv's SDK numbers:
- **SDK-7:** `tree` and `table`, with selection bound to state. The data browser and the dev tools
  are built on them.
- **SDK-4:** `file_dialog` (a native listing within the document's access; the browser's file picker
  and OPFS), `message_box` and modal windows. *Built* with §7.4's verb: `window: modal:`,
  `message_box:` and `(message-box)`, `file_dialog:` and `(file-dialog)`, in every backend
  (ARIADNE.md §5.32).
- **SDK-3:** a toolbar, a status bar, menu shortcuts and icons.
- **SDK-5:** `input_float` with step, decimals and suffix, and an editable `combo`.
- **SDK-8, SDK-9:** state and exec introspection for the dev tools. *Built* with DT1:
  - SDK-8: `(state-child-names p)` (one level), `(state-info p)` (the inspector's record of a
    node) and `(state-set-typed p x [type])` (the write-back that keeps a node's type), the first
    two on the read lane; pycvc `state_info` and `state_set_typed` on a `pycvc.State`
    (`state_inspect.h`). One-level names were already pycvc's `state_children` and
    `State.childNames`.
  - SDK-9: `owner` in `(ps)` and `(inspect)` (pycvc's `process_info.owner` had it), names on a
    document's processes (`action` and the start of its program, `on_tick`, `init`), and
    `(parse text)`, which with `eval` runs text and reports a syntax error where it is. The
    owner-scoped `kill`, `pause` and `resume` were already built (S2-Q8, ARIADNE_SHELL.md 4.12).

### 7.3 Dev tools

cyconv §5's state inspector (a `tree` of the state with a property `table`, typed write-back) and
exec console (DSL input and `processes.ari`'s process table) are `dev/` components, written directly
on SDK-7 instead of converted from volrover3's widgets. `py_console` (scripting P2) and
`processes.ari` (SH0) exist already.

*Built* (DT1): `dev/state_inspector.ari` (a `tree` of the document's state, the selected node's
`state-info` as a property `table`, Set through `state-set-typed`, and Find) and
`dev/exec_console.ari` (each entry a process of its own, `console N`, over `processes.ari`'s rows
in a `table` with Pause, Resume and Kill), with
[`dev_tools.ari`](../../examples/ariadne/documents/dev_tools.ari) as their demo (ARIADNE.md §6.5).
Left: the thread monitor (volrover3's `ThreadMonitorWidget`, the app's pools rather than its
processes), a filter that narrows the tree itself, and the console's history (SDK-6's key hook
on `message_input`).

### 7.4 Opening files

Components never load files (§1 rule 2), so the app does: File › Open runs `file_dialog`, reads the
file through the app's handlers (volume, geometry, contour, molecule), and puts the result on the
state tree as a dataset, where the data browser lists it. `data-put` (#1446) does the state-tree
half today. What is new is a verb that reads a path the user picked into a dataset, natively and
in the browser (OPFS or an upload), within the document's file access.

*Built:* `(data-open NAME FILE [AS])` (ARIADNE.md §5.17) reads a file `(file-dialog)` or
`(file-pick)` handed the program as a handle, through the app's decoders, into `data.NAME`; its
`uri` names the handle, never a path.
[`open_volume.ari`](../../examples/ariadne/documents/open_volume.ari) is File > Open for a volume. Left: Save through a dialog (a handle to write to), and U6's folder
picker.

### 7.5 Parameter panels from parameter tables

Every port has a `cvc::param_table`, and P0b generates its state keys, properties, CLI, pycvc and
DSL from it. **PP1** adds one more generator: a parameter table's widget list as an `.ari` unit
(`slider_float` or `input_float` with its range and step, `checkbox`, `combo` for an enum,
`input_text`), bound to the port's parameter keys. Each port's window then starts from its
generated panel, with its run and stop buttons and its result picker added by hand. That makes the
windows in §5 and §6 small. The jobs window is `jobs.ari`, planned by the TexMol plan's J1.

**Built** (PP1, transfix/libcvc#1620):
- **The generator.** `cvc::param_panel_ari<P>(spec)` (`inc/cvc/core/param_panel.h`) sits beside
  `params_markdown<P>()`. A table becomes a file with these units:
  - `<stem>_params`: the widgets alone, a group;
  - `<stem>_panel`: a window holding them, with a `before` slot above and an `after` slot below for
    a port's run and stop buttons and its result picker;
  - `<stem>_<group>_params` for each group of dotted fields (volume_grid's `slice.*`), so a window
    can show one group at a time, as V0's filter window does with each filter's fields.

  All take `keys`, the key root the fields sit under, and the window also takes `title` and `id`.
  Each widget binds `{keys}.<field>`, the key `params_to_state` and `params_from_state` use. `keys`
  is one arg rather than `node` plus a prefix because a table can sit under more than one node:
  `tile_params` is contour_lab's `tiler.*` and volume_grid's `grid.tile.*`.
- **The widgets.**
  - A bool is a `checkbox`.
  - An enum is a `combo`: it shows the names in words and stores the names.
  - A string or a list is an `input_text`.
  - An int is a `slider_int` over a range of at most 1000, and an `input_int` otherwise.
  - A number is a `slider_float`, log when its range spans three decades above 0. A number whose
    default is infinite (a threshold that is off) is an `input_text`, since no slider holds it.

  The schema has no `input_float` and no slider step until SDK-5. So a number with an open end
  gets a slider over a range made up from its default, and its tooltip says so. A slider over the
  table's own range takes `range: key`, so it follows the key's `min` and `max` properties when a
  node rewrites them.
- **The shipped panels.**
  - All 24 tables, every `cvc::param_table` in `inc/`, are at `src/cvc/ariadne/components/params/`,
    served as `cvc://components/params/<stem>_panel.ari`. `params/INDEX.ari` is generated in CC1's
    collection format.
  - They are checked in, not generated at build time. The components directory is installed and
    embedded in every wasm host as it is, so a build-time directory would need its own install and
    embed lines in each host.
  - `param_panel_test` fails when a file is not what the generator writes, and when a table in
    `inc/` has no panel. `CVC_WRITE_PARAM_PANELS=1` writes them again.
- **pycvc:** `P.ari_panel(stem, keys, title)` on every wrapped params struct.
- **Tests.** `param_panel_test` is a port test, so it runs natively and as wasm-mt under node. The
  ports lane now installs yaml-cpp, so the loading cases run there too. It checks that:
  - every panel loads clean, as a window and inside a window of one's own with its slots filled,
    each field bound in table order, and each group unit alone;
  - an edit in each kind of widget writes its key, and `params_from_state` reads it;
  - a state change shows in the widgets;
  - the seeded segmentation panel drives volume_grid's keys, and its range follows the keys'
    properties;
  - two apps do not share a panel's state.
- **Left.**
  - V0's three filters arrive as fields of `volume_filter_params`, so their panel only needs
    writing again. V1's `tight_cocone_params` joins the list. In both cases whichever PR lands
    second does it.
  - The open-ended number sliders become `input_float` with SDK-5.
  - A node that knows its data's range (volume_grid for the thresholds) can write `min` and `max`
    on those keys, so their sliders follow the data.

### 7.6 Documentation fixes found on the way

All three were fixed with CC1.

- ARIADNE_SHELL.md's status line ("Nothing in it is built").
- ARIADNE.md §6.5 still says most components use a fixed node id, and its table misses seven
  components that `INDEX.ari` lists.
- ARIADNE.md says the provider registry is process-wide, while `ariadne.h` says it is per app.

---

## 8. Phases

Sizes as in the VolumeRover plan: S is a PR or two, M a few, L a short series.

| Phase | Size | What lands | Needs |
|---|---|---|---|
| CC1 Collections | S–M | §4.2: `volume/`, `mesh/` and `dev/` with forwarders at the old paths, per-collection `INDEX.ari`, the recursive test and globs, the resolver's containment check | — |
| PP1 Parameter panels | S–M | §7.5's generator, with a test that every port's table yields a panel that loads clean. *Built:* transfix/libcvc#1620, 24 panels in `cvc://components/params/` | — |
| SDK-7 | L | `tree`, `table`, selection bound to state, in ImGui, FTXUI and tvision | — |
| SDK-4 + open | M | `file_dialog`, `message_box`, modal windows, §7.4's open verb. *Built* (ARIADNE.md §5.32, §5.17) | — |
| SDK-3, SDK-5 | M | Toolbar, status bar, shortcuts, icons; `input_float`, editable `combo` | — |
| DT1 Dev tools | M | §7.3's state inspector and exec console in `dev/`. *Built*, with SDK-8 and SDK-9 | SDK-7, SDK-8, SDK-9 |
| V0 Filter jobs | S | §2.4; merged in #1621 | — |
| V1 Tight Cocone | S–M | §2.4; built in #1625 (the volume path follows) | — |
| V2 Curation | S | §2.4 | V1 |
| V3 Super-secondary structures | S | §2.4 | V1, §9 item 3 |
| V4 HLS surface | M | §2.4; also TexMol's T2 HLevelSet. *Built* in #1816 | — |
| V5 Multi-domain meshes | M | §2.4 | V4, §9 item 3 |
| V6 Level-set segmentation | L | §2.4, CPU first | — |
| V7 Virus-map segmentation | L | §2.4 | §9 item 3 |
| V8 SecStruct | M | §2.4 | T5's component, §9 item 3 |
| V9 Hex meshes | S–M | §2.4 | §9 item 3 |
| V10 SDF2D | S | §2.4, when wanted | — |
| V11a PEDetection feasibility | M | §2.4: the legacy build, runs on five FUMPE cases, a report (done: [PEDETECTION-FEASIBILITY.md](PEDETECTION-FEASIBILITY.md)); the DICOM and `.mat` readers and the per-case FUMPE data packages | — |
| V11b EM material classification | M | §2.4: a data-driven EM classifier job (Joe 2026-11-28: "Stop, but do V11b") | V11a |
| V11c–V11d PEDetection | — | stopped (Joe 2026-11-28) | — |
| T5b | S | T5's CLI, pycvc, intrinsics, `mesh_lab` request and components; built in #1691 | CC1 |
| M0b | L | M0 part 2 with the molecular scene nodes | — |
| T1b | M–L | T1 part 2 | — |
| T2–T4, T6, J0, R, F, C | | As the TexMol plan's §8, each ending in its `mol/` component | As there |
| AR1 arirov v1 | M | §5.3; part 1 built (transfix/volrover#54, its libcvc pieces transfix/libcvc#1755), part 2 `arigl test` and the lab nodes' dataset source | CC1, PP1, SDK-7, SDK-4 + open, DT1, V0, T5b |
| AR2 arirov v2 | rolling | §5.3, a window per V phase | AR1 and each V phase |
| AR3 arirov in the shell, retirement | M | §5.3 | AR2's parity, SH3, SH6, SH7, SH10 |
| AM1 arimol v1 | M–L | §6.3; started in transfix/TexMol#8 with libcvc's `mol/surface`, HLS to follow V4 | CC1, M0b, T1b, V4, T5b, AR1's data browser |
| AM2 arimol analysis and docking | M | §6.3 | AM1, T3, T4, T6, F3 |
| AM3 arimol in the shell, retirement | S–M | §6.3 | AM2, as AR3 |

**Parallel tracks.**
- CC1, PP1, SDK-7, SDK-4, V0, V1, V4, V6, V11a and M0b share no files and can start at once.
- The V ports run as separate sessions, as P1–P10 did. V2 and V3 follow V1; V5 follows V4.
- AR1 is the first app milestone. It mostly assembles what exists, so it shows the app shape early
  and makes every later port land as a window in a running app.
- The shell phases (SH3, SH6, SH7, SH9, SH10) follow ARIADNE_SHELL.md's own plan, and AR3 and AM3
  wait for them.

---

## 9. Decisions for Joe

**Answered 2026-11-28.** Joe accepted every recommendation below ("Yes, all of them"). He then
moved PEDetection out of item 5: "this was pulmonary embolism detection by sangmin park, it would be
nice to get this working if possible/practical". It is V11 (§2.4).

1. **Build the apps from component collections, not by conversion.**
   - cyconv's §7 and §8 build arirov and arimol by converting their Qt UIs with a probe and a
     bridge, and wait on its D9–D14. Nothing of it is built.
   - This plan builds them as documents over collections. Every feature needs a new window over a
     new `cvc::` API anyway, VolumeRover2 is the Qt3/Qt4-era code cyconv's D6 excludes, and
     volrover3's ten dialogs mostly exist as components already.

   **Recommended:** collections. cyconv keeps its converter for other Qt apps if one comes up. Its
   dev tools and SDK items become libcvc work here (§7.2, §7.3). Its D9 (Python extension modules)
   and D11 (cp312) are moot for these two apps. D10 (molecular nodes in libcvc) is adopted, and
   D12–D14 stay with F2Dock.
2. **Where the apps live.**
   - cyconv's D3 put them in their legacy repos: arirov in transfix/volrover and arimol in
     transfix/TexMol.
   - With no native code (§1 rule 3), an app is a few documents. Kept in libcvc, as
     `cvc://apps/<app>/main.ari` beside `cvc://components/` and `cvc://worlds/`, they are tested by
     the same CI as the components they use, ship in one release with them, and are in the shell's
     catalog with no extra package.

   **Recommended:** libcvc. The legacy repos keep their legacy code until AR3 and AM3 retire it.

   **Re-decided (Joe, 2026-12-08): the legacy repos.** "arirov can be a thin layer to organize the
   sub components into a coherent application that replaces the legacy volrover (which we would
   keep until we reach feature parity and work out the kinks). We want to do the same for the
   texmol -> arimol application", as nicotina and sublevels already live in repositories of their
   own on the stock hosts. So:
   - arirov is `share/arirov/main.ari` in transfix/volrover, and arimol `share/arimol/main.ari` in
     transfix/TexMol, each with a launcher, a documents-only cvcpkg recipe, and CI on the released
     `ari` and `arigl` from cvcpkg.org, shaped like cy-pca/nicotina;
   - libcvc keeps what any application uses (the collections, node types, verbs and hosts), and a
     feature an app needs ships in a libcvc release before the app uses it;
   - the legacy code stays beside the app until parity (AR3, AM3).
3. **The licences of the files with no header.** The precedent is Joe's ruling of 2026-11-21 on
   SecondaryStructures ("It is also LGPL-2.1 like the rest"). The question is whether the same holds
   for:
   - SuperSecondaryStructures (22 files);
   - MMHLS (9 files);
   - SweetMesh (9 files);
   - SecStruct's helix and sheet hunters and cylinder fits;
   - the virus segmentations' CVC notice with its commercial-licence clause and Xcode stubs.

   **Recommended:** yes, each recorded per library as SecondaryStructures' was, since they are UT CVC
   code in the same repository. V3, V5, V7, V8 and V9 wait for this.
4. **ET Reconstruction.** It is "All right are reserved" by CAS, with no licence, and links GPL FFTW.
   **Recommended:** leave it behind unless its authors relicense it. libcvc's filtered back-projection
   stays.
5. **What else stays behind:** ContourFilter, SweetLBIE, the multi-tile server, the ray tracer and
   SegServ (§2.3). **Recommended:** as listed. PEDetection was on this list; it is now V11.
6. **The level-set segmentations' CUDA.** **Recommended:** a CPU stepper first, for wasm and the A/B,
   then the CUDA kernels as an option on the per-device cache.
7. **The collections.** **Recommended:** domain collections (`volume/`, `mesh/`, `mol/`, `dev/`) that
   both apps assemble, with forwarders at the old paths. The alternative is one collection per app
   (`volrover/`, `texmol/`), which would split shared windows such as the volume grid between them.
8. **Names:** arirov and arimol (from cyconv's D3); the collections `volume`, `mesh`, `mol` and
   `dev`; `cvc::tight_cocone` and `cvc cocone`; the phase names CC1, PP1, V0–V11, AR1–AR3 and
   AM1–AM3.
9. **Where to start.** **Recommended:** CC1, PP1, V0, V1 and M0b first, in parallel sessions, then
   AR1 as soon as CC1, PP1 and the two widget phases land.
10. **FoldHub: arimol and aridock combined (Joe, 2026-12-20).** "We are building out arimol and
    aridock per the https://github.com/cy-pca/cyconv plan. I want foldhub to be the combination of
    both. arimol and aridock should be modular and compatible such that their functionality can be
    combined in a coherent foldhub app."
    - FoldHub is Anchor Discovery's app (Anchor-Discovery/foldhub, private). It started as a copy
      of arimol at transfix/TexMol `d02608cc`. Its `docs/plan.md` has the plan, and a table of where
      each piece of F2Dock lands: the engine in libcvc as `cvc::dock`, and none of it in TexMol or
      arimol.
    - Joe accepted its four recommendations ("Yes, all four"). They are cyconv's D15–D18
      (cy-pca/cyconv#2):
      1. aridock lives in transfix/F2Dock, beside `libf2dock`;
      2. aridock is written as documents over libcvc's components, as arimol is, not converted
         from TexMol's six F2Dock forms (item 1's route, extended to aridock);
      3. windows any molecular app can use go to this plan's `mol/` collection, and arimol,
         aridock and FoldHub are thin documents over it;
      4. FoldHub's fixes go back to arimol (transfix/TexMol#10 took the Outputs tree fix), and
         then FoldHub shrinks to the composition.
    - For arimol, that means its windows become includable documents with arguments, or move
      into `mol/`.
    - arimol and aridock share one state contract,
      [MOL-APPS-CONTRACT.md](MOL-APPS-CONTRACT.md): the datasets, the current molecule, the
      receptor, the ligand, the poses, and the docking jobs as `cvc::jobs` records (§5 of the
      F2Dock roadmap).
