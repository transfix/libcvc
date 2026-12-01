/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol::ses (ses.h): TexMol's SkinRegion2 (src/Blurmaps) and SphericalPatch
// (src/SphericalPatchIntersections), transfix/TexMol ed20eae, UT LGPL-2.1, as a stepper. The
// arithmetic is theirs type for type (float positions, box and spacing; double distances), so with
// texmol_quirks the field is TexMol's to the bit (tools/texmol-goldens).

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/mol/ses.h>
#include <exception>
#include <limits>
#include <stdexcept>
#include <utility>

namespace cvc {
namespace mol {

namespace {

std::string join(const std::vector<std::string> &v, const char *sep) {
  std::string out;
  for (std::size_t i = 0; i < v.size(); ++i)
    out += (i ? sep : "") + v[i];
  return out;
}

// ---- SphericalPatch ----

double dist3(const double a[3], const double b[3]) {
  return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) +
                   (a[2] - b[2]) * (a[2] - b[2]));
}

// The point of a circle nearest a point in its plane, and how far the point is from the circle.
// At the circle's centre TexMol divided by zero, and the NaN point passed every face test; quirks
// keeps that, else every point of the circle is as near, and its centre (a tangent point, for a
// circle of radius 0) or its point along the first axis stands for them.
double intersect_circle(const double center[2], double radius, const double point[2],
                        double inter[2], bool quirks) {
  const double t0 = center[0] - point[0], t1 = center[1] - point[1];
  const double d = std::sqrt(t0 * t0 + t1 * t1);
  if (d == 0 && !quirks) {
    inter[0] = center[0] + radius;
    inter[1] = center[1];
    return radius;
  }
  inter[0] = (-t0) / d * radius + center[0];
  inter[1] = (-t1) / d * radius + center[1];
  return std::fabs(radius - d);
}

bool in_cube(const double p[3], const double bmin[3], const double bmax[3]) {
  for (int a = 0; a < 3; ++a)
    if (p[a] < bmin[a] || p[a] > bmax[a])
      return false;
  return true;
}

bool in_square(const double p[2], double minx, double maxx, double miny, double maxy) {
  return !(p[0] < minx || p[0] > maxx || p[1] < miny || p[1] > maxy);
}

// The sphere's circle on the face d0 = coord0 (sphere_to_circle from its centre): the distance
// from the point to the circle's point nearest it, when that lies on the face.
double point_to_circle(int d0, int d1, int d2, double sphere_to_circle, double r, const double c[3],
                       const double point[3], const double bmin[3], const double bmax[3],
                       double coord0, bool quirks) {
  if (sphere_to_circle > r)
    return -1;
  const double center[2] = {c[d1], c[d2]};
  const double radius = std::sqrt(r * r - sphere_to_circle * sphere_to_circle);
  const double on_plane[2] = {point[d1], point[d2]};
  double inter[2];
  const double d2d = intersect_circle(center, radius, on_plane, inter, quirks);
  if (in_square(inter, bmin[d1], bmax[d1], bmin[d2], bmax[d2]))
    return std::sqrt((point[d0] - coord0) * (point[d0] - coord0) + d2d * d2d);
  return -1;
}

double point_to_sphere(double r, const double c[3], const double point[3], const double bmin[3],
                       const double bmax[3]) {
  const double d = dist3(point, c);
  if (d == 0)
    return r;
  double inter[3];
  for (int a = 0; a < 3; ++a)
    inter[a] = (point[a] - c[a]) * r / d + c[a];
  return in_cube(inter, bmin, bmax) ? std::fabs(r - d) : -1;
}

// The sphere's crossings with the edge from `vertex` along axis ray_d: the distance to the nearer
// one inside the box. TexMol dropped the second crossing when the first lay outside; quirks keeps
// that.
double point_to_segment(double r, const double c[3], const double point[3], const double bmin[3],
                        const double bmax[3], const double vertex[3], int ray_d, bool quirks) {
  const double B = (vertex[ray_d] - c[ray_d]);
  const double C = (vertex[0] - c[0]) * (vertex[0] - c[0]) +
                   (vertex[1] - c[1]) * (vertex[1] - c[1]) +
                   (vertex[2] - c[2]) * (vertex[2] - c[2]) - r * r;
  const double det = 4 * (B * B - C);
  if (det < 0)
    return -1;
  const double half = std::sqrt(det) / 2;
  const double t1 = (-B - half), t2 = (-B + half);
  double inter[3] = {vertex[0], vertex[1], vertex[2]};
  double cur = -1;
  inter[ray_d] = vertex[ray_d] + t1;
  if (inter[ray_d] >= bmin[ray_d] && inter[ray_d] <= bmax[ray_d])
    cur = dist3(point, inter);
  inter[ray_d] = vertex[ray_d] + t2;
  if (inter[ray_d] >= bmin[ray_d] && inter[ray_d] <= bmax[ray_d]) {
    const double d = dist3(point, inter);
    if (cur > d || (!quirks && cur < 0))
      cur = d;
  }
  return cur;
}

// TrilinearGrid's numbering: x fastest, then y, then z; a cell by its lowest vertex.
struct grid3 {
  unsigned d[3] = {0, 0, 0};
  std::size_t vtx(int x, int y, int z) const {
    return static_cast<std::size_t>(x) + static_cast<std::size_t>(y) * d[0] +
           static_cast<std::size_t>(z) * d[0] * d[1];
  }
  std::size_t cell(int x, int y, int z) const {
    return static_cast<std::size_t>(x) + static_cast<std::size_t>(y) * (d[0] - 1) +
           static_cast<std::size_t>(z) * (d[0] - 1) * (d[1] - 1);
  }
  void vtx_xyz(std::size_t v, int &x, int &y, int &z) const {
    x = static_cast<int>(v % d[0]);
    y = static_cast<int>((v / d[0]) % d[1]);
    z = static_cast<int>(v / (static_cast<std::size_t>(d[0]) * d[1]));
  }
  void cell_xyz(std::size_t c, int &x, int &y, int &z) const {
    const std::size_t t0 = d[0] - 1, t1 = d[1] - 1;
    x = static_cast<int>(c % t0);
    y = static_cast<int>((c / t0) % t1);
    z = static_cast<int>(c / (t0 * t1));
  }
  // The cell's eight vertices, in TrilinearGrid::getCellVertices' order.
  void cell_vertices(std::size_t c, std::size_t out[8]) const {
    int x, y, z;
    cell_xyz(c, x, y, z);
    out[0] = vtx(x, y, z);
    out[1] = vtx(x + 1, y, z);
    out[2] = vtx(x, y + 1, z);
    out[3] = vtx(x + 1, y + 1, z);
    out[4] = vtx(x, y, z + 1);
    out[5] = vtx(x + 1, y, z + 1);
    out[6] = vtx(x, y + 1, z + 1);
    out[7] = vtx(x + 1, y + 1, z + 1);
  }
};

// Whether some of the eight corners are inside and some not.
template <class In> bool crosses(const std::size_t corners[8], In inside) {
  bool in = false, out = false;
  for (int i = 0; i < 8; ++i)
    (inside(corners[i]) ? in : out) = true;
  return in && out;
}

// An atom as SkinRegion2 held it: a float position and its (float) radius.
struct ball {
  float pos[3];
  float radius;
};

constexpr double kFar = 10000000; // getDistToSas' "nothing found"
constexpr double kFarther = 1e8;  // getSesSurfaceAndVolume's start

} // namespace

