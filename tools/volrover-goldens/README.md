# volrover-goldens: the legacy libraries' outputs, for the ports' parity tests

The VolumeRover library ports (docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md) each start by
matching the legacy library's output on committed inputs: row T1 of §1.7. This directory makes
those outputs reproducibly:

1. `make_goldens.py` fetches transfix/volrover at the commit in `volrover.sha`. It is a shallow,
   sparse checkout of just the directories the libraries need.
2. It builds the legacy libraries with this directory's `CMakeLists.txt`. That build is never
   part of libcvc's.
3. It runs them on the committed inputs (`inputs/<library>/`).
4. It writes the goldens to `src/cvc/tests/data/volrover-goldens/<library>/`, where the ports'
   tests read them.

GPL code may be built here, and only here. The libraries that need CGAL (Skeletonization,
SecondaryStructures, ContourTiler, PocketTunnel, TightCocone, Curation, SuperSecondaryStructures) build against a CGAL where CMake finds it (cvcpkg's, in CI). Nothing built here is linked into
libcvc, cvcGL or pycvc, and nothing here is installed or packaged.

```bash
python3 tools/volrover-goldens/make_goldens.py            # write the goldens
python3 tools/volrover-goldens/make_goldens.py --check    # make them again and compare
python3 tools/volrover-goldens/make_inputs.py             # rewrite the inputs (then commit them)
```

You need git, cmake, a C++ compiler and Python 3.8 or later. Ninja is used when it is on PATH.
`--work DIR` says where the checkout and the build go (default: the system temp directory).
`--volrover DIR` uses an existing checkout instead of fetching one.

CI's `volrover goldens` job runs `--check` on Linux whenever this directory or the goldens change.
When the check fails, it uploads the goldens it made.

## GenSeg

GenSeg is `src/Segmentation/GenSeg`, the seeded segmentation of §5. It is the first library here
because it has no CGAL.

- **What is built:** the legacy `segment.cpp` (the fast marching) and `inout.cpp` (its rawiv
  reader and writer), as they are at the pinned commit, with their warnings off.
  `genseg_driver.cpp` stands in for `general_segmentation.cpp`, the XML-RPC entry. It builds the
  seed lists the same way and calls `read_data` and `Segment` as that entry did.
- **What is shimmed:** `shim/` replaces three things the legacy files include:
  - VolMagick's `VolumeFileInfo` (the rawiv header, used only for the world coordinates in the
    border point cloud);
  - VolMagick's `big_endian()`;
  - the `XmlRpcValue` declaration in `genseg.h`.

  The real VolMagick needs volrover's whole core library to build, and GenSeg reads every voxel
  by hand anyway.
- **Inputs:** `inputs/genseg/<case>.raw` (float32, little-endian, x fastest) and `<case>.json`
  (dimensions, `tlow`, `thigh`, and seeds as `[class, x, y, z]`). `make_inputs.py` wrote them, and
  they are committed, so the goldens never depend on a machine's `exp()`. The script writes each
  input as the big-endian float rawiv file the legacy reader expects, on the unit grid. The legacy
  reader then normalizes the data to 0..255, so `tlow` and `thigh` are on that scale.
- **Goldens:** for each case, in `src/cvc/tests/data/volrover-goldens/genseg/`:
  - `<case>.labels.u8` holds the class of every voxel (uint8, x fastest; 255 means no class).
    It is read from the legacy `<prefix>_subunit_NN.rawiv` files: a voxel is in class NN where
    that file is nonzero. Every labelled voxel is at or above `tlow`, so it is above 0.
  - `<case>.indices.txt` is the legacy `<prefix>_indices.txt`: the voxels where two fronts met.
  - `<case>.json` records the case, the volrover commit, the platform it was made on, each
    class's voxel count, and the files' SHA-256.

| Case | Size | What it covers |
|---|---|---|
| `two_blobs` | 24³ | two touching blobs, one seed each |
| `three_classes_noisy` | 24³ | three classes on noisy data |
| `two_seeds_one_class` | 20³ | a class with two seeds |
| `auto_seeds_sweep` | 28³ | automatic seeds away from the user seeds: two chains of blobs seeded at one end, a blob between them, an isolated blob, a seed on the volume's face, a class with no seed |
| `blob_touching_shell` | 24³ | a blob touching a noisy shell, a seed in each |
| `noisy_many_seeds` | 24³ | heavy noise on a broad blob: 316 automatic seeds, 302 of them classified by the threshold sweep |

