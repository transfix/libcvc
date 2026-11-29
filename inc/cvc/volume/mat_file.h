/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// MATLAB MAT-files: their numeric arrays, as volumes. Masks and label volumes often come this way
// (FUMPE's expert PE masks, docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md, V11); `cvc import` reads
// them.
//
//   cvc::mat_file f = cvc::read_mat_file("PAT001.mat");
//   const cvc::mat_array &m = f.array("Mask");                // or f.arrays.front()
//   cvc::volume v = cvc::mat_volume(app, m);                   // rows x columns x slices
//
// What is read: the Level 5 format (MATLAB 5 to 7, `save -v7` and `-v6`, MATLAB's default),
// little- or big-endian, with compressed elements (zlib, by cvc::archive). Numeric arrays of any
// class (double, single, int8 to uint64, logical); for a complex array, its real part. Cells,
// structs, character arrays, sparse matrices and objects are listed by name and not read. A v7.3
// file (an HDF5 file) and the Level 4 format are refused, with the reason.
//
// MATLAB stores an array column-major: element (r, c, s) of a rows x columns x slices array is
// at r + rows * (c + columns * s). mat_volume puts columns along x, rows along y and slices along
// z, so voxel (x, y, z) is element (y, x, z): an image's rows stay rows.
//
// Everything here holds no state: no statics, no globals.

#ifndef CVC_VOLUME_MAT_FILE_H
#define CVC_VOLUME_MAT_FILE_H

#include <cstdint>
#include <cvc/volume/volume.h>
#include <string>
#include <vector>

namespace cvc {

enum class mat_class { double_, single, int8, uint8, int16, uint16, int32, uint32, int64, uint64 };

const char *mat_class_name(mat_class c);

// One numeric array: its name, class and dimensions, and its real part as the class's C type
// (double, float, std::int8_t ... std::uint64_t), in the host's byte order, column-major.
struct mat_array {
  std::string name;
  mat_class cls = mat_class::double_;
  bool logical = false;
  bool complex = false; // only the real part is kept
  std::vector<std::uint64_t> dims;
  std::string data;

  std::uint64_t count() const;      // the product of dims
  double at(std::uint64_t i) const; // element i, column-major
};

struct mat_file {
  std::string header;               // the 116-byte descriptive text, trimmed
  std::vector<mat_array> arrays;    // the numeric arrays, in file order
  std::vector<std::string> skipped; // names of the variables not read, with their kind

  // The array called `name`; throws std::runtime_error listing the names when there is none.
  const mat_array &array(const std::string &name) const;
};

// Throws std::runtime_error naming the file and the problem.
mat_file read_mat_file(const std::string &path);

// The array as a volume: columns along x, rows along y, the third dimension (1 for a matrix)
// along z. A logical or uint8 array is UChar, uint16 UShort, uint32 UInt, single Float, and the
// others (signed, 64-bit, double) Double. Without `box`, one unit between voxels from 0. Throws
// std::runtime_error for more than three dimensions.
volume mat_volume(app &ctx, const mat_array &a);
volume mat_volume(app &ctx, const mat_array &a, const bounding_box &box);

} // namespace cvc

#endif // CVC_VOLUME_MAT_FILE_H