double sphere_patch_distance(double r, const double c[3], const double point[3],
                             const double bmin[3], const double bmax[3], bool quirks) {
  const bool at_centre =
      quirks ? c[0] == point[0] : (c[0] == point[0] && c[1] == point[1] && c[2] == point[2]);
  if (at_centre)
    return r;
  double dist = point_to_sphere(r, c, point, bmin, bmax);
  if (dist >= 0)
    return dist;
  const auto take = [&](double cur) {
    if ((dist < 0) || (dist > cur && cur >= 0))
      dist = cur;
  };
  // The faces, x's, y's and z's: TexMol tested the y faces again (dims 1, 2, 0) in place of z's.
  struct face {
    int d0, d1, d2;
  };
  const face faces[3] = {{0, 1, 2}, {1, 0, 2}, quirks ? face{1, 2, 0} : face{2, 0, 1}};
  for (const face &f : faces) {
    take(point_to_circle(f.d0, f.d1, f.d2, std::fabs(c[f.d0] - bmin[f.d0]), r, c, point, bmin, bmax,
                         bmin[f.d0], quirks));
    take(point_to_circle(f.d0, f.d1, f.d2, std::fabs(c[f.d0] - bmax[f.d0]), r, c, point, bmin, bmax,
                         bmax[f.d0], quirks));
  }
  // The twelve edges, in SphericalPatch's order: four along x, four along y, four along z.
  const double edges[12][3] = {
      {bmin[0], bmin[1], bmin[2]}, {bmin[0], bmax[1], bmin[2]}, {bmin[0], bmax[1], bmax[2]},
      {bmin[0], bmin[1], bmax[2]}, {bmin[0], bmin[1], bmin[2]}, {bmax[0], bmin[1], bmin[2]},
      {bmax[0], bmin[1], bmax[2]}, {bmin[0], bmin[1], bmax[2]}, {bmin[0], bmin[1], bmin[2]},
      {bmax[0], bmin[1], bmin[2]}, {bmax[0], bmax[1], bmin[2]}, {bmin[0], bmax[1], bmin[2]}};
  for (int e = 0; e < 12; ++e)
    take(point_to_segment(r, c, point, bmin, bmax, edges[e], e / 4, quirks));
  return dist;
}