In the first three cases every automatic seed (GenSeg's local maxima) lies under a user seed, so
GenSeg's threshold sweep, which gives each other automatic seed a class, never runs. The last three
make it run, and `noisy_many_seeds` runs it hundreds of times. With noise 0.5 instead of 0.45 that
case makes the legacy executable crash: a seed the sweep classifies has nowhere to go, and the
legacy march then pops an empty heap, reading before its arrays (the port ends that march instead;
segmentation_test's `RunsWhereTheLegacyLibraryCrashed`).

**Platforms:** the goldens were made on Windows with MSVC 2022. CI's check on ubuntu-24.04 with
GCC then made the same bytes for the first three cases (2026-11-10, transfix/libcvc#1115).

The roadmap (§5) says the legacy GenSeg "doesn't work properly today". These goldens record what
it does, so the port can first match it voxel for voxel, before the port fixes it.

## SegMed

SegMed is `src/Segmentation/SegMed`, the paper's automatic seeding: the critical points of the
gradient field after anisotropic gradient vector diffusion (the roadmap's §5, P6).

- **What is built:** `GVF.cpp` (the diffusion and the critical points) and `inout.cpp` (the rawiv
  reader), from copies in the build tree with two patches, each of which must apply or the
  configure fails:
  - `GVF_Compute`'s `return;` right after `InitGVF` (`GVF.cpp:97`) goes. It skipped everything
    after the initial field, so at the pinned commit the diffusion, the critical points and their
    clustering never ran: the goldens are of that dead code, which is what the port ports;
  - `read_data` opens its file `"rb"`, not `"r"` (the same on POSIX; text mode on Windows mangles
    the floats).

  `segmed_driver.cpp` stands in for `medical_segmentation.cpp`, the XML-RPC entry. It includes the
  patched `GVF.cpp`, so it can also read the diffused field from the legacy globals.
  `segment.cpp` (a march from 13 voxels hard-coded for one heart dataset) and `diffuse.cpp`
  (uncalled) are left out.
- **Inputs:** `inputs/segmed/<case>.raw` (float32, little-endian, x fastest) and `<case>.json`
  (dimensions and `tlow`, on the 0..255 scale the legacy reader rescales to). `make_inputs.py
  --only segmed` wrote them.
- **Goldens:** for each case, in `src/cvc/tests/data/volrover-goldens/segmed/`:
  - `<case>.critical.txt`: `GVF_Compute`'s critical list, `x y z` a line, in its order (its
    field's minima above `tlow`, each 26-connected run thinned to one voxel in 21);
  - `<case>.field.f32`: the field `gvfflow()` leaves, x, y, z float32 per voxel. `--check`
    compares it to within 1e-6, not byte for byte: the legacy `exp()` is the platform's `expf`;
  - `<case>.json`: the case, the volrover commit, the platform, the count and the SHA-256.

| Case | Size | What it covers |
|---|---|---|
| `many_blobs` | 20³ | eight small blobs, every source (`tlow` -1): 22 points, 41 before the thinning |
| `plateau` | 20³ | a flat-topped plateau, every source: the background is one long run, thinned |
| `noisy_blob` | 18³ | a broad blob under heavy noise, `tlow` 20 |
| `noisy_slab` | 20³ | a noisy flat-topped slab, `tlow` 20 |

`critical_points_test` (`MatchSegMed`) checks `cvc::gradient_vector_diffusion` on SegMed's
initial field against the field (bit for bit on MSVC), and `cvc::critical_point_seeds` with
SegMed's parameters (`cp_field` gradient_magnitude, `cp_weights` initial, `cp_sample` 20,
`cp_background_threshold` the `tlow`) against the list, point for point.

**Platforms:** the SegMed goldens were made on Windows with MSVC 2022.

## Skeletonization

Skeletonization is `src/Skeletonization`, the skeleton of a point cloud (the roadmap's §2). It
needs CGAL, so this build needs CGAL, GMP, MPFR and Boost where CMake finds them: for example
cvcpkg's `cgal gmp mpfr boost` in a prefix on `CMAKE_PREFIX_PATH`, as CI's job installs them.
`--libs genseg` builds GenSeg alone.

- **What is built:** every legacy source but `PolyTess.cpp` (the ear-clipper nothing calls,
  whose notice forbids commercial use; `shim/Skeletonization/PolyTess.h` stands in for its header)
  and `main.cpp.unused`. They are compiled from copies in the build tree, patched at configure
  time. A patch that does not apply fails the configure. The patches:
  - **Five `CGAL_assertion()`s with side effects become plain calls:** `has_vertex()` in
    `medax.cpp` and `tcocone.cpp`, and `find_acceptor()` in `u1.cpp` and `u2.cpp`. These calls
    fill the indices the code then uses. A release build compiles the assertions out, which leaves
    those indices at -1 (or uninitialised), so the code reads and writes out of bounds. The port
    makes the same calls.
  - **`is_cospherical_pair()` returns false when one of the two cells is infinite,** as the port
    does. It used to test the infinite vertex's default-constructed (uninitialised) point.
  - **The helix strips `build_simple_skel()` returns get alpha 0.75 instead of 1,** so that
    `skeleton_driver.cpp` can tell them from the polyline segments, which share their colours.
- **What is shimmed:** `shim/cvcraw_geometry/Geometry.h`, the one piece of the legacy Geometry the
  library reads: its float vertex array.
- **Inputs:** `inputs/skeleton/<case>.pts` (a point a line, each coordinate the exact decimal of a
  float, so float and double parsers read the same value) and `<case>.json` (the parameters,
  legacy names, defaults when empty). `make_inputs.py --only skeleton` wrote them.
- **Goldens:** for each case, in `src/cvc/tests/data/volrover-goldens/skeleton/`:
  - `<case>.skel.txt`: what the legacy `skeletonize()` returned, a line per element: `L` polyline
    segments, `S` star segments, `H` helix strips and `P` sheet polygons
    (`skeleton_driver.cpp` gives the format);
  - `<case>.json`: the counts, the volrover commit, the platform and the SHA-256.

| Case | Points | What it covers |
|---|---|---|
| `torus` | 768 | a jittered torus: the legacy output is empty, because its core circle is a closed loop |
| `capsule` | 941 | a jittered capsule: one strand along the axis |
| `dumbbell` | 1,236 | two spheres joined by a rod: one strand through all three |
| `box_grid` | 154 | a box's surface on a lattice, exactly cospherical everywhere: strands, stars and two sheets |

`skeleton_test` (`MatchesTheLegacyLibrary`) compares the port with these goldens:
- **exactly (to 1e-9)** on the capsule, the torus and the box: every polyline and star segment,
  every sheet point and the sheets' area. The triangulation is CGAL's, cell for cell, even on the
  cospherical box. Closed loops are left out of the comparison, because the legacy code dropped
  them;
- **as a superset** on the dumbbell. Where U2's chains merge, which pieces are kept depends on the
  order the saddles are traced in. The legacy code used its cells' memory order (CGAL's allocation
  history); the port uses a geometric one. So the port has all 362 legacy segments, and 1 more.

**Platforms:** the skeleton goldens are the ones CI's check made on ubuntu-24.04 with GCC and
cvcpkg's CGAL (two runs made the same bytes), so `--check` passes there and only there. A Windows
build (MSVC 2022, CGAL 6.0.1) makes the same elements to 1e-9 on the capsule, the torus and the
box, but not the same bytes: the last digits differ, and so does the order of tied sheet polygons.
Its dumbbell differs more, because the cells' memory order is the allocator's: 361 segments, one
of them not in Linux's 362, and two of Linux's missing. The port contains both platforms'
dumbbell segments, and its test compares coordinates to 1e-9, so it passes against either set.

## PocketTunnel

PocketTunnel is `src/PocketTunnel`, the pockets, tunnels and voids of a molecular surface
(docs/roadmap/TEXMOL-F2DOCK-ARISRV-ROADMAP.md §2.2, T5). TexMol carries a copy; the goldens are made
from VolumeRover's, which is the same at the pinned commit. It needs CGAL, as Skeletonization does
(`--libs pockettunnel` builds it alone).

- **What is built:** every legacy source but `main.cpp.unused`, two of them from patched copies in
  the build tree (a patch that does not apply fails the configure):
  - **`tcocone.cpp`** is Skeletonization's, with the same two `CGAL_assertion()`s whose
    `has_vertex()` calls fill the indices the code then uses: plain calls, as the port makes them;
  - **`pocket_tunnel.cpp`** calls the driver's `pocket_tunnel_driver_report()` after
    `detect_handle()`. `pocket_tunnel_fromsurf()` keeps its triangulation and clusters in locals;
    the hook reads them, and changes nothing.

  The legacy build's `-DHUGE=1000000` is left out: no source uses it, and it breaks MSVC's own
  `HUGE`.
- **What is shimmed:** `shim/cvcraw_geometry/cvcgeom.h`, the points, colours and triangles of the
  legacy `cvcgeom_t`; and `shim/PEDetection/Timer.h`, which `datastruct.h` includes and does not
  use.
- **Inputs:** `inputs/pockettunnel/<case>.pts` (float-exact, as the skeleton's; the legacy entry
  reads its points as floats) and `<case>.json` (`num_pockets` and `num_tunnels`, VolumeRover2's
  3 and 3). `make_inputs.py --only pockettunnel` wrote the four balls: each has chambers cut out
  of it, joined to the outside by narrower necks, sampled on the solid's boundary. `1grl.pts` is a
  protein's surface, which needs libcvc to make: PDB 1GRL's heavy atoms blurred by
  `cvc::mol::blur` (blobbiness -0.2, a 3 Å grid) and `cvc::iso` at 10, the points as floats.
  `pocket_tunnel_test`'s `OnAProtein` makes it again natively, checks the committed copy against
  it, and writes it with `CVC_POCKETTUNNEL_WRITE_1GRL=<path>`. x86 Linux and Windows make the same
  2,609 points. On aarch64 (macOS CI) the mesher's multiply-adds are fused and it makes 2,606, so
  there the test checks only the count, to 1%.
- **Goldens:** for each case, in `src/cvc/tests/data/volrover-goldens/pockettunnel/`:
  - `<case>.ptv.txt`: every cluster outside the surface (kind, mouths, volume, cells, maxima), the
    geometry `pocket_tunnel_fromsurf()` returned (its points with their colours, its triangles,
    each with the cluster it bounds and its class), and Tight Cocone's marking (the cells it marked
    outside, the facets it left on the surface); `pockettunnel_driver.cpp` gives the format;
  - `<case>.json`: the counts, the volrover commit, the platform and the SHA-256.

  `--check` compares a remade `.ptv.txt` by content: each point's colour by its coordinates, the
  triangles as a set, volumes to within 1e-9.

| Case | Points | What it covers |
|---|---|---|
| `pocket` | 1,923 | a chamber with one neck: one pocket |
| `tunnel` | 2,074 | a chamber with two necks: one tunnel (two mouths) |
| `three_chambers` | 3,487 | a tunnel and two pockets of different sizes in one ball |
| `cavity` | 1,873 | a chamber with no neck: Tight Cocone marks it inside, so there is no cluster |
| `1grl` | 2,609 | PDB 1GRL (a GroEL subunit) at a 3 Å map's resolution: a tunnel (two mouths) and a pocket of over a thousand Å³ each, and three pockets of one cell |

**The legacy result depends on the cells' addresses.** CGAL's facet iterator reports a facet from
the cell at the lower address, and Tight Cocone's peeling (`create_surface`, `grow_boundary`) is
greedy: it starts from the first infinite cell it meets and walks in that order. Where its choices
are close, the cells it marks outside differ with the order. Within one process a second
triangulation of the same points, placed elsewhere in the heap, can be marked differently: on
`tunnel`, one Windows run in five marked 33 more cells outside, which made five pockets of one or
two cells. So the driver runs the legacy entry once a process, and records the marking with the
result.

`pocket_tunnel_test` compares the port with these goldens at two levels:
- **exactly after Tight Cocone** (`MatchesTheLegacyLibraryAfterTightCocone`): given the legacy
  marking (`pocket_tunnel_marked.h`), the port's own stages (S_max, the mouths, the output) make
  every cluster with the same kind, mouths, cells and maxima, volumes to 1e-12, every shown
  triangle with its cluster and class, and every point's colour, on all five cases;
- **end to end** (`MatchesTheLegacyLibrary`): the port's Tight Cocone walks in tet_complex's
  spatial order. On `pocket`, `tunnel` and `cavity` it marks the same cells and the whole result
  is the legacy's: on `tunnel`, a tunnel of 3,085 cells and five pockets of one or two. On
  `three_chambers` each cluster has 3 to 6 more cells than the legacy's (the tunnel 3,105 to
  3,099, volume 10.619 to 10.614). On `1grl` the large pocket is the legacy's, cell for cell, and
  the tunnel has 317 cells to the legacy's 307 (1,195 Å³ to 1,180); both find three one-cell
  pockets. Every cluster of more than a hundred cells keeps its kind and mouths, and its cells
  and volume to 5%.

**Platforms:** as with Skeletonization, the goldens are the ones CI's check made on ubuntu-24.04
with GCC and cvcpkg's CGAL, so `--check` passes there and only there. A Windows build (MSVC 2022,
CGAL 6.0.1) makes the same files in a new process each time, but its heap orders the cells
differently, and on three cases it marks other cells outside:
- `tunnel`: 33 fewer, and a single tunnel of 3,083 cells;
- `three_chambers`: 41 more, the clusters the port's to the cell;
- `1grl`: 67 more, a tunnel of 309 cells and 17 one-cell pockets.
Given either platform's marking, the port's stages make that platform's result exactly.

