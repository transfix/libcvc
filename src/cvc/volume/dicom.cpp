/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// DICOM image series as volumes (dicom.h). A reader of the data set encoding (PS3.5 section 7)
// for the uncompressed little-endian transfer syntaxes, written for libcvc: the tags it needs are
// read, sequences are walked to be skipped, and the pixels are read last, slice by slice.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cvc/volume/dicom.h>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <sstream>
#include <stdexcept>

namespace cvc {
namespace {

const char *const implicit_le = "1.2.840.10008.1.2";
const char *const explicit_le = "1.2.840.10008.1.2.1";
const char *const explicit_be = "1.2.840.10008.1.2.2";
const char *const deflated_le = "1.2.840.10008.1.2.1.99";

[[noreturn]] void fail(const std::string &path, const std::string &why) {
  throw std::runtime_error(path + ": " + why);
}

std::string read_bytes(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    fail(path, "cannot open");
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

std::string trim(std::string s) {
  while (!s.empty() && (s.back() == ' ' || s.back() == '\0'))
    s.pop_back();
  std::size_t i = 0;
  while (i < s.size() && s[i] == ' ')
    ++i;
  return s.substr(i);
}

// The backslash-separated numbers of a DS or IS value.
std::vector<double> numbers(const std::string &value) {
  std::vector<double> out;
  std::stringstream ss(value);
  std::string item;
  while (std::getline(ss, item, '\\')) {
    item = trim(item);
    if (item.empty())
      continue;
    try {
      out.push_back(std::stod(item));
    } catch (const std::exception &) {
      return {};
    }
  }
  return out;
}

// VRs whose explicit-VR length is 4 bytes, after two reserved bytes (PS3.5 table 7.1-1).
bool long_vr(const char *vr) {
  const char *const vrs = "OBODOFOLOVOWSQUCUNURUT";
  for (std::size_t i = 0; vrs[i]; i += 2)
    if (vr[0] == vrs[i] && vr[1] == vrs[i + 1])
      return true;
  return false;
}

bool is_vr(const char *p) { return p[0] >= 'A' && p[0] <= 'Z' && p[1] >= 'A' && p[1] <= 'Z'; }

constexpr std::uint32_t undefined_length = 0xFFFFFFFFu;

// A data set being read: the file's bytes, where we are, and how elements are encoded.
class parser {
public:
  parser(const std::string &path, const std::string &bytes) : path_(path), b_(bytes) {}

  // One file's header. Returns false when the file is DICOM but holds no image (no PixelData).
  bool parse(dicom_slice &s) {
    s.path = path_;
    std::size_t pos = 0;
    bool explicit_vr = false;
    if (b_.size() >= 132 && b_.compare(128, 4, "DICM") == 0) {
      pos = 132;
      // The file meta group (0002) is always explicit VR little endian.
      while (pos + 8 <= b_.size() && u16(pos) == 0x0002) {
        element e = next(pos, true);
        if (e.number == 0x0010)
          s.transfer_syntax = trim(b_.substr(e.offset, e.length));
        pos = e.offset + e.length;
      }
      if (s.transfer_syntax.empty())
        s.transfer_syntax = implicit_le;
    } else {
      // A bare data set: implicit VR little endian, unless its first element carries a VR.
      s.transfer_syntax = b_.size() >= 6 && is_vr(b_.data() + 4) ? explicit_le : implicit_le;
    }
    if (s.transfer_syntax == implicit_le)
      explicit_vr = false;
    else if (s.transfer_syntax == explicit_le)
      explicit_vr = true;
    else if (s.transfer_syntax == explicit_be)
      fail(path_, "big-endian transfer syntax (" + s.transfer_syntax + ") is not read");
    else if (s.transfer_syntax == deflated_le)
      fail(path_, "deflated transfer syntax (" + s.transfer_syntax + ") is not read");
    else
      explicit_vr = true; // an encapsulated syntax: refused at PixelData, which says why

    unsigned samples = 1;
    while (pos + 8 <= b_.size()) {
      element e = next(pos, explicit_vr);
      if (e.group == 0x7FE0 && e.number == 0x0010) {
        if (e.undefined)
          fail(path_, "compressed (encapsulated) pixel data, transfer syntax " + s.transfer_syntax +
                          ", is not read");
        s.pixel_offset = e.offset;
        s.pixel_bytes = e.length;
        break;
      }
      if (e.undefined) { // a sequence (or UN) of undefined length
        pos = skip_undefined(e.offset, explicit_vr && e.vr != "UN");
        continue;
      }
      if (e.offset + e.length > b_.size())
        fail(path_, "truncated data set");
      take(e, s, samples);
      pos = e.offset + e.length;
    }
    if (!s.pixel_offset)
      return false;
    if (s.pixel_offset + s.pixel_bytes > b_.size())
      fail(path_, "truncated pixel data");
    if (samples != 1 || (s.photometric != "MONOCHROME1" && s.photometric != "MONOCHROME2"))
      fail(path_, "a " + (s.photometric.empty() ? std::string("colour") : s.photometric) +
                      " image with " + std::to_string(samples) +
                      " samples per pixel: only greyscale (MONOCHROME1 or 2) is read");
    if (s.bits_allocated != 8 && s.bits_allocated != 16)
      fail(path_, std::to_string(s.bits_allocated) + " bits allocated: only 8 or 16 are read");
    if (s.bits_stored == 0 || s.bits_stored > s.bits_allocated)
      s.bits_stored = s.bits_allocated;
    if (!s.rows || !s.columns)
      fail(path_, "no Rows or Columns");
    const std::uint64_t want = std::uint64_t(s.rows) * s.columns * (s.bits_allocated / 8);
    if (s.pixel_bytes < want)
      fail(path_, "pixel data holds " + std::to_string(s.pixel_bytes) + " bytes, " +
                      std::to_string(s.rows) + " x " + std::to_string(s.columns) + " needs " +
                      std::to_string(want));
    return true;
  }

private:
  struct element {
    std::uint16_t group = 0, number = 0;
    std::string vr;
    std::size_t offset = 0; // where the value starts
    std::uint32_t length = 0;
    bool undefined = false;
  };

  std::uint16_t u16(std::size_t at) const {
    return static_cast<std::uint16_t>(static_cast<unsigned char>(b_[at]) |
                                      static_cast<unsigned char>(b_[at + 1]) << 8);
  }
  std::uint32_t u32(std::size_t at) const {
    return std::uint32_t(u16(at)) | std::uint32_t(u16(at + 2)) << 16;
  }

  element next(std::size_t pos, bool explicit_vr) const {
    if (pos + 8 > b_.size())
      fail(path_, "truncated data set");
    element e;
    e.group = u16(pos);
    e.number = u16(pos + 2);
    if (e.group == 0xFFFE) { // item and delimitation tags carry no VR
      e.length = u32(pos + 4);
      e.offset = pos + 8;
    } else if (explicit_vr) {
      e.vr.assign(b_, pos + 4, 2);
      if (!is_vr(e.vr.data()))
        fail(path_, "bad VR at byte " + std::to_string(pos + 4));
      if (long_vr(e.vr.data())) {
        if (pos + 12 > b_.size())
          fail(path_, "truncated data set");
        e.length = u32(pos + 8);
        e.offset = pos + 12;
      } else {
        e.length = u16(pos + 6);
        e.offset = pos + 8;
      }
    } else {
      e.length = u32(pos + 4);
      e.offset = pos + 8;
    }
    e.undefined = e.length == undefined_length;
    if (e.undefined)
      e.length = 0;
    return e;
  }

  // Past a sequence of undefined length whose items start at `pos`: to just after its sequence
  // delimitation item. Nested sequences are walked the same way.
  std::size_t skip_undefined(std::size_t pos, bool explicit_vr) const {
    while (pos + 8 <= b_.size()) {
      element item = next(pos, explicit_vr);
      if (item.group != 0xFFFE)
        fail(path_, "bad sequence item at byte " + std::to_string(pos));
      if (item.number == 0xE0DD) // sequence delimitation
        return item.offset;
      if (item.number != 0xE000)
        fail(path_, "bad sequence item at byte " + std::to_string(pos));
      if (!item.undefined) {
        pos = item.offset + item.length;
        continue;
      }
      // An item of undefined length: its elements, to the item delimitation.
      pos = item.offset;
      for (;;) {
        element e = next(pos, explicit_vr);
        if (e.group == 0xFFFE && e.number == 0xE00D) {
          pos = e.offset;
          break;
        }
        pos = e.undefined ? skip_undefined(e.offset, explicit_vr && e.vr != "UN")
                          : e.offset + e.length;
        if (pos > b_.size())
          fail(path_, "truncated sequence");
      }
    }
    fail(path_, "unterminated sequence");
  }

  std::string text(const element &e) const { return trim(b_.substr(e.offset, e.length)); }
  unsigned us(const element &e) const { return e.length >= 2 ? u16(e.offset) : 0; }

  void take(const element &e, dicom_slice &s, unsigned &samples) const {
    const std::uint32_t tag = std::uint32_t(e.group) << 16 | e.number;
    switch (tag) {
    case 0x00180050: {
      const auto v = numbers(text(e));
      if (!v.empty())
        s.slice_thickness = v[0];
      break;
    }
    case 0x00200013: {
      const auto v = numbers(text(e));
      if (!v.empty())
        s.instance = static_cast<std::int64_t>(v[0]);
      break;
    }
    case 0x00200032: {
      const auto v = numbers(text(e));
      if (v.size() == 3) {
        std::copy(v.begin(), v.end(), s.position.begin());
        s.has_position = true;
      }
      break;
    }
    case 0x00200037: {
      const auto v = numbers(text(e));
      if (v.size() == 6)
        std::copy(v.begin(), v.end(), s.orientation.begin());
      break;
    }
    case 0x00280002:
      samples = us(e);
      break;
    case 0x00280004:
      s.photometric = text(e);
      break;
    case 0x00280010:
      s.rows = us(e);
      break;
    case 0x00280011:
      s.columns = us(e);
      break;
    case 0x00280030: {
      const auto v = numbers(text(e));
      if (v.size() == 2)
        s.pixel_spacing = {v[0], v[1]};
      break;
    }
    case 0x00280100:
      s.bits_allocated = us(e);
      break;
    case 0x00280101:
      s.bits_stored = us(e);
      break;
    case 0x00280103:
      s.is_signed = us(e) == 1;
      break;
    case 0x00281052: {
      const auto v = numbers(text(e));
      if (!v.empty())
        s.intercept = v[0];
      break;
    }
    case 0x00281053: {
      const auto v = numbers(text(e));
      if (!v.empty())
        s.slope = v[0];
      break;
    }
    default:
      break;
    }
  }

  const std::string &path_;
  const std::string &b_;
};

bool read_slice(const std::string &path, dicom_slice &s) {
  const std::string bytes = read_bytes(path);
  return parser(path, bytes).parse(s);
}

double dot(const std::array<double, 3> &a, const std::array<double, 3> &b) {
  return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

bool close(double a, double b, double rel = 1e-4) {
  return std::fabs(a - b) <= rel * std::max({1.0, std::fabs(a), std::fabs(b)});
}

// The stored value of pixel `i` of a slice's pixel data, masked to its bits stored and
// sign-extended when signed.
double stored_value(const unsigned char *p, std::size_t i, const dicom_slice &s) {
  std::uint32_t v =
      s.bits_allocated == 8 ? p[i] : std::uint32_t(p[2 * i]) | std::uint32_t(p[2 * i + 1]) << 8;
  const std::uint32_t mask = s.bits_stored >= 32 ? 0xFFFFFFFFu : (1u << s.bits_stored) - 1;
  v &= mask;
  if (s.is_signed && (v >> (s.bits_stored - 1)) & 1)
    return static_cast<double>(static_cast<std::int64_t>(v) - (std::int64_t(1) << s.bits_stored));
  return static_cast<double>(v);
}

} // namespace

std::vector<std::size_t> dicom_series::instance_rank() const {
  std::vector<std::size_t> order(slices.size());
  std::iota(order.begin(), order.end(), std::size_t(0));
  std::stable_sort(order.begin(), order.end(), [this](std::size_t a, std::size_t b) {
    if (slices[a].instance != slices[b].instance)
      return slices[a].instance < slices[b].instance;
    return slices[a].path < slices[b].path;
  });
  std::vector<std::size_t> rank(slices.size());
  for (std::size_t r = 0; r < order.size(); ++r)
    rank[order[r]] = r;
  return rank;
}

bool looks_like_dicom(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  char h[132] = {};
  in.read(h, sizeof h);
  const std::streamsize n = in.gcount();
  if (n >= 132 && std::memcmp(h + 128, "DICM", 4) == 0)
    return true;
  if (n < 8)
    return false;
  const unsigned group = static_cast<unsigned char>(h[0]) | static_cast<unsigned char>(h[1]) << 8;
  return group == 0x0008 || group == 0x0002;
}

dicom_slice read_dicom_header(const std::string &path) {
  dicom_slice s;
  if (!read_slice(path, s))
    fail(path, "a DICOM file without an image (no PixelData)");
  return s;
}

dicom_series read_dicom_series(const std::string &dir) {
  namespace fs = std::filesystem;
  std::error_code ec;
  if (!fs::is_directory(dir, ec))
    fail(dir, "not a folder");
  std::vector<std::string> files;
  for (const auto &entry : fs::directory_iterator(dir, ec))
    if (entry.is_regular_file(ec) && looks_like_dicom(entry.path().string()))
      files.push_back(entry.path().string());
  if (ec)
    fail(dir, "cannot list: " + ec.message());
  std::sort(files.begin(), files.end());
  if (files.empty())
    fail(dir, "no DICOM files");
  return read_dicom_series(files);
}

dicom_series read_dicom_series(const std::vector<std::string> &files) {
  dicom_series series;
  for (const auto &f : files) {
    dicom_slice s;
    if (read_slice(f, s)) // a DICOM file without an image (a DICOMDIR) is skipped
      series.slices.push_back(std::move(s));
  }
  if (series.slices.empty())
    throw std::runtime_error("no DICOM images among " + std::to_string(files.size()) + " files");

  const dicom_slice &a = series.slices.front();
  for (const auto &s : series.slices) {
    if (s.rows != a.rows || s.columns != a.columns)
      fail(s.path, std::to_string(s.columns) + " x " + std::to_string(s.rows) + " pixels, " +
                       a.path + " " + std::to_string(a.columns) + " x " + std::to_string(a.rows) +
                       ": not one series");
    if (s.bits_allocated != a.bits_allocated || s.bits_stored != a.bits_stored ||
        s.is_signed != a.is_signed)
      fail(s.path, "a pixel format other than " + a.path + "'s: not one series");
    if (!close(s.pixel_spacing[0], a.pixel_spacing[0]) ||
        !close(s.pixel_spacing[1], a.pixel_spacing[1]))
      fail(s.path, "a pixel spacing other than " + a.path + "'s: not one series");
    for (int i = 0; i < 6; ++i)
      if (!close(s.orientation[i], a.orientation[i]))
        fail(s.path, "an orientation other than " + a.path + "'s: not one series");
  }

  const std::array<double, 3> row{a.orientation[0], a.orientation[1], a.orientation[2]};
  const std::array<double, 3> col{a.orientation[3], a.orientation[4], a.orientation[5]};
  series.normal = {row[1] * col[2] - row[2] * col[1], row[2] * col[0] - row[0] * col[2],
                   row[0] * col[1] - row[1] * col[0]};

  const bool positioned = std::all_of(series.slices.begin(), series.slices.end(),
                                      [](const dicom_slice &s) { return s.has_position; });
  auto where = [&](const dicom_slice &s) { return dot(s.position, series.normal); };
  if (positioned) {
    std::stable_sort(series.slices.begin(), series.slices.end(),
                     [&](const dicom_slice &x, const dicom_slice &y) {
                       const double dx = where(x), dy = where(y);
                       return dx != dy ? dx < dy : x.instance < y.instance;
                     });
  } else { // no positions: InstanceNumber order, spaced by the slice thickness
    std::stable_sort(series.slices.begin(), series.slices.end(),
                     [](const dicom_slice &x, const dicom_slice &y) {
                       return x.instance != y.instance ? x.instance < y.instance : x.path < y.path;
                     });
  }

  const std::size_t n = series.slices.size();
  if (n == 1 || !positioned) {
    series.slice_spacing = a.slice_thickness > 0 ? a.slice_thickness : 1.0;
    return series;
  }
  std::vector<double> gaps;
  for (std::size_t k = 0; k + 1 < n; ++k)
    gaps.push_back(where(series.slices[k + 1]) - where(series.slices[k]));
  std::vector<double> sorted = gaps;
  std::nth_element(sorted.begin(), sorted.begin() + sorted.size() / 2, sorted.end());
  series.slice_spacing = sorted[sorted.size() / 2];
  if (series.slice_spacing <= 0)
    throw std::runtime_error("slices repeat the same positions: more than one series?");
  for (std::size_t k = 0; k < gaps.size(); ++k) {
    const double err = std::fabs(gaps[k] - series.slice_spacing);
    series.max_spacing_error = std::max(series.max_spacing_error, err);
    if (err > 0.01 * series.slice_spacing)
      fail(series.slices[k + 1].path, "is " + std::to_string(gaps[k]) + " mm from " +
                                          series.slices[k].path + ", the series' spacing is " +
                                          std::to_string(series.slice_spacing) +
                                          " mm: uneven or repeated slices (more than one series?)");
  }
  return series;
}

bool dicom_is_axial(const dicom_series &series) {
  if (series.slices.empty() || !series.slices.front().has_position)
    return false;
  const std::array<double, 6> axial{1, 0, 0, 0, 1, 0};
  for (int i = 0; i < 6; ++i)
    if (!close(series.slices.front().orientation[i], axial[i], 1e-6))
      return false;
  return true;
}

bounding_box dicom_box(const dicom_series &series) {
  if (series.slices.empty())
    throw std::runtime_error("dicom_box: an empty series");
  const dicom_slice &a = series.slices.front();
  const uint64 nx = a.columns, ny = a.rows, nz = series.slices.size();
  // Spacing: between columns along x, between rows along y, the slice spacing along z.
  const double sx = a.pixel_spacing[1], sy = a.pixel_spacing[0], sz = series.slice_spacing;
  const bool axial = dicom_is_axial(series);
  const double x0 = axial ? a.position[0] : 0, y0 = axial ? a.position[1] : 0,
               z0 = axial ? a.position[2] : 0;
  // A single row, column or slice still gets one spacing of extent, so the box is not flat.
  return bounding_box(x0, y0, z0, x0 + sx * double(nx > 1 ? nx - 1 : 1),
                      y0 + sy * double(ny > 1 ? ny - 1 : 1), z0 + sz * double(nz > 1 ? nz - 1 : 1));
}

volume dicom_volume(app &ctx, const dicom_series &series, dicom_voxels voxels) {
  if (series.slices.empty())
    throw std::runtime_error("dicom_volume: an empty series");
  const dicom_slice &a = series.slices.front();
  const uint64 nx = a.columns, ny = a.rows, nz = series.slices.size();

  data_type type = Float;
  if (voxels == dicom_voxels::stored) {
    if (a.is_signed)
      fail(a.path, "signed stored values: the volume has no signed 16-bit type, read them "
                   "rescaled");
    type = a.bits_allocated == 8 ? UChar : UShort;
    for (const auto &s : series.slices)
      if (s.slope != a.slope || s.intercept != a.intercept)
        fail(s.path, "a rescale other than " + a.path + "'s: stored values would not share one");
  }

  const bool is_axial = dicom_is_axial(series);
  volume out(ctx, dimension(nx, ny, nz), type, dicom_box(series));
  unsigned char *raw = *out;
  const std::size_t plane = std::size_t(nx) * ny;
  for (std::size_t k = 0; k < nz; ++k) {
    const dicom_slice &s = series.slices[k];
    const std::string bytes = read_bytes(s.path);
    if (s.pixel_offset + s.pixel_bytes > bytes.size())
      fail(s.path, "changed since its header was read");
    const auto *p = reinterpret_cast<const unsigned char *>(bytes.data() + s.pixel_offset);
    if (type == Float) {
      auto *dst = reinterpret_cast<float *>(raw) + k * plane;
      for (std::size_t i = 0; i < plane; ++i)
        dst[i] = static_cast<float>(stored_value(p, i, s) * s.slope + s.intercept);
    } else if (type == UShort) {
      auto *dst = reinterpret_cast<std::uint16_t *>(raw) + k * plane;
      for (std::size_t i = 0; i < plane; ++i)
        dst[i] = static_cast<std::uint16_t>(stored_value(p, i, s));
    } else {
      auto *dst = raw + k * plane;
      for (std::size_t i = 0; i < plane; ++i)
        dst[i] = static_cast<unsigned char>(stored_value(p, i, s));
    }
  }

  std::ostringstream d;
  if (type == Float)
    d << "DICOM rescaled values (stored x slope + intercept)";
  else
    d << "DICOM stored values; rescaled = stored x " << a.slope << " + " << a.intercept;
  if (!is_axial)
    d << "; orientation " << a.orientation[0] << "\\" << a.orientation[1] << "\\"
      << a.orientation[2] << "\\" << a.orientation[3] << "\\" << a.orientation[4] << "\\"
      << a.orientation[5] << " not applied";
  out.desc(d.str());
  out.unsetMinMax(); // written through the raw buffer: min and max are found when asked for
  return out;
}

} // namespace cvc