struct ses_stepper::impl {
  enum class stage {
    checking,
    classifying,
    boundary,
    spheres,
    subdividing,
    distances,
    done,
    failed,
    cancelled
  };

  app &ctx;
  std::vector<ball> atoms;
  ses_params p;
  bool colored = false;
  std::vector<rgb8> atom_rgb;
  stage st = stage::checking;
  std::atomic<bool> cancel_requested{false};
  std::exception_ptr error;

  // The grid.
  float mn[3] = {0, 0, 0}, mx[3] = {0, 0, 0}, span[3] = {0, 0, 0};
  float max_rad = 0; // the box's padding, as "checking" finds it
  grid3 g;
  std::size_t nverts = 0, ncells = 0;
  int n_side = 0; // a subdivided cell's vertices a side: 2^(depth-1) + 1
  grid3 sub;      // its own small grid
  std::size_t n_small_verts = 0, n_small_cells = 0;

  // What each phase finds.
  std::vector<std::uint8_t> sas_in, vdw_in, boundary_cell, regions;
  std::vector<int> boundary_index;
  std::size_t nboundary = 0;
  std::vector<std::vector<int>> cell_spheres;
  std::vector<std::uint8_t> sub_in, sub_boundary;
  std::vector<float> field;
  std::vector<std::uint8_t> red, green, blue;

  // Where the phase is: the atom, cell or vertex next, and (boundary) the pass.
  std::size_t cursor = 0;
  int pass = 0;
  bool taken_field = false, taken_regions = false, taken_colors = false;

  impl(app &c, const molecule &m, ses_params params, std::vector<rgb8> colors)
      : ctx(c), p(std::move(params)) {
    atoms.reserve(m.atoms.size());
    for (const atom &a : m.atoms)
      atoms.push_back({{static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(a.z)},
                       static_cast<float>(a.radius)});
    color_scheme scheme{};
    if (!colors.empty()) {
      colored = true;
      atom_rgb = std::move(colors);
    } else if (!p.color_by.empty() &&
               param_detail::enum_from_name(std::string_view(p.color_by), scheme)) {
      colored = true;
      atom_rgb = atom_colors(m, scheme);
    }
  }

  // An atom's sphere's radius (getSphereRadiusCenter): its own and enlarged_radius.
  double radius_of(const ball &b) const {
    return static_cast<double>(b.radius) + p.enlarged_radius;
  }

