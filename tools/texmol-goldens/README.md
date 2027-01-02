# texmol-goldens: TexMol's outputs, for cvc::mol's parity tests

Each TexMol library port is checked against its TexMol original
(docs/roadmap/TEXMOL-F2DOCK-ARISRV-ROADMAP.md §1 item 5), as the VolumeRover ports are against the
legacy VolumeRover (`tools/volrover-goldens`). This directory makes those outputs reproducibly:

1. `make_goldens.py` fetches transfix/TexMol at the commit in `texmol.sha`. It is a shallow, sparse
   checkout of just the directories the parser and GOABlur need.
2. It builds `blur_legacy` with this directory's `CMakeLists.txt`. That build is never part of
   libcvc's.
3. It runs it on PDB entry 1GRL (`examples/data/molecules/1grl.pdb`) for each case.
4. It writes the goldens to `src/cvc/tests/data/texmol-goldens/blur/`, where `blur_test` reads
   them.

TexMol's libraries are UT LGPL-2.1, as libcvc is. Nothing built here is linked into libcvc, cvcGL
or pycvc, and nothing here is installed or packaged.

```bash
python3 tools/texmol-goldens/make_goldens.py            # write the goldens
python3 tools/texmol-goldens/make_goldens.py --check    # make them again and compare
```

You need git, cmake, a C++ compiler and Python 3.8 or later. Ninja is used when it is on PATH.
`--work DIR` says where the checkout and the build go (default: the system temp directory).
`--texmol DIR` uses an existing checkout instead of fetching one.

CI's `texmol goldens` job runs `--check` on Linux whenever this directory, the goldens or the
molecules (`examples/data/molecules`) change. When the check fails, it uploads the goldens it made
(blur, parser, ses, f2d and skin).

## The parser and GOABlur

- **What is built:** TexMol's PDBParser (all of it), the pieces it includes (Utility, UsefulMath,
  ByteOrder, ColorManager, SimpleVolumeData) and Blurmaps' `GOABlur.cpp`, as they are at the
  pinned commit, with their warnings off and no floating-point contraction.
  `blur_driver.cpp` stands in for `BlurMapsDataManager::getBlurredVolume`, the resolution entry.
  It parses the file (`parserPDBtoGOA::parsePDBModels`), flattens it (`FlattenGOA`), sizes the grid
  as getBlurredVolume does (extent / resolution + 3 points), and calls
  `GOABlur::generateBlurmap` for the electron density with van der Waals radii and no colour.
- **What is shimmed:** `shim/` replaces two headers.
  - `Blurmaps/BlurMapsDataManager.h`: the real one pulls in most of TexMol, and GOABlur uses only
    its `getBoundingBox`. `CMakeLists.txt` copies that function's text, as it is, out of
    `BlurMapsDataManager.cpp` into the build tree.
  - `cvc/endians.h`, libcvc 3.x's, of which ByteOrder uses one function.
- **Cases:** `1grl_r1.5`, TexMol's default blobbiness (-2.3442) at 1.5 Å, and `1grl_coarse`, a
  low-resolution map (blobbiness -0.5 at 2 Å), the kind the skeleton demo uses.
- **Goldens:**
  - `1grl.atoms.txt`: the atoms TexMol's parser read, in its order (`x y z radius`, `%.9g`). It is
    the same for both cases.
  - `<case>.f32`: the density, float32 little-endian, x fastest.
  - `<case>.grid.txt`: the grid's dims, then its box's min and max.
  - `<case>.json`: the case, the TexMol commit, the platform and the files' SHA-256.
- **What `blur_test` checks:**
  - The atoms and radii are TexMol's, read with `unknown_radius` 1.0. TexMol gave an atom missing
    from its table its occupancy as its radius, and every 1GRL atom has occupancy 1.00.
  - The atoms come in a different order. TexMol's group tree keeps a sheet's strands together, so
    1GRL's residues 48-50 follow 38-40.
  - The grid and its box are TexMol's.
  - The densities match to 1e-5 relative. Most voxels match bit for bit; the rest are the same float
    sums taken in TexMol's order. `--check` uses the same tolerance, so another compiler's rounding
    passes.

## The other densities, a box, and a PQR's charges and colours (T1 part 2)

