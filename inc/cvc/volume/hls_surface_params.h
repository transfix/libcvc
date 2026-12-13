/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// The parameter table of cvc::hls_surface_params (cvc/core/param_table.h): its state keys,
// validate() and the rest, from one declaration (docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md
// §1.5).

#ifndef CVC_VOLUME_HLS_SURFACE_PARAMS_H
#define CVC_VOLUME_HLS_SURFACE_PARAMS_H

#include <cvc/core/param_table.h>
#include <cvc/volume/hls_surface.h>
#include <string>
#include <tuple>
#include <vector>

namespace cvc {

template <> struct param_table<hls_surface_params> : param_fields<hls_surface_params> {
  using P = hls_surface_params;
  static constexpr auto fields = std::tuple{
      field("iterations", &P::iterations, range(0, 10000),
            doc("the flow's time steps, each followed by a re-initialisation (VolumeRover2's "
                "Iterations; MMHLS used 3, TexMol 2)")),
      field("edge_length", &P::edge_length, range(1e-6, 1e6),
            doc("points: their spacing; it sets the grid's padding, the shell 0.9 of it outside "
                "the points and the flow's weight")),
      field("max_dim", &P::max_dim, range(16, 1024),
            doc("points, dialog scheme: the grid's points along the cloud's longest side")),
      field("scheme", &P::scheme,
            doc("points: dialog (VolumeRover2's HLS Surface) or multi_domain (MMHLS's per-label "
                "volumes, on the given box and dims)")),
      field("box", &P::box,
            doc("points, multi_domain scheme: the grid's box, min x y z then max x y z")),
      field("dims", &P::dims,
            doc("points, multi_domain scheme: the grid's points along x, y and z")),
      field("volrover_quirks", &P::volrover_quirks,
            doc("points: bound the spline prefilter's taps along z by the grid's x size and along "
                "x by its z size, as the legacy HLevelSet did")),
      field("dim", &P::dim, range(8, 1024),
            doc("atoms: the grid's points along each side of the atoms' padded cube")),
      field("weight", &P::weight, range(0.0, 1e6),
            doc("atoms: the flow's weight (TexMol's): how far curvature moves the surface where "
                "the atoms' Gaussians are flat")),
  };
  static void check(const P &p, std::vector<std::string> &problems) {
    if (p.scheme != hls_scheme::multi_domain)
      return;
    if (p.box.size() != 6)
      problems.push_back("box: " + std::to_string(p.box.size()) +
                         " values, not six (min x y z, max x y z) for the multi_domain scheme");
    else
      for (int a = 0; a < 3; ++a)
        if (!(p.box[std::size_t(a)] < p.box[std::size_t(a) + 3])) {
          problems.push_back("box: each minimum must be below its maximum");
          break;
        }
    if (p.dims.size() != 3)
      problems.push_back("dims: " + std::to_string(p.dims.size()) +
                         " values, not three (x, y, z) for the multi_domain scheme");
    else
      for (int d : p.dims)
        if (d < 8 || d > 1024) {
          problems.push_back("dims: each must lie between 8 and 1024");
          break;
        }
  }
};

} // namespace cvc

#endif // CVC_VOLUME_HLS_SURFACE_PARAMS_H
