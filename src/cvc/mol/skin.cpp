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

// cvc::mol skin points (cvc/mol/skin.h): TexMol's SkinGenerator and AtomPopulator (src/Blurmaps,
// transfix/TexMol ed20eae, UT LGPL-2.1) as steppers, in memory. The arithmetic is theirs type for
// type (float positions, box and spacing; double distances), so the points are TexMol's to the bit
// (tools/texmol-goldens).

#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cvc/mol/skin.h>
#include <exception>
#include <limits>
#include <random>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace cvc {
namespace mol {

namespace {

std::string join(const std::vector<std::string> &v, const char *sep) {
  std::string out;
  for (const std::string &s : v)
    out += (out.empty() ? "" : sep) + s;
  return out;
}

// A coordinate as TexMol's float held it, widened back to the point's double. Through a volatile:
// GCC 11.4 at -O3 (the Linux Release lane) dropped a plain static_cast<float> round trip on a
// point's x and y but kept it on z, so the points weren't TexMol's.
double as_float(double v) {
  const volatile float f = static_cast<float>(v);
  return f;
}

// An atom's centre as TexMol held it, in floats: its I point.
f2d_point centre_of(const atom &a) {
  f2d_point p;
  p.interior = true;
  p.x = as_float(a.x);
  p.y = as_float(a.y);
  p.z = as_float(a.z);
  return p;
}

// The skin points taken so far, by cube, in DPG's point grid's place. A cube's side is twice the
// clash distance, so a point within the clash distance of another lies in one of the 27 cubes
// around it however the divisions round.
class point_grid {
public:
  explicit point_grid(double clash) : side(2 * clash), d2(clash * clash) {}

  // Whether a cube can be numbered for (x, y, z).
  bool holds(double x, double y, double z) const {
    constexpr double lim = 4e15; // well inside an int64, and where doubles still count by 1
    return std::fabs(x / side) < lim && std::fabs(y / side) < lim && std::fabs(z / side) < lim;
  }

  // Whether a point taken lies within the clash distance of (x, y, z): DPG's range query, the
  // squared distance at most the clash distance's square.
  bool clashes(double x, double y, double z) const {
    const key k = key_of(x, y, z);
    for (std::int64_t dx = -1; dx <= 1; ++dx)
      for (std::int64_t dy = -1; dy <= 1; ++dy)
        for (std::int64_t dz = -1; dz <= 1; ++dz) {
          const auto it = cells.find({k.x + dx, k.y + dy, k.z + dz});
          if (it == cells.end())
            continue;
          for (const std::array<double, 3> &q : it->second) {
            const double ex = q[0] - x, ey = q[1] - y, ez = q[2] - z;
            if (ex * ex + ey * ey + ez * ez <= d2)
              return true;
          }
        }
    return false;
  }

  void add(double x, double y, double z) { cells[key_of(x, y, z)].push_back({x, y, z}); }

private:
  struct key {
    std::int64_t x, y, z;
    bool operator==(const key &o) const { return x == o.x && y == o.y && z == o.z; }
  };
  struct key_hash {
    std::size_t operator()(const key &k) const noexcept {
      const std::uint64_t h = static_cast<std::uint64_t>(k.x) * 0x9E3779B97F4A7C15ull ^
                              static_cast<std::uint64_t>(k.y) * 0xC2B2AE3D27D4EB4Full ^
                              static_cast<std::uint64_t>(k.z) * 0x165667B19E3779F9ull;
      return static_cast<std::size_t>(h ^ (h >> 29));
    }
  };
  key key_of(double x, double y, double z) const {
    return {static_cast<std::int64_t>(std::floor(x / side)),
            static_cast<std::int64_t>(std::floor(y / side)),
            static_cast<std::int64_t>(std::floor(z / side))};
  }

  double side, d2;
  std::unordered_map<key, std::vector<std::array<double, 3>>, key_hash> cells;
};

} // namespace

// ---- SkinGenerator ----

struct skin_stepper::impl {
  enum class stage { checking, normals, placing, done, failed, cancelled };

  geometry mesh; // a copy-on-write copy
  skin_params p;
  f2d_points out; // the atoms' I points, from the start
  stage st = stage::checking;
  std::exception_ptr error;
  std::atomic<bool> cancel_requested{false};

