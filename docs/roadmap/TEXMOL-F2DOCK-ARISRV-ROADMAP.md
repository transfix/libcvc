# TexMol Libraries, libf2dock, and arisrv as a Many-Room Compute and Scene Server — Roadmap (sketch)

**Status:** sketch, 2026-11-09, merged as transfix/libcvc#1090. §9 lists the decisions that need
Joe. Revised the same day for Joe's "make them resumable like we have for the
FEM routines": every long routine here, docking included, is a resumable stepper that runs on the
scheduler in slices with progress for the UI, interactive on one thread (§1 item 2, §2.6, §3.2).
**Progress:**
- **M0 part 1** (2026-11-21): `cvc::mol` (`inc/cvc/mol/molecule.h`). A flat molecule model (atoms
  with residue, chain, model, radius and charge; HELIX, SHEET and TURN ranges); PDB, PQR and XYZR
  readers as each app's own file handlers; and PDBParser's residue-atom table, row for row, for
  the radii and charges a PDB file lacks. Tests: `molecule_test`, natively and in the wasm-mt
  ports lane, on fixtures and on PDB entry 1GRL. Not yet in it: the group tree, torsions, the
  writers, CLI, pycvc and intrinsics (M0 part 2), and the A/B against TexMol's parser, which comes
  with T1's (`tools/texmol-goldens/`).
