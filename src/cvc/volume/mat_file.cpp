/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// MATLAB Level 5 MAT-files (mat_file.h), from MathWorks' published "MAT-File Format" (the data
// element tags, the small data element format, miCOMPRESSED, and the miMATRIX subelements).

#include <algorithm>
#include <cstring>
#include <cvc/utility/archive.h>
#include <cvc/volume/mat_file.h>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace cvc {
namespace {

// Data types (mi*) and array classes (mx*), as the format numbers them.
enum : std::uint32_t {
  miINT8 = 1,
  miUINT8 = 2,
  miINT16 = 3,
  miUINT16 = 4,
  miINT32 = 5,
  miUINT32 = 6,
  miSINGLE = 7,
  miDOUBLE = 9,
  miINT64 = 12,
  miUINT64 = 13,
  miMATRIX = 14,
  miCOMPRESSED = 15,
  miUTF8 = 16,
  miUTF16 = 17,
  miUTF32 = 18,
};

enum : unsigned {
  mxCELL = 1,
  mxSTRUCT = 2,
  mxOBJECT = 3,
  mxCHAR = 4,
  mxSPARSE = 5,
  mxDOUBLE = 6,
  mxSINGLE = 7,
  mxINT8 = 8,
  mxUINT8 = 9,
  mxINT16 = 10,
  mxUINT16 = 11,
  mxINT32 = 12,
  mxUINT32 = 13,
  mxINT64 = 14,
  mxUINT64 = 15,
};

std::size_t mi_size(std::uint32_t t) {
  switch (t) {
  case miINT8:
  case miUINT8:
  case miUTF8:
    return 1;
  case miINT16:
  case miUINT16:
  case miUTF16:
    return 2;
  case miINT32:
  case miUINT32:
  case miSINGLE:
  case miUTF32:
    return 4;
  case miDOUBLE:
  case miINT64:
  case miUINT64:
    return 8;
  default:
    return 0;
  }
}

std::size_t class_size(mat_class c) {
  switch (c) {
  case mat_class::int8:
  case mat_class::uint8:
    return 1;
  case mat_class::int16:
  case mat_class::uint16:
    return 2;
  case mat_class::int32:
  case mat_class::uint32:
  case mat_class::single:
    return 4;
  default:
    return 8;
  }
}

// A run of bytes in the file's byte order, and a cursor over its data elements.
class elements {
public:
  elements(const std::string &path, const char *p, std::size_t n, bool swap)
      : path_(path), p_(p), n_(n), swap_(swap) {}

  struct element {
    std::uint32_t type = 0;
    const char *data = nullptr;
    std::size_t bytes = 0;
  };

  bool done() const { return pos_ >= n_; }

  // The next data element: a full tag (type, byte count) or the small format (byte count in the
  // upper 16 bits, data in the tag's second word). Data is padded to 8 bytes, except compressed.
  element next() {
    if (pos_ + 8 > n_)
      fail("truncated data element");
    const std::uint32_t w0 = u32(p_ + pos_);
    element e;
    if (w0 >> 16) {
      e.type = w0 & 0xFFFF;
      e.bytes = w0 >> 16;
      if (e.bytes > 4)
        fail("bad small data element");
      e.data = p_ + pos_ + 4;
      pos_ += 8;
      return e;
    }
    e.type = w0;
    e.bytes = u32(p_ + pos_ + 4);
    e.data = p_ + pos_ + 8;
    if (e.bytes > n_ - pos_ - 8)
      fail("truncated data element");
    const std::size_t padded = e.type == miCOMPRESSED ? e.bytes : (e.bytes + 7) / 8 * 8;
    pos_ += 8 + std::min(padded, n_ - pos_ - 8);
    return e;
  }

  std::uint32_t u32(const char *q) const {
    std::uint32_t v;
    std::memcpy(&v, q, 4);
    return swap_ ? byte_swap32(v) : v;
  }

  // Not `swap32`: OpenBSD's <sys/endian.h> defines that as a macro.
  static std::uint32_t byte_swap32(std::uint32_t v) {
    return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);
  }

  [[noreturn]] void fail(const std::string &why) const {
    throw std::runtime_error(path_ + ": " + why);
  }

private:
  const std::string &path_;
  const char *p_;
  std::size_t n_;
  std::size_t pos_ = 0;
  bool swap_;
};