  std::size_t nverts = 0, nfaces = 0;
  std::vector<geometry::vector_t> normals; // "normals": made from the faces
  bool own_normals = false;
  std::size_t cursor = 0; // the face ("normals", then a vertex) or vertex ("placing") it is on
  int pass = 0;           // "normals": 0 adds the faces up, 1 makes unit vectors
  std::size_t taken_count = 0;
  bool taken = false;
  point_grid grid;

  impl(const molecule &m, const geometry &surface, skin_params params)
      : mesh(surface), p(std::move(params)), grid(p.clash_distance > 0 ? p.clash_distance : 1) {
    out.points.reserve(m.atoms.size());
    for (const atom &a : m.atoms)
      out.points.push_back(centre_of(a));
  }

  const geometry::normals_t &vertex_normals() const {
    return own_normals ? normals : mesh.const_normals();
  }

  // "checking": the parameters, the molecule and the surface.
  void check_step(std::size_t &budget) {
    const std::vector<std::string> bad = params_validate(p);
    if (!bad.empty())
      throw std::invalid_argument("skin_points: " + join(bad, "; "));
    if (out.points.empty())
      throw std::invalid_argument("skin_points: the molecule has no atoms");
    grid = point_grid(p.clash_distance);
    nverts = static_cast<std::size_t>(mesh.num_points());
    const std::size_t nn = mesh.num_points() ? mesh.const_normals().size() : 0;
    if (nn != 0 && nn != nverts)
      throw std::invalid_argument("skin_points: the surface has " + std::to_string(nn) +
                                  " normals for " + std::to_string(nverts) + " vertices");
    const auto check_index = [&](geometry::index_t i) {
      if (i >= nverts)
        throw std::invalid_argument("skin_points: a face of the surface names vertex " +
                                    std::to_string(i) + " of " + std::to_string(nverts));
    };
    if (nverts > 0) {
      for (const geometry::tri_t &t : mesh.const_tris())
        for (geometry::index_t i : t)
          check_index(i);
      for (const geometry::quad_t &q : mesh.const_quads())
        for (geometry::index_t i : q)
          check_index(i);
      nfaces = static_cast<std::size_t>(mesh.num_tris() + mesh.num_quads());
    }
    if (nverts > 0 && nn == 0 && nfaces == 0)
      throw std::invalid_argument("skin_points: the surface has neither normals nor faces to "
                                  "make them from");
    budget = budget > 1 ? budget - 1 : 0;
    cursor = 0;
    if (nverts > 0 && nn == 0) {
      own_normals = true;
      normals.assign(nverts, geometry::vector_t{{0.0, 0.0, 0.0}});
      pass = 0;
      st = stage::normals;
    } else {
      st = nverts > 0 ? stage::placing : stage::done;
    }
  }

