/*
  Copyright 2007-2011 The University of Texas at Austin

        Authors: Joe Rivera <transfix@ices.utexas.edu>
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

// npy.h — a minimal NumPy .npy v1.0 writer (little-endian, C order), and a reader
// for 2-D arrays. Just enough for the world bundle (uint8, uint16 and float32 2-D
// arrays that np.load reads natively) and an elevation raster (load_dem).

#ifndef CVC_WORLD_NPY_H
#define CVC_WORLD_NPY_H

#include <cstdint>
#include <string>
#include <vector>

namespace cvc {
namespace world {

void write_npy(const std::string &path, const std::vector<std::uint8_t> &data, int rows, int cols);
void write_npy(const std::string &path, const std::vector<std::uint16_t> &data, int rows, int cols);
void write_npy(const std::string &path, const std::vector<float> &data, int rows, int cols);

// Serialize to a byte buffer (for tests / in-memory checks).
std::vector<std::uint8_t> npy_bytes(const std::vector<std::uint16_t> &data, int rows, int cols);

// Read a 2-D .npy (v1 or v2, C order; f4, f8, i1, u1, i2, u2, i4 or u4, little-endian) as float32.
// Throws std::runtime_error on a missing file, another layout or dtype, or a short body.
std::vector<float> read_npy(const std::string &path, int &rows, int &cols);
// The same, from the `size` bytes at `data` (`name` names them in errors): no file. The shape is
// checked against the bytes before anything is allocated: a side past an int's range, or more
// samples than the body holds, is refused.
std::vector<float> read_npy_bytes(const std::uint8_t *data, std::size_t size, int &rows, int &cols,
                                  const std::string &name);

} // namespace world
} // namespace cvc

#endif // CVC_WORLD_NPY_H
