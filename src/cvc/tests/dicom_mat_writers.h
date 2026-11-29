/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Writers for tests of the DICOM and MAT-file readers (cvc/volume/dicom.h, mat_file.h): DICOM
// Part 10 files and bare data sets, and MATLAB Level 5 MAT-files, byte by byte from the formats'
// own layouts. Shared by volume_dicom_mat_test and the cvc CLI's import tests; never installed.

#ifndef CVC_TESTS_DICOM_MAT_WRITERS_H
#define CVC_TESTS_DICOM_MAT_WRITERS_H

#include <cstdint>
#include <cstring>
#include <cvc/utility/archive.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace cvc_test {

// ── writing DICOM ────────────────────────────────────────────────────────────────────────────────

inline void le16(std::string &b, unsigned v) {
  b += static_cast<char>(v & 0xFF);
  b += static_cast<char>((v >> 8) & 0xFF);
}
inline void le32(std::string &b, std::uint32_t v) {
  le16(b, v & 0xFFFF);
  le16(b, v >> 16);
}

inline bool is_long(const char *vr) {
  for (const char *v : {"OB", "OW", "SQ", "UN", "UT"})
    if (std::strcmp(vr, v) == 0)
      return true;
  return false;
}

// One element; text values are padded to an even length (UI with a NUL, others with a space).
inline void element(std::string &b, bool explicit_vr, unsigned g, unsigned e, const char *vr,
                    std::string value) {
  if (value.size() % 2)
    value += std::strcmp(vr, "UI") == 0 || std::strcmp(vr, "OB") == 0 ? '\0' : ' ';
  le16(b, g);
  le16(b, e);
  if (explicit_vr) {
    b += vr;
    if (is_long(vr)) {
      le16(b, 0);
      le32(b, static_cast<std::uint32_t>(value.size()));
    } else {
      le16(b, static_cast<unsigned>(value.size()));
    }
  } else {
    le32(b, static_cast<std::uint32_t>(value.size()));
  }
  b += value;
}

inline void us(std::string &b, bool explicit_vr, unsigned g, unsigned e, unsigned v) {
  std::string val;
  le16(val, v);
  element(b, explicit_vr, g, e, "US", val);
}

inline const char *const kExplicit = "1.2.840.10008.1.2.1";
inline const char *const kImplicit = "1.2.840.10008.1.2";

// A Part 10 file: preamble, "DICM", the file meta group (explicit VR), then `dataset`.
inline std::string part10(const std::string &transfer_syntax, const std::string &dataset) {
  std::string meta;
  element(meta, true, 0x0002, 0x0001, "OB", std::string("\0\1", 2));
  element(meta, true, 0x0002, 0x0010, "UI", transfer_syntax);
  std::string b(128, '\0');
  b += "DICM";
  std::string len;
  le32(len, static_cast<std::uint32_t>(meta.size()));
  element(b, true, 0x0002, 0x0000, "UL", len);
  return b + meta + dataset;
}

struct slice_spec {
  int instance = 1;
  double z = 0;
  unsigned rows = 3, columns = 4;
  bool is_signed = false;
  int base = 0; // stored value of pixel (r, c) is base + 10 r + c
  bool with_sequence = false;
  bool with_pixels = true;
};

