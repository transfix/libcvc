/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// pocket-tunnel.compute, cvc::pocket_tunnel in the DSL
// (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §3, T5b; TEXMOL-F2DOCK-ARISRV-ROADMAP.md T5;
// VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.6), in the three forms cvc/core/job_intrinsics.h gives every
// port's op:
//
//   (pocket-tunnel.compute g [params])        the result: the calling process waits on the job
//   (pocket-tunnel.compute-async g [params])  a future of it
//   (pocket-tunnel.compute-start g [params] target)
//                                             the task's pid at once; the task publishes the node
//                                             keys under `target` and writes the result to
//                                             `target.result`. The form for Ariadne actions.
//
// `g` is a cvc::geometry: a data object holding one, or a state path naming the node whose data
// channel does, such as a dataset's "data.surface.geometry" (only its points are read, as the
// legacy library read them). `params` is a dict of pocket_tunnel_params' fields
// (cvc/geometry/pocket_tunnel_params.h: "pockets", "tunnels", "cocone_phi", ...), or nil for the
// defaults; (params.defaults "pocket-tunnel.compute") lists them. The result is a dict:
//   "surface"                       a data object holding the coloured cvc::geometry of the shown
//                                   features' boundary facets (pocket_tunnels::surface, over every
//                                   input point); (data-put NAME "pockets" surface) makes it a
//                                   dataset output the scene draws
//   "triangles"                     its triangles
//   "pockets", "tunnels", "voids"   the clusters of each kind
//   "points"                        the distinct input points
//   "shown"                         the features the surface shows
//   "features"                      a list of dicts, one per cluster outside the surface, the
//                                   largest first: "kind" ("pocket", "tunnel" or "void"),
//                                   "mouths", "volume", "cells", "maxima", "shown" (its rank among
//                                   the shown features, or -1)
//   "warnings"                      a list of strings
// A failure (too few points, all in one plane, a bad parameter) raises at the call.

#ifndef CVC_GEOMETRY_POCKET_TUNNEL_INTRINSICS_H
#define CVC_GEOMETRY_POCKET_TUNNEL_INTRINSICS_H

#include <cvc/core/job_intrinsics.h>
#include <cvc/core/sliced_task.h>
#include <memory>

namespace cvc {
class app;
namespace state_exec {
struct intrinsics_context;
}

// The op, for a host that registers ops itself.
job_op pocket_tunnel_op(sliced_threading threading = sliced_threading::automatic);

// pocket-tunnel.compute's three forms, and job.cancel and params.*, in `env`.
void register_pocket_tunnel_intrinsics(state_exec::environment_ptr env,
                                       state_exec::intrinsics_context &ictx, cvc::app &app);

// The same for every program lane of `app`'s Ariadne documents: a provider registered on the app
// under the key "cvc.pocket-tunnel" (registering again replaces it). register_cvcgl_extensions
// calls it.
void install_pocket_tunnel_intrinsics(cvc::app &app);

} // namespace cvc

#endif // CVC_GEOMETRY_POCKET_TUNNEL_INTRINSICS_H
