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
#include <cvc/geometry/geometry.h>
#include <cvc/image/image.h>
#include <cvc/state/state_volume_codec.h>
#include <cvc/volume/volume.h>
#include <initializer_list>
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
    left -= 2 * nf;
    body += 2 * nf;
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

// ---- volume codec ----

std::vector<unsigned char> encode_volume(const boost::any &val) {
  const volume &vol = boost::any_cast<const volume &>(val);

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
  const geometry &geo = boost::any_cast<const geometry &>(val);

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

  return boost::any(geo);
}

// ---- image codec ----

std::vector<unsigned char> encode_image(const boost::any &val) {
  const image &img = boost::any_cast<const image &>(val);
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
  buffer_check c;
  c.refusal = "no check for data of type '" + type_name.substr(0, 64) + "'";
  return c;
}

bool has_buffer_check(const std::string &type_name) {
  const std::vector<std::string> known = buffer_check_types();
  return std::find(known.begin(), known.end(), type_name) != known.end();
}

std::vector<std::string> buffer_check_types() {
  return {"cvc::volume", "cvc::geometry", "cvc::image"};
}

} // namespace cvc