## SecondaryStructures

SecondaryStructures is `src/SecondaryStructures`, a protein's helices and sheets from the isosurface
of its density map (TexMol roadmap T5). It needs CGAL, as Skeletonization does (`--libs secondary`
builds it alone).

- **What is built:** every legacy source (not the `.back` and `.junk` files), from patched copies in
  the build tree. A patch that does not apply fails the configure. The patches:
  - **Eight `CGAL_assertion()`s with side effects become plain calls:**
    - `has_vertex()` in `tcocone.cpp` and `find_acceptor()` in `u1.cpp` and `u2.cpp`, as for
      Skeletonization;
    - `get_eid()` in `skel.cpp`'s `add_u1_to_skel` and `add_u2_to_skel`. Compiled out, it left the
      edge index -1, and the code wrote before its edge array.
  - **`is_cospherical_pair()`** returns false when a cell is infinite, as for Skeletonization.
  - **A chain step's width:** between two cells with no common facet, it is the smaller cell's
    circumradius. The legacy took its squared circumradius, where every other width is a length.
    The port does the same.
  - **An empty run is skipped.** A candidate point with nothing else within the join distance made
    an empty run, and `build_cylindrical_helices` divided by zero and read past an empty array for
    it. The port does the same.
  - **The variable-length array** becomes a `std::vector` (MSVC has no VLAs).
  - **`init.cpp`'s `triang.dual(cit)`** becomes `CGAL::circumcenter` of the cell's points. That is
    what `dual()` computed in the CGAL the code was written for; CGAL 6's asks the cell base for it.
