/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Tight Cocone's marking of a triangulation, given instead of computed, internal to libcvc: for
// the legacy A/Bs of the ports that start from Tight Cocone (PocketTunnel, surface curation,
// super-secondary structures; tools/volrover-goldens), which run the port's own stages on the
// legacy library's marking and compare them exactly.
//
// Tight Cocone's peeling is greedy: it starts at the first infinite cell it meets and walks in
// facet order, so where its choices are close, the cells it marks outside depend on that order.
// The legacy library's order is its cells' addresses (CGAL reports a facet from the cell at the
// lower address), which differ from run to run of one process and between platforms; the port's
// is tet_complex's, a spatial order. Given the same marking, the stages after it are compared bit
// for bit. tight_cocone_stages.h's apply_marking puts a marking on a triangulation.

#ifndef CVC_GEOMETRY_COCONE_MARKING_H
#define CVC_GEOMETRY_COCONE_MARKING_H

#include <array>
#include <set>

namespace cvc::cocone {

// Cells and facets by their corners' input indices, ascending (a duplicate point by its first
// occurrence).
struct marking {
  std::set<std::array<int, 4>> outside; // the finite cells outside the surface
  std::set<std::array<int, 3>> cocone;  // the finite facets on it (both sides flagged)
};

} // namespace cvc::cocone

#endif // CVC_GEOMETRY_COCONE_MARKING_H