- **T1 part 1** (2026-11-21): `cvc::mol::blur` (`inc/cvc/mol/blur.h`), GOABlur's electron density
  (exp(B (r^2/R^2 - 1)) per atom, the box padded by four of the largest radius, extent / resolution
  + 3 grid points, centres snapped to the grid) as a resumable stepper, in GOABlur's arithmetic.
  Its A/B: `tools/texmol-goldens` builds TexMol's PDBParser and GOABlur at a pinned sha and runs
  them on 1GRL (CI's `texmol goldens` job checks they come out again); `blur_test` finds TexMol's
  atoms and radii, its grid, and its densities to 1e-5 (most voxels bit for bit: TexMol sums a
  sheet's strands together). Not in it: the hydrophobicity and electrostatic densities, colour,
  the multilevel blur, the surfaces (T1 part 2).
- **The skeleton demo on a molecule** (2026-11-21; Joe: skeletonization was meant for molecular
  data too): mesh_lab reads a molecule file (`.pdb`, `.ent`, `.pqr`, `.xyzr`) as its heavy atoms'
  blur map's isosurface (`source.blobbiness`, `source.resolution`, `source.isovalue`,
  `source.hydrogens`), and the skeleton lab shows 1GRL. At blobbiness -0.2 on a 2 Å grid,
  isovalue 10, decimated to 4,000 triangles, the skeleton's strands run along the helices: 81 of
  243 helix C-alphas lie within 3 Å of a strand, 22 of 232 coil ones (`cvcgl_mesh_skeleton`
  checks the ratio stays above 2). At TexMol's default blobbiness the surface is the atoms' own
  and the skeleton finds no strands; sheets follow the beta strands only weakly.
- **M0 part 2, the molecular scene nodes** (2026-11-28, transfix/libcvc#1622, merged 2026-12-01;
  phase M0b of VOLROVER-TEXMOL-APPS-ROADMAP.md): `cvc::mol` views (`inc/cvc/mol/view.h`:
  ball-and-stick, spacefill, sticks and a secondary-structure cartoon; colour by element, chain,
  residue, B-factor or structure; bonds by distance) as a resumable stepper; the `molecule` data
  decoder; cvcGL's `molecule` node type over `MoleculeNode`, with impostor spheres (tessellated
  where their shader can't be built), exact atom picks, per-chain visibility, a golden and the
  arigl-web case. Written for libcvc: nothing from TexMol's renderers, `libmol` or its element
  table. The `mol/molecule_view` component and its 4HVP demo are transfix/libcvc#1624.
- **M0 part 2, the rest** (2026-11-28, transfix/libcvc#1626, merged 2026-12-01):
  PDBParser's group tree (`inc/cvc/mol/groups.h`: TexMol's rules, and `flatten_atoms` in its
  `FlattenGOA` order) and the torsions (`torsions.h`: an amino acid's phi, psi and omega; a
  nucleotide's alpha to zeta, chi, nu0 to nu4, eta and theta), both resumable steppers. A residue's
  neighbours are the ones bonded to it; TexMol took the tree's next residue, wrong across a gap or
  a strand moved into its sheet. The PDB, PQR, XYZR and `.pts` writers and the `molecule` data
  encoder; `mol.*` DSL intrinsics; `cvc mol-info`, `mol-convert`, `mol-view` and `mol-blur`;
  pycvc's molecules and their jobs. The A/B against TexMol's own PDBParser on 1GRL
  (`tools/texmol-goldens`, `parser_legacy`): the tree line for line, the walk's atom order, and
  phi and psi to 2e-5 wherever TexMol's neighbour was the real one (874 angles).
- **T1 part 2, the densities** (2026-11-28, transfix/libcvc#1636, merged with #1626; phase T1b of
  VOLROVER-TEXMOL-APPS-ROADMAP.md): `cvc::mol::blur` carries what TexMol's other blur maps did
  (`function`: the per-atom and per-residue hydrophobicities from the residue-atom table, and the
  atoms' charges, which TexMol called its electrostatic potential: a charge-weighted blob reaching
  12.5 Å, not a Coulomb potential), an explicit box, and colour (each grid point the colour of
  the atom giving it the most). `mol.colored-blur`, `cvc mol-blur --function --color-by` and
  pycvc's `blur_with_colors`. Its A/B: every case bit for bit against TexMol's GOABlur, on 1GRL
  and on a PQR file (chain N of 1PNX, PDB2PQR's charges).
- **T1 part 2, the solvent-excluded surface** (2026-11-29, transfix/libcvc#1642, merged with #1626):
  `cvc::mol::ses` (`inc/cvc/mol/ses.h`), SkinRegion2 and SphericalPatch as a resumable stepper:
  -probe outside the SAS, 10 probe radii inside an atom, and between, the distance to the SAS, so
  its isosurface at the probe radius is the SES. `mol.ses`, `cvc mol-ses` and pycvc's `ses`. Its
  A/B (`ses_legacy`): with `texmol_quirks`, 1GRL's 48^3 field bit for bit. SphericalPatch slipped
  four ways (z faces never tested, a centre found by x alone, an edge's second crossing dropped, a
  division by zero over a face circle's centre); by default all four are fixed. Area and
  enclosed volume need no port: `compute_contour_spectrum` gives both on any grid, wasm
  included (TexMol's AreaVolume also swapped two of its six tetrahedra's values and returned 0
  for the area).
- **T1 part 2, F2D generation** (2026-11-29, transfix/libcvc#1643, merged with #1626):
  `cvc::mol::make_f2d` (`inc/cvc/mol/f2d.h`), F2DGenerator in memory: F2Dock's input records (a
  molecule and each record's kind) from a molecule and its interior and skin points, for a receptor
  or a ligand. Files are libcvc's (`inc/cvc/mol/f2d_io.h`): F2Dock's `.f2d` and TexMol's points
  (`.xyz`) as each app's handlers and as the data system's `f2d` and `f2d_points` codecs; the
  records as a PQR are a molecule's. `mol.f2d`, `cvc mol-f2d` and pycvc's `make_f2d`. Its A/B
  (`f2d_legacy`, with TexMol's own PQR reader): the `.f2d` byte for byte and the side PQR's chains,
  for both roles, on 1PNX's chain N. F2Dock's own port (§3, F1 onward) builds on the same: in-memory
  records, files through libcvc's handlers. The skin points themselves came after (below).
  SignDistanceMolSurface (the "skin region"
  field) stays behind for now: it indexes its grid as i dim0^2 + j dim1 + k (right for cubic grids
  only) and its interior test skips the first slabs of y and z. Left out: TexMol's MultilevelBlur
  and RadiusOptimizer, broken there (an uninitialised radius array, a loop over the wrong atom, a
  `memset` with '0'), so nothing to compare against.
- **T1 part 2, the molecular surface** (2026-12-05, transfix/libcvc#1743): `cvc::mol::surface`
  (`inc/cvc/mol/surface.h`), a field's isosurface as a resumable job: the SES field's at its probe
  radius, which was TexMol's molecular surface (MolecularSurface::getMolecularSurface), or a blur's
  at 1. The mesh is mesher_stepper::iso's, its triangles and normals turned to face out, in a build
  with the mesher (arigl-web has it; the port tests' wasm lanes do not). The area and the enclosed
  volume are the contour spectrum's at the isovalue, on every build, with or without a mesh;
  TexMol's AreaVolume needs no port (it swapped two tetrahedra's corner values and gave 0 for
  every area). `mol.surface`, `cvc mol-surface`, pycvc's `surface` and `surface_job`, and a
  `mol_surface` panel.
- **T1 part 2, the skin points** (2026-12-06, in review): `inc/cvc/mol/skin.h`, F2Dock's receptor
  skin in memory, as `f2d_points` for `make_f2d`, both of TexMol's ways as resumable jobs.
  `skin_points` is SkinGenerator: each vertex of a surface (cvc::mol::surface's mesh, or any with
  normals or faces) moved out along its normal by the probe and the floating band, kept unless one
  taken lies within the clash distance (F2Dock's server's 1.1, 0.6 and 1.1 Å by default); a hash
  grid takes DPG's place. `populate_skin` is AtomPopulator: the cells of a grid over TexMol's box
  that the solvent-accessible surface crosses, shuffled, each a skin point at its centre unless
  one lies within the probe's reach in cells. TexMol shuffled with rand(); the port draws from a
  seeded std::mt19937, so a seed gives the same points everywhere. The A/B (`skin_legacy`) is
  exact for both: SkinGenerator on a surface made from 1PNX's chain N by a fixed rule, and
  AtomPopulator with its rand() replaced by the port's generator, cell for cell and point for
  point. Not kept: TexMol's byte counter of the spheres over a grid point, which wraps at 256.
  `mol.skin`, `mol.populate`, `cvc mol-skin`, `cvc mol-populate`, pycvc's `skin_points` and
  `populate_skin` (and their jobs), and `mol_skin` and `mol_populate` panels.
- **T4, the docking inputs and results** (2026-12-13, in review, #1882): `cvc::mol`'s docking
  values and their files, so a run F2Dock made loads into arimol and a service can drive one from
  Python.
  `inc/cvc/mol/dock.h`: `dock_params`, F2DockClient's 23 run parameters with a `cvc::param_table`
  (so the CLI flags, the DSL dict, pycvc's keywords, the Markdown and the `mol_dock` panel are all
  generated), and its four complex types' presets, which are the legacy client's own numbers;
  `dock_inputs`, the files a run names; `dock_pose`, one row of the pose table held by value (rank,
  score and its eleven parts, the 3x4 transform, conformation and RMSD, and GB-Rerank's four
  columns); `dock_statistics`, the run's own numbers; `dock_results`, the poses best first with the
  statistics and the parameters F2Dock echoed. `apply_pose` puts a ligand under a pose
  (x' = M x + t), `apply_pose_to_points` any points, `pose_rmsd` the distance between two
  molecules' atoms. Files are libcvc's (`inc/cvc/mol/dock_io.h`): F2Dock's `.inp` and its pose
  table (`.out`, `<name>_out.txt`) as each app's own handlers (no singletons) and as the data
  system's `dock_results` and `dock_input` codecs, so File > Open decodes a run's results.
  `mol.dock-params`, `mol.dock-input`, `mol.dock-read`, `mol.dock-read-input`, `mol.dock-results`,
  `mol.dock-poses`, `mol.dock-pose`, `mol.apply-pose` and `mol.pose-rmsd`; `cvc mol-dock-input` and
  `cvc mol-dock-results`; pycvc's `dock_preset`, `make_dock_input`, `read_dock_results`,
  `apply_pose` and the rest, which is the whole path the F2Dock service of arisrvx needs from
  Python (F3). The component is `mol/dock_results.ari`, the pose table over the data the app put on
  the state tree, where picking a row shows that pose's ligand: the window AM2 mounts. Written from
  the file format and F2Dock's own writer (`Docking.cpp`, `GB-rerank.cpp`) with F2DockClient's
  structs beside it, all UT LGPL-2.1 (TexMol#7 merged, `ed20eae`). Tested against F2Dock's own
  files (`tests/1ACB.inp` and two smoke-test tables, 54 and 108 poses in 32 columns, in
  `src/cvc/tests/data/f2dock-goldens`), round trips at the file's precision, and malformed files.
  A file whose COLNAME lines are not one a column is refused rather than read wrongly (an old
  antibody build wrote 57 lines over 32 values). The engine itself is F1/F4; this is only what goes
  in and what comes out.
**Asked for (Joe, 2026-11-09):** port TexMol's legacy libraries; port the F2Dock server to arisrv
and Ariadne documents, with TexMol talking to it; consider conference mode for this; make arisrv
general for TexMol and VolumeRover compute tasks; and load scientific visualizations and digital
twins in different rooms with different scenes, in the conference mode cyprty uses.
**Based on:**
- libcvc `origin/master @ 016a2038`;
- transfix/TexMol and transfix/F2Dock at their default branches (F2Dock `20e9f1d`), read
  2026-11-09;
- cy-pca/cyprty (deployed relay: arisrv 3.7.10, room `standup`);
- cy-pca/cyconv `docs/plan/PLAN.md` revision 2.

**Companions, and how this fits with them:**
- [VOLROVER-TEXMOL-APPS-ROADMAP.md](VOLROVER-TEXMOL-APPS-ROADMAP.md): what is left of this plan, each
  phase ending in a component in the `mol/` collection, and arimol as an Ariadne application.
- [VOLROVER-LIBRARY-PORTS-ROADMAP.md](VOLROVER-LIBRARY-PORTS-ROADMAP.md) (merged in #1074). Its §1
  rules govern every port here too:
  - no GPL code;
  - no singletons anywhere in libcvc;
  - one API shape pycvc wraps;
  - parameters and data on the state tree;
  - DSL intrinsics;
  - the test matrix, including the A/B against what is replaced;
  - wasm from the first PR.

  This plan does not repeat them; §1 lists only what it adds.
- [ARIADNE_SCRIPTING_HOSTS.md](ARIADNE_SCRIPTING_HOSTS.md) §6.5: `arisrvx`, stages S0–S7 (S0 is
  built, #1046).
- [ARIADNE_WORLDS.md](ARIADNE_WORLDS.md): rooms (§10, RM1–RM2), features (§11, CF1–CF2), sections
  and assets by hash (§3, §12, AD1–AD2), persistence (§8, WD8).
- [ARIADNE_CONFERENCE_ROADMAP.md](ARIADNE_CONFERENCE_ROADMAP.md),
  [CONFERENCE_SHARING.md](CONFERENCE_SHARING.md) (named streams SH0),
  [ARIADNE_DATA_ROADMAP.md](ARIADNE_DATA_ROADMAP.md) (remote data sources).
- **cyconv's PLAN.md** owns the apps:
  - **arimol** (TexMol as Ariadne documents), **arirov** (VolumeRover) and **aridock** (F2Dock);
  - decisions D1–D14;
  - the F2Dock server design (§9.3): `arisrvx --python -m f2dock_server`, one service layer
    behind both `room-call` exports and FastAPI `/v1/*`, `dock.jobs.<id>.*` published and scoped
    per principal, worker processes, sqlite.

  **This plan is the libcvc side of that work,** and it keeps D8. Two things in PLAN.md are stale:
  it says arisrv has no `--doc` and that #1026 is open (PLAN.md:1108, 1134). S0 is built, and
  #1026 merged on 2026-11-06.

---

## 0. Summary

- **TexMol** (§2) is about 714k lines, but most of it is vendored or duplicates libcvc. Its
  science is about 68k lines of UT-LGPL headless C++, and Qt appears only in the GUI libraries.
  - **Port** in this order:
    1. molecules: PDBParser and GOAFileTypes;
    2. the Blurmaps surface engine, which also generates F2Dock's F2D input;
    3. HLevelSet's solvent-excluded surface;
    4. Pocket, rebuilt on `cvc::sdf` and `cvc::iso`;
    5. the docking-analysis set: interface statistics, molecular characteristics, and the clash,
       desolvation, Lennard-Jones and residue-contact filters, of which TexMol and F2Dock each
       carry a copy, so they are ported once and shared;
    6. the F2Dock client's Qt-free parameter and result code.
  - **PocketTunnel and SecondaryStructures** follow on the VolumeRover plan's shared cocone core.
  - **Leave behind:**
    - the renderers and GUI;
    - the restored copies of libraries libcvc already has;
    - code with licence blockers: Decimation's SHASTRA and IMSL code (missing from TexMol's
      notices), C2C, levmar, KIFMM3D, FastSummation;
    - the dead code.
  - **The GB and PB solvers** come only if rewritten without NFFT, PETSc and the GPL FMM.
  - **On the server,** each port becomes a job kind, matching TexMol's own batch commands (about
    45 `TexMol -<cmd>` modes).

- **F2Dock** (§3) needs more than a move: as found, there was no engine library and no real
  server. The library exists now (below); there is still no real server.
  - **The engine** was globbed into the executable, with all defaults inside `main()`.
    *Half overtaken:* transfix/F2Dock#45 (2026-12-17, `a24215eb`) builds the four translation
    units other than `main` as `libf2dock` (target `f2dock-engine`), and the executable links
    it. The defaults are still inside `main()` (now `f2dockMain`), in `F2Dock.cpp`, the one file
    left out of the library.
    - It kept its work queues in globals, so two jobs in one process corrupted each other.
      *Overtaken:* transfix/F2Dock#44 (2026-12-16, `62ee3631`) moved eleven pieces of
      per-process state (the rotation cursor and its lock, the pose queue's counters and locks,
      the adaptive cutoff's accumulators) into a per-job `DOCK_CONTEXT` on `PARAMS_IN` (§3.1).
    - It called `exit()` on a malformed input, so one bad job killed the host: 53 calls
      reachable from the engine, mostly in the filter libraries rather than `src/f2dock`
      (§3.1). *Overtaken:* transfix/F2Dock#46 (2026-12-19, `c2b150a1`) made all 53 counted calls
      throw `f2dock::error`, and #48 (2026-12-20, `04da4cba`) made PG-range's two, which that
      count never reached. A count over all 15 libraries of the default link closure on
      `04da4cba`, with a counter that reads `.cc` as well, reads 0 (§3.1).
    - It mutates its own inputs. The multi-state goldens bake that in.
  - **The XML-RPC "server" never calls the engine.** It writes a shell script that runs the
    F2Dock, GB-Rerank, MolSurf and PDB2PQR executables, and runs it inside `Submit`, blocking.
    - Its job markers race, so one job's finish can mark another's done.
    - A failed run reports COMPLETED.
    - A client's parameter text can name any file the server user can read or write.
  - **The plan follows cyconv's D12:**
    1. bug fixes in place (F0);
    2. then `libf2dock`, a reentrant library with a context, a parameter table, a resumable
       stepper (sliced within a rotation, so it runs even on single-threaded wasm), progress by
       rotation, cancel, and results by value (F1);
    3. an A/B against the legacy executable (F2);
    4. then the service (F3), built on the `arisrvx` side as part of the shared world work
       (ARIADNE_WORLDS.md), as Joe set it on 2026-12-13;
    5. `cvc::dock` inside libcvc later (F4).
- **arisrv becomes a many-room server** (§4) that hosts **scene rooms** and **compute services**
  side by side.
  - **Today:** one room per process. Its write gate, chat, area of interest and holon are all
    built for one room. Server documents (S0) exist, but browsers drop what they publish, and a
    room's scene carries only primitives and meshes.
  - **What this plan adds:**
    - **Many rooms on one relay,** each with its own world document (the worlds plan's RM1–RM2,
      brought forward).
    - **Room features**, so a room can be a walk-around conference room (cyprty), a workspace
      with no avatars or media, or both (CF1, and cyconv's SDK-19).
    - **Room scenes rich enough for science.** Volumes, molecules, `data:` sources, skeletons and
      tiled surfaces go into the room wire format as sections with assets by hash (AD1). Digital
      twins are live data sources bound into a room's scene.
    - **One generic job service, `cvc::jobs`,** that F2Dock docking, the VolumeRover ports
      (skeleton, segmentation, tiling) and the TexMol computations all use. It has submit,
      status, progress, cancel, paged results and durable records. It runs in-process for libcvc's
      own sliced jobs and in worker processes for engines that aren't safe in the host yet.
    - **The same service in three forms:** `room-call` exports for native and browser clients
      (S2), FastAPI for HTTP (S1, cyconv's D8), and DSL intrinsics in server documents, so a room
      can run a pipeline itself.
- **TexMol talks to the server** as arimol, through the room: subscribe, submit, watch progress,
  and see results appear in the room's scene for everyone in it.
  - The legacy TexMol `F2DockClient` (XML-RPC, a 37-argument `Submit`) is retired, with no
    shim. XML-RPC leaves F2Dock and libcvc altogether (§1 item 6, settled 2026-11-09).
- **Order** (§8):
  - The VolumeRover plan's P0a (libcvc under the app) comes first, because many rooms in one
    process is exactly where process-wide state breaks.
  - Then the arisrvx stages the services need: S1, S2, S5, S6, as cyconv's D14 orders them.
  - Then rooms, room features, the job service and the scene format, in parallel with the library
    ports.
- **Decisions for Joe** (§9): rooms per process, MolSurf / PDB2PQR in-process, the arisrvx order,
  and names. Settled:
  - the legacy F2Dock client: retired;
  - F2Dock's server: on the `arisrvx` side, in the shared world work (Joe, 2026-12-13; §3.2 F3);
  - the job core, J0: C++ in libcvc (Joe, 2026-12-13; §5, §9 item 1).

---

## 1. What this plan adds to the VolumeRover plan's rules

Every port here follows the VolumeRover plan's §1 as written. Six additions:

1. **Molecular types in libcvc.** Molecules, quadrature points, F2D / PQR / PDB readers, and
   molecular scene node types go in libcvc, as cyconv's D10 (SDK-15) recommends. Then arimol,
   aridock, the server and the browser share one implementation. Readers are I/O handlers
   registered on the app, as the VolumeRover plan's §1.3 requires.
2. **Long work is a resumable stepper behind a `result_job`,** as the VolumeRover plan's §1.9 and
   P0b define them. It does `step(budget)` in small units, with every phase sliced, and its
   blocking function is the stepper run to the end. So a local app, a browser tab on
   single-threaded wasm and a server all run the same code: cooperatively a few milliseconds a
   frame, or in pool chunks. They publish the same `progress` and `phase`, and a Stop lands at the
   next step. **A job that can run on a server is also a `cvc::jobs` kind** (§5):
   - its parameter table is the job's spec;
   - its progress and phase are the job's;
   - its result struct is what the job stores.
3. **Engines that can't yet run safely in the host run in worker processes.** Legacy F2Dock exits
   on bad input and holds process-wide queues, so until `libf2dock` passes the no-singletons scan
   and the bad-input tests (T5, T6), the service runs it out of process. The job layer makes both
   look the same to clients.
4. **The server accepts data, never paths.** Inputs arrive as blobs by sha256 (cyconv's SDK-17) or
   come from the room's own assets. A job never names a server-side file. That closes the legacy
   server's read-and-write-anything hole.
5. **The A/B row (T16) compares against the legacy program, not only CGAL.**
   - `libf2dock` against the legacy F2Dock executable;
   - each TexMol port against its TexMol original;
   - with the same split between exact agreement and agreement by tolerance.
6. **No XML-RPC** (Joe, 2026-11-09: "remove the legacy xmlrpc and f2dock server's usage of xmlrpc
   since we are switching to arisrv"). arisrv carries everything XML-RPC did:
   - the room's state replication for status;
   - `room-call` for calls;
   - `cvc::jobs` for submitting, watching and cancelling work (§5).

   So:
   - `F2DockServer` is retired once F3's service runs (§3.2);
   - TexMol's `F2DockClient` transport is retired with no shim (§9 item 4);
   - libcvc drops `cvc::xmlrpc` and the vendored XmlRpc++ in its 4.0 break (the VolumeRover plan's
     §1.10).

   Nothing here adds an XML-RPC endpoint, including for backward compatibility.

---

## 2. TexMol's libraries

### 2.1 What TexMol is

transfix/TexMol (master `e621ebc`) is UT CVC's molecular visualization and computation package,
in a Qt6 modernization fork. Each library has `src/<Lib>` and `inc/<Lib>`.

**Size.** About 714k source lines, mostly not TexMol's own science:
- a 262k-line lookup table in `LBIE_lib`;
- glew (35k), three copies of `glext.h` (about 21k) and log4cplus (17k);
- a group of "compat" libraries restored after an earlier modernization phase deleted them, which
  libcvc already provides: Geometry, the volume and geometry file types, SDF v2, LBIE, libcontour,
  contouring, the contour tree, and XmlRpc++.

**Qt** appears only in DataManager, the app, ColorTable2, Histogram, QGLViewer and the F2Dock
dialogs. The compute libraries are headless.

**Batch mode.** The app has about 45 commands (`TexMol -<cmd>`, `Server.cpp:156-441`), among them
`-getPockets`, `-getSurfaceUsingHLS`, `-getMolecularCharacteristics` and `-blur`. They are the
natural list of job kinds (§5).

**What works in the Qt6 code**, judged from the code, with nothing run:
- **Wired:** pockets, HLS pockets, Pocket-Tunnel, secondary structures (with CGAL and LAPACK), and
  the F2Dock client.
- **Stubbed:** Construct Surface, Construct Volume, depth-coloured volume, curvatures, area and
  volume, and the scripting dialogs.
- **Unavailable by default:** GB energy (needs NFFT) and PB energy (needs PETSc).

### 2.2 What to port

Each lands as the VolumeRover plan's ports do: a headless `cvc::` core, CLI, pycvc, DSL
intrinsics, a job kind, and Ariadne components, wasm included.

| Library | Lines | Licence | What it gives libcvc | What has to change on the way in |
|---|---:|---|---|---|
| **PDBParser** + **GOAFileTypes** | 12.4k | UT LGPL-2.1 | Molecules: atoms in groups, residues, chains, radii, charges, torsions; PDB, PQR, XYZ, XYZR and PTS I/O. Every other port needs it (M0 in §8) | The parser's file-level statics (`GOAFileIO.cpp:42-45`, `:210-212`) and the self-registering file types (`PDBFile.h:47`) go: readers become I/O handlers on the app |
| **Blurmaps**, with **Summation**, **DPG**, **SphericalPatchIntersections** | 15.6k | UT LGPL-2.1 (DPG's cuckoo hash: permissive, attribution) | Gaussian-blob density maps and multilevel blurring; molecular surfaces; SAS; skin regions; area and volume; interface atoms and surfaces; curvature grids; **F2D generation for F2Dock** (`F2dGenerator`) | Debug files written to the current directory go (`BlurMapsDataManager.cpp:680`, `GOABlur.cpp:52`, `MultilevelBlur.cpp:41,76`, …). Output becomes `cvc::volume` and `cvc::geometry`. DPG's spatial grid may give way to nanoflann |
| **HLevelSet** | 6.5k | UT LGPL-2.1 | Solvent-excluded surfaces by a higher-order level set with B-spline coefficients | File-scope globals (`HLevelSet_SES.cpp:77-82`) go into a context. `iterationNum` is `float` there but `extern int` in `MainWindow.cpp:159`, which is undefined behaviour. Remove its `output.txt` writes |
| **Pocket** | 0.15k | UT LGPL-2.1 | Pockets by morphological closing on signed distance fields | Rewritten on `cvc::sdf` and `cvc::iso`, about 60 lines, with no file round trips (today every step goes through a file, `Pocket.cpp:47-74`) . *Built (T2b, 2027-01-01):* `cvc::mol::pockets` (`cvc/mol/pockets.h`), a `result_job` stepper with a parameter table over `cvc::sdf`'s SDF_V2 and libcvc's isosurfacer, with no file round trips; `mol.pockets` (three job forms), `cvc mol-pockets`, `pycvc.pockets`, the `mol_pockets` panel and the `mol/pockets.ari` component. The legacy arithmetic is not this closing: `Pocket.cpp:76-86` contours `min(V1, V2 - distance)` at 1.5, with V2 signed by the shell contourer's winding, which works out as "at least 1.5 Å clear of the molecule and at least `distance` + 1.5 Å inside the dilation's edge" — a pocket test of its own, whose surfaces stand 1.5 Å off the molecule and which reports no pocket narrower than that. The port computes the closing itself, `max(V2 + distance, -V1)`, with V2's sign taken from V1 rather than from the contourer, and keeps TexMol's chain whole behind `texmol_quirks` (the raw V2, the 1.5, the 256-level copies and its own contourer). The A/B is `pocket_legacy` (`tools/texmol-goldens/pocket_driver.cpp`): TexMol's Pocket over `DistanceTransform` and `MultiContour` on two committed surfaces, compared field point for field point and triangle for triangle. It settled three things a reading of the source had got wrong — `DistanceTransform`'s grid growth is live, not commented out (a 50 Å ball closed at 40 Å gets a box of 2.936 × 50 Å), so it applies under the quirks too; the legacy finds *nothing at all* on a convex surface rather than wrapping it, its field topping out at 0 below the 1.5 it is contoured at; and that field holds whole Ångströms only, because `f1 = minimum(f1, f2);` resolves to `int minimum(int, int)` (`Utility/utility.h:130`, in scope through `using namespace CVCUtility;`) and truncates both sides towards zero, which makes the clearance it asks for 2 Å rather than 1.5. Every voxel of all three field goldens is a whole number; that is how it came out. |
| **Docking analysis:** **InterfaceStats**, **MolecularCharacteristics**, and the filters **fast-clash**, **fast-hydro** (pseudo-Gsol), **fast-LJ**, **fast-resCont** | 11.8k | UT LGPL-2.1, plus files with no header; `ElementInformation.h` is UT GPL in TexMol (TexMol#7 relicenses it) | CAPRI criteria; interface area, volume, gap, planarity and circularity; residue contacts; per-molecule statistics; the octree filters and scores | **F2Dock carries its own copies of the same filters.** Port them once, as `cvc::mol` filters that `libf2dock` and the analysis both use (§3.2). pthreads become the app's pool; 39 `exit()`s become exceptions. The element table waits on cyconv's D13 |
| **F2DockClient's Qt-free core** | about 6.5k | UT LGPL-2.1 | The docking, rerank, F2D-generation and quad-generation parameter structs, the `.inp` writers, and the `.out` result parser (`summaryResults.cpp`), so legacy results and inputs load into arimol | The XML-RPC transport, the Qt dialogs and the "Nagger" polling thread stay behind; the job service replaces them (§5). Fix on the way: `dockControl.cpp:416` checks the wrong pointer; `return NULL` into `std::string` (`f2dockMasterControl.cpp:269-281`) |
| **PocketTunnel** | 5.0k | UT LGPL-2.1 | Pockets, tunnels and voids by stable manifolds, with surface curation | Needs the VolumeRover plan's `cvc::cocone` core on Qhull (its cocone files are the copies that plan merges). `exit()`s and `debug_output/` writes go. *Built (T5, first part):* `cvc::pocket_tunnel` (`cvc/geometry/pocket_tunnel.h`), a `result_job` stepper with a parameter table, on the cocone core lifted to `src/cvc/geometry/cocone`; it lists every cluster with its kind, mouths and volume, which the legacy code only printed. Its own stages match the legacy library's exactly given the same Tight Cocone marking, on four synthetic surfaces and on PDB 1GRL's blurred surface; Tight Cocone's greedy peeling follows the cells' order, which in the legacy code is their addresses, so end to end a cell or two by the surface can differ (`tools/volrover-goldens/README.md`). *T5b:* `cvc pockets`, `pycvc.pocket_tunnel`, `pocket-tunnel.compute`, mesh_lab's `pocket_tunnel` request, the `mesh/pocket_tunnel.ari` component and the 1GRL demo `protein_features_lab.ari` (VOLROVER-TEXMOL-APPS-ROADMAP.md §3) |
| **SecondaryStructures** | 9.0k | UT LGPL-2.1: volrover's copy carries UT's header on all 14 `.cpp` files; TexMol's copy has none (Joe, 2026-11-21: "It is also LGPL-2.1 like the rest") | Helices and sheets from a volume's isosurface, via the cocone medial axis | On the same cocone core; it is the "SecondaryStructures port" the VolumeRover plan leaves Skeletonization's helix window to. `MainWindow.cpp:2267,2276` keep dangling `c_str()` pointers; its `.rawc` and `.off` writes go. *Ported (T5):* `cvc::find_secondary_structures` (§2.6) |
| **Curvatures**, **ColorSurfaceByFunction** | 1.1k | UT LGPL-2.1 | Analytic curvature of a sum-of-Gaussians surface (not libcvc's mesh fit); Coulomb colouring of surface vertices | Small; they sit beside `mesh_ops`. *Built (T6, 2027-01-02):* one port, `cvc::mol::surface_function` (`cvc/mol/surface_function.h`), because the only functions ColorSurfaceByFunction had to colour by were the charges and these curvatures, which is how `ConstructCurvaturesDialog` used them: a `result_job` stepper with a parameter table over a cell list of the atoms' blobs, giving `charge_density`, `charge_average`, `mean_curvature`, `gaussian_curvature`, `k1` or `k2` at every vertex of a surface, with the colours from `mesh_ops`' own colormaps; `mol.surface-function` (three job forms), `cvc mol-surface-function`, `pycvc.surface_function`, the `mol_surface_function` panel and the `mol/surface_function.ari` component. The A/B is `curvature_legacy` (`tools/texmol-goldens/curvature_driver.cpp`), both libraries over one `.pqr` and one surface. Two differences are deliberate and documented in the header: the per-atom cutoff is 1e-3 where TexMol's was 1e-20 in effect (which reaches 27 Å for no change a float can hold), and the colouring is a colormap's where TexMol hard-coded red for a negative charge and blue for a positive one. Its header also declares `colorSurfaceByCharge`'s last two arguments in the opposite order from its definition, which the one caller got right by accident. |

### 2.3 Only if rewritten

- **GBEnergy and PB2** (generalized Born; boundary-element Poisson–Boltzmann). They stand on NFFT
  with its GPL `fastsum`, PETSc, and Lexing Ying's GPL KIFMM3D. A port means a new fast-summation
  base, and is a project of its own.
- **MultiresolutionSurface,** which links GPL FFTW; it could move to PocketFFT.
- **libCG** (coarse-graining), which has no licence headers and uses GPL levmar; Eigen could
  replace levmar.
- **TriElement,** only if a boundary-element solver is planned. ASpline is no longer on this list:
  QUAD generation needs it (§3.2, input preparation).
- **AssemblyUtils and VirusAssembly,** which only test executables use.

### 2.4 What stays behind

- **The GUI and renderers:** DataManager, the GL renderers (impostors, splatting, volume library,
  objects, NURBS), the OpenGL viewer, Histogram, QGLViewer, ColorTable2 (libcvc has `tf_editor`),
  glew, log4cplus, the app, and the F2Dock dialogs. Ariadne documents and cvcGL replace them, in
  arimol (cyconv).
  - cvcGL has no molecule renderer yet. The molecular scene nodes (M0 in §8) are where impostor
    spheres and ball-and-stick go.
- **The restored copies of libcvc's own libraries.** VolumeFileTypes' DX reader was the one gap.
  *Closed (T6, 2027-01-02):* `cvc::dx_io` (`src/cvc/volume/dx_io.cpp`), a volume I/O handler for
  OpenDX's regular scalar fields as APBS and Delphi write them, reading and writing. It is
  keyword-driven where `DXFile.cpp` parsed by position (every one of its `sscanf` tests compares
  against `EOF`, so the first non-comment line became the counts whatever it said), it refuses a
  sheared grid, a binary field and a miscounted one instead of reading them wrong, and it keeps the
  grid to seventeen digits and the values to nine so a float comes back as itself.
- **Licence blockers:**
  - **Decimation** has SHASTRA "no commercial use" code (`Bezier/BezierMath.*`, `Linear/root.c`)
    and IMSL "All Rights Reserved" code (`Misc/dscal.c`, `dsvdc.c`). It is built and linked into
    TexMol by default, and **TexMol's THIRD_PARTY_NOTICES.md does not list either** (§2.5).
    libcvc's `cvc::simplify` replaces it.
  - **C2C** carries a GPL arithlib and LizardTech's GPL libdjvu++; it only loads legacy `.c2c`
    surfaces.
  - **levmar** (GPL), **KIFMM3D** (GPL), **FastSummation** (its `fastsum.c` is GPL).
- **Dead code:** Docking and F2DockAnimator (they can't build), PatchComplex, Interface (an older
  copy of the filters), MolSurfAPI (its own `WARNING.txt` says to remove it; its QUAD path is
  ASpline's, which is ported instead, §3.2), vis-lib,
  DynamicAdaptiveGrid and the small helpers.

### 2.5 Found on the way (for TexMol's own tracker)

- **Licence notices.** TexMol's `THIRD_PARTY_NOTICES.md` omits:
  - Decimation's SHASTRA and IMSL notices;
  - VRender (GPL) and gpc (non-commercial), which QGLViewer builds by default;
  - the GPL FFTW that MultiresolutionSurface links.

  TexMol#7 (open) handles the UT GPL headers, not these.
- **Undefined behaviour:**
  - HLevelSet's `iterationNum` type mismatch;
  - SecondaryStructures' dangling `c_str()` file names.
- **F2DockClient bugs:**
  - Its command-line path busy-waits on `clock()` for "3 s", which is about 3,000 s on Windows,
    where `CLOCKS_PER_SEC` is 1000, and can spin forever (`commandLineControl.cpp:53-57`).
  - Its "Nagger" thread polls every 60 s, never stops, and downloads results on the GUI thread.
  - Status and output calls can go to a different server than `Submit`.
- **Stale comment:** `src/TexMol/CMakeLists.txt` says libcvc replaces the compat libraries, yet
  links them.

### 2.6 How the TexMol ports sit with the rest

- **Molecules first (M0).** PDBParser and GOAFileTypes, with the molecular scene nodes, are the
  base for arimol, `libf2dock`'s inputs and the server's docking scenes.
- **The filters once.** The `cvc::mol` filters serve the analysis here and, after F4, `cvc::dock`.
  Until then `libf2dock` keeps its own copies, and an A/B (T16) checks that the two agree.
- **Cocone last.** PocketTunnel and SecondaryStructures wait for the VolumeRover plan's P1
  (`cvc::tet_complex` and the cocone core on Qhull).
  - *SecondaryStructures, built (T5, 2026-11-21):* `cvc::find_secondary_structures`
    (`inc/cvc/geometry/secondary_structures.h`). It uses the shared cocone core
    (`src/cvc/geometry/cocone/`) for the triangulation and Tight Cocone, and the skeleton's U1 and
    U2 (`src/cvc/geometry/skeleton/`), unchanged. Its own stages are in
    `src/cvc/geometry/secondary/`: the inner medial axis peeled from its free
    boundary, the skeleton graph with its widths, and the helices and sheets chosen from it. The
    result keeps the graph, so `select_secondary_structures` re-chooses them as the legacy GUI's
    sliders did. Its stepper is a `result_job`; the parameters are a `param_table`; its geometries
    belong to the app the call names.
  - *Its A/B* (`tools/volrover-goldens`, the legacy library built from the pinned volrover sha
    with its fixes as recorded patches).
    - On a synthetic surface (three tubes and a slab) it matches exactly: every polygon,
      edge, component area, width, helix axis (to 1e-9) and sheet polygon.
    - On 1GRL's blur-map isosurface (blobbiness -0.3, 2 Å, isovalue 12) it matches statistically:
      99% of the polygon widths, every helix width, and 17 of the 20 helix axes within 3 Å.
    - There the core's Tight Cocone already differs a little from the legacy (19,166 surface
      facets against 19,154), and so does P1's own skeleton: 98.5% of the legacy Skeletonization's
      segments on the same surface.
  - *Against the PDB file:* 18 of its 20 helix axes on 1GRL lie on HELIX residues, and 15 of the
    file's 19 helices have an axis through them.
  - *T5b:* `cvc secondary`, `pycvc.find_secondary_structures` and `select_secondary_structures`,
    `secondary-structures.compute` and `.select`, mesh_lab's `secondary_structures` request, the
    `mesh/secondary_structures.ari` component (Run, and Select on the kept skeleton) and the 1GRL
    demo `protein_features_lab.ari` (VOLROVER-TEXMOL-APPS-ROADMAP.md §3).
  - *Still to do:* the CLI, pycvc, DSL intrinsics and a `mesh_lab` request.
- **Job kinds.** Every port is a job kind (§5): `mol.surface`, `mol.blur`, `mol.hls`,
  `mol.pockets`, `mol.characteristics`, `dock.interface`, `mol.tunnels`, `mol.secondary`. TexMol's
  batch commands map onto them.
- **Resumable** (the VolumeRover plan's §1.9). Each port's stepper, and the unit it counts:
  - **PDBParser:** reading, a record per unit, so a large assembly loads without a stall.
  - **Blurmaps:**
    - the Gaussian-blob density, an atom's splat per unit (split into blocks of voxels for a
      large blob radius);
    - the multilevel blur, a voxel per unit;
    - the surfaces, SAS and skin regions, through libcvc's isosurface and SDF steppers;
    - `F2dGenerator`, a grid voxel per unit.
  - **HLevelSet:** the B-spline coefficient fit and each level-set iteration, a voxel of the
    narrow band per unit. The iteration count is a parameter, and the progress note says which
    iteration it is on.
  - **Pocket:** on `sdf_stepper` and libcvc's isosurface stepper, which are resumable already.
    *Built:* `pocket_stepper`, its stages the two distance fields, the shell, the closing (a grid
    point per unit), the mesh and the measures.
  - **Docking analysis:** building the octrees, an atom per unit; the filters and statistics, an
    atom pair or contact per unit.
  - **PocketTunnel, SecondaryStructures:** the cocone core's stepper, as the VolumeRover plan's
    skeleton.
  - **Curvatures, ColorSurfaceByFunction:** a surface vertex per unit, and for the Coulomb sum a
    vertex against a block of atoms.

---

## 3. F2Dock: from executable to `libf2dock`, then `cvc::dock`

### 3.1 What it is today

**Code.** About 12.6k lines in `src/f2dock`, of which `Docking.cpp` is 8,372 and its
`dockingMain` alone about 1,900. Static libraries for the filters and utilities:
- `fast-LJ`, `fast-clash`, `fast-hydro`, `fast-GB`, `fast-resCont`;
- `PG-range`, `fft-utils`, `math`, `vol`, `misc-ident`;
- the F3 modules.

All of them were globbed into one executable. `libmol` (~20k lines) is not built. Since
transfix/F2Dock#45 (2026-12-17, `a24215eb`), `src/f2dock`'s sources other than `F2Dock.cpp`, which
holds `main()`, build as the static library `libf2dock` (target `f2dock-engine`, which links the
libraries above `PUBLIC`), and the `F2Dock` executable is `F2Dock.cpp` linked against it. The
target is not called `f2dock` because that would differ from the executable's name only in case.

**The pipeline:**
1. Read two molecules (F2D: atoms plus skin pseudo-atoms; PQR; QUAD quadrature points) and a
   rotation set.
2. Build Gaussian-gridded shape, electrostatics, hydrophobicity and charge terms, and FFT the
   receptor's once.
3. For each rotation: rotate the ligand's grid, forward FFT, multiply, backward FFT, then scan the
   correlation for peaks and pass them through the on-the-fly filters (LJ, clash, pseudo-Gsol,
   dispersion), translational clustering and a top-N heap.
4. Merge, filter poses, apply the cluster penalty, and optionally rerank.
5. Write a 32-column pose table.

GB-Rerank is a separate executable that rescores that output.

**FFT.** PocketFFT by default (BSD-3), or FFTW opt-in (GPL). Transforms are single-threaded;
parallelism is across rotations. PocketFFT measures 1.3–1.7× slower than FFTW: 0.046 s for one
120³ transform.

**Cost.**
- **Memory:** about 0.2 GB shared plus 0.37–0.46 GB per worker thread at numFreq 120, so about
  2 GB at 4 threads.
- **Time:** the goldens record 65–99 s for 54 rotations on one thread (1–1.8 s per rotation). The
  examples' rotation set has 4,392 rotations, and the full sets go to 232,020. So a production run
  is tens of minutes to hours.

**State that makes it single-job,** as found, with line numbers from before transfix/F2Dock#44.
What F1 has since changed is marked on each item.
- The rotation work queue and its lock are globals (`Docking.cpp:47-48`), re-initialised by each
  job. *Overtaken by #44 (2026-12-16, `62ee3631`):* the lock and the cursor (`curRotation`,
  `maxRotation`, `processedRotations`) are fields of a per-job `DOCK_CONTEXT`, `PARAMS_IN::ctx`,
  which `initRotationServer` resets.
- The pose queue's counters are function statics (`:4606`). *Overtaken by #44:* they are per-job
  fields too (`queueCount`, `queueMax`), and so are the queue's two locks, which this item did
  not list.
- The adaptive pseudo-Gsol cutoff keeps function statics that are never reset (`:6227`), so even a
  second job run after the first differs. *Overtaken by #44:* its three accumulators are per-job
  fields that `initPseudoGsolFilter` zeroes at the start of each run, and
  `tests/unit/test_dock_context.cpp` checks that two jobs hand out their own rotations and that a
  job's cutoff trace does not depend on the jobs before it.
- `srand(time(NULL))` runs in `main` and in the cuckoo hash.
- 53 `exit()` calls reachable from the engine, including in filter constructors on an unreadable
  PQR or a parameter file missing its QUAD keys. Measured 2026-12-17 over `libf2dock`'s link
  closure in the default configuration, with comments and string literals stripped; they sit in
  the filter libraries rather than the engine itself -- fast-GB 16, fast-LJ 10, fast-hydro 10,
  fast-clash 8, fast-resCont 7, and only 2 in `src/f2dock`. `libmol` holds 100 more, which reach
  the default path only if cyconv's D13 rules it back in, and the bundled test programs' own
  `main()`s hold 6 that nothing in the engine reaches. **All 53 counted calls are throws of
  `f2dock::error` as of transfix/F2Dock#46 (2026-12-19, `c2b150a1`): a re-count of those six
  places on master reads 0, the bundled test `main()`s included.**
  - **Not in the 53, and fixed separately in transfix/F2Dock#48** (2026-12-20, `04da4cba`, 10/10
    green): PG-range, which the engine links, was never counted. Its
    cuckoo hash calls `exit(0)` when a `calloc` fails (`alloc_dict`, `src/PG-range/cuckoo.cc:48`
    and `:52`), and every `PG` constructs `IntegerRange`s that reach it; `pseudoGsol` and the
    clustering both build `PG`s. The same count over every library `libf2dock` links in the
    default configuration, made on `c2b150a1` (2026-12-19), read 2, not 0, so a failed allocation
    there ended the host, with status 0. #48 made all three of that function's allocation paths
    throw -- the dict's own `calloc` was unchecked too, so a failure there dereferenced null
    before either `exit()` was reached. **The count now reads 0** over all 15 libraries of the
    default closure on `04da4cba`, taken with a counter that reads `.c .cc .cpp .cxx .h .hh .hpp
    .hxx .inl` and prints what each library scanned, so a library it cannot read says so instead
    of reporting zero. The closure was taken from `F2DOCK_LINK_LIBS` in
    `src/f2dock/CMakeLists.txt` plus the two `f3dock` targets that exist by default, not from a
    guess at the directory names: guessing is what hid PG-range. The other `exit()`s in the tree
    are outside the closure: `libmol` is off, `f3dock-icp`'s 16 need
    `F2DOCK_ENABLE_GPL_COMPONENTS`, and `f3dock-loop-closure`'s one is linked only by its own
    test.
  - **Console writes, recounted** (master `c2b150a1`, 2026-12-19; `src/` of the same
    libraries, PG-range's `.cc` files included, comments and string literals stripped, files that
    define `main()` and header-inline code left out). The 588 recorded here before (393 `printf`,
    195 `fprintf`) counted every `fprintf` as a console write and missed the other kinds. Of 599
    console-bound writes, 393 are `printf`, 152 `printError` (which writes to `std::cerr`), 12
    `f_printf` (which writes to `std::cout` and to its file at once, which is how the two kinds
    got conflated), 21 `std::cout`, 10 `std::cerr`, 10 `fprintf(stderr)` and 1 `fputs`. A
    further 188 are `fprintf` to a `FILE*` the caller opens: 174 in `src/f2dock`, mostly the
    pose table and its header, and 14 in fast-GB and fast-hydro. The integration cases compare
    that table row by row within a tolerance, so it is not console output, and routing it into
    a log would break every golden. The `printf` count is two fewer than the 395 measured on
    2026-12-17, because two of them became throws. The 599 are not 599 independent sites, and not
    one funnel either: three definitions of `printError(const std::string &)` existed -- the free
    one in `src/utils/utils.cpp` and members of `clashFilter` and `resContFilter` with identical
    bodies -- besides an unrelated `printError(int)` in `src/fft-utils/rank-fftw.cpp`. Counting
    calls alone, definition lines and `main()`-defining files left out, gives 150, of which 132
    are inside the seven filter classes; 12 go through `f_printf` beside the free `printError`.
    The 152 here counts definition lines, so it runs ahead of the call count. F1's increment 5
    turns that shadowing into the mechanism (§8).
- **The console-write total stops measuring progress once routing replaces rewriting.** The same
  counter reads 443 console-bound writes on `04da4cba` (`printf` down to 244, the 149 the engine
  converted in #47 now going to the sink). F1's increment 5 routes 130 filter calls to a sink and
  the total goes up, to 453, because each of the five new member `printError` definitions adds a
  definition line and a `std::cerr` fallback for the null-sink case. Per increment the figure to
  read is how many call sites reach a host, not how many console writes the text still holds.
- `dockingMain` centres and rotates the caller's coordinates in place, and rewrites the caller's
  grid parameters and rotations.

**Bugs found reading it** (fix in F0):
- **Auto-detect never applies.** The complex-type detection uses `==` where it means `=`
  (`F2Dock.cpp:2158-2175`). An auto-detected antibody or enzyme complex always runs as generic, so
  the A / E presets and rerank filters never apply.
- **Multi-state runs keep one table.** The output file is opened inside `dockingMain`, so a
  multi-state run (F3 flex or domain) keeps only its last state's pose table, contrary to the
  migration doc. And the second state sees coordinates already centred by the first.
- **Crashes on bad input:** a key with no value dereferences NULL in the parser (`:858`);
  `GetOutput` with an index outside 0–9 returns a NULL `std::string`.
- **Hidden parameters.** Modules re-read the parameter file for keys the main parser never sees,
  such as `staticMoleculeQUAD`.
- **Namespace squat.** F2Dock's FFT seam is declared in `namespace cvc::fft`
  (`inc/fft-utils/fft_provider.h:68`), which collides as soon as it moves into libcvc.
- **Silent GPL link.** NFFT3 (GPL as far as checked) is linked in silently whenever pkg-config
  finds it, and the licence banner doesn't count it.
- **A missing data file:** `deg15.mtx`, which every example uses, is not installed.
- **The goldens use GPL code.** They were recorded with FFTW plus sparse FFT, so the default
  (PocketFFT) build is not what they test.
- **Untested:** the goldens all run one thread, so multithreaded determinism is never checked.

**The server** (`F2DockServer`, XML-RPC on libcvc's optional `cvc::xmlrpc`):
- `Submit` takes 37 positional values (flag / contents pairs for each input file, the job type)
  and returns an id.
- `getJobStatus` takes the id as a *string* and returns 1, 2 or 3; unknown ids read as SUBMITTED.
- `GetOutput` takes the id as an *int* and a file index.
- It never calls the engine. It writes `job<id>.scr` and runs it with `std::system`, synchronously
  on the local platform, or hands it to `qsub` on the PRISM2 cluster.
- State is marker files written by Perl scripts regenerated in the working directory for each
  submission, so concurrent jobs overwrite each other's markers.
- No auth, TLS, cancel, progress beyond three states, failure state, queue, per-job directory or
  cleanup.
- **TexMol's client** (`F2DockClient`, per the 2010 tutorial) polls `getJobStatus` from a "Nagger"
  thread and fetches outputs by index.

### 3.2 The plan

**F0, fixes in place (in transfix/F2Dock).**
- Fix the auto-detect, the NULL dereference and the `GetOutput` index.
- Open one output per state.
- Install `deg15.mtx`.
- Rename the FFT namespace (to `f2dock::fft`).
- Stop NFFT3 auto-linking; it is opt-in only, and counted.
- Re-record the goldens with PocketFFT, and add multithreaded golden runs.

Each changed result is called out in its PR: the auto-detect fix changes antibody and enzyme
runs, and the centring fix changes the multi-state goldens.

**F1, `libf2dock`, following cyconv's D12.** The engine as a library in the F2Dock repo, in the
VolumeRover plan's §1.4 shape:
- **Inputs:** two in-memory molecules (coordinates, charges, radii, atom kinds, names and residue
  numbers), quadrature points, the rotation set, and the optional RMSD reference and
  efficient-grid sizes. The parsers become reader functions, so there is no file I/O in the
  algorithm.
- **Parameters:** `dock_params`, about 140 scalars plus the module-private keys, with a parameter
  table. The defaults leave `main()`, and the antibody / enzyme presets become a function.

  **The second sentence is done in transfix/F2Dock#54** (2026-12-27, `25833aa9`,
  10/10 green, 248/248 locally): `PARAMS_IN` declares 220 fields and has no default
  member initialisers, so a declared one held whatever the stack held, and the ~300
  lines that filled it in sat inline in `f2dockMain` -- which meant only the command
  line ever produced a usable one. They are `f2dock::set_default_params` (177
  assignments) and `f2dock::apply_complex_type_presets` (35, over 22 fields) in
  `src/f2dock/Params.cpp`, and `f2dockMain` is 351 lines shorter. The call order is
  unchanged -- defaults, presets, parameter file, then the CLI's flags -- so each layer
  still overwrites the one before it.

  **The first sentence is done in transfix/F2Dock#55** (2026-12-29, `f002dc3`, 10/10
  green, 256/256 locally, master's tree verified identical to the tested tree):
  `inc/f2dock/ParamTable.h` declares `cvc::param_table<PARAMS_IN>` over the **111 keys**
  of `setParamFromFile` that set exactly one `int`, `double`, `bool` or `short` field --
  940 of that function's 1323 lines. It is built on T4's own facility rather than beside
  it: `cvc/core/param_table.h` is in the libcvc prefix F2Dock already compiles against,
  so F2Dock's ~140 scalars and `dock_params`' 23 describe themselves the same way. 64
  entries carry a `doc()` taken from the field's own trailing comment in `Docking.h`, and
  53 carry the lower bound its handler checked by hand -- every guard in the chain is a
  lower bound and none has a maximum, and the 12 reals rejected with `dval <= 0` take
  `std::numeric_limits<double>::denorm_min()`, the smallest value above zero, because
  `range()`'s minimum is inclusive. The entries were generated from the chain rather than
  retyped. The 31 keys that stay behind are 20 `char *` filenames, a type the table does
  not take, 4 that also set an `XSpecified` flag, and 7 that call a reader. **Nothing
  reads the table yet, so this changed no behaviour.** Replacing the chain with a
  `cvc::param_set_text` lookup was its own increment, because it is an 800-line deletion and
  bundling the two would leave nobody able to say which half moved a golden.

  **That lookup is done in transfix/F2Dock#56** (2026-12-31, `6ee2d2a`, 10/10 green, 265/265
  locally, master's tree verified identical to the tested tree): `f2dock::set_table_param` in
  `src/f2dock/Params.cpp` finds the field the table holds under a key, parses the text and checks
  the one lower bound the table records, and **106** of `setParamFromFile`'s 142 branches are now
  that one call. It joins the chain's own trailing cascade as its first arm, so every key it does
  not hold still reaches the samplers and the warning behind them. `F2Dock.cpp` is 806 lines
  shorter, `Params.cpp` 99 longer. The goldens' 98 parameter lines are identical on all four
  comparable cases -- the end-to-end check that matters here, since those lines are the engine's
  own echo of every parameter it parsed.

  Three things the rewire established, each of which would otherwise be found the hard way:

  - **Five of the table's 111 keys must not be routed through it**, and a shape test over each
    branch body is what caught them. `useSparseFFT`, `icpRefine` and `nfftAccelerate` answer
    `true`, in a build without the GPL or optional component, with an explanation and a refusal --
    routed, the flag would have been set silently and the guard that keeps GPL off the default
    path lost. `dockMode` is an `int` field whose file value is a mode name (`f2`, `f3`,
    `flexible`) that `f3dock::parse_dock_mode` reads, and two integration cases set `dockMode f3`.
    `breakDownScores` takes `"true"` as 1 and anything else as 0 with no error branch, so
    `breakDownScores 1` means **false** today where `parse_bool` makes it true. The criterion that
    built the table -- sets exactly one field -- counted the assignment in each of these and
    missed the rest of the branch, so the routing had to be narrower than the table itself.
  - **`cvc::param_table` compares a name exactly** (`name == f.name`), while a parameter-file key
    has always been matched with `strcasecmp`. Any bridge from a parameter file to a `param_table`
    has to canonicalise the key first or it silently narrows what the file accepts: a file
    spelling `DISTCUTOFF`, which works today, would stop being recognised. That applies to
    `dock_params` and the host schemas as much as to this chain.
  - **A value that is not a number has been silently becoming zero.** `atoi` and `atof` return 0
    for unparseable text and the handler assigned it, so wherever the guard allowed zero, or there
    was none, a misspelt value became zero with nothing said. The table's parser rejects it. Of
    everything in this increment that is the change most likely to surface in someone's parameter
    file.
- **A per-job `dock_context`** owns everything that is global today:
  - the rotation cursor and lock, and the pose queue;
  - the adaptive cutoff state;
  - a seeded generator;
  - the grids, plans and filters, and per-worker scratch;
  - a cancel flag, progress counters and a warnings sink.

  **Begun in transfix/F2Dock#44** (2026-12-16, `62ee3631`): the first two items are now
  `DOCK_CONTEXT`, a plain struct in `inc/f2dock/Docking.h` that `PARAMS_IN` carries as `ctx`.
  The seeded generator, the grids and plans, the cancel flag, the progress counters and the
  warnings sink are still to come, and `rand()`'s process-wide seed is untouched.
- **The stepper and the job:** `dock_stepper`, and
  `std::unique_ptr<result_job<dock_result>> dock_job(inputs, params)` around it (the VolumeRover
  plan's §1.9).
  - Phases: validate, setup (the receptor's grids, a voxel per unit), rotation scan, merge and
    cluster, pose filtering, rerank.
  - **Progress counts rotations,** by the cursor, so pruned rotations count too. **A step is far
    smaller than a rotation.** One rotation is a sequence of sliced sub-phases:
    1. rotating the ligand's grid, a plane per unit;
    2. the forward 3D FFT as three passes of 1D transforms, each pass over a slab of planes, a line
       per unit (PocketFFT transforms any axis of any sub-block);
    3. the multiply, a plane per unit;
    4. the backward FFT, the same way;
    5. the peak scan, a plane per unit;
    6. the on-the-fly filters, a peak per unit.

    The pose queue, the rotation cursor and the half-done rotation's buffers belong to the
    stepper, so a step can stop anywhere in that sequence and the next one carries on.
  - One 120³ transform takes 0.046 s, so one pass over one plane is about a tenth of a
    millisecond (an estimate F1 measures). A 4 ms slice holds dozens of them.
  - Cancel lands at the next step, inside a rotation, not only between rotations.
- **Results by value:** poses (rank, score and its components, a 3×4 transform, conformation,
  RMSD) and statistics. The legacy `.out` writer becomes a separate function.
- **Threads:** raw pthreads give way to `app.computePool()`, with stable worker indices for the
  per-worker scratch the filters index by thread. In threaded mode a chunk runs several rotations
  side by side on the pool, each worker on its own rotation. In cooperative mode one rotation at
  a time is sliced as above. Both feed the same pose queue, so with the deterministic cutoff
  (below) the results don't depend on the mode.
- **No exits: done** (transfix/F2Dock#46, 2026-12-19,
  `c2b150a1`, 10/10 green): all 53 throw `f2dock::error`, a type deriving from
  `std::runtime_error`, so a host catching `std::exception` needs no F2Dock header; a re-count
  of them on master reads 0. Sixteen of them were conditional, fatal only before the octree
  exists, and kept that distinction. **Two more were never counted** -- the `exit(0)`s on a
  failed `calloc` in PG-range's cuckoo hash (§3.1) -- and transfix/F2Dock#48 (2026-12-20,
  `04da4cba`, 10/10 green) made those throw as well, three allocation paths rather than two. The
  count over the closure now reads 0, so **a failure in the library no longer ends its host**.
  The console writes remain: 599 over the link closure (§3.1 has the
  kinds), and 188
  `fprintf`s to files, mostly the pose table, that stay as they are. The engine's own four
  translation units hold 214 of the 599 (183 `printf`, 12 `f_printf`, 12 `std::cout`, 7
  `std::cerr`) and 174 of the 188; 164 of the 599 go through `printError` and `f_printf`, so the
  work is two funnels and 435 direct calls. The console writes become the warnings sink and
  `app.log()`, which needs somewhere for a warning to go
  and so arrives with `dock_context` rather than before it. The exits came first because a
  library that exits kills its host, and F3's in-process service and any embedding app need
  that before anything else: F1's parts are listed here without an order, and cyconv agreed
  to this one on 2026-12-17.
- **No stray `main()`s reachable from the library.** `fast-GB`, `fast-LJ` and `fast-hydro` are
  globbed from `*.cpp`, so their bundled test programs' `main()`s sit inside those static
  libraries and resolve `main` ahead of `GTest::gtest_main` -- a test that links the engine runs
  F2Dock's argument parser instead of its tests unless it defines its own `main()`, which is what
  happened to `test_dock_context` in F2Dock#44. `libmol` and `hbondFilter` add three more if D13
  rules them in. The engine's own command line is unaffected: `F2Dock.cpp` is the only `main()`
  in `src/f2dock`, and F2Dock#45 leaves it out of the library.
- **Determinism:** the adaptive pseudo-Gsol cutoff was shared across whole jobs, not just
  workers, and F2Dock#44 verified the cause: `updatePseudoGsolCutoff()` locked the per-job
  `pseudoGsolLock` while mutating three function statics, so two jobs in one process took
  different locks over the same accumulators and the mutex ordered nothing, while
  `maxAttempts += 2` was never reset, so a job's adaptation rate depended on whatever ran before
  it in the process. Harmless while the engine is an executable running one job per process. F1
  makes it per-job -- merged in #44 -- and offers a
  deterministic variant that does not depend on thread order. That variant is new behaviour,
  compared by tolerance, not exactly.
- **Wasm:** a rotation costs 0.5–1.8 s natively, far too long for one frame, which is why a step
  is a slice of a rotation, not a whole one.
  - **Single-threaded wasm** runs `libf2dock` cooperatively, a rotation in hundreds of slices,
    with the page interactive throughout. It is slow there: the goldens' 54 rotations take 65–99 s
    on one native thread, and wasm is slower still. So it suits small rotation sets, rescoring
    and demos, and production runs go to the server.
  - It needs one worker's memory: about 0.2 GB shared plus 0.4 GB of scratch at numFreq 120,
    inside wasm32's 4 GB.
  - **wasm-mt** runs it threaded, as natively, with browser memory capping the thread count.
- **Licence:** `ElementInformation.h` is on the default path (hydrophobicity, pseudo-Gsol), and
  its relicensing from GPL has no record. It and `libmol` wait on UT's rulings (cyconv's D13). If
  the ruling goes the wrong way, the hydrophobicity table is rebuilt from its published source
  (Kapcha and Rossky).

**F2, the A/B.** `libf2dock` runs against the legacy F2Dock executable on the four golden
complexes and on new ones:
- poses and scores equal, after F0, at the goldens' tolerance;
- the same pose sets at one thread and at N threads, with the deterministic cutoff;
- times for both.

This is the VolumeRover plan's T16, with the legacy program as side A.

**F3, the service** (§5). Docking becomes a `cvc::jobs` kind, `dock`.
- **Where it is built** (Joe, 2026-12-13: "note that the f2dock server functionality should be
  built on the arisrvx side as part of the shared world work"):
  - F2Dock's server functionality lives in `arisrvx`, not in a server of its own: submitting,
    workers, progress, results and the FastAPI and `room-call` fronts.
  - It comes with the shared world work of ARIADNE_WORLDS.md: rooms (§10, RM1), a room's
    features (§11, CF1) and server programs (§7). The docking lab is a room whose features
    include docking, and its poses go into that room's scene.
  - libcvc keeps what the server calls: T4's parameter and result types with their pycvc API,
    and later `libf2dock` and `cvc::dock` (F1, F4).
- Before F1 passes its no-singletons scan and its bad-input tests, the service runs the legacy
  executable in a worker process, as cyconv's §9.3 describes.
- After that, it runs `libf2dock` in-process or in a worker, by configuration.
- GB-Rerank becomes a second kind, `dock.rerank`, on the same results.
- **The XML-RPC server is retired** (§1 item 6).
  - Once the service runs, `F2DockServer`, with its shell-script runner and job markers, is
    deleted from transfix/F2Dock, along with F2Dock's build dependency on libcvc's `cvc::xmlrpc`.
  - The engine executable never used XML-RPC, so the worker form is unaffected.
  - Legacy result files still load into arimol through T4's `.out` parser. Legacy clients do
    not reconnect.

**F4, `cvc::dock`.** When `libf2dock` has settled, its implementation moves into libcvc behind the
same API (cyconv's D12). Then the browser's arimol, the server and every host share one engine,
and the docking intrinsics (`dock.submit`, `dock.score`) become ordinary libcvc intrinsics.

**Input preparation.** Today PDB2PQR (Python) and MolSurf (F2D, QUAD and RAWN generation) run as
external programs, which the legacy server shells out to.
- **TexMol's Blurmaps already has an `F2dGenerator`,** so the F2D step comes in-process with the
  Blurmaps port (§2.2). That is what makes docking in the browser possible: a browser can't run
  MolSurf.
- **QUAD (surface quadrature) generation is in TexMol** (found 2026-12-17). MolSurf's
  `-aSpline -quad` mode is `aSplineRawQuad()` in `src/MolSurfAPI/molsurf.cpp:172-178`, which
  calls ASpline's `Triangle_Bezier_Patch_With_Quadrature`, `printRawnWithQuadrature` and
  `printQuadratureResults`.
  - **Licence:** `molsurf.cpp` and ASpline (`src/ASpline/ASpline.cpp`, `bezier.cpp` and
    `quadrature.cpp`, about 1.8k lines, and `inc/ASpline/`) are UT 2011 under LGPL-2.1.
    transfix/MolSurf, a mirror of CVC-Lab/MolSurf described as GPL v2, is not the copy to port.
  - **What the port takes:** ASpline's Bezier patches and quadrature, run on Blurmaps' surfaces,
    giving QUAD (and RAWN) in memory. MolSurfAPI is dead code (§2.4), so its wrapper stays
    behind. ASpline needs TexMol's Utility and Geometry and LBIE_lib's `Geoframe`.
  - **Not started;** no phase in §8 names it yet.
- **PDB2PQR** stays a worker kind (`mol.pqr`) until a native replacement is worth writing
  (§9 item 5).

---

## 4. arisrv: many rooms, each a scene, each able to host compute

### 4.1 Today (origin/master 016a2038)

- **One room per process** (`--room NAME`, default `standup`). The write gate, the area of
  interest, chat, the holon and the room's world are each built with that one name. Hosting N
  rooms means N processes on N port sets, and there is no lobby.
- **Transports:** gRPC state (7700), gRPC media and streams (7701), WebSocket state (7702), and the
  WS↔gRPC bridge. No TLS; browsers come in through a `wss://` proxy, as cyprty's does.
- **Writes are bound per participant; reads are not.** Every client gets the whole relayed tree.
  The area of interest filters others' poses and media by distance, which the conference roadmap
  calls "delivery policy, not access control".
- **Identity:** one shared room token per relay, and Ed25519 device keys pinned on first use.
  There is no OIDC on the server.
- **Server documents (S0, #1046)** run `init:` and `on_tick:` at 60 Hz on the relay loop, and
  `server: publish:` makes namespaces the document can write. But **clients drop those
  namespaces:** arigl's interest is `conf` only, until S2's `relay: subscribe:`.
  - A document can call async functions, but arisrv registers none.
  - There is no Python, no HTTP, no persistence, and no reload.
- **A room's scene** (`conf.rooms.<room>.scene.*`) carries the environment, light rigs, the
  primitives (plane, box, sphere), meshes by URI, transforms and plain materials. Everything else
  is dropped with a warning: heightfields, volumes, `data:` sources, custom node types, children,
  textures and shaders.
- **Asking the server for work:**
  - The C++ chat request / reply is the only request path; cyconv calls it the template.
  - `room-call` doesn't exist.
  - Wire messages never reach DSL `msg-recv`, because the shard bus and the scheduler's bus are
    separate.
- **cyprty** is one document, a copy of `conference_roster.ari` at 3.7.9. Its page has no room
  parameter, so every browser joins `standup`. Its relay is the arisrv 3.7.10 bundle, from before
  S0 and WD1.

### 4.2 The target

**One relay, many rooms** (worlds plan RM1–RM2, brought forward).
- **Rooms are declared.** The server document declares its rooms. Each room names its world
  document or defines one inline, and each gets its own write gate, area of interest, chat, holon,
  clock and server document.
- **A room is an object.** The relay's room-shaped pieces become one `room_host` per room, on the
  app (the VolumeRover plan's §1.3).
- **A lobby** (`conf.lobby.rooms.<id>.{title, world, features, capacity, occupancy, access}`) is
  what a client reads first.
- **Rooms appear at run time** from server programs, or from participants where the rules allow.
- **Bound reads per room:** a client receives only the rooms it joined.
- **Joining picks a room.** `room-join` gets real transport wiring, so a client can join a room
  other than the relay's default and move between rooms. The page and `arigl` take a room
  parameter.

**Room features decide what a room runs** (worlds plan CF1, and cyconv's SDK-19).

| Feature | Brings | Example rooms |
|---|---|---|
| `presence` | participants, roster, chat | all of them |
| `avatars` | avatars, the holon's physics, area of interest | cyprty's conference room, a walk-around exhibit |
| `media` | cameras, microphones, screen and app share (SH0–SH6) | meetings |
| `scene` | a shared scene document with science node types (below) | a molecule review, a volume lab, a digital twin |
| `compute` | the job service (§5), scoped to the room | a docking lab, a segmentation workspace |

A room is any combination of these.
- A **workspace** is `presence` plus `scene` plus `compute`, with no avatars or media: cyconv's
  "app-server mode".
- A **docking lab** for a group adds `avatars` and `media`, so people meet beside the pose browser.

The holon, the area of interest and the media router run only in rooms that ask for them.

**Room scenes for science and for digital twins.** The room's world travels as sections with
assets by hash (worlds plan §3 and AD1). This plan adds the node types science needs:
- **volumes:** `volume_slice` and `volren`, from region reads on the server or a hashed volume
  asset;
- **molecules:** atoms and bonds, surfaces, poses (cyconv's SDK-15);
- **geometry from the ports:** skeleton strands and sheets, tiled surfaces, segmentation labels;
- **`data:` sources:** the data roadmap's remote sources (`cvc+ws://`, `cvc+grpc://`) bound into
  the scene.

**A digital twin** is a room whose scene binds live data:
- a server-side `data:` source, or an entity fed by an external feed (worlds plan WD3), writes the
  room's state;
- every client's scene follows it.

Clients fetch only what they need (AD2).

**What a room can have.** Several scenes per room as separate viewports or layers, not one merged
world:
- the room's world, where avatars walk;
- the science scene, in a `viewport` (ARIADNE.md §5.18);
- a job's result scene.

`scenes:` already exists on the client side; the room publishes which ones it carries.

**Clients:**
- arimol, arirov and aridock, through `ariglx` or arigl-web;
- cyprty, as one of them.

All need S2's `relay: subscribe:` to see published namespaces such as `jobs` and `dock`.
Browsers need it over WS.

### 4.3 cyprty as the front door

cyprty becomes the lobby and the conference rooms for this work:
- **The lobby** is a room with the room list.
- **Doors lead to:**
  - a **docking lab**: the receptor and the top poses in the scene, a job panel, and video;
  - a **volume lab**: a `volume_grid` scene, with segmentation and skeleton jobs;
  - a **twin**: a site or a device, bound to live data.

**What that needs, beyond §4.2:**
- a room parameter on cyprty's page;
- a relay at or past S0 / WD1 (3.7.10 is older), with the room-scene section format;
- cyprty's own light rig moved into the world document (master already says the rig belongs
  there).

---

## 5. One job service: `cvc::jobs`

Every server-side computation goes through one job layer, so a client handles a docking run, a
segmentation and a skeleton the same way. cyconv names this layer F13 ("the job layer the server
runs on"). This plan puts it in libcvc, so arisrv, `arisrvx`, the CLI and local apps share it.

**Job kinds.** Each kind has a name, a spec, a result type, an executor and limits.
- **The name:** `dock`, `dock.rerank`, `segment.seeded`, `skeleton.compute`, `tiler.tile`, and the
  TexMol kinds (§2).
- **The spec** is the port's parameter table, plus inputs given as blob hashes or room assets.
- **The result type** is the port's result struct, stored in pages.
- **The executor** is in-process or a worker process. In-process, it runs the kind's stepper as a
  sliced task (the VolumeRover plan's §1.9): threaded on a server, and cooperative in a
  single-threaded host such as a browser tab running a job locally. `on_progress` becomes the
  `jobs.<id>.progress` and `phase` writes.
- **The limits:** time, memory, concurrency, and a quota per principal.

**What a job publishes.** Per room, scoped by S6 to the jobs a principal may see:
- `jobs.<id>.{kind, owner, room, state, phase, progress, created, started, finished, error}`;
- a small `summary` (for docking, the best poses);
- `pages.<n>`: a few hundred rows each, one data blob per page, never a leaf per row.

Clients that only watch read the state tree. Nothing polls.

**Calls.** S2's `room-call` exports, with `ctx.principal`, an idempotency key and deadlines:
- `jobs.submit(kind, spec)` returns an id at once, so an hours-long job never rides a call
  deadline;
- `jobs.cancel(id)`;
- `jobs.list(filter)`;
- `jobs.result(id, page)`;
- `jobs.blobs_needed(hashes)` and the blob upload, client to server only (SDK-17).

**The same service in three fronts, so they can't drift apart:**
- `room-call` exports for native and browser clients;
- **FastAPI** routes in `arisrvx` (S1, cyconv's D8): `POST /v1/jobs`, `GET /v1/jobs/{id}`, paged
  results, `DELETE` to cancel, `PUT /v1/blobs/{sha256}`;
- **DSL intrinsics** in server documents, `jobs.submit-async` and friends, so a room's document
  can run a pipeline: PDB to PQR to F2D to dock to rerank to scene.

**Results into the scene.** A job's result can be placed into the room's scene: the top poses as
molecule nodes, a skeleton, segmentation labels on a slice. Everyone in the room sees it, and the
job's provenance stays on the node.

**Durability.** A job record and its result pages go to a store on the server: sqlite and files,
per cyconv's §9.3.
- On restart the server republishes `jobs.*`, and clients re-sync through the join snapshot.
- This is the job layer's own store, separate from world persistence (worlds plan WD8), though
  they may share a backend.

**Workers.**
- **In-process** for libcvc's own sliced jobs: the VolumeRover ports and the TexMol ports, once
  they pass their no-singletons and bad-input rows.
- **Worker processes** for the rest: legacy F2Dock, anything that can `exit()`, and any Python
  engine. A worker reports progress and pages up a pipe, and the server turns them into state
  writes.
- **Cancel** sets the engine's cancel flag, then kills the worker after a grace period.

**Security.**
- **Principals** from S5's authenticate hook; **read scope** from S6 (cyconv's D14 pulls S6
  forward for exactly this).
- **Rooms** carry their own access (open, token, invitation or private).
- **Data, not paths:** a job never names a server path (§1 item 4).
- **Limits** per principal and per room.

**Native or Python** (§9 item 1).
- cyconv's design puts the F2Dock service in Python on `arisrvx`, which keeps FastAPI natural.
- This plan puts the job layer in C++ in libcvc, so plain `arisrv`, the CLI and the browser have
  it with no Python, and wasm hosts, single-threaded ones included, can run jobs locally under
  the same schema.
- Python services register kinds on the same layer. **Recommended:** the C++ layer, with Python
  kinds on it; cyconv's F2Dock package becomes a set of kinds rather than its own service.
- **Settled (Joe, 2026-12-13):** "J0 should be C++ in libcvc". The server around it, F2Dock's
  included, is `arisrvx`'s, in the shared world work (§3.2 F3).

---

## 6. Ariadne pieces this needs (beyond the VolumeRover plan's §6)

1. **`room_host`:** the relay's per-room objects, many per process (§4.2).
2. **The lobby section and room access**, from the worlds plan §10.
3. **Room features in `server:` and `requires:`** (CF1): `presence`, `avatars`, `media`, `scene`,
   `compute`.
4. **Room scene sections for the science node types**, with assets by hash (§4.2, AD1).
5. **`relay: subscribe:`** on clients, native and browser (S2).
6. **`room-call`** (S2), with `ctx.principal` (S5) and per-principal read scope (S6).
7. **Uploads by hash, client to server only** (cyconv's SDK-17): relay-addressed messages, or
   `room-call` with bytes arguments up to tens of MB, chunked.
8. **Named streams over WS** (SH0, cyconv's SDK-18), for live views such as an FFT score field or
   a job's partial results.
9. **Wire messages into DSL `msg-recv`,** so server and client documents can talk without C++.
10. **A job panel component** (`cvc://components/jobs.ari`): a list with progress, cancel,
    results and "place in scene", bound to `jobs.*`.

---

## 7. Tests

Every port and service here carries the VolumeRover plan's matrix (T1–T16). Additions:

| # | Kind | What it checks |
|---|---|---|
| R1 | Rooms | Two rooms in one relay: separate gates, chat, area of interest, clocks and server documents. A client in room A never receives room B's tree (bound reads). Rooms created and closed at run time. Two apps in one process, each with rooms (the no-singletons rule) |
| R2 | Room scenes | Each science node type round-trips through the room wire format. A late joiner gets the whole scene by hashes. A digital-twin source updates every client's scene |
| J1 | Jobs | Submit, progress, cancel in every phase, paged results, failure codes. Idempotent resubmit. Quotas. Restart republishes `jobs.*` from the store. An in-process job and a worker job look the same to the client |
| J2 | Job security | A principal sees only its own and shared jobs (S6). No spec can name a server path. A worker that exits or crashes becomes a failed job, not a dead server |
| J3 | Fronts | The same job through `room-call`, FastAPI and a server document's intrinsic gives the same records |
| C1 | cyprty | The lobby lists rooms; a browser walks from the lobby into a docking lab and sees a job's poses appear (headless Chrome, as the arigl-web lane does) |

---

## 8. Phases

Sizes: S is a PR or two, M a few, L a short series, XL a longer one.

| Phase | Size | What lands | Needs |
|---|---|---|---|
| T0 TexMol decisions | S | The library list in §2 settled, TexMol#7's relicensing merged, the UT rulings on `libmol` and `ElementInformation.h` (cyconv's D13) | — |
| T1 Surfaces | L | Blurmaps with Summation, DPG and SphericalPatchIntersections: densities, molecular surfaces, SAS, skin regions, F2D generation; `mol.surface` / `mol.blur` kinds | M0, VolumeRover P0a–P0b |
| T2 SES and pockets | M | HLevelSet (built as V4, #1816); Pocket rebuilt on `cvc::sdf` and `cvc::iso` (built, T2b: `mol.pockets`, the CLI, pycvc, the panel and the component); `mol.hls` / `mol.pockets` | T1 |
| T3 Docking analysis | M | InterfaceStats, MolecularCharacteristics, and the `cvc::mol` filters (clash, pseudo-Gsol, LJ, residue contacts) shared with F2Dock, with an A/B against `libf2dock`'s copies | M0, the D13 rulings |
| T4 Docking inputs and results | S | **Built (2026-12-13, in review, #1882):** F2DockClient's Qt-free parameter structs, `.inp` writer and `.out` parser as `cvc::mol`'s `dock_params` / `dock_results` with their codecs, intrinsics, CLI, pycvc and the `mol/dock_results` component, so legacy jobs load into arimol and a Python service can drive a run | M0 |
| T5 Tunnels and secondary structure | M | PocketTunnel and SecondaryStructures on the cocone core (both cores, their tests and legacy A/Bs built); T5b: their CLI, pycvc, DSL, mesh_lab requests and components (built) | VolumeRover P1 (SecondaryStructures' licence settled 2026-11-21: LGPL-2.1) |
| T6 Small pieces | S | Curvatures, ColorSurfaceByFunction, the DX volume reader. **Done (2027-01-02):** `cvc::mol::surface_function` (one port for both libraries) and `cvc::dx_io`, in the same PR as T2's A/B | T1 |
| F0 F2Dock fixes | S–M | §3.2 F0, in transfix/F2Dock. **Done, all five merged 2026-12-15/16, each on its own green run:** #43 configure accepts libcvc 3.3 through 4.x (`e45a1fa`; it has since taken 4.0.18 with no change, where `SameMajorVersion` would have broken again), #39 auto-detect and parser (`579d7bb`), #40 one output per state from uncentred coordinates (`357fbf9`), #41 `deg15.mtx` / `f2dock::fft` / NFFT3 opt-in (`2bd6ad6`), #42 PocketFFT goldens and four-thread runs (`01a6bad`). The package lanes' qhull blocker is cleared: qhull entered F2Dock's bundles with libcvc 4.x and its package carried no licence texts, so F2Dock's own licence gate stopped there until cy-pca/cvcpkg#673 shipped them as `8.0.2+cvc.4` — nothing in F2Dock changed for it. `GetOutput` dropped: the server is retired on the arisrvx side (F3) | — |
| F1 `libf2dock` | L | §3.2 F1, with `dock_stepper` sliced within a rotation (T7 natively and under node, single-threaded included). **Started 2026-12-16 in transfix/F2Dock, roughly ten increments:** #44 moved the engine's eleven pieces of per-process state into a per-job `DOCK_CONTEXT` (`62ee3631`, 10/10 green), which is the no-singletons scan F3 is gated on; #45 builds the engine's four non-`main` translation units as `libf2dock` (target `f2dock-engine`, `a24215eb` on a 10/10 green run, with `lib/libf2dock.a` and the F2Dock executable linked against it confirmed in the Linux lane's log), so the engine is now something a host can link. #46 made all 53 counted `exit()` calls throws of `f2dock::error` (`c2b150a1` on a 10/10 green run): the executable keeps its message and exit code 1 through a top-level catch in `main`, two allocation failures and `pseudoGsol::processQPoints` clean up before throwing where `exit()` had made that moot, and `tests/unit/test_no_exit.cpp` shows a host surviving three bad jobs in a row. That count was wrong, and #48 (`04da4cba`, 10/10 green) closed the gap: the counter behind #46 read only `.cpp`, `.c`, `.h` and `.hpp`, so PG-range's `.cc` sources were never scanned and its two `exit(0)`s on a failed `calloc` went unseen (§3.1; #1970 found this, after #1933 and #1964 had recorded 0). #48 made those throw, three allocation paths rather than two, since `alloc_dict`'s own `calloc` was unchecked and a failure there dereferenced null before either `exit()` was reached. **The count now reads 0 across all 15 libraries of the default link closure**, taken on `04da4cba` with a counter that reads `.cc` and prints what it scanned per library, over a closure read from `F2DOCK_LINK_LIBS` rather than guessed -- so **F3's in-process service is clear of exits**, which with #44's per-job state is both of the things it was gated on. #47 is increment 4: the engine's 149 console writes go to a `message_sink` the job's `DOCK_CONTEXT` carries, a null sink still writing to the console so the command line is unchanged (`e6f9546`, 10/10 green). Master's tree after both, `c0baa266`, was built and run locally before #48 merged -- 218/218, the seven integration cases included, with both new test targets registered -- because a squash lands a tree no CI round has tested. #49 is increment 5: each of the seven filter classes -- `fastGB::fastBornRadius`, `fastDispE`, `fastGpol`, `fastLJ`, `pseudoGsol`, `clashFilter` and `resContFilter` -- carries the job's sink, set by the engine at the five places it builds a filter, and a null sink still writes to the console (`fd6de5f0`, 10/10 green). 132 `printError` calls rebind to a member of their own class with no edit at the call site, because a member shadows the free `printError` inside that class's own member functions; 130 of the 132 reach a host, the other two being in `fastLJ`'s constructors, which run before the sink is set. Coverage was attributed per class rather than assumed, each of the seven sources defining methods of one class and no free functions. **The first figure published for this increment, 137, counted the seven new definition lines as call sites** -- §3.1's own error, repeated while writing §3.1's up as a finding, and corrected before the squash. The console-write count reconciles now: replicating §3.1's method gives 594 against its 599, the gap being definition lines, bare `cout` without the `std::` prefix and one `fputs`; the 624 reported earlier counted headers and `main()`-defining files and was wrong. On this mechanism the running total is not the measure -- see §3.1. #50 is increment 6: the 157 `printf` calls in those six sources go through `f2dock::sayf` to the same sink (`55dee7f0`, 10/10 green), so a host now collects the filters' progress -- the parameter echo, `reading atoms from x... `, `done ( 0.42 sec, read 1174 atoms )` -- and not only their errors. 155 take `severity::info`; the two in `pseudoGsol` that print `Error: %s must be a Boolean value!` take `severity::error`, which is a deliberate change of stream, those two having gone to stdout through `printf` and so having escaped increment 5's routing entirely. Only the call prefix changed at each site, checked by a byte walk over each file rather than by re-reading the diff, and every site is in a non-static member function, so `messageSink` was already in scope -- worth checking rather than assuming, these filters being multithreaded and a pthread entry point having no `this`. The text is byte-preserving under a null sink: many of these are partial lines whose pairing a sink that added its own newline would break, which is why `say` writes with `fwrite` and appends nothing. **It needed a build change, not just an edit:** `sayf` lived in the engine, which globs `src/f2dock/*.cpp`, but `FilterOutput`, `GB-Rerank` and `test_clash_filter` link the filter libraries without the engine, so the first build failed on an unresolved `f2dock::sayf`, and the engine cannot go on the filters' link line because it already links them. `Messages.cpp` is now `src/messages/Messages.cpp`, a pure rename built as a leaf library the five reporting filter libraries link PUBLIC; the header did not move, so no include changed. Increment 5 needed none of this, its `printError` reaching the sink through a virtual call. #51 is increment 7: the engine's own 22 remaining `printf` calls go to the same sink (`4ad06776`, 10/10 green, 231/231 locally). **That sentence's framing was wrong twice and the survey for #51 corrected both.** `TopValues`' 6 were put down here as needing a sink member on the class, the way the filters got one: they do not, both of its printing methods taking a `PARAMS` already, so nothing about the class, its constructor or its five construction sites changed. And the 77 counted `printf` only, so it undercounts what the engine held: `Docking.cpp` also has **19 `std::cout` / `std::cerr` writes**, in `build_fks`, `applyFilters`, `saveGrid`, `initForbiddenVolumeFilter` and `dockingMain`, which were never in the figure. Of the engine's 28, fourteen needed no plumbing (both `build_fks` overloads take `PARAMS_IN`; `printIntermediateStats` and `applyRotations` take `PARAMS`; `applyFilters` takes `FILTER_PARAMS`), two are `createValidOutputMap`, which takes no job and so gained a `message_sink *` parameter with its two callers in `dockingMain` passing `pr->ctx.sink`, and twelve are in dead code -- `test1`..`test4`, `build_fks_bak` and `computeInterpFuncExtent`, each named in only one tracked file, its own definition, and declared in no header -- so they are left alone and deleting them is its own change. What a prefix-only conversion is checked with changed too: a token comparison against master, comments stripped, beats #50's byte walk because it survives the `clang-format` rewrap a longer prefix forces (35 differing regions in `Docking.cpp`'s 59,063 tokens, all of them the substitution). #52 is increment 8: those 19 `<<` writes now go to the same sink (`c01ab81f`, 10/10 green, 239/239 locally), through a `message_stream` that `Messages.h` gains -- `saying(sink) << ...` buffers into an `ostringstream` and hands the whole text over when it dies, so the chain is kept as written and `std::endl` keeps working. **The reason given here for an adapter was too vague to act on, and the real one is sharper.** "No format string to keep" understates it: `operator<<` and `printf` format a `double` differently, and the specifier that looks right is the wrong one -- `std::cout << 1.5` writes `1.5` where `printf("%lf", 1.5)` writes `1.500000`, `0.000001234` comes out `1.234e-06` against `0.000001`, and `100.0` as `100` against `100.000000`, because `operator<<` defaults to six *significant* digits where `%lf` means six *decimal places*. Nine of the values these chains write are doubles, so a `sayf` pass would have changed the output at every one of them; a test now fails if someone makes that substitution. Only five of the 19 stream a value, and for those the change is one token (`std::cout` becomes `saying(pr->ctx.sink)`); the other fourteen write a plain literal and became `say()`. The seven `std::cerr` writes became `warning`, not `error`: `initForbiddenVolumeFilter` reports them and returns `false`, and its one caller discards the return, so the job goes on without the filter -- a change in what a host sees, not in the output, since `say()` sends both to stderr. **The 19 were only `Docking.cpp`'s; the closure holds 10 more, not the 39 this row claimed when #52 landed.** That claim put `f3dock-icp`'s 29 in the default closure, "built unconditionally, then linked into the engine by `if(TARGET f3dock-icp)`". It is not: `src/CMakeLists.txt:34` sits inside `if(F2DOCK_ENABLE_GPL_COMPONENTS)` inside `if(F2DOCK_ENABLE_F3DOCK_EXPERIMENTAL)`, and the GPL option is OFF by default because libicp is GPL-2.0-or-later and linking it would make the binary a combined GPL work -- the very thing §3.2 keeps off the default path. A default build produces no `f3dock-icp` artifacts at all. The `if(TARGET f3dock-icp)` guard in the engine's `CMakeLists.txt` is what should have given this away: that idiom is there because the target may not exist. The claim came from a grep for `add_subdirectory(f3dock-icp` whose output was empty because the file writes `ADD_SUBDIRECTORY` in capitals, and empty output was read as "no guard" rather than "no match" -- the same mistake as the `.cc` filter that once made this row report 0 exits. So what remains in the default closure is `PG-range`'s 7 and `utils`'s 3, and neither is simply the adapter's job: `PG.cc`'s are unconditional debug traces ("Inside removeatom", "REMOVING AN ATOM"), six of them in a `removePoint` whose own test is skipped for known Windows breakage, so they want deleting or gating rather than routing, and `utils`'s are the shared `printError` fallback plus `f_printf`, which teed the engine's results file to stdout. **#53 is increment 9, and closes that last one** (`1aef8c14`, 10/10 green, 241/241 locally): `f_printf` takes the sink first, like `say`/`sayf`/`saying`, and all 17 of its call sites pass one they already had -- `pr->pri->ctx.sink` for the engine's 12, and `nullptr` for GB-Rerank's 5, which is its own executable with no job to carry one. Two things in it are worth repeating elsewhere. `inc/utils/utils.h` *declares* `message_sink` instead of including `Messages.h`, because that header is pulled in by libraries that do not all have `inc/` on their include path -- the trap #49 hit from `misc-ident`, avoided by construction rather than found by a second failed build. And **four structs in this tree are named `PARAMS_IN`** (`inc/f2dock/Docking.h:588`, `inc/fast-GB/fastDispE.h:70`, `inc/fast-hydro/pseudoGsol.h:74`, `inc/GB-rerank/GB-rerank.h:74`) of which only the engine's carries a `DOCK_CONTEXT`: reading `rerankF2DockOutput(PARAMS_IN *params, ...)` and reaching through `params->ctx` cost five compile errors, because a signature gives a type's name and not which type it is. With that done the engine's console output is a host's to take, bar `PG.cc`'s debug traces. Then the 40 `printf` in `miscIdent` (21), `fft-utils` (16) and `vol` (3), which are free functions needing a sink parameter threaded through, and `math`'s 3 `print()` methods on value types, which may be better left. The 161 in `main()`-defining files stay outside §3.2. **transfix/F2Dock#54 is increment 10** (`25833aa9`, 10/10 green, 248/248 locally, master's tree verified identical to the tested tree): the parameter defaults and the complex-type presets leave `main()`, which is the second sentence of the parameters bullet in §3.2. The values were moved rather than retyped, and a parser check says all 212 assignments match `master` in field, value and order. **The end-to-end check was already in the repository and nothing was using it:** every `tests/integration/expected/*.txt` records 98 `# <name> = <value>` lines from the engine's own parameter printer, and `compare_f2dock_outputs.py` skips every line starting with `#`, so the suite never compares them -- comparing them is an exact before-and-after for anything touching parameter handling, with no second build (97 of 98 identical; the two to exclude are the harness's own `outputFilename` and, for the `_threads` cases, `numThreads`). **transfix/F2Dock#55 is increment 11** (`f002dc3`, 10/10 green, 256/256 locally, master's tree verified identical to the tested tree): the parameter table of that bullet's first sentence, `cvc::param_table<PARAMS_IN>` over the 111 keys of `setParamFromFile` that set exactly one number or boolean field, generated from the chain rather than retyped, with nothing reading it yet. Three things it turned up are worth more than the increment. **The blocker was not parameters at all:** `inc/utils/utils.h` defined a function-like macro named `transform`, and `Docking.h` includes that header, so every translation unit in the engine had `std::transform` poisoned -- the first build died with 26 errors inside MSVC's `<algorithm>` and none in F2Dock's own sources, `cvc/core/param_table.h` being the first standard-library user to be parsed after it. It is now the inline function template `transformPoint`, the macro's arithmetic kept exactly, with its two call sites in `fastLJ.cpp` updated; the macro also evaluated each coordinate argument three times. **The table's own test found a real inconsistency on its first run:** `minEffGridSize` and `maxEffGridSize` default to `0`, which the file reader rejects as "must be a positive integer", so the built-in default is a value a parameter file may not express. Their only reader is `computeEffGrid`, reached from `-effGridFile` alone, and nothing anywhere treats `0` as "unset", so fixing it changes behaviour whichever side is picked. It is left alone and recorded, and the test requires the offending set to be exactly those two, so a new inconsistency fails it and so does a half fix. And **the chain is not the regular chain it reads as**, which is why replacing it is its own increment: there are two separate `if`-chains rather than one, one branch (`vdwSmoothWidth`) sits inside a block comment, six have their `else if` split from the closing `}` by a blank line, and it ends in a trailing `else` that tries the flex sampler and then two domain parsers and, failing all three, warns that the line was ignored. **Two of those were recorded wrong here when #55 landed** -- as an `#ifdef` split and as no trailing `else` at all, so that an unrecognised key was silently ignored -- and doing the rewire is what found them: the `else` is separated from the last branch by the commented-out one, and the first attempt at the lookup added a second trailing `else`, which would have given one `if` two of them. The commented branch is why the function holds 142 live keys against 143 raw matches. The lookup that replaces the chain is smaller than first drafted: `cvc::param_set_text` does the name match and the parse and reports an unknown key, and deliberately skips ranges, so each branch collapses to that call plus the range check -- a contract a test pins now, before the increment that leans on it. **The lookup itself is #56** (`6ee2d2a`, 265/265, the goldens' parameter lines identical on all four comparable cases): 106 of the 142 branches became one call to `f2dock::set_table_param`, 806 lines out of `F2Dock.cpp`. Five table keys had to stay behind and a shape test over each branch body found them -- three feature gates whose refusal would have been lost, `dockMode` (a mode name in an `int` field, which two integration cases set), and `breakDownScores` (where `1` means false today). For a computed deletion of that size the pass count is the weaker check, since a brace matcher that lands a line off still compiles, and mine did land wrong at first, mis-measuring every `} else if`; what settles it is that all 36 kept branches are token-identical to master and clang-format changed only whitespace, 9,576 tokens either side. Left of F1: results by value, and the stepper. | F0 |
| F2 F2Dock A/B | S | §3.2 F2 | F1 |
| M0 Molecular types | M | Molecules, F2D / PQR / PDB / QUAD readers on the app, molecule scene nodes (cyconv's SDK-15) | VolumeRover P0a |
| J0 `cvc::jobs` core | M | Kinds, specs from parameter tables, in-process executor running each kind's stepper as a sliced task (`result_job`), the published `jobs.*` layout, the store; works in a local app and the CLI with no server | VolumeRover P0b |
| S1, S2, S5, S6 | per ARIADNE_SCRIPTING_HOSTS | `arisrvx` and FastAPI; `room-call` and `relay: subscribe:`; principals; read scope (cyconv's D14 order) | VolumeRover P0a |
| J1 Jobs on the server | M | `room-call` and FastAPI fronts on J0, worker processes, uploads by hash (SDK-17), the job panel component | J0, S2, S5, S6 |
| R1 Many rooms | L | `room_host`, the lobby, run-time rooms, bound reads per room, real `room-join` wiring, room parameters for arigl and arigl-web | VolumeRover P0a, S6 |
| R2 Room features | M | `presence` / `avatars` / `media` / `scene` / `compute` (CF1), workspaces with no holon or media (SDK-19) | R1 |
| R3 Science scenes | L | Room scene sections for volumes, molecules, port geometry and `data:` sources, assets by hash (AD1), fetch by need (AD2) | R1, M0 |
| F3 Docking service | M | On the `arisrvx` side, as part of the shared world work (Joe, 2026-12-13; §3.2 F3): `dock` and `dock.rerank` kinds, legacy executable in a worker first, then `libf2dock`; then `F2DockServer` and F2Dock's `cvc::xmlrpc` dependency deleted (§1 item 6) | J1, the worlds plan's RM1 and CF1, T4, F1 for in-process |
| C1 cyprty rooms | M | The lobby and the docking lab, volume lab and twin rooms, a relay past S0 / WD1, the page's room parameter | R2, R3, J1, F3 |
| F4 `cvc::dock` | L | `libf2dock`'s implementation inside libcvc, docking intrinsics, the browser's arimol docking in wasm, single-threaded (cooperative) and wasm-mt (threaded) | F2, M0 |

**Parallel tracks.**
- F0–F2 run in the F2Dock repo, beside everything else.
- T0 and T1–T6 run beside the VolumeRover ports, sharing their P0. T5 waits for the VolumeRover
  plan's P1.
- J0, M0 and the arisrvx stages can run at once.
- R1 waits for the VolumeRover plan's P0a: many rooms in one process is where shared state breaks.

---

## 9. Decisions for Joe

1. **The job layer: C++ in libcvc, or Python on `arisrvx` only?**
   - cyconv's §9.3 has the F2Dock service in Python.
   - This plan puts `cvc::jobs` in C++, so plain arisrv, the CLI and wasm hosts have it, and
     Python registers kinds on it.

   **Recommended:** C++, with FastAPI from `arisrvx` and the F2Dock package as kinds. That amends
   cyconv's D8 without reversing it: the server still runs in `arisrvx`, with FastAPI.

   **Answered for the server side (Joe, 2026-12-13):** "note that the f2dock server
   functionality should be built on the arisrvx side as part of the shared world work". F3 is
   `arisrvx`'s, built with ARIADNE_WORLDS.md's rooms and features (§3.2 F3).

   **Answered for the job core (Joe, 2026-12-13):** "J0 should be C++ in libcvc". So `cvc::jobs`
   is C++ in libcvc, shared with local apps, the CLI and wasm hosts. `arisrvx`'s Python registers
   kinds on it and serves its FastAPI front, as recommended.
2. **Many rooms in one process, or a process per room behind a lobby?**
   - One process is simpler to operate and is what the worlds plan describes.
   - Processes isolate a crashed room.

   **Recommended:** one process with many rooms, and compute isolated by worker processes, where
   crashes actually come from.
3. **The arisrvx order.** cyconv's D14 is S0 → S1 → S2 + S5 + S6 → S7. This plan needs the same,
   with R1 right after S6. Confirm D14.
4. **The legacy TexMol `F2DockClient`. Settled 2026-11-09: retired, with no XML-RPC shim.** Joe
   asked for XML-RPC to go altogether (§1 item 6), and arimol replaces the client. Its Qt-free
   parameter structs, `.inp` writers and `.out` parser still come over (T4, built 2026-12-13).
5. **Input preparation in-process.** Bring MolSurf's F2D and QUAD generation into libcvc (§3.2),
   and replace PDB2PQR (Python) with a native step or a worker kind?

   **Recommended:** MolSurf in-process with the TexMol ports, because it gates docking in the
   browser. PDB2PQR as a worker kind first.
6. **Names.**
   - Services and types: `cvc::jobs`, `room_host`.
   - Room features: `presence`, `avatars`, `media`, `scene`, `compute`.
   - Job kinds: `dock`, `dock.rerank`.
   - The F2Dock libraries: `libf2dock`, then `cvc::dock`.