  // "checking": the parameters, the box (BlurMapsDataManager::getBoundingBox with SkinRegion2's
  // integer probe radius, floor(2 probe + 1), and no blur), then the grid.
  void check_step(std::size_t &budget) {
    if (cursor == 0) {
      const std::vector<std::string> bad = params_validate(p);
      if (!bad.empty())
        throw std::invalid_argument("ses: " + join(bad, "; "));
      if (atoms.empty())
        throw std::invalid_argument("ses: the molecule has no atoms");
      if (colored && atom_rgb.size() != atoms.size())
        throw std::invalid_argument("ses: " + std::to_string(atom_rgb.size()) + " colours for " +
                                    std::to_string(atoms.size()) + " atoms");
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
      max_rad = cursor == 0 || radius > max_rad ? radius : max_rad;
      ++cursor;
      --budget;
    }
    if (cursor < atoms.size())
      return;
    for (int a = 0; a < 3; ++a) {
      if (p.box.size() == 6) {
        mn[a] = static_cast<float>(p.box[static_cast<std::size_t>(a)]);
        mx[a] = static_cast<float>(p.box[static_cast<std::size_t>(a) + 3]);
      } else {
        mn[a] -= 4 * max_rad;
        mx[a] += 4 * max_rad;
      }
      g.d[a] = static_cast<unsigned>(p.dims[static_cast<std::size_t>(a)]);
      span[a] = (mx[a] - mn[a]) / static_cast<float>(g.d[a] - 1);
      if (!(span[a] > 0))
        throw std::invalid_argument("ses: the box is flat along an axis");
    }
    nverts = static_cast<std::size_t>(g.d[0]) * g.d[1] * g.d[2];
    ncells = static_cast<std::size_t>(g.d[0] - 1) * (g.d[1] - 1) * (g.d[2] - 1);
    n_side = static_cast<int>(std::pow(2.0f, static_cast<float>(p.depth - 1)) + 1);
    sub.d[0] = sub.d[1] = sub.d[2] = static_cast<unsigned>(n_side);
    n_small_verts = static_cast<std::size_t>(n_side) * n_side * n_side;
    n_small_cells = static_cast<std::size_t>(n_side - 1) * (n_side - 1) * (n_side - 1);
    sas_in.assign(nverts, 0);
    vdw_in.assign(nverts, 0);
    regions.assign(nverts, static_cast<std::uint8_t>(ses_region::exterior));
    field.assign(nverts, 0.0f);
    boundary_cell.assign(ncells, 0);
    boundary_index.assign(ncells, -1);
    if (colored) {
      red.assign(nverts, 0);
      green.assign(nverts, 0);
      blue.assign(nverts, 0);
    }
    cursor = 0;
    st = stage::classifying;
  }

  // "classifying" (getSasInterior): the grid points inside each atom's SAS sphere and its own.
  void classify_step(std::size_t &budget) {
    const double probe = p.probe_radius;
    while (cursor < atoms.size() && budget > 0) {
      const ball &b = atoms[cursor];
      const double radius = radius_of(b);
      const double c[3] = {b.pos[0], b.pos[1], b.pos[2]};
      const double max_r = radius + probe + 1;
      int amin[3], amax[3];
      for (int a = 0; a < 3; ++a) {
        double apos = (b.pos[a] - mn[a]) / span[a]; // float arithmetic, as TexMol's
        apos = ((apos - std::floor(apos)) >= 0.5) ? std::ceil(apos) : std::floor(apos);
        int lo = static_cast<int>(apos - (max_r / span[a]) - 1);
        amin[a] = lo < 0 ? 0 : lo;
        int hi = static_cast<int>(apos + (max_r / span[a]) + 1);
        amax[a] = hi > static_cast<int>(g.d[a]) ? static_cast<int>(g.d[a]) : hi;
      }
      const double sas2 = (radius + probe) * (radius + probe), vdw2 = radius * radius;
      for (int i = amin[0]; i < amax[0]; ++i)
        for (int j = amin[1]; j < amax[1]; ++j)
          for (int k = amin[2]; k < amax[2]; ++k) {
            const std::size_t v = g.vtx(i, j, k);
            const float pnt[3] = {mn[0] + i * span[0], mn[1] + j * span[1], mn[2] + k * span[2]};
            const double r = (c[0] - pnt[0]) * (c[0] - pnt[0]) + (c[1] - pnt[1]) * (c[1] - pnt[1]) +
                             (c[2] - pnt[2]) * (c[2] - pnt[2]);
            if (r < sas2) {
              sas_in[v] = 1;
              if (regions[v] != static_cast<std::uint8_t>(ses_region::vdw_volume))
                regions[v] = static_cast<std::uint8_t>(ses_region::sas_volume);
            }
            if (r < vdw2) {
              vdw_in[v] = 1;
              regions[v] = static_cast<std::uint8_t>(ses_region::vdw_volume);
            }
          }
      ++cursor;
      --budget;
    }
    if (cursor < atoms.size())
      return;
    cursor = 0;
    pass = 0;
    st = stage::boundary;
  }