  // A face's normal, as long as twice its area (a quad's, its two triangles' (a, b, c), (a, c, d)),
  // added to each of its vertices'.
  void add_triangle(geometry::index_t a, geometry::index_t b, geometry::index_t c) {
    const geometry::points_t &pts = mesh.const_points();
    const geometry::point_t &pa = pts[a], &pb = pts[b], &pc = pts[c];
    const double u[3] = {pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
    const double v[3] = {pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2]};
    const double n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2],
                         u[0] * v[1] - u[1] * v[0]};
    for (geometry::index_t i : {a, b, c})
      for (int k = 0; k < 3; ++k)
        normals[i][k] += n[k];
  }

  // "normals": the faces' normals added up at their vertices, then each made a unit vector.
  void normals_step(std::size_t &budget) {
    if (pass == 0) {
      const std::size_t ntris = static_cast<std::size_t>(mesh.num_tris());
      while (cursor < nfaces && budget > 0) {
        if (cursor < ntris) {
          const geometry::tri_t &t = mesh.const_tris()[cursor];
          add_triangle(t[0], t[1], t[2]);
        } else {
          const geometry::quad_t &q = mesh.const_quads()[cursor - ntris];
          add_triangle(q[0], q[1], q[2]);
          add_triangle(q[0], q[2], q[3]);
        }
        ++cursor;
        --budget;
      }
      if (cursor < nfaces)
        return;
      pass = 1;
      cursor = 0;
    }
    while (cursor < nverts && budget > 0) {
      geometry::vector_t &n = normals[cursor];
      const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
      if (len > 0)
        for (int k = 0; k < 3; ++k)
          n[k] /= len;
      ++cursor;
      --budget;
    }
    if (cursor < nverts)
      return;
    cursor = 0;
    st = stage::placing;
  }

  // "placing": SkinGenerator::populate's loop. Each vertex moved along its normal by the probe and
  // the band is a skin point unless one taken lies within the clash distance.
  void place_step(std::size_t &budget) {
    const double dist = p.probe_radius + p.band_width;
    const geometry::points_t &pts = mesh.const_points();
    const geometry::normals_t &ns = vertex_normals();
    while (cursor < nverts && budget > 0) {
      const geometry::point_t &v = pts[cursor];
      const geometry::vector_t &n = ns[cursor];
      const double x = v[0] + n[0] * dist;
      const double y = v[1] + n[1] * dist;
      const double z = v[2] + n[2] * dist;
      if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) || !grid.holds(x, y, z))
        throw std::invalid_argument("skin_points: vertex " + std::to_string(cursor) +
                                    " of the surface, or its normal, isn't a finite number "
                                    "within reach");
      if (!grid.clashes(x, y, z)) {
        grid.add(x, y, z);
        f2d_point s;
        s.interior = false;
        s.x = x;
        s.y = y;
        s.z = z;
        out.points.push_back(s);
        ++taken_count;
      }
      ++cursor;
      --budget;
    }
    if (cursor < nverts)
      return;
    release();
    st = stage::done;
  }

  void release() {
    mesh = geometry();
    normals = {};
    grid = point_grid(1);
  }

  void must_be_done(const char *what) const {
    if (st == stage::failed)
      std::rethrow_exception(error);
    if (st != stage::done)
      throw std::logic_error(std::string("skin_stepper::") + what + ": not done");
  }
};

skin_stepper::skin_stepper(const molecule &m, const geometry &surface, skin_params params)
    : _impl(std::make_unique<impl>(m, surface, std::move(params))) {}
skin_stepper::~skin_stepper() = default;
skin_stepper::skin_stepper(skin_stepper &&) noexcept = default;
skin_stepper &skin_stepper::operator=(skin_stepper &&) noexcept = default;

bool skin_stepper::step(std::size_t budget) {
  impl &d = *_impl;
  if (d.st == impl::stage::failed)
    std::rethrow_exception(d.error);
  if (d.st == impl::stage::done || d.st == impl::stage::cancelled)
    return true;
  if (d.cancel_requested.load(std::memory_order_acquire)) {
    d.st = impl::stage::cancelled;
    d.release();
    d.out = {};
    return true;
  }
  std::size_t left = budget == 0 ? std::numeric_limits<std::size_t>::max() : budget;
  try {
    while (left > 0 && d.st != impl::stage::done) {
      switch (d.st) {
      case impl::stage::checking:
        d.check_step(left);
        break;
      case impl::stage::normals:
        d.normals_step(left);
        break;
      case impl::stage::placing:
        d.place_step(left);
        break;
      default:
        left = 0;
        break;
      }
    }
  } catch (...) {
    d.error = std::current_exception();
    d.st = impl::stage::failed;
    d.release();
    d.out = {};
    throw;
  }
  return d.st == impl::stage::done;
}

bool skin_stepper::done() const { return _impl->st == impl::stage::done; }

const char *skin_stepper::phase() const {
  switch (_impl->st) {
  case impl::stage::checking:
    return "checking";
  case impl::stage::normals:
    return "normals";
  case impl::stage::placing:
    return "placing";
  case impl::stage::done:
    return "done";
  case impl::stage::failed:
    return "failed";
  case impl::stage::cancelled:
    return "cancelled";
  }
  return "failed";
}

double skin_stepper::progress() const {
  const impl &d = *_impl;
  // Normals (when made) to 0.3, placing the rest.
  const double n0 = d.own_normals ? 0.3 : 0.0;
  switch (d.st) {
  case impl::stage::checking:
    return 0.0;
  case impl::stage::normals: {
    const double whole = static_cast<double>(d.nfaces + d.nverts);
    const double done = static_cast<double>(d.pass == 0 ? d.cursor : d.nfaces + d.cursor);
    return whole > 0 ? 0.3 * done / whole : 0.3;
  }
  case impl::stage::placing:
    return n0 + (1.0 - n0) * (d.nverts ? static_cast<double>(d.cursor) / d.nverts : 1.0);
  case impl::stage::done:
    return 1.0;
  default:
    return 0.0;
  }
}