- **What is shimmed:**
  - `secondary_dsyev.cpp` stands in for LAPACK's `dsyev_`, which the helix fit calls: a Jacobi
    eigensolver, so an axis's direction may have the other sign;
  - `shim/cvcraw_geometry/cvcgeom.h` stands in for the legacy geometry's arrays;
  - `shim/Histogram/histogram_data.h` keeps the widths its GUI's histograms were given, so the
    driver can write them;
  - `shim/Contour/basic.h` is empty: the header includes it and uses nothing from it;
  - `shim/secondary_huge.h`, force-included, makes the legacy's `HUGE` 1000000 after `math.h`
    (glibc redefines it, the UCRT rejects it).
- **The driver:** `secondary_driver.cpp` calls `compute_secondary_structures`, then
  `buildAllGeometry` with the GUI's defaults (20 helices, 2 sheets, both width windows 2 to 3), as
  TexMol's `SecondaryStructureData` did. It reads the skeleton's private data members by compiling
  `Skel`'s header with `private` as `public`.
- **Inputs:** `inputs/secondary/<case>.pts`, a point a line, each coordinate an exact decimal. A
  surface's points are what the legacy reads. `<case>.json` records where the case came from.
- **Goldens:** for each case, in `src/cvc/tests/data/volrover-goldens/secondary/`:
  - `<case>.ss.txt`, in `secondary_driver.cpp`'s format:
    - the skeleton's counts;
    - each component's area;
    - the two histograms' widths;
    - the candidate runs;
    - the helix axes, longest first;
    - each sheet polygon drawn, as its vertex count, centre and area;
  - `<case>.json`: the counts, the volrover commit, the platform and the SHA-256.

| Case | Points | What it covers |
|---|---|---|
| `helices_and_sheet` | 2,920 | three tubes of radius 2.5 at three angles and a slab 2.5 thick (`make_inputs.py`): 3 helices, 1 sheet |
| `1grl` | 9,581 | PDB 1GRL's surface: the isosurface at 12 of its heavy atoms' blur map (blobbiness -0.3, 2 Å grid), from `cvc::mol::blur` and `cvc::iso`, rounded to 1/64 Å. `make_inputs.py` leaves it as committed. 22 helices (20 drawn), 2 of 10 sheet candidates |

`secondary_structures_test` (`MatchesTheLegacyLibrary`) compares the port with these goldens.

- **Exactly on `helices_and_sheet`:**
  - every polygon, edge, component area and histogram width;
  - each helix axis, to 1e-9, either way round, from the same points;
  - every sheet polygon, to a float's precision (the legacy sheet geometry holds floats).

  Which of two coincident Voronoi vertices joins a run depends on the cells' order. So one helix
  of the port holds two points more than the legacy's run, each within 1e-7 of one it already has.
- **By shares on `1grl`:**
  - the measured values: 99% of the polygon widths, every helix width, 65 of the 69 component
    areas, 15 of the 20 helix axes within 1 Å at both ends and 17 within 3 Å, and every sheet
    polygon;
  - the bounds the test sets are lower, to leave room for another platform's legacy output.

  The core's Tight Cocone and U2 keep the legacy's results only up to the cells' order and the
  rounding of their Voronoi vertices:
  - Tight Cocone's surface already differs, 19,166 facets against 19,154;
  - P1's skeleton port matches 98.5% of the legacy Skeletonization's segments on the same
    surface.

**Platforms:** the goldens are the ones CI's check made on ubuntu-24.04 with GCC and cvcpkg's
CGAL, so `--check` passes there and only there. A Windows build (MSVC 2022, CGAL 6.0.1) makes
the same counts but not the same bytes:
- on `helices_and_sheet`, the same values to 4e-13, some of them in another order;
- on `1grl`, 21 candidate runs to Linux's 22. Both draw 20, and the port's axes are as close to
  either set: 13 (Windows) or 15 (Linux) of the 20 within 1 Å at both ends, 17 within 3 Å.

The test passes against either set.

## ContourTiler

ContourTiler is `src/ContourTiler`, the contour tiler of the roadmap's §3. It needs CGAL, as
Skeletonization does (`--libs tiler` builds it alone).

