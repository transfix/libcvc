/*
  Copyright 2027 The University of Texas at Austin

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

// The parameter table of cvc::level_set_params (cvc/core/param_table.h): its state keys,
// validate() and the rest, from one declaration (docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md
// §1.5).

#ifndef CVC_VOLUME_LEVEL_SET_PARAMS_H
#define CVC_VOLUME_LEVEL_SET_PARAMS_H

#include <cvc/core/param_table.h>
#include <cvc/volume/level_set.h>
#include <tuple>

namespace cvc {

template <> struct param_table<level_set_params> : param_fields<level_set_params> {
  using P = level_set_params;
  static constexpr auto fields = std::tuple{
      field("mode", &P::mode,
            doc("two_phase (VolumeRover2's MSLevelSet), higher_order (its HOLevelSet: the "
                "curvature from a cubic spline) or multiphase (several functions at once)")),
      field("iterations", &P::iterations, range(0, 10000),
            doc("the steps the boundary moves; 0 keeps the starting balls")),
      field("mu", &P::mu, range(0.0, 1e6),
            doc("the curvature's weight: larger gives a smoother boundary and fewer pieces")),
      field("nu", &P::nu, range(-65025.0, 65025.0),
            doc("two_phase and higher_order: a steady shrinking (above 0) or growing (below 0)")),
      field("lambda1", &P::lambda1, range(0.0, 1e4),
            doc("two_phase and higher_order: how strongly the inside keeps to its mean")),
      field("lambda2", &P::lambda2, range(0.0, 1e4),
            doc("two_phase and higher_order: how strongly the outside keeps to its mean")),
      field("epsilon", &P::epsilon, range(0.01, 100.0), unit("voxels"),
            doc("the width of the band around the boundary that a step moves")),
      field("delta_t", &P::delta_t, range(1e-6, 100.0), doc("the time step")),
      field("functions", &P::functions, range(1, 6),
            doc("multiphase: the level-set functions n, for 2^n phases")),
      field("reinit_iterations", &P::reinit_iterations, range(1, 999),
            doc("the sweeps that bring a function back to a distance before each step")),
      field("init_radius", &P::init_radius, range(1, 512), unit("voxels"),
            doc("the starting balls' radius")),
      field("init_band", &P::init_band, range(1, 512), unit("voxels"),
            doc("the band around each starting ball")),
      field("init_gap", &P::init_gap, range(1, 512), unit("voxels"),
            doc("the gap between the starting balls' bands")),
      field("seed", &P::seed, range(0, 1000000000),
            doc("multiphase: of the starting balls' jitter, different for each function")),
      field("volrover_quirks", &P::volrover_quirks,
            doc("sum the means, treat the volume's faces and end the run as the legacy "
                "libraries did")),
  };
};

} // namespace cvc

#endif // CVC_VOLUME_LEVEL_SET_PARAMS_H