std::string skin_stepper::status() const {
  const impl &d = *_impl;
  char b[160];
  switch (d.st) {
  case impl::stage::placing:
    std::snprintf(b, sizeof b, "placing: vertex %zu of %zu, %zu skin points", d.cursor, d.nverts,
                  d.taken_count);
    return b;
  case impl::stage::done:
    std::snprintf(b, sizeof b, "%zu skin points from %zu vertices, %zu atoms", d.taken_count,
                  d.nverts, d.out.points.size() - d.taken_count);
    return b;
  default:
    return phase();
  }
}

void skin_stepper::cancel() { _impl->cancel_requested.store(true, std::memory_order_release); }

f2d_points skin_stepper::take() {
  impl &d = *_impl;
  d.must_be_done("take");
  if (d.taken)
    throw std::logic_error("skin_stepper::take: already taken");
  d.taken = true;
  return std::move(d.out);
}

f2d_points skin_points(const molecule &m, const geometry &surface, const skin_params &params) {
  skin_stepper s(m, surface, params);
  s.step(0);
  return s.take();
}

std::unique_ptr<result_job<f2d_points>> skin_points_job(const molecule &m, const geometry &surface,
                                                        const skin_params &params) {
  return make_result_job(std::make_unique<skin_stepper>(m, surface, params));
}

// ---- AtomPopulator ----

struct populate_stepper::impl {
  enum class stage { checking, interior, cells, shuffling, placing, done, failed, cancelled };

  // An atom as AtomPopulator held it: a float position and radius.
  struct ball {
    float pos[3];
    float radius;
  };

  std::vector<ball> atoms;
  populate_params p;
  f2d_points out; // the atoms' I points, from the start
  stage st = stage::checking;
  std::exception_ptr error;
  std::atomic<bool> cancel_requested{false};

  // The grid: TexMol's m_Dim, m_Orig (= m_Min), m_Max and m_Span.
  unsigned d[3] = {0, 0, 0};
  float mn[3] = {0, 0, 0}, mx[3] = {0, 0, 0}, span[3] = {0, 0, 0};
  float max_rad = 0; // "checking": the box's padding
  std::size_t nverts = 0, ncells = 0;
  std::vector<std::uint8_t> inside;  // a grid point inside an atom's grown sphere
  std::vector<std::size_t> boundary; // the boundary cells, ascending
  std::vector<std::size_t> order;    // "shuffling", "placing": the boundary cells, shuffled
  std::vector<std::uint8_t> present; // "placing": a cell with a skin point (atomPresent)
  std::vector<std::size_t> skin;     // the cells that got one, in order
  std::mt19937 gen;
  std::size_t cursor = 0; // the atom, cell or boundary cell it is on
  bool taken = false;

  impl(const molecule &m, populate_params params) : p(std::move(params)) {
    atoms.reserve(m.atoms.size());
    out.points.reserve(m.atoms.size());
    for (const atom &a : m.atoms) {
      atoms.push_back({{static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(a.z)},
                       static_cast<float>(a.radius)});
      out.points.push_back(centre_of(a));
    }
  }

  // "checking": the parameters, then the box (BlurMapsDataManager::getBoundingBox with the integer
  // probe radius floor(2 probe + 1) and no blur), then the grid.
  void check_step(std::size_t &budget) {
    if (cursor == 0) {
      const std::vector<std::string> bad = params_validate(p);
      if (!bad.empty())
        throw std::invalid_argument("populate_skin: " + join(bad, "; "));
      if (atoms.empty())
        throw std::invalid_argument("populate_skin: the molecule has no atoms");
    }
    const int iprobe = static_cast<int>(p.probe_radius * 2 + 1);
    while (cursor < atoms.size() && budget > 0) {
      const ball &b = atoms[cursor];
      for (int a = 0; a < 3; ++a) {
        mn[a] = cursor == 0 ? b.pos[a] : (b.pos[a] < mn[a] ? b.pos[a] : mn[a]);
        mx[a] = cursor == 0 ? b.pos[a] : (b.pos[a] > mx[a] ? b.pos[a] : mx[a]);
      }
      float radius = b.radius;
      radius += iprobe;
      if (max_rad < radius)
        max_rad = radius;
      ++cursor;
      --budget;
    }
    if (cursor < atoms.size())
      return;
    for (int a = 0; a < 3; ++a) {
      mn[a] -= 4 * max_rad;
      mx[a] += 4 * max_rad;
      d[a] = static_cast<unsigned>(p.dims[static_cast<std::size_t>(a)]);
      span[a] = (mx[a] - mn[a]) / static_cast<float>(d[a] - 1);
      if (!(span[a] > 0) || !std::isfinite(span[a]))
        throw std::invalid_argument("populate_skin: the box is flat or not finite along an axis");
    }
    const std::size_t plane = static_cast<std::size_t>(d[0]) * d[1];
    nverts = plane * d[2];
    if (plane / d[0] != d[1] || nverts / plane != d[2])
      throw std::invalid_argument("populate_skin: the grid is too large");
    ncells = static_cast<std::size_t>(d[0] - 1) * (d[1] - 1) * (d[2] - 1);
    inside.assign(nverts, 0);
    cursor = 0;
    st = stage::interior;
  }

