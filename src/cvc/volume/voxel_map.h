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

#ifndef CVC_VOLUME_VOXEL_MAP_H
#define CVC_VOLUME_VOXEL_MAP_H

namespace cvc {
namespace voxel_map {

// voxels::map's value for one voxel: to_min + (v - from_min) * scale. Defined in voxels.cpp,
// whose voxels::map calls it for every voxel, and called by volume_filter.cpp's contrast engine,
// so the engine's mapping is voxels::map's to the bit whatever each file's FMA contraction.
// voxels.cpp is built with the compiler's default, which fuses this multiply-add where the target
// has FMA (Clang on arm64: macOS CI); volume_filter.cpp is built without contraction. It is out of
// line on purpose: an inline copy would be contracted, or not, by the file it lands in.
double mapped(double v, double from_min, double to_min, double scale);

} // namespace voxel_map
} // namespace cvc

#endif