  // "boundary" (getBoundaryVerticesCells, fillBoundaryIndices): first the cells an atom's own
  // sphere crosses (their corners on the van der Waals surface), then the ones the SAS crosses.
  void boundary_step(std::size_t &budget) {
    std::size_t corners[8];
    while (cursor < ncells && budget > 0) {
      g.cell_vertices(cursor, corners);
      if (pass == 0) {
        if (crosses(corners, [&](std::size_t v) { return vdw_in[v] != 0; }))
          for (std::size_t v : corners)
            regions[v] = static_cast<std::uint8_t>(ses_region::vdw_surface);
      } else if (crosses(corners, [&](std::size_t v) { return sas_in[v] != 0; })) {
        for (std::size_t v : corners)
          if (regions[v] == static_cast<std::uint8_t>(ses_region::sas_volume))
            regions[v] = static_cast<std::uint8_t>(ses_region::sas_surface);
        boundary_cell[cursor] = 1;
        boundary_index[cursor] = static_cast<int>(nboundary++);
      }
      ++cursor;
      --budget;
    }
    if (cursor < ncells)
      return;
    if (pass == 0) {
      pass = 1;
      cursor = 0;
      return;
    }
    vdw_in = {};
    cell_spheres.assign(nboundary, {});
    sub_in.assign(nboundary * n_small_verts, 0);
    sub_boundary.assign(nboundary * n_small_cells, 0);
    cursor = 0;
    st = stage::spheres;
  }

  // Whether the sphere meets cell (i, j, k) (SkinRegion2::intersects, the box test).
  bool meets(const double c[3], double radius, int i, int j, int k) const {
    const int idx[3] = {i, j, k};
    double dmin = 0;
    for (int a = 0; a < 3; ++a) {
      const double lo = mn[a] + span[a] * idx[a]; // float arithmetic, as TexMol's
      const double hi = lo + span[a];
      if (c[a] < lo)
        dmin += (c[a] - lo) * (c[a] - lo);
      else if (c[a] > hi)
        dmin += (c[a] - hi) * (c[a] - hi);
    }
    return dmin <= radius * radius;
  }

  // "spheres" (getBoundarySphereIndices): for each atom, the boundary cells its SAS sphere meets.
  void spheres_step(std::size_t &budget) {
    const double probe = p.probe_radius;
    while (cursor < atoms.size() && budget > 0) {
      const ball &b = atoms[cursor];
      const double radius = radius_of(b);
      const double c[3] = {b.pos[0], b.pos[1], b.pos[2]};
      int bbmin[3], bbmax[3];
      for (int a = 0; a < 3; ++a) {
        bbmin[a] = static_cast<int>(std::floor((b.pos[a] - (radius + probe) - mn[a]) / span[a]));
        --bbmin[a];
        if (bbmin[a] < 0)
          bbmin[a] = 0;
        bbmax[a] = static_cast<int>(std::floor((b.pos[a] + (radius + probe) - mn[a]) / span[a]));
        ++bbmax[a];
        if (bbmax[a] > static_cast<int>(g.d[a]) - 2)
          bbmax[a] = static_cast<int>(g.d[a]) - 2;
      }
      for (int i = bbmin[0]; i <= bbmax[0]; ++i)
        for (int j = bbmin[1]; j <= bbmax[1]; ++j)
          for (int k = bbmin[2]; k <= bbmax[2]; ++k) {
            const std::size_t cell = g.cell(i, j, k);
            if (boundary_cell[cell] && meets(c, radius + probe, i, j, k))
              cell_spheres[static_cast<std::size_t>(boundary_index[cell])].push_back(
                  static_cast<int>(cursor));
          }
      ++cursor;
      --budget;
    }
    if (cursor < atoms.size())
      return;
    cursor = 0;
    st = stage::subdividing;
  }

