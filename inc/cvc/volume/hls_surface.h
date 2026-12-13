/*
  Copyright 2006-2007, 2011, 2026 The University of Texas at Austin

        Authors: Dr. Xu Guo Liang <xuguo@ices.utexas.edu> (HLevelSet)
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// cvc::hls_surface: a higher-order level set (HLS) surface as a volume, Xu and Li's cubic B-spline
// level-set method, ported from HLevelSet (UT LGPL-2.1; transfix/volrover src/HLevelSet and
// transfix/TexMol src/HLevelSet) per docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V4. One
// port serves VolumeRover2's Tools > HLS Surface and TexMol's HLS molecular surface (its T2,
// mol.hls).
//
// Two inputs, each its own legacy method:
//   - points (volrover's HLevelSet_Recon2.cpp, getHigherOrderLevelSetSurface_Xu_Li): a surface
//     through a point cloud. A grid around the points (max_dim points along their longest side),
//     the distance to the points by fast sweeping, a signed distance to a shell `offset` outside
//     them (the outside found by scanning in from the grid's faces), then `iterations` steps of a
//     mean curvature flow pulled towards the points, each followed by a re-initialisation to a
//     distance function (20 upwind ENO Godunov steps). The result is normalised to [0, 1]; the
//     surface through the points is at `isovalue`, the level of -offset;
//   - atoms (TexMol's HLevelSet_SES.cpp, getHigherOrderLevelSetSurface): a solvent-excluded-like
//     surface of atoms. Each atom's sphere grown by a 1.4 Å water probe makes a Gaussian on an
//     n^3 grid over the atoms' padded cube; the sum, scaled, is re-initialised and flowed by
//     `iterations` steps of a weighted mean curvature flow on its cubic B-spline. The result is the
//     level-set function itself, the surface at -1.4 (TexMol's IsoValueofHLS).
//
// The points scheme `multi_domain` is MMHLS's (getHigherOrderLevelSetSurface_Xu_Li_N), which V5
// (multi-domain meshes) builds its per-label volumes on: the grid's box and size are given, the
// flow is weighted and timed differently, and the isovalue is MMHLS's.
//
// What changed from the legacy code:
//   - the file-scope statics (Height, Height0, the 27-point tensors, TotalTime, offset;
//     HLevelSet_Recon2.cpp:139-143) are the stepper's members, and nothing is global;
//   - every grid is on the heap: volrover's copy of the atoms method put three 1M-float arrays on
//     the stack (HLevelSet_SES.cpp:131) for a fixed 65^3 grid;
//   - nothing is printed and no file is written (volrover's copy of the atoms method wrote
//     output.txt from its re-initialisation, which TexMol's copy no longer calls); the volume is
//     returned in memory, where VolumeRover2's dialog computed it and threw it away
//     (CVCMainWindow.cpp:2027, 2056-2072);
//   - the atoms method is TexMol's copy, the newer: its grid size, iterations and weight are
//     parameters. volrover's older copy (fixed 65^3, one iteration, weight 0, re-initialised by
//     the spline gradient, normalised) was called by nothing in volrover;
//   - the points' truncated B-spline prefilter bounds its taps along z by the grid's x size and
//     along x by its z size (HLevelSet_Recon2.cpp, ConvertToInterpolationCoefficients_3D), which
//     drops taps or reads the next row, or past the grid, wherever the two sizes differ. Each axis
//     uses its own size here; `volrover_quirks` keeps the legacy bounds (reads past the grid add
//     nothing). The A/B (tools/volrover-goldens) runs with it;
//   - the voxel list the legacy kept in the output array (three floats a voxel, past its end when
//     more than a third of the grid lay on the shell) is a list of its own;
//   - the shell grows, and the outside is filled, by a breadth-first search, not by rescanning a
//     list or sweeping the grid until nothing changes; the two mark the same voxels;
//   - the spline coefficient passes whose result nothing read are left out;
//   - the atoms' box and radius range start from the first atom, not from +-10000 Å and +-10 Å
//     (HLevelSet_SES.cpp's computeFunction), which only a molecule within those bounds fitted;
//   - inputs are checked: a point cloud flat along an axis, or too thin for the grid's padding,
//     gave the legacy a negative box, and a grid spacing of 69 or more no narrow band at all;
//     here each is an hls_surface_error.
//
// Resumable (docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.9): hls_surface_stepper runs a line
// of the grid (or a point, or an atom) a unit; hls_surface() is the stepper at budget 0 and
// hls_surface_job() its result_job. The arithmetic is the legacy code's, in float, so a result is
// the legacy library's on the same platform (built without FMA contraction, as both sides are).

#ifndef CVC_VOLUME_HLS_SURFACE_H
#define CVC_VOLUME_HLS_SURFACE_H

#include <array>
#include <cstddef>
#include <cvc/core/result_job.h>
#include <cvc/volume/volume.h>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
#ifndef SWIG
#include <boost/describe/enum.hpp>
#endif

namespace cvc {
class app;
class geometry;
namespace mol {
struct molecule;
}

// What is wrong with an HLS surface's input or parameters: the message says what.
class hls_surface_error : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

// How a point cloud's surface is made.
enum class hls_scheme {
  // VolumeRover2's Tools > HLS Surface: the grid from max_dim and edge_length, the flow weighted by
  // 4 edge_length^2 and stepped by at most dx^2, re-initialised after every step.
  dialog,
  // MMHLS's per-label volumes (V5): the grid's box and size given (box, dims), the flow weighted by
  // 0.01 edge_length^2 and stepped by at most dx, re-initialised after every third step, then one
  // more flow step; a narrow band 8 voxels wide; the isovalue's offset shrunk by 0.9 when the
  // function's minimum is the smaller in size.
  multi_domain,
};
#ifndef SWIG
BOOST_DESCRIBE_ENUM(hls_scheme, dialog, multi_domain)
#endif

// The defaults are VolumeRover2's HLS Surface dialog's (CVCMainWindow.cpp:1998-2001: 1 iteration,
// edge length 1, max dim 100; its Dimension field, 128, was never read), and for atoms a 64^3 grid
// and TexMol's weight (MainWindow.cpp:1969 passes 2 iterations and 1e-5). A param_table
// (cvc/volume/hls_surface_params.h) gives the state keys, the `cvc hls` flags, the DSL dict
// hls.surface takes and pycvc's keywords.
struct hls_surface_params {
  // Both inputs: the flow's time steps (the dialog's Iterations, TexMol's nIterations). 0 keeps
  // the initial function.
  int iterations = 1;
  // Points: the points' spacing (the dialog's Edge Length). It sets the grid's padding, the shell's
  // distance outside the points (0.9 of it, at least a voxel) and the flow's weight.
  double edge_length = 1.0;
  // Points, dialog: the grid's points along the cloud's longest side (the dialog's Max Dim).
  int max_dim = 100;
  hls_scheme scheme = hls_scheme::dialog;
  // Points, multi_domain: the grid's box, min x y z then max x y z, and its points along x, y, z.
  std::vector<double> box;
  std::vector<int> dims;
  // Points: bound the prefilter's taps as the legacy code did (see above).
  bool volrover_quirks = false;
  // Atoms: the grid's points along each side of the atoms' padded cube.
  int dim = 64;
  // Atoms: the flow's weight (TexMol's `weight`): how much curvature moves the surface where the
  // atoms' Gaussians are flat.
  double weight = 1e-5;
};

// An atom for the atoms method: its centre and radius (Å). The 1.4 Å probe is added to the radius.
struct hls_atom {
  double x = 0.0, y = 0.0, z = 0.0;
  double radius = 0.0;
};

enum class hls_source { points, atoms };
#ifndef SWIG
BOOST_DESCRIBE_ENUM(hls_source, points, atoms)
#endif
const char *to_string(hls_source s);

struct hls_surface_result {
  // The level-set function, float, x fastest; its box the grid's; larger outside. Points: a signed
  // distance normalised to [0, 1]. Atoms: TexMol's function, near the signed distance to the
  // solvent-accessible surface (each sphere grown by 1.4 Å), so the SES is about 1.4 inside it.
  volume field;
  double isovalue = 0.0; // the surface's level in `field`
  hls_source source = hls_source::points;
  std::size_t inputs = 0; // the points or atoms read
  int iterations = 0;
  // Points: the shell's distance outside the points (after multi_domain's shrink); atoms: 1.4.
  double offset = 0.0;
  // The function's range before the points' normalisation (atoms: the field's range).
  double min_value = 0.0, max_value = 0.0;
  double band = 0.0; // the narrow band's half-width (the legacy Height): the flow works inside it
  double time = 0.0; // the flow's total time (the legacy TotalTime)
};

// The HLS surface of `points` (the points method). Throws hls_surface_error for no points, a
// coordinate that is not finite, a cloud flat or too thin along an axis for the grid's padding,
// parameters that are not valid, or a grid too large to allocate.
hls_surface_result hls_surface(app &ctx, const std::vector<std::array<double, 3>> &points,
                               const hls_surface_params &params = {});
// The same for a geometry's points (only its points are read, as the legacy dialog read them).
hls_surface_result hls_surface(app &ctx, const geometry &g, const hls_surface_params &params = {});
// The HLS surface of `atoms` (the atoms method). Throws hls_surface_error for no atoms, a centre
// or radius that is not finite, a negative radius, or parameters that are not valid.
hls_surface_result hls_surface(app &ctx, const std::vector<hls_atom> &atoms,
                               const hls_surface_params &params = {});
// The same for a molecule's atoms (every atom, at its radius), as TexMol read a GroupOfAtoms.
hls_surface_result hls_surface(app &ctx, const mol::molecule &m,
                               const hls_surface_params &params = {});

// The atoms of a molecule as hls_surface reads them.
std::vector<hls_atom> hls_atoms(const mol::molecule &m);

// hls_surface, a slice at a time (§1.9). Points phases: "checking" (a point a unit), "distance"
// (each point's distances, a point a unit; then a line of the grid a unit), "sweeping" (fast
// sweeping, nine passes of the grid), "sign" (the shell and the outside: scans, a line a unit; the
// shell's growth and the outside's fill, a line's worth (nz) of voxels a unit), "shell distance"
// (a shell voxel a unit),
// "prefilter" (the points' attraction as spline coefficients), "flow" (mean curvature steps),
// "reinitialising" and "output". Atoms phases: "checking" (an atom a unit), "gaussians" (an atom a
// unit), "initial" (a line a unit), "coefficients" (the B-spline prefilter, a line a unit),
// "reinitialising", "flow" and "output". Otherwise a unit is a line of the grid (along z) of the
// pass running. A failure is an hls_surface_error from step() (std::bad_alloc for a grid too
// large), rethrown by later steps and take(). cancel() is the one thread-safe member: the step
// running (or the next) ends the stepper with no result. Not thread-safe otherwise, but it may move
// between threads between steps. Constructing one copies the input.
class hls_surface_stepper {
public:
  hls_surface_stepper(app &ctx, std::vector<std::array<double, 3>> points,
                      hls_surface_params params = {});
  hls_surface_stepper(app &ctx, const geometry &g, hls_surface_params params = {});
  hls_surface_stepper(app &ctx, std::vector<hls_atom> atoms, hls_surface_params params = {});
  hls_surface_stepper(app &ctx, const mol::molecule &m, hls_surface_params params = {});
  ~hls_surface_stepper();
  hls_surface_stepper(hls_surface_stepper &&) noexcept;
  hls_surface_stepper &operator=(hls_surface_stepper &&) noexcept;

  bool step(std::size_t budget); // true once done; budget 0 runs to the end
  bool done() const;
  const char *phase() const; // as listed above, "done", or "failed"
  double progress() const;   // in [0, 1], monotone; 1 once done
  std::string status() const;
  void cancel();
  std::size_t units() const; // the units done so far
  hls_surface_result take(); // once done; moved out, so call it once

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

std::unique_ptr<result_job<hls_surface_result>>
hls_surface_job(app &ctx, std::vector<std::array<double, 3>> points,
                hls_surface_params params = {});
std::unique_ptr<result_job<hls_surface_result>> hls_surface_job(app &ctx, const geometry &g,
                                                                hls_surface_params params = {});
std::unique_ptr<result_job<hls_surface_result>>
hls_surface_job(app &ctx, std::vector<hls_atom> atoms, hls_surface_params params = {});
std::unique_ptr<result_job<hls_surface_result>> hls_surface_job(app &ctx, const mol::molecule &m,
                                                                hls_surface_params params = {});

} // namespace cvc

#endif // CVC_VOLUME_HLS_SURFACE_H
