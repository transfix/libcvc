/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// secondary-structures.compute and secondary-structures.select, cvc::find_secondary_structures and
// cvc::select_secondary_structures in the DSL (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §3,
// T5b; TEXMOL-F2DOCK-ARISRV-ROADMAP.md T5; VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.6), each in the
// three forms cvc/core/job_intrinsics.h gives every port's op:
//
//   (secondary-structures.compute g [params])   the result: the calling process waits on the job
//   (secondary-structures.compute-async g [params])            a future of it
//   (secondary-structures.compute-start g [params] target)     the task's pid at once; the task
//                                               publishes the node keys under `target` and writes
//                                               the result to `target.result`. The form for
//                                               Ariadne actions.
//   (secondary-structures.select skeleton [params]), -async, -start
//                                               stages 5 and 6 again (the helices and sheets) on
//                                               the skeleton a compute kept, with other
//                                               parameters: what the legacy GUI did when a slider
//                                               moved, without the triangulation again
//
// `g` is a cvc::geometry: a data object holding one, or a state path naming the node whose data
// channel does, such as a dataset's "data.surface.geometry" (the vertices its triangles and quads
// use, or all of its points when it has neither). `skeleton` is the "skeleton" a compute returned
// (a data object), or a state path holding it. `params` is a dict of secondary_params' fields
// (cvc/geometry/secondary_structures_params.h: "helix_min_width", "sheet_count", ...), or nil for
// the defaults; (params.defaults "secondary-structures.compute") lists them (select takes the same
// table; it reads only the helix_* and sheet_* fields). Both results are a dict:
//   "helix_geometry"                a data object holding the helices' cylinders (a
//                                   cvc::geometry of triangles, magenta)
//   "sheet_geometry"                ... the sheets' polygons (triangles, a colour per sheet)
//   "skeleton_geometry"             ... every edge of the skeleton graph (lines)
//   "skeleton"                      a data object holding the skeleton graph, for select
//   "helices"                       a list of dicts, the longest first: "start", "end" (lists of
//                                   three numbers, the axis), "length", "radius", "points" (how
//                                   many skeleton points it was fitted to)
//   "sheets"                        a list of dicts, the largest first: "component", "area",
//                                   "polygons"
//   "helix_count", "sheet_count"    their lengths
//   "helix_candidates", "sheet_candidates"   the runs and components long or large enough, before
//                                   the counts
//   "helix_widths", "sheet_widths"  lists of numbers: what the legacy GUI's histograms showed
//   "warnings"                      a list of strings
// (data-put NAME "helices" (get-attr r "helix_geometry")) puts a part in a dataset the scene draws.
// A failure (too few points, all in one plane, a bad parameter) raises at the call.

#ifndef CVC_GEOMETRY_SECONDARY_STRUCTURES_INTRINSICS_H
#define CVC_GEOMETRY_SECONDARY_STRUCTURES_INTRINSICS_H

#include <cvc/core/job_intrinsics.h>
#include <cvc/core/sliced_task.h>
#include <memory>

namespace cvc {
class app;
namespace state_exec {
struct intrinsics_context;
}

// The ops, for a host that registers ops itself.
job_op secondary_structures_op(sliced_threading threading = sliced_threading::automatic);
job_op secondary_select_op(sliced_threading threading = sliced_threading::automatic);

// Both ops' three forms, and job.cancel and params.*, in `env`.
void register_secondary_structures_intrinsics(state_exec::environment_ptr env,
                                              state_exec::intrinsics_context &ictx, cvc::app &app);

// The same for every program lane of `app`'s Ariadne documents: a provider registered on the app
// under the key "cvc.secondary-structures" (registering again replaces it).
// register_cvcgl_extensions calls it.
void install_secondary_structures_intrinsics(cvc::app &app);

} // namespace cvc

#endif // CVC_GEOMETRY_SECONDARY_STRUCTURES_INTRINSICS_H