- **What is built:** the library's sources, but for its tools (ecs, smfconvert, its command line),
  `contour_graph.cpp` (unused; its reader needs ContourFilter) and `minkowski.cpp` (unused).
  `tiler_driver.cpp` stands in for `main.cpp`: it reads a Reconstruct series with the legacy reader
  (`xml/Ser_reader`, as the command line's `.ser` path did) and calls `tile()`.
- **What is shimmed:** `shim/log4cplus`, a log4cplus that logs nothing, so the build needs no
  log4cplus.
- **What is patched** (from copies in the build tree; a patch that does not apply fails the
  configure):
  - `print_utils.cpp`: `raw_print_tiles_impl` writes coordinates with 17 digits (its commented-out
    `setprecision`, back in), not the stream's default 6, and each vertex's z as the tiler's own (a
    contour vertex's is its section index), not `(z + 0.5) * z_scale`;
  - `offset_polygon.cpp` and `skeleton.cpp`: CGAL 6's straight-skeleton functions return
    `std::shared_ptr` where CGAL 5's returned `boost::shared_ptr`;
  - `tiler_output.cpp`: `Callback::untiled_region`, the debug hook called on every untiled region,
    falls off its end without returning its `bool`. That is undefined behaviour, and clang's code
    aborts there, on every series with an untiled region (a cap or a branch). It returns true, as
    `Callback::tile_added` does.
- **Compilers:** MSVC cannot compile the legacy kernel (`Cartesian_25`'s conversions to CGAL's
  points); clang-cl and GCC can. On Windows, configure with `CXX=clang-cl` (the MSVC-built GMP and
  MPFR link). MSVC's standard library leaves out `std::ptr_fun` and `std::unary_function` under
  C++17; `_HAS_AUTO_PTR_ETC` and a forced `<functional>` bring them back.
- **Inputs:** `inputs/tiler/<case>/<case>.ser` and its numbered sections, each trace closed,
  counterclockwise (the legacy curation requires it) and in an identity transform, with
  coordinates multiples of 2^-8, so the port's snapping grid holds them unchanged; and
  `inputs/tiler/<case>.json`, the section range and the legacy parameters (`curation_delta`,
  `collinear_epsilon`, `remove_intersections`, `z_scale`). `make_inputs.py --only tiler` wrote
  them.
- **Goldens:** for each case and component, in `src/cvc/tests/data/volrover-goldens/tiler/`:
  - `<case>.<component>.tiles.txt`: the legacy `.rawc` without its colours: a line with the vertex
    and triangle counts, the vertices (x y z), then the triangles (vertex indices), in the legacy
    order;
  - `<case>.json`: the counts, the volrover commit, the platform and the SHA-256s.

| Case | Sections | What it covers |
|---|---|---|
| `tube` | 1-6 | one component tiled between contour vertices only: no caps, no untiled regions |
| `branch` | 0-7 | a component that branches (one contour, then two) and an annulus (a contour and its hole), with caps where the range passes their ends: correspondence, branching, tiling regions and untiled regions; the legacy fails to trace one of the annulus's untiled regions ("No chord was legal") |
| `touching` | 1-5 | two components whose traces overlap: curation (dilate, subtract, erode) and the removal of intersections between components' tiles |

`tiler_test` (`TilerLegacy.*`) compares the port with these goldens, as the parity §9 item 2
settled (2026-11-17):
- **exactly** on `tube`: the same 330 triangles over the same 196 vertices;
- **exactly away from untiled regions** on `branch`: every triangle whose corners are all contour
  vertices is the legacy's (494 of 494 and 268 of 268), and the topology is the same; the untiled
  regions' fill (from cvc::planar's convex partition, not CGAL's) is within a quarter of the slice
  spacing (0.13 measured);
- **by topology and distance** on `touching`: Clipper2's Booleans rebuild the overlapping contours
  where the legacy used CGAL's exact ones, so the surfaces are within twice the curation distance
  (1.03 times it measured), with the same topology.

**Platforms:** the tiler goldens were made on Windows with clang-cl 19 and CGAL 6.0.1, and
`--check` there makes the same files. GCC 16 compiles the same sources.

## TightCocone

TightCocone is `src/TightCocone`, a watertight surface through a point cloud (VolumeRover2's Tools >
Tight Cocone; docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V1). It needs CGAL, as
Skeletonization does (`--libs tightcocone` builds it alone). volrover's own CI configures with
`-DDISABLE_CGAL=ON`, so this is the only build of it.

- **What is built:** the point-cloud entry, `surfaceReconstruction(const cvcgeom_t &, const
  Parameters &)`, with the files it calls (`init`, `util`, `tcocone`, `rcocone`, `robust_cc`,
  `medax`, `op`), from patched copies in the build tree (a patch that does not apply fails the
  configure):
  - **`tcocone.cpp`** is Skeletonization's, with the same two `CGAL_assertion()`s whose
    `has_vertex()` calls fill the indices the code then uses: plain calls, as the port makes them;
  - **`tight_cocone_points.cpp`** is that one function of `tight_cocone.cpp`, with the globals it
    reads. The volume entries (boundary points through GVF and `segment.cpp`, on VolMagick) are left
    out: the port's volume path comes later. In the robust branch, the min-max span is reset before
    the second triangulation when the driver asks (`reset_box=1`).
- **What is shimmed:** `shim/cvcraw_geometry/cvcgeom.h`, the legacy `cvcgeom_t`, and
  `shim/VolMagick/VolMagick.h`, which declares the `Volume` the header names.
- **Inputs:** `inputs/tightcocone/<case>.json` names the points (`input`: another library's committed
  `.pts`, so the clouds are not stored twice, or `tightcocone/<case>.pts`) and the parameters, the
  legacy names. `make_inputs.py --only tightcocone` wrote them, and the two clouds of its own.
- **Goldens:** for each case, in `src/cvc/tests/data/volrover-goldens/tightcocone/`:
  - `<case>.tc.txt`, in `tightcocone_driver.cpp`'s format: the input's size, the legacy global
    bounding box, and the returned surface (its points, every finite vertex, and its triangles by
    index, in the order and orientation returned). `--check` compares it by content: the triangles
    by their corners' coordinates, as a set;
  - `<case>.json`: the counts, the volrover commit, the platform and the SHA-256. A robust case runs
    again with `reset_box=1`, and records both boxes and whether the surface changed.

| Case | Points | What it covers |
|---|---|---|
| `capsule`, `torus`, `dumbbell` | 941, 768, 1,236 | the skeleton's clouds: genus 0, 1 and 0 |
| `box_grid` | 154 | a box's surface on a lattice, exactly cospherical everywhere |
| `pocket` | 1,923 | PocketTunnel's chambered ball with one neck |
| `1grl` | 2,609 | PDB 1GRL's surface at a 3 Å map's resolution (PocketTunnel's input): one non-manifold edge |
| `helices_and_sheet` | 2,920 | SecondaryStructures' tubes and slab: four closed parts |
| `dumbbell_narrow` | 1,236 | the dumbbell with other parameters (cocone φ 0.3, flat φ 0.9, flatness 2) |
| `capsule_robust` | 941 | Robust Cocone on a clean sample: it keeps every point |
| `noisy_sphere` | 2,023 | a sphere 1% off its radius with 60 points inside it, with Robust Cocone: 1,745 kept |
| `outlier_sphere` | 1,975 | a sphere with 12 points well outside it, with Robust Cocone |

**The robust mode's bounding box.** The legacy never resets its min-max span between Robust Cocone's
two triangulations (`tight_cocone.cpp:602-700`), and the box is a global the first call fills. It
makes no difference, twice over:
- nothing on the surface path reads the box (its one reader is the medial-axis writer `write_axis`,
  which `surfaceReconstruction` never calls);
- Robust Cocone keeps every vertex of the convex hull (`rc_walk` marks a hull facet's corners from
  the finite cell beside it, inside or out), so the points it keeps span the same box as the input.

On all three robust cases the two runs give the same surface and the same box. The port keeps no box.

`tight_cocone_test` (`MatchesTheLegacyLibrary`) compares the port with these goldens:
- **exactly** on `capsule`, `dumbbell`, `box_grid`, `pocket`, `helices_and_sheet`,
  `dumbbell_narrow` and `capsule_robust`: every triangle, facing the same way;
- **by topology and share** on the other four. The triangulation is CGAL's cell for cell, and the
  port's Tight Cocone is the legacy code, but where its peeling meets close choices it takes them in
  the cells' order: CGAL's memory order in the legacy, tet_complex's insertion order in the port
  (PocketTunnel found the same). Both surfaces have the same Euler characteristic and open and
  non-manifold edges, no triangle faces the other way, and they share 98% of the torus's triangles,
  99% of 1GRL's, and 95% or more of the two noisy spheres' (Robust Cocone keeps the same number
  of points on both sides).

**Platforms:** the committed goldens are CI's, made on ubuntu-24.04 with GCC and CGAL 6.0.1, as for
the other CGAL libraries; two CI runs made identical files. They were first made on Windows with
MSVC 2022, where every case but `noisy_sphere` came out as the same triangles (in another order).
There the legacy's robust cases change from run to run: its heap orders the cells differently each
time, and five runs on `noisy_sphere` gave two surfaces 162 triangles apart. Linux's `noisy_sphere`
is 162 triangles from the first Windows golden, which the port was within 8 triangles of; it shares
3,321 of Linux's 3,486 (95%). The non-robust cases came out the same every run on both.

## Curation

Curation is `src/Curation`, VolumeRover2's Tools > Surface Curation: Tight Cocone, the pockets,
tunnels and voids by the stable manifolds of the distance function's maxima, merged by a merge
ratio, and all but the largest few filled (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V2).
It needs CGAL, as PocketTunnel does (`--libs curation` builds it alone); volrover's CI builds with
`DISABLE_CGAL`, so this is its first build in years.

- **What is built:** every legacy source, two of them from patched copies in the build tree (a
  patch that does not apply fails the configure):
  - **`tcocone.cpp`** is Skeletonization's, with the same two `CGAL_assertion()`s whose
    `has_vertex()` calls fill the indices the code then uses: plain calls, as the port makes them;
  - **`main.cpp`** (where `curate()` is) calls the driver's `curation_driver_report()` after
    `detect_handle()` and `curation_driver_curated()` after `curate_tr()`. `curate()` keeps its
    triangulation and clusters in locals; the hooks read them, and change nothing.
- **What is shimmed:** `shim/cvcraw_geometry/cvcgeom.h`, as for PocketTunnel.
- **Inputs:** `inputs/curation/<case>.json` names one of PocketTunnel's inputs and `curate()`'s
  parameters (`mr`, `keep_pockets_count`, `keep_tunnels_count`; Curation.h's defaults are 9999, 3 and
  3). `curation_driver.cpp` passes the points alone: `curate()` reads a mesh's triangles only for an
  alignment and vertex normals nothing after uses, and its reader's edge lookups sit in `assert()`s
  that a release build compiles out, leaving their indices at -1.
- **Goldens:** for each case, in `src/cvc/tests/data/volrover-goldens/curation/`:
  - `<case>.cur.txt`: every cluster outside the surface (kind, mouths, volume, cells, maxima, and
    whether `curate_tr` kept or filled it), the geometry `curate()` returned (its points and
    triangles), and Tight Cocone's marking; `curation_driver.cpp` gives the format;
  - `<case>.json`: the counts, the volrover commit, the platform and the SHA-256.

  `--check` compares a remade `.cur.txt` by content: the triangles as a set by their corners'
  coordinates, volumes to within 1e-9.

| Case | Input | Parameters | What it covers |
|---|---|---|---|
| `tunnel_kept` | `pockettunnel/tunnel` | 9999, 3, 3 | the defaults: the tunnel kept |
| `tunnel_filled` | `pockettunnel/tunnel` | 9999, 0, 0 | every feature filled: a closed ball |
| `pocket_filled` | `pockettunnel/pocket` | 9999, 0, 3 | the pocket filled |
| `three_chambers` | `pockettunnel/three_chambers` | 9999, 1, 0 | the larger pocket kept, the tunnel and the smaller pocket filled |
| `three_chambers_mr` | `pockettunnel/three_chambers` | 2, 1, 1 | a merge ratio that keeps neighbours apart: eight features, four of them voids |
| `1grl` | `pockettunnel/1grl` | 9999, 1, 1 | PDB 1GRL's surface: the largest pocket and the tunnel kept, seven filled |

`surface_curation_test` compares the port with these goldens at two levels:
- **after Tight Cocone** (`MatchesTheLegacyLibraryAfterTightCocone`): given the legacy marking
  (`../../src/cvc/geometry/curation/surface_curation_marked.h`), the port's own stages make every
  feature with the same kind, mouths, cells, maxima and kept flag, volumes to 1e-12, and the same
  curated surface triangle for triangle, on the five cases at the merge ratio 9999. On
  `three_chambers_mr` a cell that flows into two maxima joins the one that grows first, in CGAL's
  cell order in the legacy and tet_complex's in the port, and the merge ratio keeps those maxima's
  clusters apart, so a few cells move between neighbouring features: every feature keeps its kind,
  mouths, maxima and kept flag, its cells within 1% and its volume within 0.3%. At 9999 every
  touching pair merges, so that order changes nothing (PocketTunnel's A/B found the same);
- **end to end** (`MatchesTheLegacyLibrary`): Tight Cocone's own marking differs by the same cell
  order on some cases (PocketTunnel's README section says where); every feature of more than a
  hundred cells keeps its kind, mouths and kept flag, its cells and volume within 5%, and the curated
  surfaces enclose the same volume within 2%.

**Platforms:** the goldens were made on Windows with MSVC 2022 and CGAL 6.0.1. CI's check on
ubuntu-24.04 with GCC makes the same files (transfix/libcvc#1757's run).

## SuperSecondaryStructures

SuperSecondaryStructures is `src/SuperSecondaryStructures`, VolumeRover2's Tools > SuperSecondary
Structures: Tight Cocone (optionally after Robust Cocone), then the inside split into the stable
manifolds of the distance function's maxima inside the surface, merged by a merge ratio, the
largest few written as segments (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V3). It needs
CGAL (`--libs supersecondary` builds it alone); volrover's CI builds with `DISABLE_CGAL`, so this
is its first build in years. Two of its files carry UT's LGPL-2.1 header and 22 none; Joe ruled
on 2026-11-28 that those are LGPL-2.1 like the rest of the UT CVC code.

- **What is built:** every legacy source but `main.cpp.unused` and `segment.cpp.unused`, two of
  them from patched copies in the build tree (a patch that does not apply fails the configure):
  - **`tcocone.cpp`**, with the same two `CGAL_assertion()`s whose `has_vertex()` calls fill the
    indices the code then uses: plain calls, as the port makes them;
  - **`supersecondary_structures.cpp`** calls the driver's `supersecondary_driver_report()` after
    `compute_smax()`; it keeps its triangulation in a local and its clusters in a global, and the
    hook reads them and changes nothing.

- **What is shimmed:** `shim/cvcraw_geometry/cvcgeom.h`, and `shim/VolMagick/VolMagick.h` for the
  `Volume` the header names. `shim/supersecondary_huge.h`, force-included, makes the legacy's
  `HUGE` `HUGE_VAL` (+infinity) after `math.h` on every platform: the legacy build's
  `-DHUGE=1000000` breaks MSVC's own `HUGE` (the C runtime's +infinity), and glibc 2.27 and later
  define none. The legacy never ran with 1000000: older glibc redefined it as `FLT_MAX`. Every
  use starts a search for a largest volume or radius or a least squared circumradius.
- **Inputs:** `inputs/supersecondary/<case>.json` names an input of another library and the legacy
  `Parameters` (`merge_ratio`, which `surfaceReconstruction` squares; `seg_number`; `robust`,
  `bb_ratio`, `theta_if`, `theta_ff`; the Parameters' own defaults where left out: merge ratio 0.09,
  30 segments). The legacy reads `flatness_ratio`, `cocone_phi` and `flat_phi` and runs Tight Cocone
  with its constants, so the driver takes none of them and the port's A/B runs with the constants
  (its defaults).
- **Goldens:** for each case, in `src/cvc/tests/data/volrover-goldens/supersecondary/`:
  - `<case>.sss.txt`: every segment (volume, cells, maxima), the triangulation's vertices, the
    facets `write_wt` writes (the watertight surface) and `write_smax` writes for each segment, and
    Tight Cocone's marking; `supersecondary_driver.cpp` gives the format. The legacy writers still
    write `seg.surf` and `seg_NN_seg.off` / `.rawc` in the scratch directory; `<case>.json` lists
    them;
  - `<case>.json`: the counts, the volrover commit, the platform and the SHA-256.

  `--check` compares a remade `.sss.txt` by content: the facets as sets of corner coordinates (the
  legacy writers face them either way), volumes to within 1e-9. `1grl`, which the legacy does not
  repeat (below), it compares within the spread seen.

| Case | Input | Parameters | What it covers |
|---|---|---|---|
| `dumbbell` | `skeleton/dumbbell` | 1.2, 10 | two balls and a neck: the balls the two largest segments |
| `capsule` | `skeleton/capsule` | 1.2, 10 | one capsule |
| `helices_and_sheet` | `secondary/helices_and_sheet` | 1.2, 10 | three capsules of a helix's radius beside a slab of a sheet's thickness |
| `helices_and_sheet_legacy_defaults` | `secondary/helices_and_sheet` | 0.09, 30 | the legacy Parameters' defaults: the merge ratio, squared again, merges nothing |
| `1grl` | `secondary/1grl` | 1.2, 10 | PDB 1GRL's surface at a 2 Å map's resolution |
| `noisy_sphere_robust` | `tightcocone/noisy_sphere` | robust, 1/16, 1.2, 10 | Robust Cocone first |

The 1.2 and 10 are VolumeRover2's dialog's merge ratio and segment count, the port's defaults.

`super_secondary_test` compares the port with these goldens at two levels:
- **after Tight Cocone** (`MatchesTheLegacyLibraryAfterTightCocone`): given the legacy marking
  (`../../src/cvc/geometry/super_secondary/super_secondary_marked.h`), the port's own stages make
  the same surface, and on `dumbbell`, `capsule` and both `helices_and_sheet` cases every segment
  with the same cells and maxima, volumes to 1e-12, and every written segment's facets. On `1grl`
  the largest segments merge 140 and more maxima, and `club_segment` compares a merged segment by
  its larger maximum, so which neighbours merge depends on the order it meets their facets in
  (CGAL's cell order in the legacy, tet_complex's in the port): the same 29,897 segmented cells,
  1,092 maxima and volume, in 206 segments to the legacy's 201;
- **end to end** (`MatchesTheLegacyLibrary`): on the four small cases the port's Tight Cocone marks
  the legacy's cells, and the surface and segments are the legacy's. On `1grl` the surfaces differ
  by 8 triangles of 19,170 and the segmented volume by 0.02% (214 segments to 201).

**The legacy robust mode measures its big balls from unset points.** `surfaceReconstruction` calls
`robust_cocone` right after inserting the points (`supersecondary_structures.cpp:273`), and
computes the cells' Voronoi vertices only after it (`initialize` and
`compute_voronoi_vertex_and_cell_radius` at 315); TightCocone computes them first
(`tight_cocone.cpp:643-652`). Robust Cocone's `compute_cell_radius` reads each cell's Voronoi
vertex, so it marks big balls from unset points and keeps other points. On `noisy_sphere_robust`
its surface has 1,780 triangles; the port runs Robust Cocone as Tight Cocone does and makes Tight
Cocone's robust surface, 3,486 triangles (V1's golden for the same input). `super_secondary_test`
prints the legacy's numbers for that case and compares it with nothing.

**The legacy does not repeat itself on `1grl`.** Four runs of one Windows build on the same input
made two Tight Cocone markings: the committed golden's (35,592 outside cells, a surface of 19,170
facets, 201 segments) once, and three times another (35,667 outside cells, 19,166 facets, of which
284 are not in the committed surface). From that second marking Windows merged 186 segments and
CI's Linux check 187: the same 29,867 cells and 1,078 maxima, grouped differently because
`club_segment` depends on the order it meets facets in. The cause is not found: not `HUGE` (186
segments with 1000000, +infinity and MSVC's own) and not medax's unpatched assertions (their
writes do not change from run to run). `--check` compares `1grl` within that spread, with margin
(`SSS_UNREPEATABLE` and `SSS_SPREAD` in `make_goldens.py`): as many segments to 10%, the segmented
cells to 1%, their maxima to 5% and their volume to 0.1%, and the surface's facets and the outside
cells differing in at most 5% of the committed ones. The committed golden stays: its marking is
the closer to the port's (8 surface triangles apart), and `super_secondary_test`'s numbers above
are against it. The port's 214 segments are 15% and 14% more than the other marking's 186 and 187,
outside the end-to-end test's 10%. The five small cases repeat exactly, run to run and on both
platforms.

**Platforms:** the goldens were made on Windows with MSVC 2022 and CGAL 6.0.1. CI's check on
ubuntu-24.04 with GCC makes the same files for the five small cases and, for `1grl`, the second
marking's 187 segments (transfix/libcvc#1759's run).

## LevelSet

LevelSet is volrover's three level-set segmentations (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md
§2.4, V6): `src/MSLevelSet` (Tools > MSLevelSet, two phases), `src/HigherOrderSegmentation`
(HOLevelSet) and `src/MultiphaseSegmentation`, all by O. Sharma. It needs no CGAL
(`--libs levelset` builds it alone), and no CUDA: the legacy runs on a GPU, and each library keeps a
CPU path beside its kernels.

