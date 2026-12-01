/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// volume.materials, cvc::material_job in the DSL (cvc/volume/material_classes.h), in the three
// forms cvc/core/job_intrinsics.h gives every port's op:
//
//   (volume.materials vol [params])          the result: the calling process waits on the job
//   (volume.materials-async vol [params])    a future of it
//   (volume.materials-start vol [params] target)
//                                            the task's pid at once; the task publishes the node
//                                            keys under `target` and writes the result to
//                                            `target.result`. The form for Ariadne actions
//
// `vol` is a cvc::volume: a data object holding one, or a state path naming the node whose data
// channel does (a document's data.<name>.volume). `params` is a dict of material_params' fields
// ("classes", "init", "mixing", "roles", "hu_slope", ...), or nil for the defaults;
// (params.defaults "volume.materials") lists them. The result is a dict:
//
//   "labels"        a data object holding a new UChar cvc::volume: each voxel's class
//   "role_labels"   with CT roles, the same holding each voxel's role index (0 air, 1 lung,
//                   2 partial_volume, 3 fat, 4 soft_tissue, 5 contrast, 6 bone); nil without
//   "classes"       a list of dicts, darkest first: "mean", "sigma", "weight", "lo", "hi",
//                   "member_lo", "member_hi", "voxels", "role"
//   "role_ranges"   a list of dicts "role", "lo", "hi" (with CT roles)
//   "roles"         "ct" or ""
//   "init"          "seeds", "peaks" or "constant"; "initial_means", "seeds", "iterations",
//                   "converged"
//
// The input is never written. Like every intrinsic, none of these reads or writes a file.

#ifndef CVC_VOLUME_MATERIAL_CLASSES_INTRINSICS_H
#define CVC_VOLUME_MATERIAL_CLASSES_INTRINSICS_H

#include <cvc/core/job_intrinsics.h>
#include <cvc/core/sliced_task.h>
#include <memory>

namespace cvc {
class app;
struct material_classes;
namespace state_exec {
struct intrinsics_context;
}

// The result as a DSL value (the dict above).
state_exec::value_t material_classes_value(material_classes &&r);

// The op, for a host that registers ops itself.
job_op material_classes_op(sliced_threading threading = sliced_threading::automatic);

// volume.materials' three forms, and job.cancel and params.*, in `env`.
void register_material_classes_intrinsics(state_exec::environment_ptr env,
                                          state_exec::intrinsics_context &ictx, cvc::app &app);

// The same for every program lane of `app`'s Ariadne documents: a provider registered on the app
// under the key "cvc.volume-materials" (registering again replaces it), so no other app sees them.
void install_material_classes_intrinsics(cvc::app &app);

} // namespace cvc

#endif // CVC_VOLUME_MATERIAL_CLASSES_INTRINSICS_H
