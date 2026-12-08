/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// surface_curation's parameters as a parameter table (cvc/core/param_table.h,
// VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.5): their state keys and properties, the `cvc curate`
// flags, the DSL dict curation.compute takes and pycvc's keywords. The Tight Cocone fields have
// pocket_tunnel_params' names and defaults.

#ifndef CVC_GEOMETRY_SURFACE_CURATION_PARAMS_H
#define CVC_GEOMETRY_SURFACE_CURATION_PARAMS_H

#include <cvc/core/param_table.h>
#include <cvc/geometry/surface_curation.h>
#include <string>
#include <tuple>
#include <vector>

namespace cvc {

template <> struct param_table<surface_curation_params> : param_fields<surface_curation_params> {
  using P = surface_curation_params;
  static constexpr double pi = 3.14159265358979323846;
  static constexpr auto fields = std::tuple{
      field("merge_ratio", &P::merge_ratio, range(0.0, 1e300),
            doc("two neighbouring clusters outside the surface merge when each maximum's squared "
                "radius over the facet's squared circumradius is below this")),
      field("pockets", &P::pockets, range(0, 1e9),
            doc("how many of the largest pockets (one mouth) stay open; the rest are filled")),
      field("tunnels", &P::tunnels, range(0, 1e9),
            doc("how many of the largest tunnels (two or more mouths) and voids (none) stay open; "
                "the rest are filled")),
      field("cocone_phi", &P::cocone_phi, unit("rad"), range(0.0, pi / 2),
            doc("Tight Cocone: half the cocone's opening angle around the surface")),
      field("sharp_phi", &P::sharp_phi, unit("rad"), range(0.0, pi),
            doc("Tight Cocone: facets meeting at more than this dihedral angle make a sharp edge")),
      field("flat_phi", &P::flat_phi, unit("rad"), range(0.0, pi / 2),
            doc("Tight Cocone: the normal deviation allowed between cocone neighbours of a flat "
                "point")),
      field("flatness_ratio", &P::flatness_ratio, range(0.0, 1e300),
            doc("Tight Cocone: the squared thinness factor of a flat point")),
  };
};

} // namespace cvc

#endif // CVC_GEOMETRY_SURFACE_CURATION_PARAMS_H