- **What is built:** the libraries' own sources, from copies patched in the build tree (a patch that
  does not apply fails the configure): `levelset_legacy`, their CPU paths, which make the goldens;
  and `levelset_legacy_gpu`, their kernels run one thread after another, for comparing the two by
  hand. Both without FMA contraction, as the port is.
- **What is shimmed:** `shim-levelset/`, the parts of CUDA 2's headers the sources use
  (`cuda_cpu.h`: arrays, textures, vector types, the thread indices) on the CPU.
- **Inputs:** `inputs/levelset/phantom.u8`, 30 x 30 x 30 bytes: shapes of three intensities in noise;
  `inputs/levelset/<case>.json`, the parameters. `make_inputs.py --only levelset` wrote them.
- **Goldens:** for each case, in `src/cvc/tests/data/volrover-goldens/levelset/`:
  - `<case>.f32`: the level-set functions one after another, float32 little-endian, x fastest;
  - `<case>.json`: the parameters, each function's voxels inside, the volrover commit, the platform
    and the SHA-256.

| Case | Parameters | What it covers |
|---|---|---|
| `two_phase` | 12 iterations | MSLevelSet with its dialog's pulls |
| `two_phase_pulls` | 8 iterations, mu 100, nu 40, lambda 1.5 and 0.75, epsilon 1.5, delta_t 0.02 | each of its parameters off its default |
| `higher_order` | 12 iterations | the cubic-spline curvature |
| `multiphase_2` | 2 functions, 12 iterations | four phases |
| `multiphase_3` | 3 functions, 4 iterations | eight phases |