  // "interior": AtomPopulator::getSasInterior, an atom a unit. A grid point is inside where an
  // atom's sphere grown by the probe holds it, strictly. (TexMol counted them in a byte, which
  // wraps.)
  void interior_step(std::size_t &budget) {
    while (cursor < atoms.size() && budget > 0) {
      const ball &b = atoms[cursor];
      float radius = b.radius;
      radius += p.probe_radius;
      const double max_r = radius + 1;
      double c[3];
      unsigned amin[3], amax[3];
      for (int j = 0; j < 3; ++j) {
        c[j] = (b.pos[j] - mn[j]) / span[j];
        c[j] = ((c[j] - std::floor(c[j])) >= 0.5) ? std::ceil(c[j]) : std::floor(c[j]);
      }
      for (int j = 0; j < 3; ++j) {
        int lo = static_cast<int>(c[j] - (max_r / span[j]) - 1);
        lo = lo < 0 ? 0 : lo;
        amin[j] = static_cast<unsigned>(lo);
        // As TexMol compared it, the int as an unsigned.
        const unsigned hi = static_cast<unsigned>(static_cast<int>(c[j] + (max_r / span[j]) + 1));
        amax[j] = hi > d[j] ? d[j] : hi;
      }
      const double cx = b.pos[0], cy = b.pos[1], cz = b.pos[2];
      const double r2 = radius * radius;
      for (unsigned l = amin[2]; l < amax[2]; ++l)
        for (unsigned k = amin[1]; k < amax[1]; ++k)
          for (unsigned j = amin[0]; j < amax[0]; ++j) {
            const float px = mn[0] + static_cast<float>(j) * span[0];
            const float py = mn[1] + static_cast<float>(k) * span[1];
            const float pz = mn[2] + static_cast<float>(l) * span[2];
            const double r = (cx - px) * (cx - px) + (cy - py) * (cy - py) + (cz - pz) * (cz - pz);
            if (r < r2)
              inside[j + k * static_cast<std::size_t>(d[0]) +
                     l * static_cast<std::size_t>(d[0]) * d[1]] = 1;
          }
      ++cursor;
      --budget;
    }
    if (cursor < atoms.size())
      return;
    cursor = 0;
    st = stage::cells;
  }

  // "cells": AtomPopulator::getSasBoundaryCells, a cell a unit: a cell with corners inside and
  // corners out is on the boundary.
  void cells_step(std::size_t &budget) {
    const std::size_t cx = d[0] - 1, cy = d[1] - 1;
    const std::size_t sy = d[0], sz = static_cast<std::size_t>(d[0]) * d[1];
    while (cursor < ncells && budget > 0) {
      const std::size_t x = cursor % cx, y = (cursor / cx) % cy, z = cursor / (cx * cy);
      const std::size_t v = x + y * sy + z * sz;
      const std::size_t corners[8] = {v,      v + 1,      v + sy,      v + sy + 1,
                                      v + sz, v + sz + 1, v + sz + sy, v + sz + sy + 1};
      bool in = false, outside = false;
      for (std::size_t c : corners)
        (inside[c] ? in : outside) = true;
      if (in && outside)
        boundary.push_back(cursor);
      ++cursor;
      --budget;
    }
    if (cursor < ncells)
      return;
    inside = {};
    if (boundary.empty())
      throw std::runtime_error("populate_skin: no cell of the grid crosses the solvent-accessible "
                               "surface (TexMol failed here too); try a finer grid");
    order = boundary;
    gen.seed(static_cast<std::uint32_t>(p.seed));
    cursor = 0;
    st = stage::shuffling;
  }