// A T read from `q`, byte-swapped when the file's byte order is not the host's.
template <class T> T load(const char *q, bool swap) {
  char b[sizeof(T)];
  std::memcpy(b, q, sizeof(T));
  if (swap)
    for (std::size_t i = 0; i < sizeof(T) / 2; ++i)
      std::swap(b[i], b[sizeof(T) - 1 - i]);
  T v;
  std::memcpy(&v, b, sizeof(T));
  return v;
}

// Convert `count` elements stored as mi type `t` to class `c`'s C type, into `out`.
template <class C>
void convert_to(std::string &out, const char *q, std::uint32_t t, std::uint64_t count, bool swap) {
  out.resize(count * sizeof(C));
  C *dst = reinterpret_cast<C *>(&out[0]);
  const std::size_t sz = mi_size(t);
  for (std::uint64_t i = 0; i < count; ++i, q += sz) {
    switch (t) {
    case miINT8:
      dst[i] = static_cast<C>(load<std::int8_t>(q, false));
      break;
    case miUINT8:
      dst[i] = static_cast<C>(load<std::uint8_t>(q, false));
      break;
    case miINT16:
      dst[i] = static_cast<C>(load<std::int16_t>(q, swap));
      break;
    case miUINT16:
      dst[i] = static_cast<C>(load<std::uint16_t>(q, swap));
      break;
    case miINT32:
      dst[i] = static_cast<C>(load<std::int32_t>(q, swap));
      break;
    case miUINT32:
      dst[i] = static_cast<C>(load<std::uint32_t>(q, swap));
      break;
    case miSINGLE:
      dst[i] = static_cast<C>(load<float>(q, swap));
      break;
    case miDOUBLE:
      dst[i] = static_cast<C>(load<double>(q, swap));
      break;
    case miINT64:
      dst[i] = static_cast<C>(load<std::int64_t>(q, swap));
      break;
    case miUINT64:
      dst[i] = static_cast<C>(load<std::uint64_t>(q, swap));
      break;
    default:
      break;
    }
  }
}

void convert(std::string &out, mat_class c, const char *q, std::uint32_t t, std::uint64_t count,
             bool swap) {
  switch (c) {
  case mat_class::double_:
    return convert_to<double>(out, q, t, count, swap);
  case mat_class::single:
    return convert_to<float>(out, q, t, count, swap);
  case mat_class::int8:
    return convert_to<std::int8_t>(out, q, t, count, swap);
  case mat_class::uint8:
    return convert_to<std::uint8_t>(out, q, t, count, swap);
  case mat_class::int16:
    return convert_to<std::int16_t>(out, q, t, count, swap);
  case mat_class::uint16:
    return convert_to<std::uint16_t>(out, q, t, count, swap);
  case mat_class::int32:
    return convert_to<std::int32_t>(out, q, t, count, swap);
  case mat_class::uint32:
    return convert_to<std::uint32_t>(out, q, t, count, swap);
  case mat_class::int64:
    return convert_to<std::int64_t>(out, q, t, count, swap);
  case mat_class::uint64:
    return convert_to<std::uint64_t>(out, q, t, count, swap);
  }
}

const char *kind_name(unsigned cls) {
  switch (cls) {
  case mxCELL:
    return "cell";
  case mxSTRUCT:
    return "struct";
  case mxOBJECT:
    return "object";
  case mxCHAR:
    return "char";
  case mxSPARSE:
    return "sparse";
  default:
    return "unknown class";
  }
}