- **What is run:** `blur_legacy` with a function (`atom_hydro`, `residue_hydro`, `charge`: GOABlur's
  PER_ATOM_HYDROPHOBICITY, PER_RESIDUE_HYDROPHOBICITY, ELECTROSTATIC_POTENTIAL), with `--box`
  (`generateBlurmap`'s overload with bbmin and bbmax), or on a PQR file. A PQR is read by the
  driver itself, each atom made with the file's radius and charge as GOAFileTypes' reader would
  (`GroupOfAtoms::addAtom` for an atom off the table), and blurred by `generateBlurmap2`, which
  takes the atoms in file order. `--colors` colours atom i (67 i + 13, 131 i + 7, 29 i + 101) mod
  256 with alpha 255 and blurs with colour.
- **Cases:** `1grl_atom_hydro`, `1grl_residue_hydro`, `1grl_charge` (the table's charges) and
  `1grl_box` (the box -20 -20 -60 to 30 30 0, which cuts the molecule), all at 2 Å; `1pnx_n_charge`
  and `1pnx_n_colors` at 1.5 Å on `examples/data/molecules/1pnx_n.pqr`, chain N of the ribosome
  1PNX as PDB2PQR wrote it.
- **Goldens:** as above, with `1pnx_n.atoms.txt` for the PQR's atoms and `1pnx_n_colors.rgb`, the
  colours (red, green, blue a byte each per grid point, x fastest).
- **What `blur_test` checks:**
  - Each matches bit for bit with MSVC, which made the goldens: the 1GRL cases blur the atoms in
    TexMol's order (the group tree walked by `cvc::mol::flatten_atoms`), so the sums are TexMol's,
    and the PQR is in file order on both sides. Elsewhere it allows another libm's exp(): every
    voxel within 1e-5 of the largest magnitude, nine in ten bit for bit, and the colours at all
    but 0.1% of the points (`--check` too).
  - A hydrophobicity comes from the residue-atom table, so an atom off it (a PQR's, or a ligand's)
    carries none; a charge's blob reaches 1 / (80 cutoff) Å whatever the atom.
  - A grid point's colour is the atom's giving it the most there.

## The solvent-excluded surface's field (T1 part 2)

- **What is built:** `ses_legacy` (`ses_driver.cpp`), TexMol's PDBParser with Blurmaps'
  `SkinRegion2.cpp` and SphericalPatchIntersections' `SphericalPatch.cpp` (GOABlur.cpp for the
  `getTime` SkinRegion2 calls), as at the pinned sha. It runs `SkinRegion2::getSkinRegion` on 1GRL
  with van der Waals radii and no colour: the field TexMol's "adaptive grid" molecular surface
  isocontours at the probe radius.
- **Case:** `1grl_ses48`, a 48^3 grid, probe 1.4 Å, depth 3 (TexMol's defaults).
- **Goldens:** `src/cvc/tests/data/texmol-goldens/ses/1grl_ses48.f32` (the field, float32
  little-endian, x fastest), `.grid.txt` and `.json`. `--check` compares the grid exactly and the
  field to 1e-5 relative.
- **What `ses_test` checks:**
  - With `texmol_quirks` and the atoms in TexMol's order, the field is TexMol's bit for bit
    (all 110,592 points, MSVC).
  - Without the quirks (SphericalPatch's z faces tested, an edge's second crossing kept, the
    centre test on all three axes, no division by zero over a face circle's centre), 151 points
    come out nearer the SAS and none further.

## F2Dock's input file (T1 part 2)

- **What is built:** `f2d_legacy` (`f2d_driver.cpp`), TexMol's PQR reader (GOAFileTypes'
  `GOALoader`) and Blurmaps' `F2dGenerator.cpp` with DPG's point grid, as at the pinned sha. DPG's
  cuckoo hashing draws its multipliers from `rand()`, which gives 15 bits with MSVC and 31 with
  glibc. With 15 the rehashing recurses until the stack overflows, so on MSVC `msvc_rand31.h` is
  forced into `cuckoo.cc` to give 31 bits. Which multipliers are drawn doesn't change what the
  generator writes.
- **Case:** chain N of 1PNX (`examples/data/molecules/1pnx_n.pqr`) with points made from it by a
  fixed rule (`points_for_f2d`: every atom but each third is an interior point at its centre; each
  tenth atom also gives a skin point 2.5 Å along x), for the receptor and the ligand, skin atoms of
  radius 1.1 Å.
- **Goldens:** `src/cvc/tests/data/texmol-goldens/f2d/`: `1pnx_n.xyz` (the points),
  `1pnx_n_receptor.f2d` and `1pnx_n_ligand.f2d`, the `_f2d.pqr` F2DGenerator wrote beside each,
  and `1pnx_n.json`. `--check` compares them byte for byte (line endings aside: TexMol opened them
  in text mode).
- **What `f2d_test` checks:** for both roles, `cvc::mol::make_f2d`'s records, written by libcvc's
  `.f2d` writer (`cvc/mol/f2d_io.h`), are TexMol's file byte for byte, and each record's chain is
  the one in the PQR TexMol wrote beside it. libcvc writes that PQR with its own molecule writer
  (`write_molecule`), so its layout is PDB2PQR's, not TexMol's.

## The skin points (T1 part 2)

- **What is built:** `skin_legacy` (`skin_driver.cpp`), TexMol's PQR reader (GOAFileTypes'
  `GOALoader`) with Blurmaps' `SkinGenerator.cpp` (and DPG's point grid) and `AtomPopulator.cpp`,
  as at the pinned sha. AtomPopulator shuffles its boundary cells with `rand()`; `skin_rand.h` is
  forced into `AtomPopulator.cpp` alone, so its `rand()` is `cvc::mol::populate_skin`'s draw
  (`std::mt19937` seeded by the case, its top 31 bits, `RAND_MAX` 2^31 - 1). Everything else in
  TexMol keeps its own `rand()`.