inline std::string slice_dataset(const slice_spec &s, bool explicit_vr) {
  std::string d;
  element(d, explicit_vr, 0x0008, 0x0060, "CS", "CT");
  if (s.with_sequence) {
    // (0008,1140) ReferencedImageSequence, undefined length: one item of undefined length holding
    // an element, then an item of defined length, then the sequence delimitation.
    le16(d, 0x0008);
    le16(d, 0x1140);
    if (explicit_vr) {
      d += "SQ";
      le16(d, 0);
    }
    le32(d, 0xFFFFFFFFu);
    le16(d, 0xFFFE);
    le16(d, 0xE000);
    le32(d, 0xFFFFFFFFu);
    element(d, explicit_vr, 0x0008, 0x1150, "UI", "1.2.3");
    le16(d, 0xFFFE);
    le16(d, 0xE00D);
    le32(d, 0);
    std::string inner;
    element(inner, explicit_vr, 0x0008, 0x1155, "UI", "1.2.3.4");
    le16(d, 0xFFFE);
    le16(d, 0xE000);
    le32(d, static_cast<std::uint32_t>(inner.size()));
    d += inner;
    le16(d, 0xFFFE);
    le16(d, 0xE0DD);
    le32(d, 0);
  }
  element(d, explicit_vr, 0x0018, 0x0050, "DS", "2.5");
  element(d, explicit_vr, 0x0020, 0x0013, "IS", std::to_string(s.instance));
  element(d, explicit_vr, 0x0020, 0x0032, "DS", "-10.5\\20.25\\" + std::to_string(s.z));
  element(d, explicit_vr, 0x0020, 0x0037, "DS", "1\\0\\0\\0\\1\\0");
  us(d, explicit_vr, 0x0028, 0x0002, 1);
  element(d, explicit_vr, 0x0028, 0x0004, "CS", "MONOCHROME2");
  us(d, explicit_vr, 0x0028, 0x0010, s.rows);
  us(d, explicit_vr, 0x0028, 0x0011, s.columns);
  element(d, explicit_vr, 0x0028, 0x0030, "DS", "0.5\\0.75");
  us(d, explicit_vr, 0x0028, 0x0100, 16);
  us(d, explicit_vr, 0x0028, 0x0101, 12);
  us(d, explicit_vr, 0x0028, 0x0102, 11);
  us(d, explicit_vr, 0x0028, 0x0103, s.is_signed ? 1 : 0);
  element(d, explicit_vr, 0x0028, 0x1052, "DS", "-1024");
  element(d, explicit_vr, 0x0028, 0x1053, "DS", "1");
  if (s.with_pixels) {
    std::string px;
    for (unsigned r = 0; r < s.rows; ++r)
      for (unsigned c = 0; c < s.columns; ++c) {
        const int v = s.base + 10 * static_cast<int>(r) + static_cast<int>(c);
        // 12 bits stored: a negative value in two's complement within those bits, and junk in
        // the four bits above, which the reader must mask off.
        const unsigned u = (static_cast<unsigned>(v) & 0x0FFF) | 0xA000;
        le16(px, u);
      }
    element(d, explicit_vr, 0x7FE0, 0x0010, "OW", px);
  }
  return d;
}

inline void write_file(const std::filesystem::path &p, const std::string &bytes) {
  std::ofstream out(p, std::ios::binary);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

struct temp_dir {
  std::filesystem::path path;
  explicit temp_dir(const std::string &name) {
    path = std::filesystem::temp_directory_path() /
           (name + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
    std::filesystem::remove_all(path);
    std::filesystem::create_directories(path);
  }
  ~temp_dir() {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
  }
};

// ── writing MAT-files ────────────────────────────────────────────────────────────────────────────

struct mat_writer {
  bool big = false; // big-endian file
  void u32(std::string &b, std::uint32_t v) const {
    if (big)
      for (int i = 3; i >= 0; --i)
        b += static_cast<char>((v >> (8 * i)) & 0xFF);
    else
      le32(b, v);
  }
  void pad8(std::string &b) const {
    while (b.size() % 8)
      b += '\0';
  }
  std::string header() const {
    std::string h = "MATLAB 5.0 MAT-file, written by libcvc's test";
    h.resize(116, ' ');
    h += std::string(8, '\0');
    if (big) {
      h += '\x01';
      h += '\x00';
      h += "MI";
    } else {
      h += '\x00';
      h += '\x01';
      h += "IM";
    }
    return h;
  }
  // A full-tag element with its data padded to 8 bytes.
  void element(std::string &b, std::uint32_t type, const std::string &data) const {
    u32(b, type);
    u32(b, static_cast<std::uint32_t>(data.size()));
    b += data;
    pad8(b);
  }
  // miMATRIX: flags, dims, name (small format when it fits in 4 bytes), real part.
  std::string matrix(const std::string &name, unsigned cls, bool logical,
                     const std::vector<std::int32_t> &dims, std::uint32_t mi_type,
                     const std::string &data) const {
    std::string m, f, d;
    u32(f, cls | (logical ? 1u << 9 : 0u));
    u32(f, 0);
    element(m, 6 /* miUINT32 */, f);
    for (auto v : dims)
      u32(d, static_cast<std::uint32_t>(v));
    element(m, 5 /* miINT32 */, d);
    if (name.size() <= 4) {
      u32(m, static_cast<std::uint32_t>(name.size()) << 16 | 1 /* miINT8 */);
      std::string n = name;
      n.resize(4, '\0');
      m += n;
    } else {
      element(m, 1, name);
    }
    element(m, mi_type, data);
    std::string out;
    u32(out, 14 /* miMATRIX */);
    u32(out, static_cast<std::uint32_t>(m.size()));
    return out + m;
  }
  // An element wrapped in miCOMPRESSED: a zlib stream of it.
  std::string compressed(const std::string &elem) const {
    std::string z = "\x78\x9C";
    z += cvc::archive::deflate(elem);
    const std::uint32_t a = cvc::archive::adler32(elem);
    for (int i = 3; i >= 0; --i)
      z += static_cast<char>((a >> (8 * i)) & 0xFF);
    std::string out;
    u32(out, 15 /* miCOMPRESSED */);
    u32(out, static_cast<std::uint32_t>(z.size()));
    return out + z;
  }
};

} // namespace cvc_test

#endif // CVC_TESTS_DICOM_MAT_WRITERS_H
