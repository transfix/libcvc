/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// DICOM image series as volumes: a CT or MR series (one file per slice, as scanners write them)
// read into a cvc::volume on its own grid. It is what `cvc import` runs on a directory, and what
// the FUMPE data packages are made with (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md, V11).
//
//   cvc::dicom_series s = cvc::read_dicom_series("PAT001");     // every slice file in the folder
//   cvc::volume ct = cvc::dicom_volume(app, s);                  // Float, rescaled (CT: HU)
//   cvc::volume raw = cvc::dicom_volume(app, s, cvc::dicom_voxels::stored); // the stored values
//
// What is read: DICOM Part 10 files (a 128-byte preamble and "DICM", else a bare data set in
// implicit VR little endian), with the transfer syntaxes that leave pixels uncompressed: implicit
// and explicit VR little endian. One sample per pixel (MONOCHROME1 or 2), 8 or 16 bits allocated,
// signed or unsigned. A compressed (encapsulated) or big-endian series, colour images, and a series
// whose slices differ in size, spacing or orientation are refused, with the file and the reason.
// Files in the folder that are not DICOM images (a DICOMDIR, a README) are skipped.
//
// The grid: x along a row (the columns), y down the columns (the rows), z along the slice normal
// (the cross product of the row and column directions). Slices are sorted by their position along
// that normal, smallest first; for an axial series in the patient frame DICOM uses, that is feet
// first, so x runs to the patient's left, y to the back and z to the head. The bounding box is in
// millimetres from the first slice's ImagePositionPatient when the rows and columns run along
// patient x and y (ImageOrientationPatient 1\0\0\0\1\0, the usual axial series); otherwise it
// starts at 0 and the orientation is reported but not applied.
//
// Everything here holds no state: no statics, no globals.

#ifndef CVC_VOLUME_DICOM_H
#define CVC_VOLUME_DICOM_H

#include <array>
#include <cstdint>
#include <cvc/volume/volume.h>
#include <string>
#include <vector>

namespace cvc {

// One slice's header: what the series needs to place and decode its pixels.
struct dicom_slice {
  std::string path;
  std::string transfer_syntax;                         // (0002,0010)
  std::int64_t instance = 0;                           // InstanceNumber (0020,0013), 0 when absent
  std::array<double, 3> position{};                    // ImagePositionPatient (0020,0032), mm
  std::array<double, 6> orientation{1, 0, 0, 0, 1, 0}; // ImageOrientationPatient (0020,0037)
  bool has_position = false;
  unsigned rows = 0, columns = 0;               // (0028,0010), (0028,0011)
  std::array<double, 2> pixel_spacing{1, 1};    // (0028,0030): between rows, between columns, mm
  double slice_thickness = 0;                   // (0018,0050)
  unsigned bits_allocated = 0, bits_stored = 0; // (0028,0100), (0028,0101)
  bool is_signed = false;                       // PixelRepresentation (0028,0103) == 1
  double slope = 1, intercept = 0; // RescaleSlope (0028,1053), RescaleIntercept (0028,1052)
  std::string photometric;         // (0028,0004)
  std::uint64_t pixel_offset = 0, pixel_bytes = 0; // where PixelData (7FE0,0010) is in the file
};

// A series: its slices sorted along the slice normal, smallest position first.
struct dicom_series {
  std::vector<dicom_slice> slices;
  std::array<double, 3> normal{0, 0, 1}; // row direction x column direction
  double slice_spacing = 1;              // median distance between neighbouring slices, mm
  double max_spacing_error = 0;          // the largest |gap - slice_spacing|, mm

  // Where each sorted slice falls in InstanceNumber order (ties by file name): instance_rank()[k]
  // is the position of slices[k] in that order. A mask stored as one array per series, slice by
  // slice in the order the scanner numbered them (FUMPE's .mat files), maps through it.
  std::vector<std::size_t> instance_rank() const;
};

// One file's header, without its pixels. Throws std::runtime_error naming the file and the problem
// when it is not a DICOM image this reader takes.
dicom_slice read_dicom_header(const std::string &path);

// True when `path` starts like a DICOM file: "DICM" at byte 128, or a bare data set whose first
// element is in group 0008 (implicit VR little endian). Cheap: reads 132 bytes.
bool looks_like_dicom(const std::string &path);

// Every DICOM image in `dir` (not its subfolders) as one series, sorted and checked: the same size,
// spacing, orientation and pixel format in every slice. Throws std::runtime_error when the folder
// holds no image, or the slices do not make one regular series (more than one series, uneven or
// repeated positions beyond 1% of the spacing, or a refused format).
dicom_series read_dicom_series(const std::string &dir);

// The same from a list of files.
dicom_series read_dicom_series(const std::vector<std::string> &files);

// What the volume holds: the rescaled values as Float (CT: Hounsfield units), or the stored values
// as written (UChar or UShort for unsigned 8 or 16 bits; a signed series throws, since the volume
// has no signed 16-bit type: use rescaled).
enum class dicom_voxels { rescaled, stored };

// The series' grid (the header comment says which): its bounding box, in millimetres for an axial
// series. dicom_volume uses it; so does anything put on the same grid (a mask from elsewhere).
bounding_box dicom_box(const dicom_series &series);

// True when the series' rows and columns run along patient x and y (ImageOrientationPatient
// 1\0\0\0\1\0) and it has positions, so dicom_box is in the patient frame.
bool dicom_is_axial(const dicom_series &series);

// The series' pixels as a volume on its grid. Its description (desc()) says what the values are,
// for a stored volume with the rescale to apply.
volume dicom_volume(app &ctx, const dicom_series &series,
                    dicom_voxels voxels = dicom_voxels::rescaled);

} // namespace cvc

#endif // CVC_VOLUME_DICOM_H