  // "subdividing" (getSubdividedNodesSasInteriorVertices, ...SasBoundaryCells): each boundary
  // cell's small vertices inside a sphere crossing it, then the small cells the SAS crosses. The
  // small vertices sit at i / n_side of the cell, as TexMol placed them.
  void subdivide_step(std::size_t &budget) {
    while (cursor < ncells && budget > 0) {
      if (!boundary_cell[cursor]) {
        ++cursor;
        continue;
      }
      const std::size_t idx = static_cast<std::size_t>(boundary_index[cursor]);
      int ci, cj, ck;
      g.cell_xyz(cursor, ci, cj, ck);
      std::uint8_t *in = sub_in.data() + idx * n_small_verts;
      for (int s : cell_spheres[idx]) {
        const ball &b = atoms[static_cast<std::size_t>(s)];
        float radius = b.radius;
        radius += p.enlarged_radius;
        radius += p.probe_radius;
        const double sx = b.pos[0], sy = b.pos[1], sz = b.pos[2];
        for (std::size_t sv = 0; sv < n_small_verts; ++sv) {
          int i, j, k;
          sub.vtx_xyz(sv, i, j, k);
          const double vx = mn[0] + (ci + i / static_cast<double>(n_side)) * span[0];
          const double vy = mn[1] + (cj + j / static_cast<double>(n_side)) * span[1];
          const double vz = mn[2] + (ck + k / static_cast<double>(n_side)) * span[2];
          const double dist = (sx - vx) * (sx - vx) + (sy - vy) * (sy - vy) + (sz - vz) * (sz - vz);
          if (dist < radius * radius)
            in[sv] = 1;
        }
      }
      std::size_t corners[8];
      for (std::size_t sc = 0; sc < n_small_cells; ++sc) {
        sub.cell_vertices(sc, corners);
        if (crosses(corners, [&](std::size_t v) { return in[v] != 0; }))
          sub_boundary[idx * n_small_cells + sc] = 1;
      }
      ++cursor;
      --budget;
    }
    if (cursor < ncells)
      return;
    sas_in = {};
    cursor = 0;
    st = stage::distances;
  }

  // getDist: grid units apart, in Å.
  double grid_dist(double x1, double y1, double z1, double x2, double y2, double z2) const {
    const double x = std::fabs(x1 - x2) * span[0];
    const double y = std::fabs(y1 - y2) * span[1];
    const double z = std::fabs(z1 - z2) * span[2];
    return std::sqrt(x * x + y * y + z * z);
  }

  // getDistToSas: grid point (vx, vy, vz) to the SAS in boundary cell (nx, ny, nz), and the
  // colour of the first atom crossing the cell.
  double dist_to_sas(int vx, int vy, int vz, int nx, int ny, int nz, rgb8 &colour) const {
    const std::size_t idx = static_cast<std::size_t>(boundary_index[g.cell(nx, ny, nz)]);
    const std::vector<int> &here = cell_spheres[idx];
    colour = {0, 0, 0};
    if (here.empty())
      return kFar;
    if (colored)
      colour = atom_rgb[static_cast<std::size_t>(here[0])];
    if (here.size() == 1) {
      const ball &b = atoms[static_cast<std::size_t>(here[0])];
      const float radius = static_cast<float>(b.radius + p.enlarged_radius + p.probe_radius);
      const double center[3] = {b.pos[0], b.pos[1], b.pos[2]};
      const double point[3] = {mn[0] + vx * span[0], mn[1] + vy * span[1], mn[2] + vz * span[2]};
      double bmin[3] = {mn[0] + nx * span[0], mn[1] + ny * span[1], mn[2] + nz * span[2]};
      const double bmax[3] = {bmin[0] + span[0], bmin[1] + span[1], bmin[2] + span[2]};
      const double d = sphere_patch_distance(radius, center, point, bmin, bmax, p.texmol_quirks);
      return d >= 0 ? d : kFar;
    }
    double cur = kFar;
    const std::uint8_t *crossed = sub_boundary.data() + idx * n_small_cells;
    const double n = static_cast<double>(n_side);
    for (std::size_t i = 0; i < n_small_cells; ++i) {
      if (!crossed[i])
        continue;
      int cx, cy, cz;
      sub.cell_xyz(i, cx, cy, cz);
      const double d =
          grid_dist(vx, vy, vz, nx + (cx + 0.5) / n, ny + (cy + 0.5) / n, nz + (cz + 0.5) / n);
      if (cur > d)
        cur = d;
    }
    return cur;
  }

