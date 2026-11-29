/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// DICOM series and MATLAB MAT-files as volumes (cvc/volume/dicom.h, cvc/volume/mat_file.h), and
// the zlib streams the MAT reader inflates (cvc/utility/archive.h). Every file is written here,
// byte by byte, from the formats' own layouts: no patient data, no third-party writer.

#include <array>
#include <cstdint>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/utility/archive.h>
#include <cvc/volume/dicom.h>
#include <cvc/volume/mat_file.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace fs = std::filesystem;

#include "dicom_mat_writers.h"

using namespace cvc_test;

// ── zlib ─────────────────────────────────────────────────────────────────────────────────────────

TEST(ArchiveZlib, Adler32MatchesTheKnownValue) {
  EXPECT_EQ(cvc::archive::adler32("Wikipedia"), 0x11E60398u);
  EXPECT_EQ(cvc::archive::adler32(""), 1u);
}

TEST(ArchiveZlib, RoundTripsAndChecksItsAdler32) {
  std::string data;
  for (int i = 0; i < 100000; ++i)
    data += static_cast<char>((i * 7) % 13);
  std::string z = "\x78\x9C" + cvc::archive::deflate(data);
  const std::uint32_t a = cvc::archive::adler32(data);
  for (int i = 3; i >= 0; --i)
    z += static_cast<char>((a >> (8 * i)) & 0xFF);
  EXPECT_EQ(cvc::archive::zlib_decompress(z), data);
  EXPECT_EQ(cvc::archive::inflate(z.substr(2), data.size()), data); // Adler-32 ignored

  std::string bad = z;
  bad.back() = static_cast<char>(bad.back() ^ 1);
  EXPECT_THROW(cvc::archive::zlib_decompress(bad), std::runtime_error);
  EXPECT_THROW(cvc::archive::zlib_decompress(std::string("\x78\x9D") + z.substr(2)),
               std::runtime_error);                                         // header check fails
  EXPECT_THROW(cvc::archive::zlib_decompress(z, 1000), std::runtime_error); // past max_bytes
}

// ── DICOM ────────────────────────────────────────────────────────────────────────────────────────

TEST(Dicom, ExplicitSeriesSortsByPositionAndRescales) {
  cvc::app ctx;
  temp_dir dir("cvc-dicom-explicit");
  // On disk in name order the slices are z = 10, 5, 7.5, and numbered 1, 3, 2.
  const std::array<slice_spec, 3> specs = {
      {{1, 10.0, 3, 4, false, 200}, {3, 5.0, 3, 4, false, 0}, {2, 7.5, 3, 4, false, 100}}};
  for (std::size_t i = 0; i < specs.size(); ++i)
    write_file(dir.path / ("IM" + std::to_string(i)),
               part10(kExplicit, slice_dataset(specs[i], true)));
  write_file(dir.path / "README.txt", "not a DICOM file");

  const cvc::dicom_series s = cvc::read_dicom_series(dir.path.string());
  ASSERT_EQ(s.slices.size(), 3u);
  EXPECT_DOUBLE_EQ(s.slices[0].position[2], 5.0);
  EXPECT_DOUBLE_EQ(s.slices[2].position[2], 10.0);
  EXPECT_DOUBLE_EQ(s.slice_spacing, 2.5);
  EXPECT_EQ(s.slices[0].transfer_syntax, kExplicit);
  // Sorted z = 5, 7.5, 10 are instances 3, 2, 1: their ranks in instance order are 2, 1, 0.
  EXPECT_EQ(s.instance_rank(), (std::vector<std::size_t>{2, 1, 0}));

  const cvc::volume v = cvc::dicom_volume(ctx, s);
  EXPECT_EQ(v.voxelType(), cvc::Float);
  EXPECT_EQ(v.XDim(), 4u);
  EXPECT_EQ(v.YDim(), 3u);
  EXPECT_EQ(v.ZDim(), 3u);
  EXPECT_DOUBLE_EQ(v.XMin(), -10.5);
  EXPECT_DOUBLE_EQ(v.YMin(), 20.25);
  EXPECT_DOUBLE_EQ(v.ZMin(), 5.0);
  EXPECT_NEAR(v.XMax() - v.XMin(), 3 * 0.75, 1e-9); // between columns
  EXPECT_NEAR(v.YMax() - v.YMin(), 2 * 0.5, 1e-9);  // between rows
  EXPECT_NEAR(v.ZMax() - v.ZMin(), 2 * 2.5, 1e-9);
  // voxel (c, r, k) = base_k + 10 r + c - 1024, base 0, 100, 200 by position
  EXPECT_DOUBLE_EQ(v(0, 0, 0), -1024.0);
  EXPECT_DOUBLE_EQ(v(3, 2, 0), 23.0 - 1024.0);
  EXPECT_DOUBLE_EQ(v(1, 2, 1), 121.0 - 1024.0);
  EXPECT_DOUBLE_EQ(v(2, 1, 2), 212.0 - 1024.0);

  const cvc::volume raw = cvc::dicom_volume(ctx, s, cvc::dicom_voxels::stored);
  EXPECT_EQ(raw.voxelType(), cvc::UShort);
  EXPECT_DOUBLE_EQ(raw(2, 1, 2), 212.0);
  EXPECT_NE(raw.desc().find("1024"), std::string::npos);
}

