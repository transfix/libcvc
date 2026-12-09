/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// curation.compute, cvc::surface_curation in the DSL (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md
// §2.4, V2; VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.6), in the three forms cvc/core/job_intrinsics.h
// gives every port's op:
//
//   (curation.compute g [params])        the result: the calling process waits on the job
//   (curation.compute-async g [params])  a future of it
//   (curation.compute-start g [params] target)
//                                        the task's pid at once; the task publishes the node keys
//                                        under `target` and writes the result to `target.result`.
//                                        The form for Ariadne actions.
//
// `g` is a cvc::geometry: a data object holding one, or a state path naming the node whose data
// channel does, such as a dataset's "data.surface.geometry" (only its points are read, as the
// legacy library used them). `params` is a dict of surface_curation_params' fields
// (cvc/geometry/surface_curation_params.h: "merge_ratio", "pockets", "tunnels", "cocone_phi", ...),
// or nil for the defaults; (params.defaults "curation.compute") lists them. The result is a dict:
//   "surface"                       a data object holding the curated surface's cvc::geometry, a
//                                   new one (the input is not changed); (data-put NAME "curated"
//                                   surface) makes it a dataset output the scene draws
//   "triangles", "surface_points"   its size
//   "pockets", "tunnels", "voids"   the features of each kind outside Tight Cocone's surface
//   "filled", "kept"                of them, those filled and those left open
//   "points", "duplicates", "cells", "inside_cells", "filled_cells"
//                                   surface_curation_result's counts
//   "features"                      a list of dicts, one per feature, the largest first: "kind"
//                                   ("pocket", "tunnel" or "void"), "mouths", "volume", "cells",
//                                   "maxima", "kept" (#t or #f)
//   "warnings"                      a list of strings
// A failure (too few points, all in one plane, a bad parameter) raises at the call.

#ifndef CVC_GEOMETRY_SURFACE_CURATION_INTRINSICS_H
#define CVC_GEOMETRY_SURFACE_CURATION_INTRINSICS_H

#include <cvc/core/job_intrinsics.h>
#include <cvc/core/sliced_task.h>
#include <memory>

namespace cvc {
class app;
namespace state_exec {
struct intrinsics_context;
}

// The op, for a host that registers ops itself.
job_op surface_curation_op(sliced_threading threading = sliced_threading::automatic);

// curation.compute's three forms, and job.cancel and params.*, in `env`.
void register_surface_curation_intrinsics(state_exec::environment_ptr env,
                                          state_exec::intrinsics_context &ictx, cvc::app &app);

// The same for every program lane of `app`'s Ariadne documents: a provider registered on the app
// under the key "cvc.curation" (registering again replaces it). register_cvcgl_extensions calls
// it.
void install_surface_curation_intrinsics(cvc::app &app);

} // namespace cvc

#endif // CVC_GEOMETRY_SURFACE_CURATION_INTRINSICS_H
