/*
  Copyright 2006-2007, 2011, 2026 The University of Texas at Austin

        Authors: Dr. Xu Guo Liang <xuguo@ices.utexas.edu> (HLevelSet)
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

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

// The two methods of cvc::hls_surface as runs of the stepper's passes (hls_detail.h): the points
// method (points_kernels.cpp, volrover's HLevelSet_Recon2.cpp) and the atoms method
// (ses_kernels.cpp, TexMol's HLevelSet_SES.cpp). Internal to libcvc.

#ifndef CVC_VOLUME_HLS_KERNELS_H
#define CVC_VOLUME_HLS_KERNELS_H

#include "hls_detail.h"

#include <array>
#include <cstddef>
#include <cvc/volume/hls_surface.h>
#include <memory>
#include <vector>

namespace cvc {
namespace hls_detail {

// What a run gives back: the field, x fastest, its grid and what hls_surface_result reports.
struct run_output {
  std::vector<float> field;
  int dims[3] = {0, 0, 0};
  float lo[3] = {0.0f, 0.0f, 0.0f}, hi[3] = {0.0f, 0.0f, 0.0f};
  // The methods' floats, widened, but for the atoms' isovalue and offset: TexMol's 1.4, exactly.
  double isovalue = 0.0, offset = 0.0, min_value = 0.0, max_value = 0.0;
  double band = 0.0, time = 0.0;
};

class run {
public:
  virtual ~run() = default;
  // Queues the run's first pass; the passes queue the rest. The run must outlive the machine's
  // work: the passes hold `this`.
  virtual void start(machine &m) = 0;
  // Once the machine has finished.
  virtual run_output take() = 0;
  // How many units the whole run takes, as far as is known yet (a guess before the grid is).
  virtual double expected_units() const = 0;
  // The flow's time step running (0 before the flow), for status().
  virtual int iteration() const = 0;
};

// Both throw hls_surface_error from the passes for input or parameters the run cannot use.
std::unique_ptr<run> make_points_run(std::vector<std::array<double, 3>> points,
                                     const hls_surface_params &params);
std::unique_ptr<run> make_atoms_run(std::vector<hls_atom> atoms, const hls_surface_params &params);

} // namespace hls_detail
} // namespace cvc

#endif // CVC_VOLUME_HLS_KERNELS_H
