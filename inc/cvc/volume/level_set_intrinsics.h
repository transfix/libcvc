/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// segment.level-set, cvc::level_set_segmentation in the DSL
// (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V6; VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.6),
// in the three forms cvc/core/job_intrinsics.h gives every port's op:
//
//   (segment.level-set in [params])          the result: the calling process waits on the job
//   (segment.level-set-async in [params])    a future of it
//   (segment.level-set-start in [params] target)
//                                      the task's pid at once; the task publishes the node keys
//                                      under `target`, the labels so far at `target.live` (the
//                                      steps' count, the volume on its data channel) and the result
//                                      at `target.result`. The form for Ariadne actions.
//
// `in` is a cvc::volume: a data object holding one, or a state path naming the node whose data
// channel does, such as a dataset's "data.ct.volume". `params` is a dict of level_set_params'
// fields (cvc/volume/level_set_params.h: "mode", "iterations", "mu", "functions", ...), or nil for
// the defaults; (params.defaults "segment.level-set") lists them. The result is a dict:
//   "labels"            a data object holding the label volume (each voxel's phase);
//                       (data-put NAME "labels" labels) makes it a dataset's output, which a
//                       volume_grid draws on its slices (labels: { data: NAME })
//   "fields"            a list of data objects, each a level-set function's volume: its
//                       isosurface at 0 is the boundary
//   "counts", "means"   per phase, its voxels and their mean intensity: lists
//   "mode", "iterations", "changed"
//                       the mode's name, the steps taken, and the voxels the last one moved
// A bad parameter raises at the call. So does a volume of one value, or one too small for a
// starting ball, from segment.level-set; -async raises that at the await, and -start writes it to
// `target.status` ("error: ...").

#ifndef CVC_VOLUME_LEVEL_SET_INTRINSICS_H
#define CVC_VOLUME_LEVEL_SET_INTRINSICS_H

#include <cvc/core/job_intrinsics.h>
#include <cvc/core/sliced_task.h>
#include <memory>

namespace cvc {
class app;
namespace state_exec {
struct intrinsics_context;
}

// The op, for a host that registers ops itself: "segment.level-set".
job_op level_set_op(sliced_threading threading = sliced_threading::automatic);

// segment.level-set's three forms, and job.cancel and params.*, in `env`.
void register_level_set_intrinsics(state_exec::environment_ptr env,
                                   state_exec::intrinsics_context &ictx, cvc::app &app);

// The same for every program lane of `app`'s Ariadne documents: a provider registered on the app
// under the key "cvc.level_set" (registering again replaces it). register_cvcgl_extensions calls
// it.
void install_level_set_intrinsics(cvc::app &app);

} // namespace cvc

#endif // CVC_VOLUME_LEVEL_SET_INTRINSICS_H
