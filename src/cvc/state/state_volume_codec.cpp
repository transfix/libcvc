/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <boost/any.hpp>
#include <cmath>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/geometry/contours.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/height_field.h>
#include <cvc/image/image.h>
#include <cvc/model/model.h>
#include <cvc/state/state_volume_codec.h>
#include <cvc/volume/point_classes.h>
#include <cvc/volume/volume.h>
#include <initializer_list>
#include <memory>
#include <set>
#include <stdexcept>

namespace cvc {

namespace {

// ---- little-endian helpers ----

void write_u32(std::vector<unsigned char> &out, std::uint32_t v) {
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<unsigned char>((v >> (8 * i)) & 0xff));
}

void write_u64(std::vector<unsigned char> &out, std::uint64_t v) {
  for (int i = 0; i < 8; ++i)
    out.push_back(static_cast<unsigned char>((v >> (8 * i)) & 0xff));
}

void write_f64(std::vector<unsigned char> &out, double v) {
  std::uint64_t bits;
  static_assert(sizeof(double) == 8, "double must be 8 bytes");
  std::memcpy(&bits, &v, 8);
  write_u64(out, bits);
}

void write_str(std::vector<unsigned char> &out, const std::string &s) {
  write_u32(out, static_cast<std::uint32_t>(s.size()));
  out.insert(out.end(), s.begin(), s.end());
}

void write_raw(std::vector<unsigned char> &out, const unsigned char *data, std::size_t len) {
  out.insert(out.end(), data, data + len);
}

bool read_u32(const unsigned char *&p, const unsigned char *end, std::uint32_t &v) {
  if (p + 4 > end)
    return false;
  v = 0;
  for (int i = 0; i < 4; ++i)
    v |= static_cast<std::uint32_t>(p[i]) << (8 * i);
  p += 4;
  return true;
}

bool read_u64(const unsigned char *&p, const unsigned char *end, std::uint64_t &v) {
  if (p + 8 > end)
    return false;
  v = 0;
  for (int i = 0; i < 8; ++i)
    v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
  p += 8;
  return true;
}

bool read_f64(const unsigned char *&p, const unsigned char *end, double &v) {
  std::uint64_t bits;
  if (!read_u64(p, end, bits))
    return false;
  std::memcpy(&v, &bits, 8);
  return true;
}

bool read_str(const unsigned char *&p, const unsigned char *end, std::string &v) {
  std::uint32_t len;
  if (!read_u32(p, end, len))
    return false;
  if (len > static_cast<std::size_t>(end - p))
    return false;
  v.assign(reinterpret_cast<const char *>(p), len);
  p += len;
  return true;
}

std::uint64_t u64_at(const unsigned char *p) {
  std::uint64_t v = 0;
  for (int i = 0; i < 8; ++i)
    v |= static_cast<std::uint64_t>(p[i]) << (8 * i);
  return v;
}

constexpr unsigned char VOL_MAGIC[4] = {'C', 'V', 'V', '1'};
constexpr unsigned char GEO_MAGIC[4] = {'C', 'V', 'G', '1'};
constexpr unsigned char GEO_FACE_MATERIALS_TAG[4] = {'F', 'M', '0', '1'};
constexpr unsigned char GEO_UVS_TAG[4] = {'U', 'V', '0', '1'};
constexpr unsigned char IMG_MAGIC[4] = {'C', 'V', 'I', '1'};

// ---- checks, before anything is allocated (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6) ----

constexpr const char kClaimsMore[] = "a header that claims more than its bytes hold";

// The product of `factors`, when it is at most `limit` (no overflow on the way); false when it is
// more.
bool product_within(std::initializer_list<std::uint64_t> factors, std::uint64_t limit,
                    std::uint64_t &out) {
  for (const std::uint64_t f : factors)
    if (f == 0) {
      out = 0;
      return true;
    }
  std::uint64_t p = 1;
  for (const std::uint64_t f : factors) {
    if (p > limit / f)
      return false;
    p *= f;
  }
  out = p;
  return true;
}

std::string past(const std::string &what, std::uint64_t n, std::uint64_t cap) {
  return std::to_string(n) + " " + what + ", past its cap of " + std::to_string(cap);
}

// The checks common to every kind once its body is measured: what the object holds against
// max_bytes, and in a strict check no byte left over.
void finish_check(buffer_check &c, std::uint64_t left_over, const buffer_caps &caps) {
  if (!c.refusal.empty())
    return;
  if (caps.strict && left_over != 0)
    c.refusal = std::to_string(left_over) + " bytes after its body";
  else if (caps.max_bytes && c.bytes > caps.max_bytes)
    c.refusal = "a buffer of " + std::to_string(c.bytes) + " bytes, past the " +
                std::to_string(caps.max_bytes) + " it may hold";
}

buffer_check check_volume(const unsigned char *data, std::size_t size, const buffer_caps &caps) {
  buffer_check c;
  const unsigned char *p = data;
  const unsigned char *const end = data + size;
  if (size < 4 || std::memcmp(p, VOL_MAGIC, 4) != 0) {
    c.refusal = "not a volume (its magic)";
    return c;
  }
  p += 4;
  std::uint64_t dims[3];
  std::uint32_t vtype;
  double box[6];
  std::uint32_t desc_len;
  if (!read_u64(p, end, dims[0]) || !read_u64(p, end, dims[1]) || !read_u64(p, end, dims[2]) ||
      !read_u32(p, end, vtype)) {
    c.refusal = "a truncated header";
    return c;
  }
  if (vtype >= static_cast<std::uint32_t>(Undefined)) {
    c.refusal = "an unknown voxel type (" + std::to_string(vtype) + ")";
    return c;
  }
  for (double &b : box)
    if (!read_f64(p, end, b)) {
      c.refusal = "a truncated header";
      return c;
    }
  if (!read_u32(p, end, desc_len)) {
    c.refusal = "a truncated header";
    return c;
  }
  if (desc_len > static_cast<std::size_t>(end - p)) {
    c.refusal = std::string(kClaimsMore) + " (its description)";
    return c;
  }
  p += desc_len;
  if (caps.strict) {
    for (const std::uint64_t d : dims)
      if (d == 0) {
        c.refusal = "a dimension of 0";
        return c;
      }
    for (const double b : box)
      if (!std::isfinite(b)) {
        c.refusal = "bounds that are not finite";
        return c;
      }
    for (int i = 0; i < 3; ++i)
      if (box[i] > box[i + 3]) { // as bounding_box refuses them, when the decoder makes one
        c.refusal = "bounds whose minimum passes their maximum";
        return c;
      }
  }
  const std::uint64_t left = static_cast<std::uint64_t>(end - p);
  const std::uint64_t voxel_size = data_type_sizes[vtype];
  std::uint64_t voxels = 0, bytes = 0;
  if (!product_within({dims[0], dims[1], dims[2]}, ~std::uint64_t{0}, voxels) ||
      !product_within({voxels, voxel_size}, left, bytes)) {
    c.refusal = std::string(kClaimsMore) + " (" + std::to_string(dims[0]) + " x " +
                std::to_string(dims[1]) + " x " + std::to_string(dims[2]) + " voxels of " +
                std::to_string(voxel_size) + " bytes in " + std::to_string(left) + ")";
    return c;
  }
  if (caps.max_voxels && voxels > caps.max_voxels) {
    c.refusal = past("voxels", voxels, caps.max_voxels);
    return c;
  }
  c.bytes = bytes + desc_len;
  finish_check(c, left - bytes, caps);
  return c;
}

buffer_check check_geometry(const unsigned char *data, std::size_t size, const buffer_caps &caps) {
  buffer_check c;
  const unsigned char *p = data;
  const unsigned char *const end = data + size;
  if (size < 4 || std::memcmp(p, GEO_MAGIC, 4) != 0) {
    c.refusal = "not a mesh (its magic)";
    return c;
  }
  p += 4;
  std::uint32_t gtype;
  std::uint64_t n[8]; // points, normals, colours, triangles, quads, tetrahedra, hexahedra, lines
  if (!read_u32(p, end, gtype)) {
    c.refusal = "a truncated header";
    return c;
  }
  for (std::uint64_t &k : n)
    if (!read_u64(p, end, k)) {
      c.refusal = "a truncated header";
      return c;
    }
  if (gtype > static_cast<std::uint32_t>(geometry::MIXED)) {
    c.refusal = "an unknown mesh type (" + std::to_string(gtype) + ")";
    return c;
  }
  // Each array against what is left, in order: no count is trusted before its bytes are there.
  constexpr std::uint64_t each[8] = {24, 24, 24, 24, 32, 32, 64, 16};
  constexpr const char *names[8] = {"points", "normals",    "colours",   "triangles",
                                    "quads",  "tetrahedra", "hexahedra", "lines"};
  const unsigned char *at[8];
  std::uint64_t left = static_cast<std::uint64_t>(end - p);
  std::uint64_t body = 0;
  for (int i = 0; i < 8; ++i) {
    if (n[i] > left / each[i]) {
      c.refusal = std::string(kClaimsMore) + " (" + std::to_string(n[i]) + " " + names[i] + " in " +
                  std::to_string(left) + " bytes)";
      return c;
    }
    at[i] = p;
    p += n[i] * each[i];
    left -= n[i] * each[i];
    body += n[i] * each[i];
  }
  const std::uint64_t points = n[0];
  if (caps.max_vertices && points > caps.max_vertices) {
    c.refusal = past("vertices", points, caps.max_vertices);
    return c;
  }
  const std::uint64_t triangles = n[3] + 2 * n[4]; // bounded by the bytes: no overflow
  if (caps.max_triangles && triangles > caps.max_triangles) {
    c.refusal = past("triangles", triangles, caps.max_triangles);
    return c;
  }
  if (caps.strict) {
    for (int i : {1, 2})
      if (n[i] != 0 && n[i] != points) {
        c.refusal = std::string(names[i]) + " that are not one per vertex (" +
                    std::to_string(n[i]) + " for " + std::to_string(points) + ")";
        return c;
      }
    for (std::uint64_t k = 0; k < 3 * points; ++k) {
      double v;
      std::memcpy(&v, at[0] + 8 * k, 8); // little-endian, as write_f64 wrote it
      if (!std::isfinite(v)) {
        c.refusal = "a vertex that is not finite (" + std::to_string(k / 3) + ")";
        return c;
      }
    }
  }
  // Every index below the vertex count: triangles, quads, tetrahedra, hexahedra, lines.
  constexpr const char *one[5] = {"triangle", "quad", "tetrahedron", "hexahedron", "line"};
  for (int i = 3; i < 8; ++i) {
    const std::uint64_t corners = each[i] / 8;
    for (std::uint64_t e = 0; e < n[i]; ++e)
      for (std::uint64_t k = 0; k < corners; ++k) {
        const std::uint64_t v = u64_at(at[i] + 8 * (e * corners + k));
        if (v >= points) {
          c.refusal = "an index out of range (" + std::string(one[i - 3]) + " " +
                      std::to_string(e) + " names vertex " + std::to_string(v) + " of " +
                      std::to_string(points) + ")";
          return c;
        }
      }
  }
  // The optional face-material trailer.
  if (left >= 4 && std::memcmp(p, GEO_FACE_MATERIALS_TAG, 4) == 0) {
    p += 4;
    left -= 4;
    std::uint64_t nf = 0;
    const bool counted = read_u64(p, end, nf);
    if (counted)
      left -= 8;
    if (!counted || nf != n[3] + n[4] || nf > left / 2) {
      c.refusal = "bad face materials";
      return c;
    }
    p += 2 * nf;
    left -= 2 * nf;
    body += 2 * nf;
  }
  // The optional texture-coordinate trailer: one per vertex.
  if (left >= 4 && std::memcmp(p, GEO_UVS_TAG, 4) == 0) {
    p += 4;
    left -= 4;
    std::uint64_t nu = 0;
    const bool counted = read_u64(p, end, nu);
    if (counted)
      left -= 8;
    if (!counted || nu != points || nu > left / 16) {
      c.refusal = "bad texture coordinates";
      return c;
    }
    if (caps.strict)
      for (std::uint64_t k = 0; k < 2 * nu; ++k) {
        double v;
        std::memcpy(&v, p + 8 * k, 8);
        if (!std::isfinite(v)) {
          c.refusal = "a texture coordinate that is not finite (" + std::to_string(k / 2) + ")";
          return c;
        }
      }
    p += 16 * nu;
    left -= 16 * nu;
    body += 16 * nu;
  }
  c.bytes = body;
  finish_check(c, left, caps);
  return c;
}

buffer_check check_image(const unsigned char *data, std::size_t size, const buffer_caps &caps) {
  buffer_check c;
  const unsigned char *p = data;
  const unsigned char *const end = data + size;
  if (size < 4 || std::memcmp(p, IMG_MAGIC, 4) != 0) {
    c.refusal = "not a picture (its magic)";
    return c;
  }
  p += 4;
  std::uint32_t format, type, w, h;
  if (!read_u32(p, end, format) || !read_u32(p, end, type) || !read_u32(p, end, w) ||
      !read_u32(p, end, h)) {
    c.refusal = "a truncated header";
    return c;
  }
  constexpr std::uint32_t channels[] = {1, 2, 3, 4}; // GRAY, GRAY_ALPHA, RGB, RGBA
  constexpr std::uint32_t widths[] = {1, 2, 4};      // u8, u16, f32
  if (format > 3 || type > 2) {
    c.refusal =
        "an unknown pixel format (" + std::to_string(format) + ", " + std::to_string(type) + ")";
    return c;
  }
  if (w > 0x7fffffffu || h > 0x7fffffffu || (caps.strict && (w == 0 || h == 0))) {
    c.refusal = "a picture " + std::to_string(w) + " x " + std::to_string(h);
    return c;
  }
  if (caps.max_side && (w > caps.max_side || h > caps.max_side)) {
    c.refusal = "a picture " + std::to_string(w) + " x " + std::to_string(h) +
                ", past its cap of " + std::to_string(caps.max_side) + " px a side";
    return c;
  }
  const std::uint64_t pixels = static_cast<std::uint64_t>(w) * h; // < 2^62
  if (caps.max_pixels && pixels > caps.max_pixels) {
    c.refusal = past("pixels", pixels, caps.max_pixels);
    return c;
  }
  const std::uint64_t left = static_cast<std::uint64_t>(end - p);
  std::uint64_t bytes = 0;
  if (!product_within({pixels, std::uint64_t{channels[format]} * widths[type]}, left, bytes)) {
    c.refusal = std::string(kClaimsMore) + " (" + std::to_string(w) + " x " + std::to_string(h) +
                " pixels in " + std::to_string(left) + " bytes)";
    return c;
  }
  c.bytes = bytes;
  finish_check(c, left - bytes, caps);
  return c;
}

void check_or_throw(const char *who,
                    buffer_check (*check)(const unsigned char *, std::size_t, const buffer_caps &),
                    const std::vector<unsigned char> &bytes) {
  const buffer_check c = check(bytes.data(), bytes.size(), buffer_caps{});
  if (!c.refusal.empty())
    throw std::runtime_error(std::string(who) + ": " + c.refusal);
}

// The payload `val` holds: a T, or a shared_ptr to one (as the data store keeps its outputs).
template <class T> const T &payload_of(const boost::any &val) {
  if (const T *v = boost::any_cast<T>(&val))
    return *v;
  if (const auto *s = boost::any_cast<std::shared_ptr<const T>>(&val); s && *s)
    return **s;
  if (const auto *s = boost::any_cast<std::shared_ptr<T>>(&val); s && *s)
    return **s;
  throw boost::bad_any_cast();
}

// ---- volume codec ----

std::vector<unsigned char> encode_volume(const boost::any &val) {
  const volume &vol = payload_of<volume>(val);

  const std::uint64_t xdim = vol.XDim();
  const std::uint64_t ydim = vol.YDim();
  const std::uint64_t zdim = vol.ZDim();
  const std::uint32_t vtype = static_cast<std::uint32_t>(vol.voxelType());
  const std::uint64_t voxel_bytes = xdim * ydim * zdim * data_type_sizes[vol.voxelType()];

  std::vector<unsigned char> out;
  out.reserve(4 + 3 * 8 + 4 + 6 * 8 + 4 + vol.desc().size() + voxel_bytes);

  out.insert(out.end(), VOL_MAGIC, VOL_MAGIC + 4);
  write_u64(out, xdim);
  write_u64(out, ydim);
  write_u64(out, zdim);
  write_u32(out, vtype);

  write_f64(out, vol.XMin());
  write_f64(out, vol.YMin());
  write_f64(out, vol.ZMin());
  write_f64(out, vol.XMax());
  write_f64(out, vol.YMax());
  write_f64(out, vol.ZMax());

  write_str(out, vol.desc());

  const unsigned char *voxels = *vol;
  write_raw(out, voxels, static_cast<std::size_t>(voxel_bytes));

  return out;
}

boost::any decode_volume(app &ctx, const std::vector<unsigned char> &bytes) {
  check_or_throw("decode_volume", check_volume, bytes); // before anything is allocated
  const unsigned char *p = bytes.data();
  const unsigned char *end = p + bytes.size();

  if (bytes.size() < 4 || std::memcmp(p, VOL_MAGIC, 4) != 0)
    throw std::runtime_error("decode_volume: bad magic");
  p += 4;

  std::uint64_t xdim, ydim, zdim;
  std::uint32_t vtype;
  if (!read_u64(p, end, xdim) || !read_u64(p, end, ydim) || !read_u64(p, end, zdim) ||
      !read_u32(p, end, vtype))
    throw std::runtime_error("decode_volume: truncated header");

  if (vtype > static_cast<std::uint32_t>(Undefined))
    throw std::runtime_error("decode_volume: invalid voxel type");

  double minx, miny, minz, maxx, maxy, maxz;
  if (!read_f64(p, end, minx) || !read_f64(p, end, miny) || !read_f64(p, end, minz) ||
      !read_f64(p, end, maxx) || !read_f64(p, end, maxy) || !read_f64(p, end, maxz))
    throw std::runtime_error("decode_volume: truncated bounding box");

  std::string desc;
  if (!read_str(p, end, desc))
    throw std::runtime_error("decode_volume: truncated description");

  data_type dt = static_cast<data_type>(vtype);
  std::uint64_t voxel_bytes = xdim * ydim * zdim * data_type_sizes[dt];
  if (static_cast<std::size_t>(end - p) < voxel_bytes)
    throw std::runtime_error("decode_volume: truncated voxel data");

  // The volume is the registering app's (register_volume_geometry_codecs).
  dimension dim;
  dim.xdim = xdim;
  dim.ydim = ydim;
  dim.zdim = zdim;
  bounding_box bbox(minx, miny, minz, maxx, maxy, maxz);

  volume vol(ctx, p, dim, dt, bbox);
  vol.desc(desc);
  p += voxel_bytes;

  return boost::any(vol);
}

// ---- geometry codec ----

std::vector<unsigned char> encode_geometry(const boost::any &val) {
  const geometry &geo = payload_of<geometry>(val);

  const auto &pts = geo.const_points();
  const auto &nrm = geo.const_normals();
  const auto &clr = geo.const_colors();
  const auto &tri = geo.const_tris();
  const auto &qua = geo.const_quads();
  const auto &tet = geo.const_tets();
  const auto &hex = geo.const_hexs();
  const auto &lin = geo.const_lines();

  const std::uint64_t np = pts.size();
  const std::uint64_t nn = nrm.size();
  const std::uint64_t nc = clr.size();
  const std::uint64_t nt = tri.size();
  const std::uint64_t nq = qua.size();
  const std::uint64_t nte = tet.size();
  const std::uint64_t nh = hex.size();
  const std::uint64_t nl = lin.size();

  std::vector<unsigned char> out;
  // Header: 4 + 4 + 8*8 = 72 bytes
  // Body est: pts*24 + nrm*24 + clr*24 + tri*24 + qua*32 + tet*32 + hex*64 + lin*16
  out.reserve(72 + np * 24 + nn * 24 + nc * 24 + nt * 24 + nq * 32 + nte * 32 + nh * 64 + nl * 16);

  out.insert(out.end(), GEO_MAGIC, GEO_MAGIC + 4);
  write_u32(out, static_cast<std::uint32_t>(geo.get_geometry_type()));
  write_u64(out, np);
  write_u64(out, nn);
  write_u64(out, nc);
  write_u64(out, nt);
  write_u64(out, nq);
  write_u64(out, nte);
  write_u64(out, nh);
  write_u64(out, nl);

  for (const auto &pt : pts) {
    write_f64(out, pt[0]);
    write_f64(out, pt[1]);
    write_f64(out, pt[2]);
  }
  for (const auto &n : nrm) {
    write_f64(out, n[0]);
    write_f64(out, n[1]);
    write_f64(out, n[2]);
  }
  for (const auto &c : clr) {
    write_f64(out, c[0]);
    write_f64(out, c[1]);
    write_f64(out, c[2]);
  }
  for (const auto &t : tri) {
    write_u64(out, t[0]);
    write_u64(out, t[1]);
    write_u64(out, t[2]);
  }
  for (const auto &q : qua) {
    write_u64(out, q[0]);
    write_u64(out, q[1]);
    write_u64(out, q[2]);
    write_u64(out, q[3]);
  }
  for (const auto &te : tet) {
    write_u64(out, te[0]);
    write_u64(out, te[1]);
    write_u64(out, te[2]);
    write_u64(out, te[3]);
  }
  for (const auto &h : hex) {
    for (int i = 0; i < 8; ++i)
      write_u64(out, h[i]);
  }
  for (const auto &l : lin) {
    write_u64(out, l[0]);
    write_u64(out, l[1]);
  }

  // Optional trailer: per-face surface materials. Readers that predate it stop
  // after the lines and never see it, so the codec id stays v1.
  if (geo.has_face_materials()) {
    const auto &fm = geo.const_face_materials();
    out.insert(out.end(), GEO_FACE_MATERIALS_TAG, GEO_FACE_MATERIALS_TAG + 4);
    write_u64(out, fm.size());
    for (const auto m : fm) {
      out.push_back(static_cast<unsigned char>(m & 0xff));
      out.push_back(static_cast<unsigned char>(m >> 8));
    }
  }
  // Optional trailer: one texture coordinate per vertex, after the face materials.
  const auto &uv = geo.const_uvs();
  if (!uv.empty() && uv.size() == np) {
    out.insert(out.end(), GEO_UVS_TAG, GEO_UVS_TAG + 4);
    write_u64(out, uv.size());
    for (const auto &t : uv) {
      write_f64(out, t[0]);
      write_f64(out, t[1]);
    }
  }

  return out;
}

boost::any decode_geometry(app &ctx, const std::vector<unsigned char> &bytes) {
  check_or_throw("decode_geometry", check_geometry, bytes); // before any array is sized
  const unsigned char *p = bytes.data();
  const unsigned char *end = p + bytes.size();

  if (bytes.size() < 4 || std::memcmp(p, GEO_MAGIC, 4) != 0)
    throw std::runtime_error("decode_geometry: bad magic");
  p += 4;

  std::uint32_t gtype;
  std::uint64_t np, nn, nc, nt, nq, nte, nh, nl;
  if (!read_u32(p, end, gtype) || !read_u64(p, end, np) || !read_u64(p, end, nn) ||
      !read_u64(p, end, nc) || !read_u64(p, end, nt) || !read_u64(p, end, nq) ||
      !read_u64(p, end, nte) || !read_u64(p, end, nh) || !read_u64(p, end, nl))
    throw std::runtime_error("decode_geometry: truncated header");

  geometry geo(ctx);
  geo.set_geometry_type(static_cast<geometry::geometry_type>(gtype));

  auto &pts = geo.points();
  pts.resize(np);
  for (std::uint64_t i = 0; i < np; ++i) {
    if (!read_f64(p, end, pts[i][0]) || !read_f64(p, end, pts[i][1]) ||
        !read_f64(p, end, pts[i][2]))
      throw std::runtime_error("decode_geometry: truncated points");
  }

  auto &nrm = geo.normals();
  nrm.resize(nn);
  for (std::uint64_t i = 0; i < nn; ++i) {
    if (!read_f64(p, end, nrm[i][0]) || !read_f64(p, end, nrm[i][1]) ||
        !read_f64(p, end, nrm[i][2]))
      throw std::runtime_error("decode_geometry: truncated normals");
  }

  auto &clr = geo.colors();
  clr.resize(nc);
  for (std::uint64_t i = 0; i < nc; ++i) {
    if (!read_f64(p, end, clr[i][0]) || !read_f64(p, end, clr[i][1]) ||
        !read_f64(p, end, clr[i][2]))
      throw std::runtime_error("decode_geometry: truncated colors");
  }

  auto &tri = geo.tris();
  tri.resize(nt);
  for (std::uint64_t i = 0; i < nt; ++i) {
    if (!read_u64(p, end, tri[i][0]) || !read_u64(p, end, tri[i][1]) ||
        !read_u64(p, end, tri[i][2]))
      throw std::runtime_error("decode_geometry: truncated tris");
  }

  auto &qua = geo.quads();
  qua.resize(nq);
  for (std::uint64_t i = 0; i < nq; ++i) {
    if (!read_u64(p, end, qua[i][0]) || !read_u64(p, end, qua[i][1]) ||
        !read_u64(p, end, qua[i][2]) || !read_u64(p, end, qua[i][3]))
      throw std::runtime_error("decode_geometry: truncated quads");
  }

  auto &tet = geo.tets();
  tet.resize(nte);
  for (std::uint64_t i = 0; i < nte; ++i) {
    if (!read_u64(p, end, tet[i][0]) || !read_u64(p, end, tet[i][1]) ||
        !read_u64(p, end, tet[i][2]) || !read_u64(p, end, tet[i][3]))
      throw std::runtime_error("decode_geometry: truncated tets");
  }

  auto &hex = geo.hexs();
  hex.resize(nh);
  for (std::uint64_t i = 0; i < nh; ++i) {
    for (int k = 0; k < 8; ++k) {
      if (!read_u64(p, end, hex[i][k]))
        throw std::runtime_error("decode_geometry: truncated hexs");
    }
  }

  auto &lin = geo.lines();
  lin.resize(nl);
  for (std::uint64_t i = 0; i < nl; ++i) {
    if (!read_u64(p, end, lin[i][0]) || !read_u64(p, end, lin[i][1]))
      throw std::runtime_error("decode_geometry: truncated lines");
  }

  if (end - p >= 4 && std::memcmp(p, GEO_FACE_MATERIALS_TAG, 4) == 0) {
    p += 4;
    std::uint64_t nf;
    if (!read_u64(p, end, nf) || nf != nt + nq || static_cast<std::uint64_t>(end - p) < 2 * nf)
      throw std::runtime_error("decode_geometry: bad face materials");
    auto &fm = geo.face_materials();
    fm.resize(nf);
    for (std::uint64_t i = 0; i < nf; ++i, p += 2)
      fm[i] = static_cast<geometry::face_material_t>(p[0] | (p[1] << 8));
  }
  if (end - p >= 4 && std::memcmp(p, GEO_UVS_TAG, 4) == 0) {
    p += 4;
    std::uint64_t nu;
    if (!read_u64(p, end, nu) || nu != np || static_cast<std::uint64_t>(end - p) / 16 < nu)
      throw std::runtime_error("decode_geometry: bad texture coordinates");
    auto &uv = geo.uvs();
    uv.resize(nu);
    for (std::uint64_t i = 0; i < nu; ++i) {
      read_f64(p, end, uv[i][0]);
      read_f64(p, end, uv[i][1]);
    }
  }

  return boost::any(geo);
}

// ---- image codec ----

std::vector<unsigned char> encode_image(const boost::any &val) {
  const image &img = payload_of<image>(val);
  const bool empty = img.empty();
  std::vector<unsigned char> out;
  out.reserve(20 + (empty ? 0 : img.size_bytes()));
  out.insert(out.end(), IMG_MAGIC, IMG_MAGIC + 4);
  write_u32(out, static_cast<std::uint32_t>(img.format()));
  write_u32(out, static_cast<std::uint32_t>(img.type()));
  write_u32(out, empty ? 0u : static_cast<std::uint32_t>(img.width()));
  write_u32(out, empty ? 0u : static_cast<std::uint32_t>(img.height()));
  if (!empty)
    write_raw(out, img.data(), img.size_bytes());
  return out;
}

boost::any decode_image(const std::vector<unsigned char> &bytes) {
  check_or_throw("decode_image", check_image, bytes); // before the pixels are allocated
  const unsigned char *p = bytes.data() + 4;
  const unsigned char *end = bytes.data() + bytes.size();
  std::uint32_t format = 0, type = 0, w = 0, h = 0;
  read_u32(p, end, format);
  read_u32(p, end, type);
  read_u32(p, end, w);
  read_u32(p, end, h);
  if (w == 0 || h == 0)
    return boost::any(image());
  return boost::any(image(static_cast<int>(w), static_cast<int>(h),
                          static_cast<image::pixel_format>(format),
                          static_cast<image::data_type>(type), p));
}

// ---- point classes, contours and height fields (what a sandbox process decodes, SH17d) ----
// Each is walked once to check it (no `out`: nothing is allocated from its counts) and, by its
// decoder, once more to build it.

constexpr unsigned char PTS_MAGIC[4] = {'C', 'V', 'P', '1'};
constexpr unsigned char CTR_MAGIC[4] = {'C', 'V', 'C', '1'};
constexpr unsigned char HGT_MAGIC[4] = {'C', 'V', 'H', '1'};

std::uint64_t left_of(const unsigned char *p, const unsigned char *end) {
  return static_cast<std::uint64_t>(end - p);
}

// Whether `count` items of at least `each` bytes fit in what is left.
bool fits(std::uint64_t count, std::uint64_t each, const unsigned char *p,
          const unsigned char *end) {
  return count <= left_of(p, end) / each;
}

void write_i32(std::vector<unsigned char> &out, int v) {
  std::uint32_t bits;
  std::memcpy(&bits, &v, 4);
  write_u32(out, bits);
}

void write_f32(std::vector<unsigned char> &out, float v) {
  std::uint32_t bits;
  static_assert(sizeof(float) == 4, "float must be 4 bytes");
  std::memcpy(&bits, &v, 4);
  write_u32(out, bits);
}

int as_i32(std::uint32_t bits) {
  int v;
  std::memcpy(&v, &bits, 4);
  return v;
}

float as_f32(std::uint32_t bits) {
  float v;
  std::memcpy(&v, &bits, 4);
  return v;
}

void write_colour(std::vector<unsigned char> &out, const std::vector<double> &rgb) {
  write_u32(out, static_cast<std::uint32_t>(rgb.size()));
  for (const double v : rgb)
    write_f64(out, v);
}

// A colour: its count, then its values. Strict: three, each finite. `what` names its owner.
bool walk_colour(const unsigned char *&p, const unsigned char *end, const buffer_caps &caps,
                 const std::string &what, buffer_check &c, std::vector<double> *out) {
  std::uint32_t n;
  if (!read_u32(p, end, n)) {
    c.refusal = "a truncated " + what;
    return false;
  }
  if (!fits(n, 8, p, end)) {
    c.refusal =
        std::string(kClaimsMore) + " (" + what + "'s colour of " + std::to_string(n) + " values)";
    return false;
  }
  if (caps.strict && n != 3) {
    c.refusal = what + " has a colour of " + std::to_string(n) + " values, not three";
    return false;
  }
  if (out)
    out->assign(n, 0.0);
  for (std::uint32_t i = 0; i < n; ++i) {
    double v;
    read_f64(p, end, v);
    if (caps.strict && !std::isfinite(v)) {
      c.refusal = what + " has a colour that is not finite";
      return false;
    }
    if (out)
      (*out)[i] = v;
  }
  return true;
}

// Wire format: magic 'C','V','P','1'; the class count (u64); per class: its name (u32 length,
// bytes), its colour (u32 count, f64 each), radius (f64), variable and timestep (i32 each), its
// point count (u64), then three i32 voxel indices per point.
buffer_check walk_point_classes(const unsigned char *data, std::size_t size,
                                const buffer_caps &caps, point_classes *out) {
  buffer_check c;
  const unsigned char *p = data;
  const unsigned char *const end = data + size;
  if (size < 4 || std::memcmp(p, PTS_MAGIC, 4) != 0) {
    c.refusal = "not point classes (its magic)";
    return c;
  }
  p += 4;
  std::uint64_t count;
  if (!read_u64(p, end, count)) {
    c.refusal = "a truncated header";
    return c;
  }
  constexpr std::uint64_t kClassMin = 4 + 4 + 8 + 4 + 4 + 8; // a class with no name or points
  if (!fits(count, kClassMin, p, end)) {
    c.refusal = std::string(kClaimsMore) + " (" + std::to_string(count) + " classes in " +
                std::to_string(left_of(p, end)) + " bytes)";
    return c;
  }
  std::uint64_t points = 0;
  for (std::uint64_t i = 0; i < count; ++i) {
    const std::string what = "class " + std::to_string(i);
    point_class pc;
    std::uint32_t ncolour = 0;
    if (!read_str(p, end, pc.name)) {
      c.refusal = "a truncated " + what;
      return c;
    }
    if (caps.strict && pc.name.empty()) {
      c.refusal = what + " has no name";
      return c;
    }
    const unsigned char *colour_at = p;
    if (!walk_colour(p, end, caps, what, c, out ? &pc.color : nullptr))
      return c;
    read_u32(colour_at, end, ncolour);
    std::uint32_t variable, timestep;
    std::uint64_t n;
    if (!read_f64(p, end, pc.radius) || !read_u32(p, end, variable) ||
        !read_u32(p, end, timestep) || !read_u64(p, end, n)) {
      c.refusal = "a truncated " + what;
      return c;
    }
    pc.variable = as_i32(variable);
    pc.timestep = as_i32(timestep);
    if (caps.strict && (!std::isfinite(pc.radius) || pc.radius < 0)) {
      c.refusal = what + " has a radius that is not a finite size";
      return c;
    }
    if (caps.strict && (pc.variable < 0 || pc.timestep < 0)) {
      c.refusal = what + " marks a negative variable or timestep";
      return c;
    }
    if (!fits(n, 12, p, end)) {
      c.refusal = std::string(kClaimsMore) + " (" + what + "'s " + std::to_string(n) +
                  " points in " + std::to_string(left_of(p, end)) + " bytes)";
      return c;
    }
    points += n; // each n fits the buffer: no overflow
    if (caps.max_vertices && points > caps.max_vertices) {
      c.refusal = past("points", points, caps.max_vertices);
      return c;
    }
    if (out)
      pc.points.resize(3 * n);
    for (std::uint64_t j = 0; j < 3 * n; ++j) {
      std::uint32_t bits;
      read_u32(p, end, bits);
      const int v = as_i32(bits);
      if (caps.strict && v < 0) {
        c.refusal = what + " has a negative voxel index";
        return c;
      }
      if (out)
        pc.points[j] = v;
    }
    c.bytes += sizeof(point_class) + pc.name.size() + 8 * std::uint64_t{ncolour} + 12 * n;
    if (out)
      out->classes.push_back(std::move(pc));
  }
  finish_check(c, left_of(p, end), caps);
  return c;
}

buffer_check check_point_classes(const unsigned char *data, std::size_t size,
                                 const buffer_caps &caps) {
  return walk_point_classes(data, size, caps, nullptr);
}

std::vector<unsigned char> encode_point_classes(const boost::any &val) {
  const point_classes &pcs = payload_of<point_classes>(val);
  std::vector<unsigned char> out(PTS_MAGIC, PTS_MAGIC + 4);
  write_u64(out, pcs.classes.size());
  for (const point_class &pc : pcs.classes) {
    write_str(out, pc.name);
    write_colour(out, pc.color);
    write_f64(out, pc.radius);
    write_i32(out, pc.variable);
    write_i32(out, pc.timestep);
    write_u64(out, pc.points.size() / 3);
    for (std::size_t j = 0; j < pc.points.size() / 3 * 3; ++j)
      write_i32(out, pc.points[j]);
  }
  return out;
}

boost::any decode_point_classes(const std::vector<unsigned char> &bytes) {
  check_or_throw("decode_point_classes", check_point_classes, bytes);
  point_classes out;
  walk_point_classes(bytes.data(), bytes.size(), buffer_caps{}, &out);
  return boost::any(std::move(out));
}

// Wire format: magic 'C','V','C','1'; z_spacing and z_origin (f64); the component count (u64) and
// per component its name (u32 length, bytes), colour (u32 count, f64 each) and visible (u32: 0
// or 1); the slice count (u64) and per slice, in ascending index order, its index (i32), its z
// (f64, NaN when the spacing gives it) and its group count (u64); per group, in ascending name
// order, the component's name and its polygon count (u64); per polygon its vertex count (u64),
// then x, y (f64 each) per vertex.
buffer_check walk_contours(const unsigned char *data, std::size_t size, const buffer_caps &caps,
                           contour_stack *out) {
  buffer_check c;
  const unsigned char *p = data;
  const unsigned char *const end = data + size;
  if (size < 4 || std::memcmp(p, CTR_MAGIC, 4) != 0) {
    c.refusal = "not contours (its magic)";
    return c;
  }
  p += 4;
  double spacing, origin;
  std::uint64_t ncomponents;
  if (!read_f64(p, end, spacing) || !read_f64(p, end, origin) || !read_u64(p, end, ncomponents)) {
    c.refusal = "a truncated header";
    return c;
  }
  if (caps.strict && (!std::isfinite(spacing) || spacing <= 0 || !std::isfinite(origin))) {
    c.refusal = "a slice spacing or origin that is not finite";
    return c;
  }
  if (out) {
    out->z_spacing = spacing;
    out->z_origin = origin;
  }
  if (!fits(ncomponents, 4 + 4 + 4, p, end)) {
    c.refusal = std::string(kClaimsMore) + " (" + std::to_string(ncomponents) + " components)";
    return c;
  }
  std::set<std::string> names;
  for (std::uint64_t i = 0; i < ncomponents; ++i) {
    const std::string what = "component " + std::to_string(i);
    contour_component cc;
    std::uint32_t visible;
    if (!read_str(p, end, cc.name)) {
      c.refusal = "a truncated " + what;
      return c;
    }
    if (caps.strict && (cc.name.empty() || !names.insert(cc.name).second)) {
      c.refusal = what + (cc.name.empty() ? " has no name" : " has the name of another");
      return c;
    }
    if (!walk_colour(p, end, caps, what, c, out ? &cc.color : nullptr))
      return c;
    if (!read_u32(p, end, visible)) {
      c.refusal = "a truncated " + what;
      return c;
    }
    if (caps.strict && visible > 1) {
      c.refusal = what + " is neither visible nor hidden";
      return c;
    }
    cc.visible = visible != 0;
    c.bytes += sizeof(contour_component) + cc.name.size() + 24;
    if (out)
      out->components.push_back(std::move(cc));
  }
  std::uint64_t nslices;
  if (!read_u64(p, end, nslices)) {
    c.refusal = "a truncated header";
    return c;
  }
  if (!fits(nslices, 4 + 8 + 8, p, end)) {
    c.refusal = std::string(kClaimsMore) + " (" + std::to_string(nslices) + " slices)";
    return c;
  }
  std::uint64_t vertices = 0;
  int last_index = 0;
  for (std::uint64_t i = 0; i < nslices; ++i) {
    std::uint32_t index_bits;
    double z;
    std::uint64_t ngroups;
    if (!read_u32(p, end, index_bits) || !read_f64(p, end, z) || !read_u64(p, end, ngroups)) {
      c.refusal = "a truncated slice";
      return c;
    }
    const int index = as_i32(index_bits);
    const std::string what = "slice " + std::to_string(index);
    if (caps.strict && i > 0 && index <= last_index) {
      c.refusal = what + " is not after slice " + std::to_string(last_index);
      return c;
    }
    last_index = index;
    if (caps.strict && std::isinf(z)) {
      c.refusal = what + " has a plane that is not finite";
      return c;
    }
    if (!fits(ngroups, 4 + 8, p, end)) {
      c.refusal =
          std::string(kClaimsMore) + " (" + what + "'s " + std::to_string(ngroups) + " components)";
      return c;
    }
    contour_slice slice;
    slice.z = z;
    std::string last;
    for (std::uint64_t g = 0; g < ngroups; ++g) {
      std::string name;
      std::uint64_t npolys;
      if (!read_str(p, end, name) || !read_u64(p, end, npolys)) {
        c.refusal = "a truncated " + what;
        return c;
      }
      if (caps.strict && (name.empty() || (g > 0 && name <= last))) {
        c.refusal = what + "'s components are not named in order";
        return c;
      }
      if (!fits(npolys, 8, p, end)) {
        c.refusal =
            std::string(kClaimsMore) + " (" + what + "'s " + std::to_string(npolys) + " polygons)";
        return c;
      }
      std::vector<contour_polygon> polys;
      if (out)
        polys.resize(npolys);
      for (std::uint64_t k = 0; k < npolys; ++k) {
        std::uint64_t nv;
        if (!read_u64(p, end, nv)) {
          c.refusal = "a truncated " + what;
          return c;
        }
        if (!fits(nv, 16, p, end)) {
          c.refusal = std::string(kClaimsMore) + " (" + what + "'s polygon of " +
                      std::to_string(nv) + " vertices)";
          return c;
        }
        vertices += nv; // each nv fits the buffer: no overflow
        if (caps.max_vertices && vertices > caps.max_vertices) {
          c.refusal = past("vertices", vertices, caps.max_vertices);
          return c;
        }
        if (out)
          polys[k].xy.resize(2 * nv);
        for (std::uint64_t v = 0; v < 2 * nv; ++v) {
          double x;
          read_f64(p, end, x);
          if (caps.strict && !std::isfinite(x)) {
            c.refusal = what + " has a vertex that is not finite";
            return c;
          }
          if (out)
            polys[k].xy[v] = x;
        }
        c.bytes += sizeof(contour_polygon) + 16 * nv;
      }
      c.bytes += 64 + name.size();
      last = name;
      if (out)
        slice.components.emplace(std::move(name), std::move(polys));
    }
    c.bytes += sizeof(contour_slice) + 32;
    if (out)
      out->slices[index] = std::move(slice);
  }
  finish_check(c, left_of(p, end), caps);
  return c;
}

buffer_check check_contours(const unsigned char *data, std::size_t size, const buffer_caps &caps) {
  return walk_contours(data, size, caps, nullptr);
}

std::vector<unsigned char> encode_contours(const boost::any &val) {
  const contour_stack &s = payload_of<contour_stack>(val);
  std::vector<unsigned char> out(CTR_MAGIC, CTR_MAGIC + 4);
  write_f64(out, s.z_spacing);
  write_f64(out, s.z_origin);
  write_u64(out, s.components.size());
  for (const contour_component &cc : s.components) {
    write_str(out, cc.name);
    write_colour(out, cc.color);
    write_u32(out, cc.visible ? 1u : 0u);
  }
  write_u64(out, s.slices.size());
  for (const auto &[index, slice] : s.slices) {
    write_i32(out, index);
    write_f64(out, slice.z);
    write_u64(out, slice.components.size());
    for (const auto &[name, polys] : slice.components) {
      write_str(out, name);
      write_u64(out, polys.size());
      for (const contour_polygon &poly : polys) {
        write_u64(out, poly.xy.size() / 2);
        for (std::size_t v = 0; v < poly.xy.size() / 2 * 2; ++v)
          write_f64(out, poly.xy[v]);
      }
    }
  }
  return out;
}

boost::any decode_contours(const std::vector<unsigned char> &bytes) {
  check_or_throw("decode_contours", check_contours, bytes);
  contour_stack out;
  walk_contours(bytes.data(), bytes.size(), buffer_caps{}, &out);
  return boost::any(std::move(out));
}

// Wire format: magic 'C','V','H','1'; rows and cols (u32: both 0, or each at least 2); x0, y0, dx
// and dy (f64); rows * cols heights (f32, row-major, row 0 first, NaN a hole); the material count
// (u64: 0, or one per cell) and the materials (u16 each).
buffer_check walk_height_field(const unsigned char *data, std::size_t size, const buffer_caps &caps,
                               std::vector<float> *heights,
                               std::vector<geometry::face_material_t> *materials, int *dims,
                               double *frame) {
  buffer_check c;
  const unsigned char *p = data;
  const unsigned char *const end = data + size;
  if (size < 4 || std::memcmp(p, HGT_MAGIC, 4) != 0) {
    c.refusal = "not a height field (its magic)";
    return c;
  }
  p += 4;
  std::uint32_t rows, cols;
  double f[4];
  if (!read_u32(p, end, rows) || !read_u32(p, end, cols) || !read_f64(p, end, f[0]) ||
      !read_f64(p, end, f[1]) || !read_f64(p, end, f[2]) || !read_f64(p, end, f[3])) {
    c.refusal = "a truncated header";
    return c;
  }
  const bool empty = rows == 0 && cols == 0;
  if (!empty && (rows < 2 || cols < 2 || rows > 0x7fffffffu || cols > 0x7fffffffu)) {
    c.refusal = "a grid of " + std::to_string(rows) + " x " + std::to_string(cols) + " samples";
    return c;
  }
  if (!empty && (!std::isfinite(f[0]) || !std::isfinite(f[1]) || !std::isfinite(f[2]) ||
                 !std::isfinite(f[3]) || f[2] <= 0 || f[3] <= 0)) {
    c.refusal = "a grid whose origin or spacing is not finite and positive";
    return c;
  }
  const std::uint64_t samples = std::uint64_t{rows} * cols; // < 2^62
  const std::uint64_t cells = empty ? 0 : std::uint64_t{rows - 1} * (cols - 1);
  if (caps.max_vertices && samples > caps.max_vertices) {
    c.refusal = past("samples", samples, caps.max_vertices);
    return c;
  }
  if (caps.max_triangles && 2 * cells > caps.max_triangles) {
    c.refusal = past("triangles", 2 * cells, caps.max_triangles);
    return c;
  }
  if (!fits(samples, 4, p, end)) {
    c.refusal = std::string(kClaimsMore) + " (" + std::to_string(samples) + " heights in " +
                std::to_string(left_of(p, end)) + " bytes)";
    return c;
  }
  if (heights)
    heights->resize(samples);
  for (std::uint64_t i = 0; i < samples; ++i) {
    std::uint32_t bits;
    read_u32(p, end, bits);
    const float h = as_f32(bits);
    if (caps.strict && std::isinf(h)) {
      c.refusal = "a height that is not finite";
      return c;
    }
    if (heights)
      (*heights)[i] = h;
  }
  std::uint64_t nmat;
  if (!read_u64(p, end, nmat)) {
    c.refusal = "a truncated material count";
    return c;
  }
  if (nmat != 0 && nmat != cells) {
    c.refusal = std::to_string(nmat) + " materials for " + std::to_string(cells) + " cells";
    return c;
  }
  if (!fits(nmat, 2, p, end)) {
    c.refusal = std::string(kClaimsMore) + " (" + std::to_string(nmat) + " materials)";
    return c;
  }
  if (materials)
    materials->resize(nmat);
  for (std::uint64_t i = 0; i < nmat; ++i) {
    const std::uint16_t m = static_cast<std::uint16_t>(p[0] | (p[1] << 8));
    p += 2;
    if (materials)
      (*materials)[i] = m;
  }
  if (dims) {
    dims[0] = static_cast<int>(rows);
    dims[1] = static_cast<int>(cols);
  }
  if (frame)
    std::copy(f, f + 4, frame);
  // The grid and the mesh it makes: a vertex (point, normal, texture coordinate) per sample, two
  // triangles per cell, each with its material.
  c.bytes = samples * (4 + 64) + cells * (2 * 24 + 4) + nmat * 2;
  finish_check(c, left_of(p, end), caps);
  return c;
}

buffer_check check_height_field(const unsigned char *data, std::size_t size,
                                const buffer_caps &caps) {
  return walk_height_field(data, size, caps, nullptr, nullptr, nullptr, nullptr);
}

std::vector<unsigned char> encode_height_field(const boost::any &val) {
  const height_field &t = payload_of<height_field>(val);
  std::vector<unsigned char> out(HGT_MAGIC, HGT_MAGIC + 4);
  const bool empty = t.rows() < 2 || t.cols() < 2;
  write_u32(out, empty ? 0u : static_cast<std::uint32_t>(t.rows()));
  write_u32(out, empty ? 0u : static_cast<std::uint32_t>(t.cols()));
  write_f64(out, t.x0());
  write_f64(out, t.y0());
  write_f64(out, t.dx());
  write_f64(out, t.dy());
  if (!empty)
    for (const float h : t.heights())
      write_f32(out, h);
  const std::vector<geometry::face_material_t> &m = t.cell_materials();
  write_u64(out, empty ? 0 : m.size());
  if (!empty)
    for (const geometry::face_material_t id : m) {
      out.push_back(static_cast<unsigned char>(id & 0xff));
      out.push_back(static_cast<unsigned char>((id >> 8) & 0xff));
    }
  return out;
}

boost::any decode_height_field(const std::vector<unsigned char> &bytes) {
  check_or_throw("decode_height_field", check_height_field, bytes);
  std::vector<float> heights;
  std::vector<geometry::face_material_t> materials;
  int dims[2] = {0, 0};
  double frame[4] = {0, 0, 1, 1};
  walk_height_field(bytes.data(), bytes.size(), buffer_caps{}, &heights, &materials, dims, frame);
  if (dims[0] == 0)
    return boost::any(height_field());
  return boost::any(height_field(dims[0], dims[1], frame[0], frame[1], frame[2], frame[3],
                                 std::move(heights), std::move(materials)));
}

// ---- model codec (docs/roadmap/ARIADNE_SHELL_SH17.md, SH17d-6d) ----
//
// Wire format: magic 'C','V','M','1'; metres_per_source_unit (f64); the counts of materials,
// meshes, nodes and clips (u64 each). Each material: its name (u32 length, bytes), base colour
// (4 f64), metallic and roughness (f64), emissive (3 f64) and its texture's path (a string; the
// picture does not cross). Each mesh: its name, material (i32, -1: none), its geometry as a
// cvc.geometry.v1 buffer (u64 length, then the bytes), its skin (bones: u64, per bone its node,
// i32, and offset, 16 f64; first: u64, u32 each; influences: u64, per influence its bone, i32, and
// weight, f64), its morph targets (u64; per target its name, position deltas and normal deltas,
// each u64 then 3 f64 each) and rest weights (u64, f64 each). Each node: its name, transform
// (16 f64), the meshes it draws (u64, i32 each) and its children (u64, i32 each). Each clip: its
// name, duration (f64), node channels (u64; per channel its node, i32, then its position, scale and
// rotation keys, each a step flag (u32), a count (u64), the times (f64 each) and the values (3 or
// 4 f64 each)) and weights channels (u64; per channel its node, i32, step flag (u32), key count
// (u64), the times (f64 each), then per key its weights (u64, f64 each)).

constexpr unsigned char MDL_MAGIC[4] = {'C', 'V', 'M', '1'};

void write_transform(std::vector<unsigned char> &out, const model::transform_t &m) {
  for (const double v : m)
    write_f64(out, v);
}

template <class Keys, class Values>
void write_keys(std::vector<unsigned char> &out, const Keys &k, const Values &values) {
  const std::size_t n = std::min(k.t.size(), values.size());
  write_u32(out, k.step ? 1u : 0u);
  write_u64(out, n);
  for (std::size_t i = 0; i < n; ++i)
    write_f64(out, k.t[i]);
  for (std::size_t i = 0; i < n; ++i)
    for (const double v : values[i])
      write_f64(out, v);
}

std::vector<unsigned char> encode_model(const boost::any &val) {
  const model &m = payload_of<model>(val);
  std::vector<unsigned char> out(MDL_MAGIC, MDL_MAGIC + 4);
  write_f64(out, m.metres_per_source_unit);
  for (const std::size_t n : {m.materials.size(), m.meshes.size(), m.nodes.size(), m.clips.size()})
    write_u64(out, n);
  for (const material &mt : m.materials) {
    write_str(out, mt.name);
    for (const double v : mt.base_color)
      write_f64(out, v);
    write_f64(out, mt.metallic);
    write_f64(out, mt.roughness);
    for (const double v : mt.emissive)
      write_f64(out, v);
    write_str(out, mt.base_color_texture_path);
  }
  for (const model::mesh &me : m.meshes) {
    write_str(out, me.name);
    write_i32(out, me.material);
    const std::vector<unsigned char> g = encode_geometry(boost::any(me.geom));
    write_u64(out, g.size());
    write_raw(out, g.data(), g.size());
    write_u64(out, me.bones.bones.size());
    for (const model::bone &b : me.bones.bones) {
      write_i32(out, b.node);
      write_transform(out, b.offset);
    }
    write_u64(out, me.bones.first.size());
    for (const boost::uint32_t f : me.bones.first)
      write_u32(out, f);
    write_u64(out, me.bones.influences.size());
    for (const auto &[bone, weight] : me.bones.influences) {
      write_i32(out, bone);
      write_f64(out, weight);
    }
    write_u64(out, me.morphs.size());
    for (const model::morph_target &mt : me.morphs) {
      write_str(out, mt.name);
      for (const geometry::points_t *d : {&mt.position_deltas, &mt.normal_deltas}) {
        write_u64(out, d->size());
        for (const auto &v : *d)
          for (int a = 0; a < 3; ++a)
            write_f64(out, v[a]);
      }
    }
    write_u64(out, me.morph_weights.size());
    for (const double w : me.morph_weights)
      write_f64(out, w);
  }
  for (const model::node &n : m.nodes) {
    write_str(out, n.name);
    write_transform(out, n.transform);
    for (const std::vector<int> *list : {&n.meshes, &n.children}) {
      write_u64(out, list->size());
      for (const int i : *list)
        write_i32(out, i);
    }
  }
  for (const model::clip &c : m.clips) {
    write_str(out, c.name);
    write_f64(out, c.duration);
    write_u64(out, c.nodes.size());
    for (const model::clip::node_channel &ch : c.nodes) {
      write_i32(out, ch.node);
      write_keys(out, ch.position, ch.position.v);
      write_keys(out, ch.scale, ch.scale.v);
      write_keys(out, ch.rotation, ch.rotation.q);
    }
    write_u64(out, c.weights.size());
    for (const model::clip::weights_channel &wc : c.weights) {
      const std::size_t n = std::min(wc.t.size(), wc.weights.size());
      write_i32(out, wc.node);
      write_u32(out, wc.step ? 1u : 0u);
      write_u64(out, n);
      for (std::size_t i = 0; i < n; ++i)
        write_f64(out, wc.t[i]);
      for (std::size_t i = 0; i < n; ++i) {
        write_u64(out, wc.weights[i].size());
        for (const double w : wc.weights[i])
          write_f64(out, w);
      }
    }
  }
  return out;
}

// Walks a model's bytes, checking each count against what is left before it is used, and, given
// `out`, builds the model (its meshes in `ctx`). Never allocates from a count its bytes do not
// hold: what it keeps while checking is one entry per mesh and per node they count.
//
// Beyond the bytes: every index in range (a mesh's material, a bone's node (-1: none), an
// influence's bone, a node's meshes and children, a channel's node), a skin's first either none or
// one per vertex and one past the last, rising from 0 to its influence count, morph deltas none or
// one per vertex, and the nodes one tree under nodes[0], each child numbered after its parent and
// the child of one node alone, as a file's reader makes them: a node listed under two parents
// would be drawn once for each path to it, as many times as a forged buffer likes. The caps bound
// what the model draws (each node's meshes, or each mesh once with no nodes): max_vertices its
// points, max_triangles its triangles. Strict: every number finite, a duration not below 0, a
// metres_per_source_unit above 0, a step flag 0 or 1, and no byte left over.
buffer_check walk_model(const unsigned char *data, std::size_t size, const buffer_caps &caps,
                        app *ctx, model *out) {
  buffer_check c;
  const unsigned char *p = data;
  const unsigned char *const end = data + size;
  const auto refused = [&c](std::string why) {
    c.refusal = std::move(why);
    return false;
  };
  const auto u32 = [&](std::uint32_t &v, const char *what) {
    return read_u32(p, end, v) || refused(std::string("a truncated ") + what);
  };
  const auto u64 = [&](std::uint64_t &v, const char *what) {
    return read_u64(p, end, v) || refused(std::string("a truncated ") + what);
  };
  const auto f64 = [&](double &v, const char *what) {
    if (!read_f64(p, end, v))
      return refused(std::string("a truncated ") + what);
    return !caps.strict || std::isfinite(v) || refused(std::string(what) + " that is not finite");
  };
  const auto str = [&](std::string *v, const char *what) {
    std::string s;
    if (!read_str(p, end, s))
      return refused(std::string("a truncated ") + what);
    if (v)
      *v = std::move(s);
    return true;
  };
  // An index read as i32: in [lo, n).
  const auto index = [&](int &v, int lo, std::uint64_t n, const char *what) {
    std::uint32_t bits;
    if (!read_u32(p, end, bits))
      return refused(std::string("a truncated ") + what);
    v = as_i32(bits);
    if (v < lo || (v >= 0 && static_cast<std::uint64_t>(v) >= n))
      return refused(std::string(what) + " out of range (" + std::to_string(v) + " of " +
                     std::to_string(n) + ")");
    return true;
  };
  // A count of items of at least `each` bytes, against what is left.
  const auto count = [&](std::uint64_t &n, std::uint64_t each, const char *what) {
    if (!read_u64(p, end, n))
      return refused(std::string("a truncated ") + what + " count");
    if (!fits(n, each, p, end))
      return refused(std::string(kClaimsMore) + " (" + std::to_string(n) + " " + what + " in " +
                     std::to_string(left_of(p, end)) + " bytes)");
    return true;
  };
  const auto transform = [&](model::transform_t *t, const char *what) {
    for (int i = 0; i < 16; ++i) {
      double v;
      if (!f64(v, what))
        return false;
      if (t)
        (*t)[i] = v;
    }
    return true;
  };

  if (size < 4 || std::memcmp(p, MDL_MAGIC, 4) != 0) {
    c.refusal = "not a model (its magic)";
    return c;
  }
  p += 4;
  double metres;
  if (!f64(metres, "unit"))
    return c;
  if (caps.strict && metres <= 0) {
    c.refusal = "a unit of " + std::to_string(metres) + " metres";
    return c;
  }
  std::uint64_t nmat, nmesh, nnode, nclip;
  // Each item's least size: a material 80 bytes, a mesh 56, a node 148, a clip 28.
  if (!count(nmat, 80, "materials") || !count(nmesh, 56, "meshes") || !count(nnode, 148, "nodes") ||
      !count(nclip, 28, "clips"))
    return c;
  if (out) {
    out->metres_per_source_unit = metres;
    out->materials.resize(nmat);
    out->meshes.resize(nmesh);
    out->nodes.resize(nnode);
    out->clips.resize(nclip);
  }
  std::uint64_t held = 0;

  for (std::uint64_t i = 0; i < nmat; ++i) {
    material *mt = out ? &out->materials[i] : nullptr;
    double v[9];
    if (!str(mt ? &mt->name : nullptr, "material name"))
      return c;
    for (double &x : v)
      if (!f64(x, "a material's factor"))
        return c;
    if (!str(mt ? &mt->base_color_texture_path : nullptr, "material's texture path"))
      return c;
    if (mt) {
      std::copy(v, v + 4, mt->base_color.begin());
      mt->metallic = v[4];
      mt->roughness = v[5];
      std::copy(v + 6, v + 9, mt->emissive.begin());
    }
    held += 80;
  }

  // Each mesh's points and triangles, for what the nodes draw.
  std::vector<std::pair<std::uint64_t, std::uint64_t>> drawn(static_cast<std::size_t>(nmesh));
  buffer_caps one = caps; // a mesh checked whole; what the model draws is capped below
  one.max_vertices = one.max_triangles = one.max_bytes = 0;
  for (std::uint64_t i = 0; i < nmesh; ++i) {
    model::mesh *me = out ? &out->meshes[i] : nullptr;
    int mat;
    std::uint64_t glen;
    if (!str(me ? &me->name : nullptr, "mesh name") || !index(mat, -1, nmat, "a mesh's material") ||
        !u64(glen, "mesh's geometry length"))
      return c;
    if (glen > left_of(p, end)) {
      c.refusal = std::string(kClaimsMore) + " (a mesh of " + std::to_string(glen) + " bytes)";
      return c;
    }
    const buffer_check g = check_geometry(p, static_cast<std::size_t>(glen), one);
    if (!g.refusal.empty()) {
      c.refusal = "mesh " + std::to_string(i) + ": " + g.refusal;
      return c;
    }
    const std::uint64_t points = u64_at(p + 8), tris = u64_at(p + 32), quads = u64_at(p + 40);
    drawn[static_cast<std::size_t>(i)] = {points, tris + 2 * quads};
    if (me) {
      me->material = mat;
      me->geom =
          boost::any_cast<geometry>(decode_geometry(*ctx, std::vector<unsigned char>(p, p + glen)));
    }
    p += glen;
    held += g.bytes;

    std::uint64_t nb, nf, ni;
    if (!count(nb, 132, "bones"))
      return c;
    if (me)
      me->bones.bones.resize(nb);
    for (std::uint64_t b = 0; b < nb; ++b) {
      int node;
      if (!index(node, -1, nnode, "a bone's node") ||
          !transform(me ? &me->bones.bones[b].offset : nullptr, "a bone's offset"))
        return c;
      if (me)
        me->bones.bones[b].node = node;
    }
    if (!count(nf, 4, "skin firsts"))
      return c;
    if (nf != 0 && nf != points + 1) {
      c.refusal =
          "a skin of " + std::to_string(nf) + " firsts for " + std::to_string(points) + " vertices";
      return c;
    }
    if (me)
      me->bones.first.resize(nf);
    std::uint32_t last = 0;
    for (std::uint64_t k = 0; k < nf; ++k) {
      std::uint32_t f;
      read_u32(p, end, f);
      if ((k == 0 && f != 0) || f < last) {
        c.refusal = "a skin's firsts that do not rise from 0";
        return c;
      }
      last = f;
      if (me)
        me->bones.first[k] = f;
    }
    if (!count(ni, 12, "influences"))
      return c;
    if (ni != (nf ? last : 0)) {
      c.refusal =
          std::to_string(ni) + " influences where its skin names " + std::to_string(nf ? last : 0);
      return c;
    }
    if (me)
      me->bones.influences.resize(ni);
    for (std::uint64_t k = 0; k < ni; ++k) {
      int bone;
      double w;
      if (!index(bone, 0, nb, "an influence's bone") || !f64(w, "an influence's weight"))
        return c;
      if (me)
        me->bones.influences[k] = {bone, w};
    }
    held += nb * 132 + nf * 4 + ni * 16;

    std::uint64_t nm;
    if (!count(nm, 20, "morph targets"))
      return c;
    if (me)
      me->morphs.resize(nm);
    for (std::uint64_t k = 0; k < nm; ++k) {
      model::morph_target *mt = me ? &me->morphs[k] : nullptr;
      if (!str(mt ? &mt->name : nullptr, "morph target name"))
        return c;
      for (geometry::points_t *d :
           {mt ? &mt->position_deltas : nullptr, mt ? &mt->normal_deltas : nullptr}) {
        std::uint64_t nd;
        if (!count(nd, 24, "morph deltas"))
          return c;
        if (nd != 0 && nd != points) {
          c.refusal =
              std::to_string(nd) + " morph deltas for " + std::to_string(points) + " vertices";
          return c;
        }
        if (d)
          d->resize(nd);
        for (std::uint64_t v = 0; v < nd; ++v)
          for (int a = 0; a < 3; ++a) {
            double x;
            if (!f64(x, "a morph delta"))
              return c;
            if (d)
              (*d)[v][a] = x;
          }
        held += nd * 24;
      }
    }
    std::uint64_t nw;
    if (!count(nw, 8, "morph weights"))
      return c;
    if (me)
      me->morph_weights.resize(nw);
    for (std::uint64_t k = 0; k < nw; ++k) {
      double w;
      if (!f64(w, "a morph weight"))
        return c;
      if (me)
        me->morph_weights[k] = w;
    }
    held += nw * 8;
  }

  // The nodes: one tree under nodes[0], each child after its parent, under one parent alone.
  std::vector<char> parented(static_cast<std::size_t>(nnode), 0);
  std::uint64_t points = 0, triangles = 0;
  const auto draws = [&](std::uint64_t mesh) { // saturating: a forged count never wraps to small
    const auto add = [](std::uint64_t &sum, std::uint64_t n) {
      sum = n > UINT64_MAX - sum ? UINT64_MAX : sum + n;
    };
    add(points, drawn[static_cast<std::size_t>(mesh)].first);
    add(triangles, drawn[static_cast<std::size_t>(mesh)].second);
  };
  for (std::uint64_t i = 0; i < nnode; ++i) {
    model::node *n = out ? &out->nodes[i] : nullptr;
    std::uint64_t nm, nc;
    if (!str(n ? &n->name : nullptr, "node name") ||
        !transform(n ? &n->transform : nullptr, "a node's transform") ||
        !count(nm, 4, "node meshes"))
      return c;
    if (n)
      n->meshes.resize(nm);
    for (std::uint64_t k = 0; k < nm; ++k) {
      int mesh;
      if (!index(mesh, 0, nmesh, "a node's mesh"))
        return c;
      draws(static_cast<std::uint64_t>(mesh));
      if (n)
        n->meshes[k] = mesh;
    }
    if (!count(nc, 4, "node children"))
      return c;
    if (n)
      n->children.resize(nc);
    for (std::uint64_t k = 0; k < nc; ++k) {
      int child;
      if (!index(child, 0, nnode, "a node's child"))
        return c;
      if (static_cast<std::uint64_t>(child) <= i || parented[static_cast<std::size_t>(child)]) {
        c.refusal = "node " + std::to_string(child) + " under node " + std::to_string(i) +
                    ", which is not one tree with each child after its parent";
        return c;
      }
      parented[static_cast<std::size_t>(child)] = 1;
      if (n)
        n->children[k] = child;
    }
    held += 148 + 4 * (nm + nc);
  }
  for (std::uint64_t i = 1; i < nnode; ++i)
    if (!parented[static_cast<std::size_t>(i)]) {
      c.refusal = "node " + std::to_string(i) + " under no node (the nodes are not one tree)";
      return c;
    }
  if (nnode == 0)
    for (std::uint64_t i = 0; i < nmesh; ++i)
      draws(i);
  if (caps.max_vertices && points > caps.max_vertices) {
    c.refusal = past("vertices drawn", points, caps.max_vertices);
    return c;
  }
  if (caps.max_triangles && triangles > caps.max_triangles) {
    c.refusal = past("triangles drawn", triangles, caps.max_triangles);
    return c;
  }

  for (std::uint64_t i = 0; i < nclip; ++i) {
    model::clip *cl = out ? &out->clips[i] : nullptr;
    double duration;
    std::uint64_t nch;
    if (!str(cl ? &cl->name : nullptr, "clip name") || !f64(duration, "a clip's duration"))
      return c;
    if (caps.strict && duration < 0) {
      c.refusal = "a clip of " + std::to_string(duration) + " s";
      return c;
    }
    if (cl)
      cl->duration = duration;
    const auto step = [&](bool *s) {
      std::uint32_t v;
      if (!u32(v, "step flag"))
        return false;
      if (caps.strict && v > 1)
        return refused("a step flag of " + std::to_string(v));
      if (s)
        *s = v != 0;
      return true;
    };
    // A channel's keys: its step flag, count, times and `width` values each.
    const auto keys = [&](std::vector<double> *t, bool *s, int width, auto *values) {
      std::uint64_t nk;
      if (!step(s) || !count(nk, 8 * (1 + width), "keys"))
        return false;
      if (t)
        t->resize(nk);
      if (values)
        values->resize(nk);
      for (std::uint64_t k = 0; k < nk; ++k) {
        double x;
        if (!f64(x, "a key's time"))
          return false;
        if (t)
          (*t)[k] = x;
      }
      for (std::uint64_t k = 0; k < nk; ++k)
        for (int a = 0; a < width; ++a) {
          double x;
          if (!f64(x, "a key's value"))
            return false;
          if (values)
            (*values)[k][a] = x;
        }
      held += nk * 8 * (1 + width);
      return true;
    };
    if (!count(nch, 4 + 3 * 12, "channels"))
      return c;
    if (cl)
      cl->nodes.resize(nch);
    for (std::uint64_t k = 0; k < nch; ++k) {
      model::clip::node_channel *ch = cl ? &cl->nodes[k] : nullptr;
      int node;
      if (!index(node, 0, nnode, "a channel's node") ||
          !keys(ch ? &ch->position.t : nullptr, ch ? &ch->position.step : nullptr, 3,
                ch ? &ch->position.v : nullptr) ||
          !keys(ch ? &ch->scale.t : nullptr, ch ? &ch->scale.step : nullptr, 3,
                ch ? &ch->scale.v : nullptr) ||
          !keys(ch ? &ch->rotation.t : nullptr, ch ? &ch->rotation.step : nullptr, 4,
                ch ? &ch->rotation.q : nullptr))
        return c;
      if (ch)
        ch->node = node;
    }
    std::uint64_t nwc;
    if (!count(nwc, 16, "weights channels"))
      return c;
    if (cl)
      cl->weights.resize(nwc);
    for (std::uint64_t k = 0; k < nwc; ++k) {
      model::clip::weights_channel *wc = cl ? &cl->weights[k] : nullptr;
      int node;
      std::uint64_t nk;
      if (!index(node, 0, nnode, "a channel's node") || !step(wc ? &wc->step : nullptr) ||
          !count(nk, 16, "keys"))
        return c;
      if (wc) {
        wc->node = node;
        wc->t.resize(nk);
        wc->weights.resize(nk);
      }
      for (std::uint64_t j = 0; j < nk; ++j) {
        double x;
        if (!f64(x, "a key's time"))
          return c;
        if (wc)
          wc->t[j] = x;
      }
      for (std::uint64_t j = 0; j < nk; ++j) {
        std::uint64_t nw;
        if (!count(nw, 8, "weights"))
          return c;
        if (wc)
          wc->weights[j].resize(nw);
        for (std::uint64_t a = 0; a < nw; ++a) {
          double w;
          if (!f64(w, "a weight"))
            return c;
          if (wc)
            wc->weights[j][a] = w;
        }
        held += 8 + nw * 8;
      }
    }
  }
  c.bytes = held;
  finish_check(c, left_of(p, end), caps);
  return c;
}

buffer_check check_model(const unsigned char *data, std::size_t size, const buffer_caps &caps) {
  return walk_model(data, size, caps, nullptr, nullptr);
}

boost::any decode_model(app &ctx, const std::vector<unsigned char> &bytes) {
  check_or_throw("decode_model", check_model, bytes); // before anything is sized
  model m;
  walk_model(bytes.data(), bytes.size(), buffer_caps{}, &ctx, &m);
  return boost::any(std::move(m));
}

} // anonymous namespace