  // "shuffling": AtomPopulator::populateAtomList's mix, a boundary cell a unit: cell c swapped with
  // cell floor(u n), u a draw over [0, 1], TexMol's rand() / RAND_MAX.
  void shuffle_step(std::size_t &budget) {
    const std::size_t n = order.size();
    const int ni = static_cast<int>(n);
    while (cursor < n && budget > 0) {
      const int draw = static_cast<int>(gen() >> 1);
      const double r = static_cast<double>(draw) / static_cast<double>(0x7fffffff);
      int index = static_cast<int>(r * ni);
      if (index >= ni)
        index = ni - 1;
      if (index < 0)
        index = 0;
      std::swap(order[cursor], order[static_cast<std::size_t>(index)]);
      ++cursor;
      --budget;
    }
    if (cursor < n)
      return;
    present.assign(ncells, 0);
    cursor = 0;
    st = stage::placing;
  }

  // "placing": the rest of populateAtomList, a boundary cell a unit (AtomPopulator::addAtom's
  // window): a skin point at the cell's centre unless one lies within the probe's reach in cells.
  void place_step(std::size_t &budget) {
    const int ext[3] = {static_cast<int>(p.probe_radius / span[0]),
                        static_cast<int>(p.probe_radius / span[1]),
                        static_cast<int>(p.probe_radius / span[2])};
    const int cxn = static_cast<int>(d[0]) - 1, cyn = static_cast<int>(d[1]) - 1,
              czn = static_cast<int>(d[2]) - 1;
    while (cursor < order.size() && budget > 0) {
      const std::size_t cell = order[cursor];
      const int x = static_cast<int>(cell % static_cast<std::size_t>(cxn));
      const int y =
          static_cast<int>((cell / static_cast<std::size_t>(cxn)) % static_cast<std::size_t>(cyn));
      const int z = static_cast<int>(cell / (static_cast<std::size_t>(cxn) * cyn));
      const int lo[3] = {x - ext[0] < 0 ? 0 : x - ext[0], y - ext[1] < 0 ? 0 : y - ext[1],
                         z - ext[2] < 0 ? 0 : z - ext[2]};
      const int hi[3] = {x + ext[0] >= cxn ? cxn - 1 : x + ext[0],
                         y + ext[1] >= cyn ? cyn - 1 : y + ext[1],
                         z + ext[2] >= czn ? czn - 1 : z + ext[2]};
      bool clash = false;
      for (int i = lo[0]; i <= hi[0] && !clash; ++i)
        for (int j = lo[1]; j <= hi[1] && !clash; ++j)
          for (int k = lo[2]; k <= hi[2] && !clash; ++k)
            if (present[static_cast<std::size_t>(k) * cxn * cyn +
                        static_cast<std::size_t>(j) * cxn + static_cast<std::size_t>(i)])
              clash = true;
      if (!clash) {
        f2d_point s;
        s.interior = false;
        s.x = as_float(mn[0] + (x + 0.5) * span[0]);
        s.y = as_float(mn[1] + (y + 0.5) * span[1]);
        s.z = as_float(mn[2] + (z + 0.5) * span[2]);
        out.points.push_back(s);
        present[cell] = 1;
        skin.push_back(cell);
      }
      ++cursor;
      --budget;
    }
    if (cursor < order.size())
      return;
    present = {};
    order = {};
    st = stage::done;
  }

  void release() {
    inside = present = {};
    order = boundary = skin = {};
    out = {};
  }

  void must_be_done(const char *what) const {
    if (st == stage::failed)
      std::rethrow_exception(error);
    if (st != stage::done)
      throw std::logic_error(std::string("populate_stepper::") + what + ": not done");
  }
};

populate_stepper::populate_stepper(const molecule &m, populate_params params)
    : _impl(std::make_unique<impl>(m, std::move(params))) {}
populate_stepper::~populate_stepper() = default;
populate_stepper::populate_stepper(populate_stepper &&) noexcept = default;
populate_stepper &populate_stepper::operator=(populate_stepper &&) noexcept = default;