// One miMATRIX element's subelements: a numeric array into `f.arrays`, anything else into
// `f.skipped`.
void read_matrix(const std::string &path, const char *p, std::size_t n, bool swap, mat_file &f) {
  elements els(path, p, n, swap);
  if (els.done()) // an empty matrix element (MATLAB writes these for empty variables)
    return;
  const auto flags = els.next();
  if (flags.type != miUINT32 || flags.bytes < 8)
    els.fail("bad array flags");
  const std::uint32_t f0 = els.u32(flags.data);
  const unsigned cls = f0 & 0xFF;
  const bool complex = (f0 >> 11) & 1, logical = (f0 >> 9) & 1;

  const auto dims_el = els.next();
  if (dims_el.type != miINT32 || dims_el.bytes % 4)
    els.fail("bad dimensions");
  std::vector<std::uint64_t> dims;
  std::uint64_t count = 1;
  for (std::size_t i = 0; i < dims_el.bytes / 4; ++i) {
    const auto d = static_cast<std::int32_t>(els.u32(dims_el.data + 4 * i));
    if (d < 0)
      els.fail("a negative dimension");
    dims.push_back(static_cast<std::uint64_t>(d));
    count *= static_cast<std::uint64_t>(d);
  }
  const auto name_el = els.next();
  if (name_el.type != miINT8)
    els.fail("bad array name");
  const std::string name(name_el.data, name_el.bytes);

  mat_class c;
  switch (cls) {
  case mxDOUBLE:
    c = mat_class::double_;
    break;
  case mxSINGLE:
    c = mat_class::single;
    break;
  case mxINT8:
    c = mat_class::int8;
    break;
  case mxUINT8:
    c = mat_class::uint8;
    break;
  case mxINT16:
    c = mat_class::int16;
    break;
  case mxUINT16:
    c = mat_class::uint16;
    break;
  case mxINT32:
    c = mat_class::int32;
    break;
  case mxUINT32:
    c = mat_class::uint32;
    break;
  case mxINT64:
    c = mat_class::int64;
    break;
  case mxUINT64:
    c = mat_class::uint64;
    break;
  default:
    f.skipped.push_back(name + " (" + kind_name(cls) + ")");
    return;
  }
  const auto real = els.next();
  const std::size_t sz = mi_size(real.type);
  if (!sz)
    els.fail("variable " + name + ": an unknown data type " + std::to_string(real.type));
  if (real.bytes / sz != count)
    els.fail("variable " + name + ": " + std::to_string(real.bytes / sz) + " elements, its " +
             "dimensions say " + std::to_string(count));
  mat_array a;
  a.name = name;
  a.cls = c;
  a.logical = logical;
  a.complex = complex;
  a.dims = std::move(dims);
  convert(a.data, c, real.data, real.type, count, swap);
  f.arrays.push_back(std::move(a));
}

} // namespace

const char *mat_class_name(mat_class c) {
  switch (c) {
  case mat_class::double_:
    return "double";
  case mat_class::single:
    return "single";
  case mat_class::int8:
    return "int8";
  case mat_class::uint8:
    return "uint8";
  case mat_class::int16:
    return "int16";
  case mat_class::uint16:
    return "uint16";
  case mat_class::int32:
    return "int32";
  case mat_class::uint32:
    return "uint32";
  case mat_class::int64:
    return "int64";
  case mat_class::uint64:
    return "uint64";
  }
  return "?";
}

std::uint64_t mat_array::count() const {
  std::uint64_t n = 1;
  for (auto d : dims)
    n *= d;
  return n;
}

double mat_array::at(std::uint64_t i) const {
  const char *q = data.data() + i * class_size(cls);
  switch (cls) {
  case mat_class::double_:
    return load<double>(q, false);
  case mat_class::single:
    return load<float>(q, false);
  case mat_class::int8:
    return load<std::int8_t>(q, false);
  case mat_class::uint8:
    return load<std::uint8_t>(q, false);
  case mat_class::int16:
    return load<std::int16_t>(q, false);
  case mat_class::uint16:
    return load<std::uint16_t>(q, false);
  case mat_class::int32:
    return load<std::int32_t>(q, false);
  case mat_class::uint32:
    return load<std::uint32_t>(q, false);
  case mat_class::int64:
    return static_cast<double>(load<std::int64_t>(q, false));
  case mat_class::uint64:
    return static_cast<double>(load<std::uint64_t>(q, false));
  }
  return 0;
}

const mat_array &mat_file::array(const std::string &name) const {
  for (const auto &a : arrays)
    if (a.name == name)
      return a;
  std::string names;
  for (const auto &a : arrays)
    names += (names.empty() ? "" : ", ") + a.name;
  throw std::runtime_error("no numeric variable " + name +
                           " (it has: " + (names.empty() ? std::string("none") : names) + ")");
}