- **Cases**, on chain N of 1PNX (`examples/data/molecules/1pnx_n.pqr`):
  - from a surface (SkinGenerator::populate, molsurf's `-populateSASUsingMesh`): `1pnx_n_mesh`
    (probe 1.1, band 0.6, clash 1.1 Å, F2Dock's server's) and `1pnx_n_mesh_wide` (1.4, 0, 2.0).
    The surface is made by a fixed rule (`mesh_for_skin`): for each atom, in file order, a vertex
    at its centre plus its radius times each of 14 directions (the axes, then the cube's corners
    halved), with that direction as its normal. Every product is exact, so a compiler that fuses
    a multiply and an add makes the same surface; `skin_test` makes it the same way.
  - from a grid (AtomPopulator::populateAtomList, probe 1.4 Å): `1pnx_n_grid64` (64^3, seed 1)
    and `1pnx_n_grid_uneven` (56 x 72 x 96, seed 7), grids fine enough that a skin point's window
    reaches the next cells.
- **Goldens:** `src/cvc/tests/data/texmol-goldens/skin/`: `<case>.xyz`, SkinGenerator's own points
  file (the atoms as I lines, then the skin as E lines, `%lf`); `<case>.txt`, the driver's account
  of AtomPopulator's run (dims, box, the boundary cells ascending, then each skin point's cell and
  position in the order it was taken, `%.9g`); and `1pnx_n.json`. `--check` compares them byte for
  byte (line endings aside).
- **What `skin_test` checks:** `cvc::mol::skin_points` gives SkinGenerator's points (the I points
  in file order, the skin within the file's six decimals), and `cvc::mol::populate_skin` gives
  AtomPopulator's box, boundary cells, skin cells in order and skin points, exactly.

## The parser's group tree and torsions

- **What is built:** `parser_legacy` (`parser_driver.cpp`), TexMol's PDBParser alone with the same
  supporting files, run on 1GRL. It prints the group tree `parsePDBModels` builds, depth first,
  one line a group (collection, model, chain, structure, residue), each residue with the phi and
  psi `finalizeParsing` stored, in radians.