TEST(Dicom, ImplicitSignedWithSequencesAndABareDataSet) {
  cvc::app ctx;
  temp_dir dir("cvc-dicom-implicit");
  slice_spec a{1, 0.0, 3, 4, true, -50, true};
  slice_spec b{2, 2.5, 3, 4, true, 50, true};
  write_file(dir.path / "a.dcm", part10(kImplicit, slice_dataset(a, false)));
  write_file(dir.path / "b.dcm", slice_dataset(b, false)); // no preamble: a bare implicit data set

  EXPECT_TRUE(cvc::looks_like_dicom((dir.path / "b.dcm").string()));
  const cvc::dicom_series s = cvc::read_dicom_series(dir.path.string());
  ASSERT_EQ(s.slices.size(), 2u);
  EXPECT_TRUE(s.slices[0].is_signed);
  const cvc::volume v = cvc::dicom_volume(ctx, s);
  EXPECT_DOUBLE_EQ(v(0, 0, 0), -50.0 - 1024.0); // sign-extended from 12 bits
  EXPECT_DOUBLE_EQ(v(3, 2, 1), 73.0 - 1024.0);
  EXPECT_THROW(cvc::dicom_volume(ctx, s, cvc::dicom_voxels::stored), std::runtime_error);
}

TEST(Dicom, RefusesCompressedBigEndianAndMixedSeries) {
  temp_dir dir("cvc-dicom-refuse");
  // JPEG baseline: encapsulated pixel data of undefined length.
  std::string d = slice_dataset({1, 0.0, 3, 4, false, 0, false, false}, true);
  le16(d, 0x7FE0);
  le16(d, 0x0010);
  d += "OB";
  le16(d, 0);
  le32(d, 0xFFFFFFFFu);
  write_file(dir.path / "jpeg.dcm", part10("1.2.840.10008.1.2.4.50", d));
  try {
    cvc::read_dicom_header((dir.path / "jpeg.dcm").string());
    FAIL() << "a compressed file was read";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("compressed"), std::string::npos) << e.what();
  }
  write_file(dir.path / "be.dcm", part10("1.2.840.10008.1.2.2", slice_dataset(slice_spec{}, true)));
  EXPECT_THROW(cvc::read_dicom_header((dir.path / "be.dcm").string()), std::runtime_error);

  // A file without pixels (a DICOMDIR) is skipped in a folder, refused alone.
  temp_dir mixed("cvc-dicom-mixed");
  write_file(mixed.path / "DICOMDIR",
             part10(kExplicit, slice_dataset({1, 0.0, 3, 4, false, 0, false, false}, true)));
  EXPECT_THROW(cvc::read_dicom_header((mixed.path / "DICOMDIR").string()), std::runtime_error);
  write_file(mixed.path / "1.dcm", part10(kExplicit, slice_dataset({1, 0.0}, true)));
  write_file(mixed.path / "2.dcm", part10(kExplicit, slice_dataset({2, 2.5}, true)));
  EXPECT_EQ(cvc::read_dicom_series(mixed.path.string()).slices.size(), 2u);
  // Another size: not one series.
  write_file(mixed.path / "3.dcm", part10(kExplicit, slice_dataset({3, 5.0, 4, 4}, true)));
  EXPECT_THROW(cvc::read_dicom_series(mixed.path.string()), std::runtime_error);
  fs::remove(mixed.path / "3.dcm");
  // A repeated position: two series, or a duplicate.
  write_file(mixed.path / "4.dcm", part10(kExplicit, slice_dataset({4, 2.5}, true)));
  EXPECT_THROW(cvc::read_dicom_series(mixed.path.string()), std::runtime_error);
}

TEST(Dicom, TwoAppsReadTheSameSeriesIndependently) {
  // Nothing is kept between calls: two apps, two volumes, the same values.
  temp_dir dir("cvc-dicom-apps");
  write_file(dir.path / "1.dcm", part10(kExplicit, slice_dataset({1, 0.0, 3, 4, false, 7}, true)));
  const cvc::dicom_series s = cvc::read_dicom_series(dir.path.string());
  cvc::app a, b;
  const cvc::volume va = cvc::dicom_volume(a, s), vb = cvc::dicom_volume(b, s);
  EXPECT_DOUBLE_EQ(va(1, 1, 0), vb(1, 1, 0));
  EXPECT_DOUBLE_EQ(va(1, 1, 0), 18.0 - 1024.0);
}

// ── MAT-files ────────────────────────────────────────────────────────────────────────────────────

