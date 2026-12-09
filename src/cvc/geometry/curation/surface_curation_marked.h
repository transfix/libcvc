/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// surface_curation with Tight Cocone's marking given instead of computed, internal to libcvc: for
// the legacy A/B (surface_curation_test, tools/volrover-goldens), which runs the port's own stages
// (S_max with the merge ratio, the mouths, curation, the surface) on the legacy library's marking
// and compares them exactly (../cocone/marking.h says why the markings differ).

#ifndef CVC_GEOMETRY_SURFACE_CURATION_MARKED_H
#define CVC_GEOMETRY_SURFACE_CURATION_MARKED_H

#include "../cocone/marking.h"

#include <array>
#include <cvc/geometry/surface_curation.h>
#include <vector>

namespace cvc::surface_curation_detail {

// surface_curation(points, params), with `given` in place of Tight Cocone's marking. A cell or
// facet of `given` that is not in the triangulation of `points` is an error
// (surface_curation_error).
surface_curation_result surface_curation_marked(const std::vector<std::array<double, 3>> &points,
                                                const surface_curation_params &params,
                                                cocone::marking given);

} // namespace cvc::surface_curation_detail

#endif // CVC_GEOMETRY_SURFACE_CURATION_MARKED_H