mat_file read_mat_file(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    throw std::runtime_error(path + ": cannot open");
  std::ostringstream ss;
  ss << in.rdbuf();
  const std::string b = ss.str();
  if (b.size() >= 520 && b.compare(512, 8, "\x89HDF\r\n\x1a\n") == 0)
    throw std::runtime_error(path + ": a MATLAB v7.3 file (HDF5) is not read; save it with "
                                    "-v7 or read it as HDF5");
  if (b.size() < 128)
    throw std::runtime_error(path + ": too short for a MAT-file");
  bool swap;
  if (b[126] == 'I' && b[127] == 'M')
    swap = false;
  else if (b[126] == 'M' && b[127] == 'I')
    swap = true;
  else
    throw std::runtime_error(path + ": not a Level 5 MAT-file (no endian indicator)");

  mat_file f;
  f.header = b.substr(0, 116);
  while (!f.header.empty() && (f.header.back() == ' ' || f.header.back() == '\0'))
    f.header.pop_back();

  elements top(path, b.data() + 128, b.size() - 128, swap);
  while (!top.done()) {
    const auto e = top.next();
    if (e.type == miMATRIX) {
      read_matrix(path, e.data, e.bytes, swap, f);
    } else if (e.type == miCOMPRESSED) {
      const std::string inner = archive::zlib_decompress(std::string_view(e.data, e.bytes));
      elements in_el(path, inner.data(), inner.size(), swap);
      while (!in_el.done()) {
        const auto m = in_el.next();
        if (m.type == miMATRIX)
          read_matrix(path, m.data, m.bytes, swap, f);
      }
    } // other top-level elements (none in practice) are skipped
  }
  return f;
}

volume mat_volume(app &ctx, const mat_array &a) {
  const auto d = [&](std::size_t i) { return i < a.dims.size() ? a.dims[i] : 1; };
  const uint64 nx = d(1), ny = d(0), nz = d(2);
  return mat_volume(ctx, a,
                    bounding_box(0, 0, 0, double(nx > 1 ? nx - 1 : 1), double(ny > 1 ? ny - 1 : 1),
                                 double(nz > 1 ? nz - 1 : 1)));
}

volume mat_volume(app &ctx, const mat_array &a, const bounding_box &box) {
  if (a.dims.size() > 3)
    for (std::size_t i = 3; i < a.dims.size(); ++i)
      if (a.dims[i] != 1)
        throw std::runtime_error("variable " + a.name + " has " + std::to_string(a.dims.size()) +
                                 " dimensions: a volume takes at most three");
  const auto d = [&](std::size_t i) { return i < a.dims.size() ? a.dims[i] : 1; };
  const uint64 rows = d(0), cols = d(1), slices = d(2);
  if (!rows || !cols || !slices)
    throw std::runtime_error("variable " + a.name + " is empty");

  data_type type = Double;
  if (a.logical || a.cls == mat_class::uint8)
    type = UChar;
  else if (a.cls == mat_class::uint16)
    type = UShort;
  else if (a.cls == mat_class::uint32)
    type = UInt;
  else if (a.cls == mat_class::single)
    type = Float;

  // x = column, y = row, z = slice: voxel (x, y, z) is element y + rows * (x + cols * z).
  volume out(ctx, dimension(cols, rows, slices), type, box);
  unsigned char *raw = *out;
  const std::size_t esz = class_size(a.cls), vsz = data_type_sizes[type];
  // The class's own bytes when the voxel type is that type (uint8, uint16, uint32, single), else
  // the value converted: double for Double, and a logical stored in a class other than uint8.
  const bool same = type != Double && esz == vsz;
  for (uint64 z = 0; z < slices; ++z)
    for (uint64 x = 0; x < cols; ++x) {
      const std::uint64_t src0 = rows * (x + cols * z);
      for (uint64 y = 0; y < rows; ++y) {
        unsigned char *dst = raw + (x + cols * (y + rows * z)) * vsz;
        if (same) {
          std::memcpy(dst, a.data.data() + (src0 + y) * esz, vsz);
          continue;
        }
        const double v = a.at(src0 + y);
        if (type == Double) {
          std::memcpy(dst, &v, sizeof v);
        } else if (type == UChar) {
          *dst = static_cast<unsigned char>(v != 0);
        } else {
          throw std::runtime_error("variable " + a.name + ": unexpected element size");
        }
      }
    }
  out.desc("MATLAB " + std::string(a.logical ? "logical" : mat_class_name(a.cls)) + " array " +
           a.name);
  out.unsetMinMax();
  return out;
}

} // namespace cvc