TEST(MatFile, ReadsAnUncompressedUint8ArrayAsAVolume) {
  cvc::app ctx;
  temp_dir dir("cvc-mat-plain");
  // A 2 x 3 x 2 uint8 array, element (r, c, s) = 100 s + 10 c + r, stored column-major.
  std::string data;
  for (int s = 0; s < 2; ++s)
    for (int c = 0; c < 3; ++c)
      for (int r = 0; r < 2; ++r)
        data += static_cast<char>(100 * s + 10 * c + r);
  mat_writer w;
  write_file(dir.path / "a.mat", w.header() + w.matrix("Mask", 9 /* mxUINT8 */, false, {2, 3, 2},
                                                       2 /* miUINT8 */, data));
  const cvc::mat_file f = cvc::read_mat_file((dir.path / "a.mat").string());
  ASSERT_EQ(f.arrays.size(), 1u);
  const cvc::mat_array &m = f.array("Mask");
  EXPECT_EQ(m.cls, cvc::mat_class::uint8);
  EXPECT_EQ(m.dims, (std::vector<std::uint64_t>{2, 3, 2}));
  EXPECT_DOUBLE_EQ(m.at(1 + 2 * (2 + 3 * 1)), 121.0); // (r 1, c 2, s 1)
  EXPECT_THROW(f.array("Nope"), std::runtime_error);

  const cvc::volume v = cvc::mat_volume(ctx, m);
  EXPECT_EQ(v.voxelType(), cvc::UChar);
  EXPECT_EQ(v.XDim(), 3u); // columns
  EXPECT_EQ(v.YDim(), 2u); // rows
  EXPECT_EQ(v.ZDim(), 2u);
  EXPECT_DOUBLE_EQ(v(2, 1, 1), 121.0); // voxel (x = c, y = r, z = s)
  EXPECT_DOUBLE_EQ(v(1, 0, 0), 10.0);
}

TEST(MatFile, ReadsCompressedElementsAndSkipsWhatIsNotNumeric) {
  cvc::app ctx;
  temp_dir dir("cvc-mat-compressed");
  mat_writer w;
  // A logical 3 x 2 mask, compressed; a double array MATLAB stored compactly as miUINT8; a char
  // array, which is listed and skipped.
  const std::string mask("\0\1\1\0\0\1", 6);
  const std::string dbl("\5\7\11", 3);
  std::string file = w.header();
  file += w.compressed(w.matrix("PE", 9, true, {3, 2}, 2, mask));
  file += w.compressed(w.matrix("scores", 6 /* mxDOUBLE */, false, {1, 3}, 2, dbl));
  file +=
      w.matrix("note", 4 /* mxCHAR */, false, {1, 2}, 4 /* miUINT16 */, std::string("h\0i\0", 4));
  write_file(dir.path / "b.mat", file);

  const cvc::mat_file f = cvc::read_mat_file((dir.path / "b.mat").string());
  ASSERT_EQ(f.arrays.size(), 2u);
  ASSERT_EQ(f.skipped.size(), 1u);
  EXPECT_NE(f.skipped[0].find("note"), std::string::npos);
  const cvc::mat_array &pe = f.array("PE");
  EXPECT_TRUE(pe.logical);
  const cvc::volume v = cvc::mat_volume(ctx, pe);
  EXPECT_EQ(v.voxelType(), cvc::UChar);
  EXPECT_DOUBLE_EQ(v(0, 1, 0), 1.0); // element (r 1, c 0)
  EXPECT_DOUBLE_EQ(v(1, 2, 0), 1.0); // element (r 2, c 1)
  EXPECT_DOUBLE_EQ(v(1, 0, 0), 0.0);
  const cvc::mat_array &sc = f.array("scores");
  EXPECT_EQ(sc.cls, cvc::mat_class::double_);
  EXPECT_DOUBLE_EQ(sc.at(2), 9.0);
  EXPECT_EQ(cvc::mat_volume(ctx, sc).voxelType(), cvc::Double);
}

TEST(MatFile, ReadsABigEndianFileAndRefusesV73) {
  cvc::app ctx;
  temp_dir dir("cvc-mat-be");
  mat_writer w;
  w.big = true;
  std::string data; // int16 values -2, 3 big-endian
  data += '\xFF';
  data += '\xFE';
  data += '\x00';
  data += '\x03';
  write_file(dir.path / "be.mat",
             w.header() + w.matrix("v", 10 /* mxINT16 */, false, {2, 1}, 3 /* miINT16 */, data));
  const cvc::mat_file f = cvc::read_mat_file((dir.path / "be.mat").string());
  ASSERT_EQ(f.arrays.size(), 1u);
  EXPECT_DOUBLE_EQ(f.arrays[0].at(0), -2.0);
  EXPECT_DOUBLE_EQ(f.arrays[0].at(1), 3.0);

  std::string v73 = "MATLAB 7.3 MAT-file";
  v73.resize(512, ' ');
  v73 += std::string("\x89HDF\r\n\x1a\n", 8);
  v73.resize(1024, '\0');
  write_file(dir.path / "v73.mat", v73);
  try {
    cvc::read_mat_file((dir.path / "v73.mat").string());
    FAIL() << "a v7.3 file was read";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("v7.3"), std::string::npos) << e.what();
  }
}
