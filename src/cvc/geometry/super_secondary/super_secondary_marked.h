/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// super_secondary_structures with Tight Cocone's marking given instead of computed, internal to
// libcvc: for the legacy A/B (super_secondary_test, tools/volrover-goldens), which runs the port's
// own stages (S_max inside the surface with the merge ratio, the surface, the segments) on the
// legacy library's marking and compares them exactly (../cocone/marking.h says why the markings
// differ).

#ifndef CVC_GEOMETRY_SUPER_SECONDARY_MARKED_H
#define CVC_GEOMETRY_SUPER_SECONDARY_MARKED_H

#include "../cocone/marking.h"

#include <array>
#include <cvc/geometry/super_secondary.h>
#include <vector>

namespace cvc::super_secondary_detail {

// super_secondary_structures(points, params), with `given` in place of Tight Cocone's marking (and
// no Robust Cocone: params.robust must be false). A cell or facet of `given` that is not in the
// triangulation of `points` is an error (super_secondary_error).
super_secondary_result super_secondary_marked(const std::vector<std::array<double, 3>> &points,
                                              const super_secondary_params &params,
                                              cocone::marking given);

} // namespace cvc::super_secondary_detail

#endif // CVC_GEOMETRY_SUPER_SECONDARY_MARKED_H
