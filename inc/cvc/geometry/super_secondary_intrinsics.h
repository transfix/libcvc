/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// super-secondary.compute, cvc::super_secondary_structures in the DSL
// (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V3; VOLROVER-LIBRARY-PORTS-ROADMAP.md
// §1.6), in the three forms cvc/core/job_intrinsics.h gives every port's op:
//
//   (super-secondary.compute g [params])        the result: the calling process waits on the job
//   (super-secondary.compute-async g [params])  a future of it
//   (super-secondary.compute-start g [params] target)
//                                               the task's pid at once; the task publishes the
//                                               node keys under `target` and writes the result to
//                                               `target.result`. The form for Ariadne actions.
//
// `g` is a cvc::geometry: a data object holding one, or a state path naming the node whose data
// channel does, such as a dataset's "data.surface.geometry" (only its points are read, as the
// legacy library read them). `params` is a dict of super_secondary_params' fields
// (cvc/geometry/super_secondary_params.h: "merge_ratio", "segments", "robust", "cocone_phi", ...),
// or nil for the defaults; (params.defaults "super-secondary.compute") lists them. The result is a
// dict:
//   "segments"                      a list of data objects, each holding a shown segment's
//                                   cvc::geometry (its boundary facets in its colour), the largest
//                                   first; (data-put NAME "segment_00" (nth segments 0)) makes one
//                                   a dataset output the scene draws
//   "all"                           a data object holding the shown segments in one geometry, each
//                                   in its colour (their points repeated per segment)
//   "surface"                       a data object holding Tight Cocone's watertight surface
//   "triangles", "surface_points"   the surface's size
//   "count", "shown"                the segments, and those returned as geometries
//   "points", "duplicates", "robust_dropped", "cells", "inside_cells", "segmented_cells"
//                                   super_secondary_result's counts
//   "features"                      a list of dicts, one per segment, the largest first:
//                                   "volume", "cells", "maxima", "shown" (its index in
//                                   "segments", or -1), "color" (a list of r, g, b)
//   "warnings"                      a list of strings
// A failure (too few points, all in one plane, a bad parameter) raises at the call.

#ifndef CVC_GEOMETRY_SUPER_SECONDARY_INTRINSICS_H
#define CVC_GEOMETRY_SUPER_SECONDARY_INTRINSICS_H

#include <cvc/core/job_intrinsics.h>
#include <cvc/core/sliced_task.h>
#include <cvc/geometry/geometry.h>
#include <memory>
#include <vector>

namespace cvc {
class app;
namespace state_exec {
struct intrinsics_context;
}

// The shown segments in one geometry, each in its colour: their points, colours and triangles one
// after another (a point two segments share is in it twice). The DSL result's "all".
geometry super_secondary_all(const std::vector<geometry> &segments);

// The op, for a host that registers ops itself.
job_op super_secondary_op(sliced_threading threading = sliced_threading::automatic);

// super-secondary.compute's three forms, and job.cancel and params.*, in `env`.
void register_super_secondary_intrinsics(state_exec::environment_ptr env,
                                         state_exec::intrinsics_context &ictx, cvc::app &app);

// The same for every program lane of `app`'s Ariadne documents: a provider registered on the app
// under the key "cvc.super-secondary" (registering again replaces it). register_cvcgl_extensions
// calls it.
void install_super_secondary_intrinsics(cvc::app &app);

} // namespace cvc

#endif // CVC_GEOMETRY_SUPER_SECONDARY_INTRINSICS_H