void register_volume_geometry_codecs(app &ctx, state_codec_registry &registry) {
  app *const a = &ctx;
  registry.register_codec(
      "cvc::volume", encode_volume,
      [a](const std::vector<unsigned char> &bytes) { return decode_volume(*a, bytes); },
      "cvc.volume.v1");
  registry.register_codec(
      "cvc::geometry", encode_geometry,
      [a](const std::vector<unsigned char> &bytes) { return decode_geometry(*a, bytes); },
      "cvc.geometry.v1");
  registry.register_codec("cvc::image", encode_image, decode_image, "cvc.image.v1");
  registry.register_codec("cvc::point_classes", encode_point_classes, decode_point_classes,
                          "cvc.point_classes.v1");
  registry.register_codec("cvc::contour_stack", encode_contours, decode_contours,
                          "cvc.contours.v1");
  registry.register_codec("cvc::height_field", encode_height_field, decode_height_field,
                          "cvc.height_field.v1");
  registry.register_codec(
      "cvc::model", encode_model,
      [a](const std::vector<unsigned char> &bytes) { return decode_model(*a, bytes); },
      "cvc.model.v1");
}

image image_from_codec(const std::vector<unsigned char> &bytes) {
  return boost::any_cast<image>(decode_image(bytes));
}

buffer_caps sandbox_buffer_caps() {
  buffer_caps c;
  c.max_vertices = std::uint64_t{16} << 20;
  c.max_triangles = std::uint64_t{32} << 20;
  c.max_voxels = std::uint64_t{1} << 30; // 1024^3
  c.max_side = 8192;                     // image_decode_limits'
  c.max_pixels = 40u * 1000u * 1000u;
  c.strict = true;
  return c;
}

buffer_check check_buffer(const std::string &type_name, const unsigned char *data, std::size_t size,
                          const buffer_caps &caps) {
  if (type_name == "cvc::volume")
    return check_volume(data, size, caps);
  if (type_name == "cvc::geometry")
    return check_geometry(data, size, caps);
  if (type_name == "cvc::image")
    return check_image(data, size, caps);
  if (type_name == "cvc::point_classes")
    return check_point_classes(data, size, caps);
  if (type_name == "cvc::contour_stack")
    return check_contours(data, size, caps);
  if (type_name == "cvc::height_field")
    return check_height_field(data, size, caps);
  if (type_name == "cvc::model")
    return check_model(data, size, caps);
  buffer_check c;
  c.refusal = "no check for data of type '" + type_name.substr(0, 64) + "'";
  return c;
}

bool has_buffer_check(const std::string &type_name) {
  const std::vector<std::string> known = buffer_check_types();
  return std::find(known.begin(), known.end(), type_name) != known.end();
}

std::vector<std::string> buffer_check_types() {
  return {"cvc::volume",        "cvc::geometry",     "cvc::image", "cvc::point_classes",
          "cvc::contour_stack", "cvc::height_field", "cvc::model"};
}

} // namespace cvc