All five start from balls of radius 4 (band 2, gap 3), which fit the small phantom.

`level_set_test` (`LevelSetLegacy.TheFunctionsAreVolumeRovers`) runs the port with
`volrover_quirks` on every case. Built by the same compiler the two are equal **bit for bit**. The
one call that another C library rounds differently is `atanf`, in every voxel's side. A last bit
there moves every function a little each step, within 1e-4 voxel, but for `higher_order`: with a
quarter to a half of the calls moved by a last bit, about 120 of its 27,000 voxels moved further,
the worst by 0.16. So the test and `--check` ask that at most one voxel in a hundred is more than
1e-2 away, none a whole voxel, and that no voxel changes sides unless it is that close to 0.

The kernels give `two_phase`'s functions bit for bit too. `higher_order`'s give other values than
its own CPU path (4.7 voxels apart at the worst after one step) though the two end with the same
voxels inside; the port follows the CPU path.

**Platforms:** the goldens were made on Windows with MSVC 2022.

## HLevelSet

HLevelSet is `src/HLevelSet`, VolumeRover2's Tools > HLS Surface: Xu and Li's higher-order level
set surface through a point cloud, as a volume (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4,
V4). It needs no CGAL (`--libs hls` builds it alone). The atoms method is TexMol's copy, whose
goldens are tools/texmol-goldens' (its HLevelSet section); volrover's older copy of it was called
by nothing.