  // "distances" (getSesSurfaceAndVolume): each grid point between the surfaces, its distance to
  // the SAS in the boundary cells within a probe radius (and a cell).
  void distance_step(std::size_t &budget) {
    const int reach[3] = {static_cast<int>(std::ceil(p.probe_radius / span[0])),
                          static_cast<int>(std::ceil(p.probe_radius / span[1])),
                          static_cast<int>(std::ceil(p.probe_radius / span[2]))};
    const float interior = static_cast<float>(10 * p.probe_radius);
    const float exterior = static_cast<float>(-p.probe_radius);
    while (cursor < nverts && budget > 0) {
      const std::size_t v = cursor++;
      --budget;
      if (regions[v] == static_cast<std::uint8_t>(ses_region::exterior)) {
        field[v] = exterior;
        continue;
      }
      if (regions[v] == static_cast<std::uint8_t>(ses_region::vdw_volume)) {
        field[v] = interior;
        continue;
      }
      int x, y, z;
      g.vtx_xyz(v, x, y, z);
      const int at[3] = {x, y, z};
      int lo[3], hi[3];
      for (int a = 0; a < 3; ++a) {
        lo[a] = at[a] - reach[a] - 1;
        if (lo[a] < 0)
          lo[a] = 0;
        hi[a] = at[a] + reach[a] + 1;
        if (hi[a] > static_cast<int>(g.d[a]) - 1)
          hi[a] = static_cast<int>(g.d[a]) - 1;
      }
      double best = kFarther;
      rgb8 colour = {0, 0, 0}, here_colour;
      for (int i = lo[0]; i < hi[0]; ++i)
        for (int j = lo[1]; j < hi[1]; ++j)
          for (int k = lo[2]; k < hi[2]; ++k) {
            if (!boundary_cell[g.cell(i, j, k)])
              continue;
            const double d = dist_to_sas(x, y, z, i, j, k, here_colour);
            if (best > d) {
              best = d;
              colour = here_colour;
            }
          }
      if (colored) {
        red[v] = colour[0];
        green[v] = colour[1];
        blue[v] = colour[2];
      }
      if (best > p.probe_radius) {
        regions[v] = static_cast<std::uint8_t>(ses_region::ses_volume);
        field[v] = static_cast<float>(best);
        if (best > interior)
          field[v] = interior;
      } else {
        field[v] = static_cast<float>(best);
        const double scale = (200 - 50) / (interior);
        double d = best * scale;
        if (d > 200)
          d = 200;
        regions[v] = static_cast<std::uint8_t>(50 + d);
      }
    }
    if (cursor < nverts)
      return;
    cell_spheres = {};
    sub_in = {};
    sub_boundary = {};
    boundary_cell = {};
    boundary_index = {};
    st = stage::done;
  }

  void must_be_done(const char *what) const {
    if (st == stage::failed)
      std::rethrow_exception(error);
    if (st != stage::done)
      throw std::logic_error(std::string("ses_stepper::") + what + ": not done");
  }

  void release() {
    sas_in = vdw_in = boundary_cell = regions = sub_in = sub_boundary = {};
    red = green = blue = {};
    field = {};
    boundary_index = {};
    cell_spheres = {};
  }
};

ses_stepper::ses_stepper(app &ctx, const molecule &m, ses_params params, std::vector<rgb8> colors)
    : _impl(std::make_unique<impl>(ctx, m, std::move(params), std::move(colors))) {}
ses_stepper::~ses_stepper() = default;
ses_stepper::ses_stepper(ses_stepper &&) noexcept = default;
ses_stepper &ses_stepper::operator=(ses_stepper &&) noexcept = default;

bool ses_stepper::step(std::size_t budget) {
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
      const impl::stage before = d.st;
      const std::size_t left_before = left;
      switch (d.st) {
      case impl::stage::checking:
        d.check_step(left);
        break;
      case impl::stage::classifying:
        d.classify_step(left);
        break;
      case impl::stage::boundary:
        d.boundary_step(left);
        break;
      case impl::stage::spheres:
        d.spheres_step(left);
        break;
      case impl::stage::subdividing:
        d.subdivide_step(left);
        break;
      case impl::stage::distances:
        d.distance_step(left);
        break;
      default:
        break;
      }
      if (d.st == before && left == left_before)
        break; // the phase took nothing: out of budget
    }
  } catch (...) {
    d.error = std::current_exception();
    d.st = impl::stage::failed;
    d.release();
    throw;
  }
  return d.st == impl::stage::done;
}

bool ses_stepper::done() const { return _impl->st == impl::stage::done; }