bool populate_stepper::step(std::size_t budget) {
  impl &d = *_impl;
  if (d.st == impl::stage::failed)
    std::rethrow_exception(d.error);
  if (d.st == impl::stage::done || d.st == impl::stage::cancelled)
    return true;
  if (d.cancel_requested.load(std::memory_order_acquire)) {
    d.st = impl::stage::cancelled;
    d.release();
    return true;
  }
  std::size_t left = budget == 0 ? std::numeric_limits<std::size_t>::max() : budget;
  try {
    while (left > 0 && d.st != impl::stage::done) {
      switch (d.st) {
      case impl::stage::checking:
        d.check_step(left);
        break;
      case impl::stage::interior:
        d.interior_step(left);
        break;
      case impl::stage::cells:
        d.cells_step(left);
        break;
      case impl::stage::shuffling:
        d.shuffle_step(left);
        break;
      case impl::stage::placing:
        d.place_step(left);
        break;
      default:
        left = 0;
        break;
      }
    }
  } catch (...) {
    d.error = std::current_exception();
    d.st = impl::stage::failed;
    d.release();
    throw;
  }
  return d.st == impl::stage::done;
}

bool populate_stepper::done() const { return _impl->st == impl::stage::done; }

const char *populate_stepper::phase() const {
  switch (_impl->st) {
  case impl::stage::checking:
    return "checking";
  case impl::stage::interior:
    return "interior";
  case impl::stage::cells:
    return "cells";
  case impl::stage::shuffling:
    return "shuffling";
  case impl::stage::placing:
    return "placing";
  case impl::stage::done:
    return "done";
  case impl::stage::failed:
    return "failed";
  case impl::stage::cancelled:
    return "cancelled";
  }
  return "failed";
}

double populate_stepper::progress() const {
  const impl &d = *_impl;
  const auto part = [](std::size_t at, std::size_t of) {
    return of ? static_cast<double>(at) / static_cast<double>(of) : 1.0;
  };
  // checking to 0.05, interior to 0.6, cells to 0.85, shuffling to 0.9, placing to 1.
  switch (d.st) {
  case impl::stage::checking:
    return 0.05 * part(d.cursor, d.atoms.size());
  case impl::stage::interior:
    return 0.05 + 0.55 * part(d.cursor, d.atoms.size());
  case impl::stage::cells:
    return 0.6 + 0.25 * part(d.cursor, d.ncells);
  case impl::stage::shuffling:
    return 0.85 + 0.05 * part(d.cursor, d.order.size());
  case impl::stage::placing:
    return 0.9 + 0.1 * part(d.cursor, d.order.size());
  case impl::stage::done:
    return 1.0;
  default:
    return 0.0;
  }
}

std::string populate_stepper::status() const {
  const impl &d = *_impl;
  char b[200];
  switch (d.st) {
  case impl::stage::placing:
    std::snprintf(b, sizeof b, "placing: boundary cell %zu of %zu, %zu skin points", d.cursor,
                  d.order.size(), d.skin.size());
    return b;
  case impl::stage::done:
    std::snprintf(b, sizeof b, "%zu skin points from %zu boundary cells of a %ux%ux%u grid",
                  d.skin.size(), d.boundary.size(), d.d[0], d.d[1], d.d[2]);
    return b;
  default:
    return phase();
  }
}

void populate_stepper::cancel() { _impl->cancel_requested.store(true, std::memory_order_release); }

populated_skin populate_stepper::take() {
  impl &d = *_impl;
  d.must_be_done("take");
  if (d.taken)
    throw std::logic_error("populate_stepper::take: already taken");
  d.taken = true;
  populated_skin r;
  r.points = std::move(d.out);
  r.dims = {static_cast<int>(d.d[0]), static_cast<int>(d.d[1]), static_cast<int>(d.d[2])};
  r.box = {d.mn[0], d.mn[1], d.mn[2], d.mx[0], d.mx[1], d.mx[2]};
  r.boundary = std::move(d.boundary);
  r.skin = std::move(d.skin);
  return r;
}

populated_skin populate_skin(const molecule &m, const populate_params &params) {
  populate_stepper s(m, params);
  s.step(0);
  return s.take();
}

std::unique_ptr<result_job<populated_skin>> populate_skin_job(const molecule &m,
                                                              const populate_params &params) {
  return make_result_job(std::make_unique<populate_stepper>(m, params));
}

} // namespace mol
} // namespace cvc
