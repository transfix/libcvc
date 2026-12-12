/*
  Copyright 2026 The University of Texas at Austin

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

// hls.surface, cvc::hls_surface in the DSL (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V4;
// VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.6), in the three forms cvc/core/job_intrinsics.h gives every
// port's op:
//
//   (hls.surface in [params])          the result: the calling process waits on the job
//   (hls.surface-async in [params])    a future of it
//   (hls.surface-start in [params] target)
//                                      the task's pid at once; the task publishes the node keys
//                                      under `target` and writes the result to `target.result`.
//                                      The form for Ariadne actions.
//
// `in` is a cvc::geometry (the points method: only its points are read, as VolumeRover2's dialog
// read them) or a cvc::mol::molecule (the atoms method, every atom at its radius, as TexMol read a
// molecule): a data object holding one, or a state path naming the node whose data channel does,
// such as a dataset's "data.points.geometry" or a molecule's "data.1grl.molecule". mol.hls is the
// same op under TexMol's name (its T2), for molecules. `params` is a dict of hls_surface_params'
// fields (cvc/volume/hls_surface_params.h: "iterations", "edge_length", "max_dim", "scheme",
// "dim", "weight", ...), or nil for the defaults; (params.defaults "hls.surface") lists them. The
// result is a dict:
//   "volume"                        a data object holding the level-set function's cvc::volume;
//                                   (data-put NAME "volume" volume) makes it a dataset whose
//                                   isosurface the scene can draw
//   "isovalue"                      the surface's level in it
//   "source"                        "points" or "atoms"
//   "inputs", "iterations"          the points or atoms read, the flow's steps
//   "dims"                          the grid's size, a list of three
//   "offset", "min", "max", "band", "time"
//                                   hls_surface_result's numbers
// A failure (no points, a cloud too thin for the grid's padding, a bad parameter) raises at the
// call.

#ifndef CVC_VOLUME_HLS_SURFACE_INTRINSICS_H
#define CVC_VOLUME_HLS_SURFACE_INTRINSICS_H

#include <cvc/core/job_intrinsics.h>
#include <cvc/core/sliced_task.h>
#include <memory>

namespace cvc {
class app;
namespace state_exec {
struct intrinsics_context;
}

// The op, for a host that registers ops itself: "hls.surface", or "mol.hls" for TexMol's name.
job_op hls_surface_op(sliced_threading threading = sliced_threading::automatic);
job_op mol_hls_op(sliced_threading threading = sliced_threading::automatic);

// hls.surface's and mol.hls's three forms, and job.cancel and params.*, in `env`.
void register_hls_surface_intrinsics(state_exec::environment_ptr env,
                                     state_exec::intrinsics_context &ictx, cvc::app &app);

// The same for every program lane of `app`'s Ariadne documents: a provider registered on the app
// under the key "cvc.hls" (registering again replaces it). register_cvcgl_extensions calls it.
void install_hls_surface_intrinsics(cvc::app &app);

} // namespace cvc

#endif // CVC_VOLUME_HLS_SURFACE_INTRINSICS_H
