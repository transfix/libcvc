/*
  Copyright (c) The Technical University of Denmark (MSLevelSet, HigherOrderSegmentation and
  MultiphaseSegmentation; author: Ojaswa Sharma)
  Copyright 2011, 2027 The University of Texas at Austin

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

// cvc::level_set_segmentation: VolumeRover2's three level-set segmentations (Tools > MSLevelSet,
// HOLevelSet and MultiPhase Segmentation) as one family with one parameter table and a mode, ported
// from Ojaswa Sharma's CUDA libraries (LGPL-2.1; transfix/volrover src/MSLevelSet,
// src/HigherOrderSegmentation, src/MultiphaseSegmentation) per
// docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V6. It runs on the CPU, so it works in every
// host, the browser included.
//
// The method is Chan and Vese's: a volume is split where its two sides differ most in their mean
// intensity, with a boundary kept short. The intensities are scaled to [0, 255]. A level-set
// function phi starts as a lattice of small balls (phi > 0 inside), and each of `iterations` steps
//   - brings phi back towards a signed distance (`reinit_iterations` upwind sweeps),
//   - takes the mean intensity of each side (or of each phase),
//   - moves phi by delta_t * delta(phi) * (mu * curvature + the sides' pull), delta being
//     (epsilon / pi) / (epsilon^2 + phi^2).
//
// The modes:
//   - two_phase (MSLevelSet): one function, the curvature by finite differences. The pull is
//     -nu - lambda1 (I - c1)^2 + lambda2 (I - c2)^2;
//   - higher_order (HigherOrderSegmentation): the same with the curvature taken from phi's cubic
//     B-spline, smoother and slower;
//   - multiphase (MultiphaseSegmentation): `functions` functions split the volume into
//     2^functions phases at once (Vese and Chan), each pulled to its own mean. nu, lambda1 and
//     lambda2 are not read.
//
// The result is a label volume (a voxel's phase: 0 or 1, or the functions' signs as bits, function
// 0 the highest), the level-set functions themselves, whose zero level is the boundary, and each
// phase's voxels and mean intensity. A labels volume of the steps so far is there to draw while
// it runs (live_labels).
//
// What changed from the legacy code:
//   - no CUDA. The legacy ran its sweeps on subvolumes that fit the card (subvolDim, and a thread
//     block size for each kernel); here a unit of work is a line of the grid, so those parameters
//     are gone, with the ones its kernels never read (the median's, DTWidth, BBoxOffset, the
//     super-ellipsoid's, the choice of starting interface). The kernels can come back as an option
//     with this as their A/B (the roadmap says how);
//   - multiphase follows the legacy's CPU path (multiPhasePDEUpdate, which its GPU run used for the
//     volume's faces only). The GPU kernel, used everywhere else, adds the phases' pull where the
//     CPU path subtracts it, weights it by the opposite sides, and reads the means with their bits
//     in the other order, so its functions move away from the boundaries;
//   - a mean is summed in double: the legacy summed up to the whole volume in one float, which
//     stops counting at 2^24 voxels;
//   - the grid's faces: the legacy's sweeps left the outermost voxels of one of their two buffers
//     as they were (uninitialised at first) and read them as neighbours, its curvature there took
//     the right-hand difference along the face as 0, and multiphase started only its first
//     function's faces as outside (the others' were uninitialised). Here every function's faces
//     start outside, and a face voxel is updated like any other, its missing neighbours taken as
//     itself (higher_order's spline has coefficients of 0 past the faces, as the legacy's had);
//   - the intensities are scaled in double, so a range far from 0 keeps its contrast;
//   - a voxel at exactly 0 with a flat neighbourhood made the legacy's sweep divide 0 by 0;
//     here it stays 0;
//   - the functions are re-initialised once more at the end, so their isosurface at 0 is smooth:
//     the last step alone leaves values of hundreds either side of it;
//   - multiphase's starting balls are jittered by a generator of the run's own (`seed`), not by the
//     process's drand48;
//   - the input is checked (a value that is not finite, a volume with no contrast, one with no
//     room for a starting ball), nothing is printed, and no file is written: the legacy wrote
//     tmp/*Phi.rawiv beside its input (CVCMainWindow.cpp:2896-2905).
// `volrover_quirks` keeps the legacy's sums, faces and last step, for the A/B against it
// (tools/volrover-goldens).
//
// Resumable (docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.9): level_set_stepper runs a line of
// the grid a unit; level_set_segmentation() is the stepper at budget 0 and level_set_job() its
// result_job. The arithmetic is the legacy's, in float (built without FMA contraction).

#ifndef CVC_VOLUME_LEVEL_SET_H
#define CVC_VOLUME_LEVEL_SET_H

#include <cstddef>
#include <cstdint>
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

// What is wrong with a level-set run's input or parameters: the message says what.
class level_set_error : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

enum class level_set_mode {
  two_phase,    // VolumeRover2's MSLevelSet Segmentation
  higher_order, // its HOLevelSet Segmentation
  multiphase,   // its MultiPhase Segmentation
};
#ifndef SWIG
BOOST_DESCRIBE_ENUM(level_set_mode, two_phase, higher_order, multiphase)
#endif
const char *to_string(level_set_mode m);

// The defaults are VolumeRover2's dialogs' (CVCMainWindow.cpp:2813-2825) and, for the start, the
// constants its constructor set (levelset3D.cu:66-73), which no dialog showed. A param_table
// (cvc/volume/level_set_params.h) gives the state keys, the `cvc levelset` flags, the DSL dict
// segment.level-set takes and pycvc's keywords.
struct level_set_params {
  level_set_mode mode = level_set_mode::two_phase;
  int iterations = 15;  // the dialogs' Maximum solver iterations; 0 keeps the starting balls
  double mu = 32.5125;  // the curvature's weight: larger gives smoother, fewer pieces
  double nu = 0.0;      // two_phase, higher_order: a steady shrinking (> 0) or growing (< 0)
  double lambda1 = 1.0; // two_phase, higher_order: the inside's pull
  double lambda2 = 1.0; // two_phase, higher_order: the outside's pull
  double epsilon = 1.0; // the width, in voxels, of the band a step moves
  double delta_t = 0.01;
  int functions = 3; // multiphase: the functions, for 2^functions phases
  // The upwind sweeps of each re-initialisation (the legacy's 8, which it made the odd 9).
  int reinit_iterations = 9;
  // The starting balls: their radius, the band around each that is not yet "far" (phi falls to
  // -init_band there), and the gap between bands, in voxels. A volume must hold at least one:
  // 2 (init_radius + init_band) + init_gap voxels along each side.
  int init_radius = 10;
  int init_band = 5;
  int init_gap = 5;
  int seed = 0;                 // multiphase: of the starting balls' jitter (within the gap)
  bool volrover_quirks = false; // the legacy's sums, faces and last step (see above)
};

struct level_set_result {
  explicit level_set_result(app &ctx) : labels(ctx, dimension(1, 1, 1), UChar) {}
  // Each voxel's phase (UChar): two_phase and higher_order 1 inside (phi >= 0) and 0 outside;
  // multiphase 0 .. 2^functions - 1. The input's box.
  volume labels;
  // The level-set functions (Float), positive inside and 0 at the boundary: one, or `functions` of
  // them. They are not distances: by the boundary they rise by a few a voxel (reinit_iterations
  // near 100 brings that to about 1).
  std::vector<volume> fields;
  // Per phase: its voxels, and their mean intensity in the input's own units (0 for an empty one).
  std::vector<std::size_t> counts;
  std::vector<double> means;
  level_set_mode mode = level_set_mode::two_phase;
  int iterations = 0;
  // The voxels the last step moved to another phase: near 0 when the run has settled.
  std::size_t changed = 0;
};

// Segment `v`. Throws level_set_error for parameters that are not valid, a value that is not
// finite, a volume of one value, or one too small for a starting ball; std::bad_alloc for one too
// large (a run needs about 4 + 8 bytes a voxel for each function, 4 more in higher_order, and while
// it makes the result another 4 for each function and 2 for the labels).
level_set_result level_set_segmentation(app &ctx, const volume &v,
                                        const level_set_params &params = {});

// level_set_segmentation, a slice at a time (§1.9). Phases: "checking" and "normalising" (a line of
// the grid along x a unit), "starting" (the balls), then a step's "reinitialising", "averaging",
// "spline" (higher_order: a line along z, y and x), "evolving" and "labelling", and "output". A
// failure is a level_set_error from step(), rethrown by later steps and take(). cancel() and
// live_labels() are the thread-safe members: after cancel() the step running (or the next) ends the
// stepper with no result. It may move between threads between steps.
class level_set_stepper {
public:
  level_set_stepper(app &ctx, const volume &v, level_set_params params = {});
  ~level_set_stepper();
  level_set_stepper(level_set_stepper &&) noexcept;
  level_set_stepper &operator=(level_set_stepper &&) noexcept;

  bool step(std::size_t budget); // true once done; budget 0 runs to the end
  bool done() const;
  const char *phase() const; // as listed above, "done", or "failed"
  double progress() const;   // in [0, 1], monotone; 1 once done
  std::string status() const;
  void cancel();
  std::size_t units() const; // the units done so far
  // The labels after the last whole step (as level_set_result::labels), to draw while it runs:
  // a new volume each step, null before the starting balls' and after take(). Thread-safe.
  std::shared_ptr<const volume> live_labels() const;
  level_set_result take(); // once done; moved out, so call it once

private:
  struct impl;
  struct shared; // cancel() and the live labels: kept apart from impl, which take() frees
  std::unique_ptr<impl> _impl;
  std::shared_ptr<shared> _shared;
};

std::unique_ptr<result_job<level_set_result>> level_set_job(app &ctx, const volume &v,
                                                            level_set_params params = {});

} // namespace cvc

#endif // CVC_VOLUME_LEVEL_SET_H