- **Golden:** `src/cvc/tests/data/texmol-goldens/parser/1grl.tree.txt`, with `1grl.tree.json`
  (the TexMol commit, the platform and the files' SHA-256). `--check` compares every line exactly
  but the angles, which may differ by 1e-6.
- **What `molecule_groups_test` checks:**
  - `cvc::mol::build_group_tree` gives TexMol's tree line for line, and its walk TexMol's atom order
    (blur's `1grl.atoms.txt`);
  - `cvc::mol::torsions` gives TexMol's phi and psi to 2e-5 wherever TexMol's neighbours are the
    residue's real ones: 874 angles. TexMol took a residue's neighbours from its tree, which puts
    a sheet's strands together, so at 34 angles it measured to another strand; the test checks
    those are the angles to that neighbour. Where an atom is missing (1GRL's C-alpha-only
    stretch), TexMol wrote 0 and `torsions` gives NaN (126 angles).

## HLevelSet's molecular surface (T2)

- **What is built:** `hls_legacy` (`hls_driver.cpp`), TexMol's PDBParser with HLevelSet's
  `HLevelSet_SES.cpp` (and LBIE_lib's `normalspline.cpp`, the B-spline initialisation it links
  against), as at the pinned sha. It runs `getHigherOrderLevelSetSurface` on 1GRL as
  `MainWindow.cpp:1969` calls it: TexMol's HLS molecular surface, whose isosurface at -1.4 is the
  surface (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V4; TexMol's T2). It is built
  without FMA contraction (`/fp:precise`, `-ffp-contract=off`), as the port is.
  `shim/Geometry/Geometry.h` stands in for the Geometry its header names. This copy no longer
  calls the re-initialisation that wrote `output.txt`; the driver runs in a scratch directory and
  the `.json` lists any file it leaves there (none).
- **Case:** `1grl_hls48`, a 48^3 grid, 2 iterations, weight 1e-5 (TexMol's).
- **Goldens:** `src/cvc/tests/data/texmol-goldens/hls/1grl_hls48.f32` (the field, float32
  little-endian, x fastest), `.grid.txt` (dims and box, `%.9g`) and `.json`. The atoms the method
  read are checked to be blur's `1grl.atoms.txt` (GOABlur's order and radii) rather than stored
  again. `--check` compares the grid exactly and the field to 1e-4.
- **What `hls_surface_test` checks** (`HlsSurfaceLegacy`):
  - `cvc::hls_atoms` reads a molecule's atoms in that order, with those radii;
  - `cvc::hls_surface` on the molecule gives TexMol's field bit for bit (all 110,592 points,
    with MSVC and under wasm), and isovalue -1.4; a platform other than the golden's is held to
    1e-4. The box and the radius range start from the first atom, where
    TexMol started them at ±10000 Å and ±10 Å: the same on any molecule within those bounds.

## Pocket's morphological closing (T2)

- **What is built:** `pocket_legacy` (`pocket_driver.cpp`), TexMol's `Pocket.cpp` with the whole
  chain under it: `DistanceTransform` (SignDistanceFunction_v2) for the two distance fields,
  `MultiContour` through `SimpleVolumeDataIsocontourer` for the shell and the pockets, and
  `Geometry`, `GeometryFileTypes` and `VolumeFileTypes` for the files it passes between them.
  libcvc carries copies of the first two, so what this pins is Pocket's own arithmetic and the
  grid those copies run on. `shim-gl/` stands in for the OpenGL its Geometry and Contouring headers
  open (the system's own headers where there are some, a stub otherwise) and carries the
  `MolecularSurface` declaration its unused GOA overload names; nothing built here draws.
- **Cases** (`make_goldens.py`'s `POCKET_CASES`): `ico25_d40_65` (a 25 Å icosphere, 65 points a
  side, closed at TexMol's own 40 Å), `ico25_d4_65` (the same at 4 Å, the port's default) and
  `pair_d4_33` (two 25 Å balls 54 Å apart, a cleft, at 33 points). The surfaces are this script's
  own (`write_surface`, two decimals) and are committed, so both sides read one file.
- **Goldens:** `src/cvc/tests/data/texmol-goldens/pockets/<case>.f32` (Pocket's own field,
  float32 little-endian, x fastest), `.grid.txt` (dims and box), `.counts.txt` (the vertices and
  triangles of the surface, the shell and the pockets), `.json`, and `ico25_d40_65.v1.f32`, the
  distance field the chain starts from, for the one case whose grid the growth rule moves. A 65^3
  field is a megabyte, which is why V1 is kept once (3.4 MiB in all, about 720 KiB once git has
  deflated them -- the fields are whole numbers and compress well). `--check` compares the grid exactly, the
  fields to 1e-4 Å and the counts to 1%.
- **What `pockets_test` checks** (`MolPocketsGoldens`): `cvc::mol::pockets` with
  `texmol_quirks` gives TexMol's grid, its field at every one of the 274,625 points to 1e-4, and
  its vertex and triangle counts for both meshes. Three findings came out of it:
  `DistanceTransform`'s grid growth is live (the 40 Å case gets a box of 2.936 x 50 Å), so the port
  applies it under the quirks too; the legacy chain finds nothing at all on a convex surface -- its
  field tops out at 0, below the 1.5 it is contoured at -- rather than wrapping it, while the cleft
  does give it a surface; and its field holds whole Ångströms only, since `f1 = minimum(f1, f2);`
  in Pocket.cpp resolves to `int minimum(int, int)` (Utility/utility.h:130, in scope through
  `using namespace CVCUtility;`), which truncates both sides towards zero. Every voxel of all three
  field goldens is a whole number; that is what gave it away. `cvc/mol/pockets.h` sets all three
  against the closing the port computes by default.

## Curvatures and colour by function (T6)

- **What is built:** `curvature_legacy` (`curvature_driver.cpp`), TexMol's `Curvatures`
  (`SumOfGaussiansCurvature`, the curvatures of a molecule's sum-of-Gaussians function, which is
  what its ConstructCurvatures dialog ran) and its `ColorSurfaceByFunction`
  (`colorSurfaceByCharge`, both modes), with DPG's point grid for the neighbour lookup mode 1 uses.
  `shim/Blurmaps/BlurMapsDataManager.h` stands in for the data manager the charge header names, as
  it does for `blur_legacy`.
- **Case:** four charged atoms in a `.pqr` and a ball of 162 points 3 Å out in a `.rawn`, both
  written by `write_curvature_input` and committed -- a molecule's own surface is tens of thousands
  of points, and what is pinned here is the arithmetic at a point. blobbiness -2.3442, 32 divisions
  and a function error of 1e-6 are TexMol's own; the reach is 5 Å rather than molsurf's 12.5, since
  at 12.5 every atom is within reach of every point and the average comes out one number everywhere.
  The ball is 3 Å out for the same reason: further than that the charge density falls below what the
  "%lf" the legacy wrote its colours with can carry, and the goldens would be mostly zeros.
- **Goldens:** `src/cvc/tests/data/texmol-goldens/curvature/case.handk.f32` (H and K at each
  point), `.normals.f32` (the level set's normal), `.q0.f32` and `.q1.f32` (the charge density and
  the mean charge within the reach, read back out of the colours the library wrote),
  `.atoms.txt` (the atoms its own loader read, as blur's `1grl.atoms.txt` does for GOABlur),
  `.counts.txt`, `.params.txt` (the blobbiness and the reach it ran under, which the port's
  side reads rather than keeping a second copy of) and `.json`, with `atoms.pqr` and
  `points.rawn`. The principal *directions* it
  solves the shape matrix for are not kept: the port gives k1 and k2 as numbers out of H and K,
  TexMol's glyphs being the one thing that wanted the directions. `--check` compares the curvatures
  and the charges to 1e-5: a charge is read back out of a colour the legacy printed with "%lf" and
  then doubled, so it carries 2e-6 of that rounding before a platform's last digit differs at all.
- **What `surface_function_test` checks** (`MolSurfaceFunctionGoldens`): the port
  gives TexMol's H, K, k1, k2 and normals at every point, and both of its charge values. The
  port's own default cutoff is 1e-3 where the legacy's was 1e-20 in effect, so the A/B runs at the
  legacy's (`cvc/mol/surface_function.h` says why the shipped default differs), and TexMol's
  colouring put a positive charge at blue, which the port leaves to `colormap`. k1 and k2 are
  checked as their sum and their product, not as H -+ sqrt(H^2 - K): on this surface H^2 and K
  agree to four figures, so that square root taken from the goldens' own float32 keeps only three
  of them, while the sum and the product say the same thing without the cancellation.