const char *ses_stepper::phase() const {
  switch (_impl->st) {
  case impl::stage::checking:
    return "checking";
  case impl::stage::classifying:
    return "classifying";
  case impl::stage::boundary:
    return "boundary";
  case impl::stage::spheres:
    return "spheres";
  case impl::stage::subdividing:
    return "subdividing";
  case impl::stage::distances:
    return "distances";
  case impl::stage::done:
    return "done";
  case impl::stage::failed:
    return "failed";
  case impl::stage::cancelled:
    return "cancelled";
  }
  return "failed";
}

double ses_stepper::progress() const {
  const impl &d = *_impl;
  const auto part = [](std::size_t at, std::size_t of) {
    return of == 0 ? 0.0 : static_cast<double>(at) / static_cast<double>(of);
  };
  switch (d.st) {
  case impl::stage::checking:
    return 0.02 * part(d.cursor, d.atoms.size());
  case impl::stage::classifying:
    return 0.02 + 0.08 * part(d.cursor, d.atoms.size());
  case impl::stage::boundary:
    return 0.10 + 0.05 * d.pass + 0.05 * part(d.cursor, d.ncells);
  case impl::stage::spheres:
    return 0.20 + 0.05 * part(d.cursor, d.atoms.size());
  case impl::stage::subdividing:
    return 0.25 + 0.10 * part(d.cursor, d.ncells);
  case impl::stage::distances:
    return 0.35 + 0.65 * part(d.cursor, d.nverts);
  case impl::stage::done:
    return 1.0;
  default:
    return 0.0;
  }
}

std::string ses_stepper::status() const {
  const impl &d = *_impl;
  if (d.st == impl::stage::done)
    return std::to_string(d.g.d[0]) + "x" + std::to_string(d.g.d[1]) + "x" +
           std::to_string(d.g.d[2]) + " grid, " + std::to_string(d.nboundary) +
           " cells on the SAS, " + std::to_string(d.atoms.size()) + " atoms";
  return phase();
}

void ses_stepper::cancel() { _impl->cancel_requested.store(true, std::memory_order_release); }

volume ses_stepper::take() {
  impl &d = *_impl;
  d.must_be_done("take");
  if (d.taken_field)
    throw std::logic_error("ses_stepper::take: already taken");
  d.taken_field = true;
  volume v(d.ctx, reinterpret_cast<const unsigned char *>(d.field.data()),
           dimension(d.g.d[0], d.g.d[1], d.g.d[2]), Float,
           bounding_box(d.mn[0], d.mn[1], d.mn[2], d.mx[0], d.mx[1], d.mx[2]));
  d.field = {};
  return v;
}

blur_colors ses_stepper::take_colors() {
  impl &d = *_impl;
  d.must_be_done("take_colors");
  if (!d.colored)
    throw std::logic_error("ses_stepper::take_colors: no color_by and no colours were given");
  if (d.taken_colors)
    throw std::logic_error("ses_stepper::take_colors: already taken");
  d.taken_colors = true;
  const dimension dims(d.g.d[0], d.g.d[1], d.g.d[2]);
  const bounding_box box(d.mn[0], d.mn[1], d.mn[2], d.mx[0], d.mx[1], d.mx[2]);
  blur_colors out{volume(d.ctx, d.red.data(), dims, UChar, box),
                  volume(d.ctx, d.green.data(), dims, UChar, box),
                  volume(d.ctx, d.blue.data(), dims, UChar, box)};
  d.red = d.green = d.blue = {};
  return out;
}

volume ses_stepper::take_regions() {
  impl &d = *_impl;
  d.must_be_done("take_regions");
  if (d.taken_regions)
    throw std::logic_error("ses_stepper::take_regions: already taken");
  d.taken_regions = true;
  volume v(d.ctx, d.regions.data(), dimension(d.g.d[0], d.g.d[1], d.g.d[2]), UChar,
           bounding_box(d.mn[0], d.mn[1], d.mn[2], d.mx[0], d.mx[1], d.mx[2]));
  d.regions = {};
  return v;
}

volume ses(app &ctx, const molecule &m, const ses_params &params) {
  ses_stepper s(ctx, m, params);
  s.step(0);
  return s.take();
}

std::unique_ptr<result_job<volume>> ses_job(app &ctx, const molecule &m, const ses_params &params) {
  return make_result_job(std::make_unique<ses_stepper>(ctx, m, params));
}

} // namespace mol
} // namespace cvc
