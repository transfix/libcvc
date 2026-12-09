/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// pocket_tunnel with Tight Cocone's marking given instead of computed, internal to libcvc: for
// the legacy A/B (pocket_tunnel_test, tools/volrover-goldens), which runs the port's own stages
// (S_max, the mouths, the output) on the legacy library's marking and compares them exactly
// (../cocone/marking.h says why the markings differ). The surface-hugging pockets of a cell or two
// are where they do.

#ifndef CVC_GEOMETRY_POCKET_TUNNEL_MARKED_H
#define CVC_GEOMETRY_POCKET_TUNNEL_MARKED_H

#include "../cocone/marking.h"

#include <array>
#include <cvc/geometry/pocket_tunnel.h>
#include <vector>

namespace cvc::pocket_tunnel_detail {

using marking = cocone::marking;

// pocket_tunnel(points, params), with `given` in place of Tight Cocone's marking. A cell or facet
// of `given` that is not in the triangulation of `points` is an error (pocket_tunnel_error).
pocket_tunnels pocket_tunnel_marked(const std::vector<std::array<double, 3>> &points,
                                    const pocket_tunnel_params &params, marking given);

} // namespace cvc::pocket_tunnel_detail

#endif // CVC_GEOMETRY_POCKET_TUNNEL_MARKED_H
