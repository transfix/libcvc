/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The kinds a plain libcvc app can run (cvc/core/jobs.h, roadmap row J0): every port that
// publishes a job_op factory becomes a kind of the same name, so jobs.submit and `cvc jobs` reach
// the same computation the port's own (<op> ...) form reaches, with the same parameter table and
// the same stepper. A port adds itself here by one line; a kind whose result wants paging passes
// its own split to kind_from_op where it is registered instead.
//
// This file is the one place in core that reaches up into the ports, as app.cpp does: the library
// is linked whole, and a kind is of no use to an app that cannot run it.

#include <cvc/core/app.h>
#include <cvc/core/jobs.h>
#include <cvc/geometry/pocket_tunnel_intrinsics.h>
#include <cvc/geometry/secondary_structures_intrinsics.h>
#include <cvc/geometry/skeleton_intrinsics.h>
#include <cvc/geometry/super_secondary_intrinsics.h>
#include <cvc/geometry/surface_curation_intrinsics.h>
#include <cvc/geometry/tight_cocone_intrinsics.h>
#include <cvc/geometry/tiler_intrinsics.h>
#include <cvc/mol/molecule_intrinsics.h>
#include <cvc/volume/hls_surface_intrinsics.h>
#include <cvc/volume/material_classes_intrinsics.h>
#include <cvc/volume/segmentation_intrinsics.h>
#include <cvc/volume/volume_filter_intrinsics.h>
#include <cvc/volume/volume_grid_contour_intrinsics.h>
#include <utility>
#include <vector>

namespace cvc {

std::vector<job_op> default_job_ops() {
  std::vector<job_op> ops;
  ops.reserve(24);
  // Geometry
  ops.push_back(skeleton_compute_op());
  ops.push_back(pocket_tunnel_op());
  ops.push_back(secondary_structures_op());
  ops.push_back(secondary_select_op());
  ops.push_back(tight_cocone_op());
  ops.push_back(surface_curation_op());
  ops.push_back(super_secondary_op());
  ops.push_back(tiler_tile_op());
  // Molecules
  ops.push_back(molecule_torsions_op());
  ops.push_back(molecule_blur_op());
  ops.push_back(molecule_colored_blur_op());
  ops.push_back(molecule_ses_op());
  ops.push_back(molecule_surface_op());
  ops.push_back(molecule_skin_op());
  ops.push_back(molecule_populate_op());
  ops.push_back(molecule_view_op());
  // Volumes
  ops.push_back(hls_surface_op());
  ops.push_back(mol_hls_op());
  ops.push_back(material_classes_op());
  ops.push_back(segment_seeded_op());
  ops.push_back(class_surfaces_op());
  ops.push_back(critical_point_seeds_op());
  ops.push_back(volume_filter_op());
  ops.push_back(grid_contours_tile_op());
  return ops;
}

std::size_t register_default_job_kinds(cvc::app &app) {
  std::size_t n = 0;
  for (job_op &op : default_job_ops()) {
    if (find_job_kind(app, op.name))
      continue; // a kind registered with a split of its own wins
    register_job_kind(app, kind_from_op(std::move(op)));
    ++n;
  }
  return n;
}

} // namespace cvc