- **What is built:** `HLevelSet_Recon2.cpp` as it is, the points method's two entries:
  `getHigherOrderLevelSetSurface_Xu_Li` (the dialog's: the grid from Max Dim and Edge Length) and
  `getHigherOrderLevelSetSurface_Xu_Li_N` (MMHLS's multi-domain scheme: the box and size given).
  It is built without FMA contraction (`/fp:precise`, `-ffp-contract=off`), as the port is.
- **What is shimmed:** `shim-hls/VolMagick/VolMagick.h`, the `Volume` the method fills (floats, x
  fastest; it includes `<cstring>` for the legacy's `memcpy`, which MSVC's headers bring in and
  libstdc++'s do not), and `shim-hls/boost/tuple/tuple.hpp`, `std::tuple` for the `boost::tuple`
  it returns.
- **The driver:** `hls_driver.cpp` replaces the global `operator new` with zeroed blocks four times
  the size asked: the legacy writes its shell list past the output array when more than a third of
  the grid lies on the shell (`InitialData_Scatter`), and its prefilter reads past the distance
  array when the grid's x and z sizes differ (`ConvertToInterpolationCoefficients_3D` bounds its z
  taps by the x size and its x taps by the z size). Inside the padding both stay in memory that is
  the same every run, so the goldens repeat themselves.
- **Inputs:** `inputs/hls/<case>.json` names the points (`input`: another library's committed
  `.pts`, or `hls/<case>.pts`) and the parameters. `make_inputs.py --only hls` wrote them.
- **Goldens:** for each case, in `src/cvc/tests/data/volrover-goldens/hls/`:
  - `<case>.f32`: the level-set function, float32 little-endian, x fastest;
  - `<case>.grid.txt`: its dims and box (`%.9g`), and for the multi-domain scheme the isovalue;
  - `<case>.json`: the parameters, the dims and box, the volrover commit, the platform and the
    SHA-256.

  `--check` compares the grid exactly and the field and isovalue to within 1e-5.

| Case | Points | Parameters | What it covers |
|---|---|---|---|
| `sphere` | 1,257 | dialog, 2 iterations, edge 0.8, max dim 40 | a sphere of radius 8: a cube grid |
| `ellipsoid` | 1,257 | dialog, 1 iteration, edge 0.6, max dim 48 | an ellipsoid off the origin: x and z sizes that differ (48 x 43 x 48), so the prefilter's legacy bounds matter |
| `1grl` | 2,609 | dialog, 1 iteration, edge 1.5, max dim 40 | PDB 1GRL's surface (PocketTunnel's input) |
| `torus_md` | 768 | multi_domain, 4 iterations, edge 0.5, box ±6 x ±6 x ±2.4, 31 x 31 x 13 | the skeleton's torus on a given grid: MMHLS's scheme and its isovalue |

The skeleton's torus through the dialog scheme is not a case: it is flatter than the dialog's
padding (Find_Box_Dim's box came out negative and the legacy wrote out of bounds). The port raises
`hls_surface_error` for it ("too little for the grid's padding"), which `hls_surface_test` checks.

`hls_surface_test` (`HlsSurfaceLegacy.ThePointsMethodIsVolumeRovers`) runs the port with
`volrover_quirks` (the legacy's prefilter bounds) on every case: **bit for bit** on every platform,
the field and the isovalue. The arithmetic is the legacy's, in float. Its one libm call that can
round is the prefilter's `pow(d, p)` with `p = 2`: an optimizing GCC or Clang compiles it as the
float square, rounded once, while MSVC (and GCC at `-O0`) call `powf`, which can round a last bit
differently; the sphere's two flow steps carry that to 1.8e-5 (17,893 of 64,000 points). The port
writes the square, so it is the optimized build's on every compiler.

**Platforms:** the goldens are CI's, made on ubuntu-24.04 with GCC and glibc by the check's job
(its `volrover-goldens` artifact), the legacy built `Release`. Made on Windows with MSVC 2022
(`/fp:precise`), the legacy's `powf` puts the sphere the 1.8e-5 above off them, past `--check`'s
1e-5, so `--check` on Windows reports it; the port matches them there too.
