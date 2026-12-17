/*
  Copyright 2007-2011 The University of Texas at Austin

        Authors: Joe Rivera <transfix@ices.utexas.edu>
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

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

// generated_world.cpp — terrain_lab's world (see generated_world.h). Moved out of
// examples/cvcgl/terrain_lab.cpp so the native lab, the generated_world Ariadne node type and a
// headless consumer build the same world.

#ifndef _USE_MATH_DEFINES
#define _USE_MATH_DEFINES
#endif
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cvc/algo/det_math.h>
#include <cvc/algo/distance_transform.h>
#include <cvc/core/app.h>
#include <cvc/lsys/derive.h>
#include <cvc/lsys/forest.h> // the preserved demo tree generators (grow_pine / grow_branchy)
#include <cvc/lsys/grammar.h>
#include <cvc/lsys/interp.h>
#include <cvc/lsys/recipes.h>
#include <cvc/lsys/rng.h> // hashed per-tree draws (uni/irand/cell_id)
#include <cvc/world/generated_world.h>
#include <cvc/world/heightfield.h>
#include <cvc/world/npy.h>
#include <cvc/world/road_grade.h>
#include <cvc/world/road_mesh.h>
#include <cvc/world/road_raster.h>
#include <cvc/world/roads.h>
#include <cvc/world/scatter.h>
#include <cvc/world/sites.h>
#include <cvc/world/surface.h>
#include <exception>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <utility>

// A world is the same bits on every platform (WORLD_IDENTITY.md section 4): its arithmetic is IEEE
// 754 binary32 and binary64, each operation rounded once to its own type (no x87 extended
// precision, no contraction: src/cvc/CMakeLists.txt), and no libm (cvc::algo::det).
static_assert(std::numeric_limits<double>::is_iec559 && std::numeric_limits<float>::is_iec559,
              "a generated world needs IEEE 754 floating point");
#if defined(FLT_EVAL_METHOD)
static_assert(FLT_EVAL_METHOD == 0, "a generated world needs each operation rounded to its type");
#endif

namespace cvc {
namespace world {

namespace det = ::cvc::algo::det; // the same bits on every platform (det_math.h)
namespace {

// The road surface stands kRoadLift over the graded ground (the roads stage), clear of the
// terrain mesh, whose cells are coarser than the road's samples; the bed under it is raised
// kRoadBedRaise (the grade stage), so the mesh physics and the navigator drive on is just under the
// road's surface, and eases back to the ground beside it over a shoulder.
constexpr double kRoadLift = 0.35;
constexpr double kRoadBedRaise = 0.30;
constexpr double kRoadClear = 0.04; // the least the road's surface keeps over the mesh

// The mesh pressed down wherever it would show through the road's surface: the mesh's cells are
// coarser than the road's samples, so over a crest or a junction its plane can rise past the
// ribbon between the samples. Each top face of `roads` (its walls aside) is sampled at its corners,
// its middle and along its edges; where the mesh there is within `clear` of the face, the four
// corners of that cell come down by the difference, a few passes, as a sample's cell meets others'.
// A dry sample is never pressed under `water_level` (a cell's corner off the road, by a shore).
void press_mesh_under_roads(cvc::height_field &hf, const cvc::geometry &roads, double clear,
                            double water_level) {
  const int rows = hf.rows(), cols = hf.cols();
  const double x0 = hf.x0(), y0 = hf.y0(), dx = hf.dx(), dy = hf.dy();
  if (rows < 2 || cols < 2 || !(dx > 0.0) || !(dy > 0.0))
    return;
  const auto &pts = roads.const_points();
  const auto &tris = roads.const_tris();
  static const double kAt[10][3] = {
      {1, 0, 0},   {0, 1, 0},   {0, 0, 1},      {1. / 3, 1. / 3, 1. / 3}, {.5, .5, 0},
      {0, .5, .5}, {.5, 0, .5}, {.7, .15, .15}, {.15, .7, .15},           {.15, .15, .7}};
  for (int pass = 0; pass < 4; ++pass) {
    std::vector<float> h = hf.heights();
    std::vector<float> down(h.size(), 0.0f);
    bool any = false;
    for (const auto &t : tris) {
      std::array<std::array<double, 3>, 3> v;
      for (int k = 0; k < 3; ++k)
        for (int c = 0; c < 3; ++c)
          v[std::size_t(k)][std::size_t(c)] = pts[static_cast<std::size_t>(t[k])][c];
      const double ux = v[1][0] - v[0][0], uy = v[1][1] - v[0][1], uz = v[1][2] - v[0][2];
      const double wx = v[2][0] - v[0][0], wy = v[2][1] - v[0][1], wz = v[2][2] - v[0][2];
      const double nx = uy * wz - uz * wy, ny = uz * wx - ux * wz, nz = ux * wy - uy * wx;
      const double nl = std::sqrt(nx * nx + ny * ny + nz * nz);
      if (!(nl > 0.0) || std::abs(nz) < 0.9 * nl)
        continue; // a skirt's wall
      for (const auto &b : kAt) {
        const double x = b[0] * v[0][0] + b[1] * v[1][0] + b[2] * v[2][0];
        const double y = b[0] * v[0][1] + b[1] * v[1][1] + b[2] * v[2][1];
        const double z = b[0] * v[0][2] + b[1] * v[1][2] + b[2] * v[2][2];
        const double m = hf.height(x, y);
        const double over = m - (z - clear);
        if (!std::isfinite(m) || over <= 0.0)
          continue;
        const int c = std::clamp(int(std::floor((x - x0) / dx)), 0, cols - 2);
        const int r = std::clamp(int(std::floor((y - y0) / dy)), 0, rows - 2);
        for (int rr = r; rr <= r + 1; ++rr)
          for (int cc = c; cc <= c + 1; ++cc) {
            float &d = down[std::size_t(rr) * cols + cc];
            d = std::max(d, float(over));
          }
        any = true;
      }
    }
    if (!any)
      return;
    for (std::size_t i = 0; i < h.size(); ++i)
      if (down[i] > 0.0f)
        h[i] = h[i] >= water_level ? float(std::max(double(h[i] - down[i]), water_level + 0.05))
                                   : h[i] - down[i];
    hf.set_heights(std::move(h));
  }
}

namespace lsys = cvc::lsys;
using idx_t = cvc::geometry::index_t;

const char *const kPresetNames[] = {"standard", "forest", "urban", "sparse", "island"};
const char *const kOntologyNames[] = {"merged_default", "soft_vegetation", "strict_water_mud"};

// ── small vector maths (Z-up, metres) ───────────────────────────────────────
struct Vec3d {
  double x = 0, y = 0, z = 0;
};
Vec3d operator+(Vec3d a, Vec3d b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Vec3d operator-(Vec3d a, Vec3d b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Vec3d operator*(Vec3d a, double s) { return {a.x * s, a.y * s, a.z * s}; }
double vlen(Vec3d a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
Vec3d vnorm(Vec3d a) {
  double l = vlen(a);
  return l > 1e-12 ? Vec3d{a.x / l, a.y / l, a.z / l} : Vec3d{0, 0, 1};
}
Vec3d vcross(Vec3d a, Vec3d b) {
  return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
Vec3d fromLsys(const lsys::vec3 &v) { return {v.x, v.y, v.z}; }
// Rotate about +Z by yaw (radians).
Vec3d rotZ(Vec3d p, double c, double s) { return {p.x * c - p.y * s, p.x * s + p.y * c, p.z}; }

// ── raster cell colour ───────────────────────────────────────────────────────
cvc::geometry::color_t heat(double t) { // blue -> green -> yellow -> red over [0, 1]
  t = std::min(1.0, std::max(0.0, t));
  double r = std::min(1.0, std::max(0.0, 1.5 - std::fabs(4.0 * t - 3.0)));
  double g = std::min(1.0, std::max(0.0, 1.5 - std::fabs(4.0 * t - 2.0)));
  double b = std::min(1.0, std::max(0.0, 1.5 - std::fabs(4.0 * t - 1.0)));
  return {r, g, b};
}

cvc::geometry::color_t cellColor(const raster_out &ro, const surface_registry &reg, std::size_t i,
                                 int mode, float hmin, float hmax) {
  if (mode == 1)
    return heat(ro.risk_raw[i]);
  if (mode == 2)
    return ro.occupancy[i] ? cvc::geometry::color_t{0.85, 0.12, 0.12}
                           : cvc::geometry::color_t{0.20, 0.22, 0.26};
  if (mode == 3) {
    double t = (hmax > hmin) ? (ro.height[i] - hmin) / (hmax - hmin) : 0.0;
    return heat(t);
  }
  const surface_class &sc = reg[ro.klass[i]];
  return {sc.albedo[0], sc.albedo[1], sc.albedo[2]};
}

// ── prop tessellation (L-system structure -> merged geometry) ────────────────
void appendCylinder(cvc::geometry &g, Vec3d a, Vec3d b, double r0, double r1,
                    const cvc::geometry::color_t &col, int sides = 6) {
  Vec3d dir = b - a;
  double len = vlen(dir);
  if (len < 1e-5)
    return;
  dir = dir * (1.0 / len);
  Vec3d up = std::fabs(dir.z) < 0.9 ? Vec3d{0, 0, 1} : Vec3d{1, 0, 0};
  Vec3d u = vnorm(vcross(dir, up)), v = vcross(dir, u);
  idx_t base = idx_t(g.points().size());
  auto &P = g.points();
  auto &C = g.colors();
  for (int ring = 0; ring < 2; ++ring) {
    Vec3d ctr = ring == 0 ? a : b;
    double rr = ring == 0 ? r0 : r1;
    for (int s = 0; s < sides; ++s) {
      double th = s * 2.0 * M_PI / sides;
      Vec3d p = ctr + (u * (det::cos(th) * rr)) + (v * (det::sin(th) * rr));
      P.push_back({p.x, p.y, p.z});
      C.push_back(col);
    }
  }
  auto &T = g.tris();
  for (int s = 0; s < sides; ++s) {
    idx_t a0 = base + s, a1 = base + (s + 1) % sides;
    idx_t b0 = base + sides + s, b1 = base + sides + (s + 1) % sides;
    T.push_back({a0, a1, b1});
    T.push_back({a0, b1, b0});
  }
}

void appendBox(cvc::geometry &g, const lsys::obox &o, const cvc::geometry::color_t &col,
               double yawC, double yawS, double sx, double sy, double sz, Vec3d origin) {
  Vec3d ax[3] = {rotZ(fromLsys(o.axis[0]), yawC, yawS), rotZ(fromLsys(o.axis[1]), yawC, yawS),
                 rotZ(fromLsys(o.axis[2]), yawC, yawS)};
  Vec3d ctr = rotZ(Vec3d{o.center.x * sx, o.center.y * sy, o.center.z * sz}, yawC, yawS) + origin;
  double hx = o.half.x * sx, hy = o.half.y * sy, hz = o.half.z * sz;
  idx_t base = idx_t(g.points().size());
  auto &P = g.points();
  auto &C = g.colors();
  for (int sx = -1; sx <= 1; sx += 2)
    for (int sy = -1; sy <= 1; sy += 2)
      for (int sz = -1; sz <= 1; sz += 2) {
        Vec3d p = ctr + (ax[0] * (hx * sx)) + (ax[1] * (hy * sy)) + (ax[2] * (hz * sz));
        P.push_back({p.x, p.y, p.z});
        C.push_back(col);
      }
  // corner index = ((sx+1)/2)<<2 | ((sy+1)/2)<<1 | ((sz+1)/2)
  auto co = [&](int ix, int iy, int iz) { return base + (ix << 2 | iy << 1 | iz); };
  auto quad = [&](idx_t a, idx_t b, idx_t c, idx_t d) {
    g.tris().push_back({a, b, c});
    g.tris().push_back({a, c, d});
  };
  quad(co(0, 0, 0), co(0, 1, 0), co(0, 1, 1), co(0, 0, 1)); // -x
  quad(co(1, 0, 0), co(1, 0, 1), co(1, 1, 1), co(1, 1, 0)); // +x
  quad(co(0, 0, 0), co(0, 0, 1), co(1, 0, 1), co(1, 0, 0)); // -y
  quad(co(0, 1, 0), co(1, 1, 0), co(1, 1, 1), co(0, 1, 1)); // +y
  quad(co(0, 0, 0), co(1, 0, 0), co(1, 1, 0), co(0, 1, 0)); // -z
  quad(co(0, 0, 1), co(0, 1, 1), co(1, 1, 1), co(1, 0, 1)); // +z
}

// A leaf marker (the L-system's terminal foliage primitive) as a small SOLID octahedron, slightly
// flattened in z so a cluster reads as a leafy mass rather than a spiky ball.
void appendLeaf(cvc::geometry &g, Vec3d pos, double size, const cvc::geometry::color_t &col) {
  double r = 0.5 * size, rz = 0.38 * size;
  idx_t b = idx_t(g.points().size());
  Vec3d v[6] = {pos + Vec3d{r, 0, 0}, pos - Vec3d{r, 0, 0},  pos + Vec3d{0, r, 0},
                pos - Vec3d{0, r, 0}, pos + Vec3d{0, 0, rz}, pos - Vec3d{0, 0, rz}};
  for (const Vec3d &p : v) {
    g.points().push_back({p.x, p.y, p.z});
    g.colors().push_back(col);
  }
  const int f[8][3] = {{0, 2, 4}, {2, 1, 4}, {1, 3, 4}, {3, 0, 4},
                       {2, 0, 5}, {1, 2, 5}, {3, 1, 5}, {0, 3, 5}};
  for (auto &t : f)
    g.tris().push_back({b + idx_t(t[0]), b + idx_t(t[1]), b + idx_t(t[2])});
}

cvc::geometry::color_t roleColor(const surface_registry &reg, lsys::role r) {
  const surface_class &sc = reg[reg.class_for_role(r)];
  cvc::geometry::color_t c{sc.albedo[0], sc.albedo[1], sc.albedo[2]};
  // Canopy foliage: brighter, so it reads as green crown against the grass rather than a dark
  // speck (the registry's bush_cover albedo is a muted ground green).
  if (r == lsys::role::foliage)
    c = {0.19, 0.47, 0.16};
  return c;
}

// A small pool of derived+interpreted variants per recipe, so instances of one species are not
// identical. Keyed by recipe name.
struct PropLib {
  std::map<std::string, std::vector<lsys::structure>> variants;
  int nvar = 5;

  void build(const world_params &wp) {
    variants.clear();
    std::map<std::string, int> gen; // recipe -> generation count
    for (const auto &sw : wp.sc.trees)
      gen[sw.recipe] = wp.sc.tree_gen;
    for (const auto &sw : wp.sc.rocks)
      gen[sw.recipe] = wp.sc.rock_gen;
    for (const auto &sw : wp.sc.buildings)
      gen[sw.recipe] = wp.sc.building_gen;
    seed_ = wp.seed;
    gen_ = gen;
  }
  const std::vector<lsys::structure> &get(const std::string &recipe) {
    auto it = variants.find(recipe);
    if (it != variants.end())
      return it->second;
    std::vector<lsys::structure> v;
    if (lsys::has_recipe(recipe)) {
      lsys::ruleset rs = lsys::load_recipe(recipe);
      int g = 3;
      auto gi = gen_.find(recipe);
      if (gi != gen_.end())
        g = gi->second;
      for (int k = 0; k < nvar; ++k) {
        lsys::derive_options opt;
        opt.master_seed = seed_ + std::uint64_t(k) * 0x9E3779B97F4A7C15ull;
        opt.generations = g;
        lsys::derive_result dr = lsys::derive(rs, opt);
        v.push_back(lsys::interpret(rs, dr.w));
      }
    }
    return variants.emplace(recipe, std::move(v)).first->second;
  }

private:
  std::uint64_t seed_ = 0;
  std::map<std::string, int> gen_;
};

// The two PRESERVED demo tree generators, invoked by reserved recipe name — the exact look from
// lsystem_forest. grow_pine fills the solid (trunk/branches) AND a needle (LINES) mesh;
// grow_branchy fills only the solid. Per-tree size / maturity / length jitter mirror grow_forest()
// so the shapes match, keyed by a STABLE cell id from the tree's position. Returns false for any
// non-reserved recipe.
// grow_pine's size is the island's, not metres: a size-1 pine stands 24, 42, 57 and 72 m at
// maturity 1..4. This scale puts the world's pines at 3..31 m (young to mature), beside the
// branchy broadleafs (about 8..28 m) and buildings at their own heights.
constexpr double kPineSize = 0.35;

// The pines' needle colour: style_needles' in the generated_world node, so a coarser rung's solid
// needles and crowns match the needles they stand in for.
const cvc::geometry::color_t kNeedleColor{0.12, 0.34, 0.14};

// Grow a native tree, the full one, at full detail or (`detail` non-null) at a coarser
// tessellation of the same tree (cvc::lsys::tree_detail).
bool growNativeTree(const std::string &recipe, const placed_prop &pp, std::uint64_t seed,
                    cvc::geometry &solid, cvc::geometry &needle,
                    const lsys::tree_detail *detail = nullptr) {
  using namespace cvc::lsys;
  static const int MATURITY[7] = {1, 2, 2, 3, 3, 3, 4};
  const std::uint64_t el =
      cell_id(std::int32_t(std::lround(pp.x)), std::int32_t(std::lround(pp.y)));
  if (recipe == "native_pine") {
    const double size = (0.55 + 0.4 * uni(seed, stream::size, el, 0)) * kPineSize * pp.scale;
    const int maturity = MATURITY[irand(seed, stream::maturity, el, 0, 0, 6)];
    if (detail) {
      tree_detail d = *detail;
      std::copy(kNeedleColor.begin(), kNeedleColor.end(), d.leaf_color);
      grow_pine(solid, needle, pp.x, pp.y, pp.z, size, maturity, d);
    } else {
      grow_pine(solid, needle, pp.x, pp.y, pp.z, size, maturity);
    }
    return true;
  }
  if (recipe == "native_branchy") {
    const double lenJitter = uni(seed, stream::size, el, 1, 0.8, 1.25);
    const std::uint64_t treeSeed = detail::splitmix(seed ^ path_id(el, 0xB2A4u));
    if (detail)
      grow_branchy(solid, treeSeed, pp.x, pp.y, pp.z, 6.0 * pp.scale * lenJitter, 0.7 * pp.scale, 4,
                   3, *detail);
    else
      grow_branchy(solid, treeSeed, pp.x, pp.y, pp.z, 6.0 * pp.scale * lenJitter, 0.7 * pp.scale, 4,
                   3);
    return true;
  }
  return false;
}

// Rung 1's tessellation of a tree (its leaves always solids): three-sided tubes, and none thinner
// than 5 cm, a third of a pixel at rung 1's nearest (260 m in the reference view).
lsys::tree_detail rung1Detail() {
  lsys::tree_detail d;
  d.ring = 3;
  d.min_radius = 0.05;
  return d;
}

// The bounds of g's points [p0, p1), grown into lo / hi.
void growBounds(const cvc::geometry &g, std::size_t p0, std::size_t p1, double lo[3],
                double hi[3]) {
  const auto &P = g.const_points();
  for (std::size_t k = p0; k < p1; ++k)
    for (int a = 0; a < 3; ++a) {
      lo[a] = std::min(lo[a], P[k][a]);
      hi[a] = std::max(hi[a], P[k][a]);
    }
}

// A crown proxy over the box [lo, hi]: a six-sided bipyramid, its waist at `waist` of the height
// (a broadleaf's round crown at about half, a pine's spindle low). 12 triangles.
void appendCrown(cvc::geometry &g, const double lo[3], const double hi[3], double waist,
                 const cvc::geometry::color_t &col) {
  const double cx = 0.5 * (lo[0] + hi[0]), cy = 0.5 * (lo[1] + hi[1]);
  const double rx = 0.5 * (hi[0] - lo[0]), ry = 0.5 * (hi[1] - lo[1]);
  const double zw = lo[2] + waist * (hi[2] - lo[2]);
  const idx_t b = idx_t(g.points().size());
  g.points().push_back({cx, cy, lo[2]});
  g.points().push_back({cx, cy, hi[2]});
  for (int s = 0; s < 6; ++s) {
    const double th = s * M_PI / 3.0;
    g.points().push_back({cx + rx * det::cos(th), cy + ry * det::sin(th), zw});
  }
  for (int k = 0; k < 8; ++k)
    g.colors().push_back(col);
  for (int s = 0; s < 6; ++s) {
    const idx_t r0 = b + 2 + idx_t(s), r1 = b + 2 + idx_t((s + 1) % 6);
    g.tris().push_back({b + 1, r0, r1}); // upper cone, outward
    g.tris().push_back({b, r1, r0});     // lower cone
  }
}

// A box over [lo, hi] in one colour: 12 triangles (a rock's rung-2 stand-in).
void appendBounds(cvc::geometry &g, const double lo[3], const double hi[3],
                  const cvc::geometry::color_t &col) {
  const idx_t b = idx_t(g.points().size());
  for (int ix = 0; ix < 2; ++ix) // corner index = ix << 2 | iy << 1 | iz
    for (int iy = 0; iy < 2; ++iy)
      for (int iz = 0; iz < 2; ++iz) {
        g.points().push_back({ix ? hi[0] : lo[0], iy ? hi[1] : lo[1], iz ? hi[2] : lo[2]});
        g.colors().push_back(col);
      }
  auto co = [&](int ix, int iy, int iz) { return b + idx_t(ix << 2 | iy << 1 | iz); };
  auto quad = [&](idx_t a, idx_t q, idx_t c, idx_t d) {
    g.tris().push_back({a, q, c});
    g.tris().push_back({a, c, d});
  };
  quad(co(0, 0, 0), co(0, 1, 0), co(0, 1, 1), co(0, 0, 1)); // -x
  quad(co(1, 0, 0), co(1, 0, 1), co(1, 1, 1), co(1, 1, 0)); // +x
  quad(co(0, 0, 0), co(0, 0, 1), co(1, 0, 1), co(1, 0, 0)); // -y
  quad(co(0, 1, 0), co(1, 1, 0), co(1, 1, 1), co(0, 1, 1)); // +y
  quad(co(0, 0, 0), co(1, 0, 0), co(1, 1, 0), co(0, 1, 0)); // -z
  quad(co(0, 0, 1), co(0, 1, 1), co(1, 1, 1), co(1, 0, 1)); // +z
}

// What g's triangles [t0, t1) with a corner at or above `zc` show from afar: their area-weighted
// mean colour, and the area they cover seen side-on (a tube's lateral area / pi).
void crownLook(const cvc::geometry &g, std::size_t t0, std::size_t t1, double zc,
               cvc::geometry::color_t &col, double &projected) {
  const auto &P = g.const_points();
  const auto &C = g.const_colors();
  const auto &T = g.const_tris();
  double c[3] = {0, 0, 0}, area = 0.0;
  for (std::size_t k = t0; k < t1 && k < T.size(); ++k) {
    const auto &a = P[T[k][0]], &b = P[T[k][1]], &d = P[T[k][2]];
    if (std::max({a[2], b[2], d[2]}) < zc)
      continue;
    const double u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const double v[3] = {d[0] - a[0], d[1] - a[1], d[2] - a[2]};
    const double x = u[1] * v[2] - u[2] * v[1], y = u[2] * v[0] - u[0] * v[2],
                 z = u[0] * v[1] - u[1] * v[0];
    const double ar = 0.5 * std::sqrt(x * x + y * y + z * z);
    area += ar;
    for (int i = 0; i < 3; ++i)
      c[i] += ar * (C[T[k][0]][i] + C[T[k][1]][i] + C[T[k][2]][i]) / 3.0;
  }
  if (area > 0.0)
    col = {c[0] / area, c[1] / area, c[2] / area};
  projected = area / M_PI;
}

// The mean colour of g's points [p0, p1).
cvc::geometry::color_t meanColor(const cvc::geometry &g, std::size_t p0, std::size_t p1) {
  double c[3] = {0, 0, 0};
  const auto &C = g.const_colors();
  for (std::size_t k = p0; k < p1 && k < C.size(); ++k)
    for (int a = 0; a < 3; ++a)
      c[a] += C[k][a];
  const double n = double(std::max<std::size_t>(1, std::min(p1, C.size()) - std::min(p0, p1)));
  return {c[0] / n, c[1] / n, c[2] / n};
}

// Tessellate the scattered TREES and ROCKS into merged meshes (buildings are the city's), leaving
// out any the city has taken the ground of (`keep` false: a road, a building). They go down a
// ground cell at a time, each at three details: w.props + w.foliage + w.needles (rung 0),
// w.props_r1 and w.props_r2, with w.prop_cells recording each cell's run of every mesh.
// The index of `a` in w.model_assets, adding it on first use.
int modelAssetIndex(generated_world &w, const model_asset &a) {
  for (std::size_t k = 0; k < w.model_assets.size(); ++k)
    if (w.model_assets[k].name == a.name)
      return int(k);
  w.model_assets.push_back(a);
  return int(w.model_assets.size()) - 1;
}

// The distance from each raster cell to the nearest water (its ground under the water level), in
// metres, row-major over w.grid; empty for a raster with no cells. With min_body_m2, only the sea
// (water touching the raster's edge) and enclosed bodies of at least that area count: a port's
// lots measure to the sea or a lake, not a pond.
std::vector<double> waterDistance(const generated_world &w, double min_body_m2 = 0.0) {
  const raster_out &ro = w.raster;
  if (ro.rows <= 0 || ro.cols <= 0 || ro.height.size() != std::size_t(ro.rows) * ro.cols)
    return {};
  std::vector<std::uint8_t> wet(ro.height.size());
  for (std::size_t i = 0; i < wet.size(); ++i)
    wet[i] = ro.height[i] < w.params.water_level_m ? 1 : 0;
  if (min_body_m2 > 0.0) { // drop the small enclosed bodies (4-connected runs of wet cells)
    const double cellArea = w.grid.cell_w() * w.grid.cell_h();
    std::vector<std::uint8_t> seen(wet.size(), 0);
    std::vector<std::size_t> run, stack;
    for (std::size_t s = 0; s < wet.size(); ++s) {
      if (!wet[s] || seen[s])
        continue;
      run.clear();
      stack.assign(1, s);
      seen[s] = 1;
      bool edge = false;
      while (!stack.empty()) {
        const std::size_t i = stack.back();
        stack.pop_back();
        run.push_back(i);
        const int r = int(i / ro.cols), c = int(i % ro.cols);
        edge = edge || r == 0 || c == 0 || r == ro.rows - 1 || c == ro.cols - 1;
        const int nr[4] = {r - 1, r + 1, r, r}, nc[4] = {c, c, c - 1, c + 1};
        for (int k = 0; k < 4; ++k)
          if (nr[k] >= 0 && nr[k] < ro.rows && nc[k] >= 0 && nc[k] < ro.cols) {
            const std::size_t j = std::size_t(nr[k]) * ro.cols + nc[k];
            if (wet[j] && !seen[j]) {
              seen[j] = 1;
              stack.push_back(j);
            }
          }
      }
      if (!edge && double(run.size()) * cellArea < min_body_m2)
        for (std::size_t i : run)
          wet[i] = 0;
    }
  }
  std::vector<double> d = cvc::algo::edt2_squared(wet.data(), ro.rows, ro.cols);
  const double cell = w.grid.cell_w();
  for (double &v : d)
    v = v >= cvc::algo::edt_far ? std::numeric_limits<double>::infinity() : std::sqrt(v) * cell;
  return d;
}

// What the theme's trees see: the world's ground, slope and water.
struct TreeThemer {
  const world_theme *theme = nullptr;
  const model_catalog *catalog = nullptr;
  std::vector<double> water; // waterDistance(w)
  bool on() const { return theme && catalog && !theme->trees.empty(); }
};

void buildProps(const world_model &wm, const surface_registry &reg, PropLib &lib,
                const std::function<bool(double, double)> &keep, double half, generated_world &w,
                const TreeThemer &themer = TreeThemer()) {
  const double kStem = 1.7, kLeaf = 2.2;
  constexpr double kInf = std::numeric_limits<double>::infinity();
  std::set<std::string> buildingRecipes, treeRecipes;
  for (const auto &sw : wm.params().sc.buildings)
    buildingRecipes.insert(sw.recipe);
  for (const auto &sw : wm.params().sc.trees)
    treeRecipes.insert(sw.recipe);
  // A themed tree in place of the L-system one at pp: true when the theme takes the spot.
  auto themedTree = [&](const placed_prop &pp) {
    if (!themer.on() || !treeRecipes.count(pp.recipe))
      return false;
    tree_site site;
    site.x = pp.x;
    site.y = pp.y;
    site.height_m = pp.z - w.params.water_level_m;
    site.slope_deg = wm.terrain().slope_deg(pp.x, pp.y, 2.0);
    if (!themer.water.empty()) {
      const grid_spec &g = w.grid;
      const int c = std::clamp(int(std::lround((pp.x - g.min_x) / g.cell_w())), 0, g.cols - 1);
      const int r = std::clamp(int(std::lround((pp.y - g.min_y) / g.cell_h())), 0, g.rows - 1);
      site.water_m = themer.water[std::size_t(r) * g.cols + c];
    }
    const tree_pick tp = pick_tree(*themer.theme, *themer.catalog, site, wm.params().seed);
    model_asset a;
    if (tp.archetype < 0 || !themer.catalog->find(themer.theme->trees[tp.archetype].asset, a))
      return false;
    generated_world::model_instance m;
    m.asset = modelAssetIndex(w, a);
    m.x = pp.x - (a.centre_x * det::cos(tp.yaw) - a.centre_y * det::sin(tp.yaw)) * tp.scale;
    m.y = pp.y - (a.centre_x * det::sin(tp.yaw) + a.centre_y * det::cos(tp.yaw)) * tp.scale;
    m.z = pp.z - a.base_z * tp.scale - 0.05; // the trunk a little into the ground
    m.yaw = tp.yaw;
    m.scale = tp.scale;
    w.models.push_back(m);
    ++w.model_trees;
    return true;
  };
  cvc::geometry &solid = w.props, &foliage = w.foliage, &needle = w.needles;
  cvc::geometry &r1 = w.props_r1, &r2 = w.props_r2;
  const std::uint64_t seed = wm.params().seed;
  const std::vector<placed_prop> &props = wm.props();

  // Cells of at least 128 m and at most 12 to a side: a big world is still ~144 draw groups.
  const double cell = std::max(128.0, 2.0 * half / 12.0);
  const int n = std::max(1, int(std::ceil(2.0 * half / cell)));
  w.prop_cell_m = cell;
  auto cellOf = [&](const placed_prop &pp) {
    const int cx = std::clamp(int((pp.x + half) / cell), 0, n - 1);
    const int cy = std::clamp(int((pp.y + half) / cell), 0, n - 1);
    return cy * n + cx;
  };
  std::vector<std::size_t> order(props.size());
  for (std::size_t k = 0; k < order.size(); ++k)
    order[k] = k;
  std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
    return cellOf(props[a]) < cellOf(props[b]);
  });

  // One prop at all three details. `i` is its index in wm.props(), which picks its variant.
  auto emit = [&](std::size_t i) {
    placed_prop pp = props[i];
    if (buildingRecipes.count(pp.recipe) || (keep && !keep(pp.x, pp.y)))
      return;
    pp.z = wm.terrain().sample(pp.x, pp.y); // the ground as built: a road's cut or bank moves it
    if (themedTree(pp))
      return;
    const std::size_t s0 = solid.points().size(), n0 = needle.points().size();
    const std::size_t t0 = solid.tris().size();
    if (growNativeTree(pp.recipe, pp, seed, solid, needle)) {
      const std::size_t s1 = solid.points().size(), n1 = needle.points().size();
      double lo[3] = {kInf, kInf, kInf}, hi[3] = {-kInf, -kInf, -kInf};
      growBounds(solid, s0, s1, lo, hi);
      const double top = hi[2];
      const bool pine = pp.recipe == "native_pine";
      // The crown: a pine's needles; a broadleaf's wood above a third of its height.
      double clo[3] = {kInf, kInf, kInf}, chi[3] = {-kInf, -kInf, -kInf};
      if (pine && n1 > n0) {
        growBounds(needle, n0, n1, clo, chi);
      } else {
        const double zc = pp.z + (top - pp.z) / 3.0;
        const auto &P = solid.const_points();
        for (std::size_t k = s0; k < s1; ++k)
          if (P[k][2] >= zc)
            growBounds(solid, k, k + 1, clo, chi);
      }
      if (!(chi[2] > clo[2]))
        std::copy(lo, lo + 3, clo), std::copy(hi, hi + 3, chi);
      // The crown looks as the full tree does from afar. A pine's needles fill it (a line draws a
      // pixel wide however far off), in the needles' colour. A broadleaf's limbs and twigs cover
      // only part of it: the crown takes their mean colour and narrows until it covers what they
      // do, side-on.
      cvc::geometry::color_t crownCol = kNeedleColor;
      if (!pine) {
        double covered = 0.0;
        crownLook(solid, t0, solid.tris().size(), clo[2], crownCol, covered);
        const double width = 0.5 * ((chi[0] - clo[0]) + (chi[1] - clo[1]));
        const double side = 0.5 * width * (chi[2] - clo[2]); // the bipyramid's side-on area
        const double s = side > 0.0 ? std::clamp(covered / side, 0.3, 1.0) : 1.0;
        for (int a = 0; a < 2; ++a) {
          const double c = 0.5 * (clo[a] + chi[a]), h = 0.5 * s * (chi[a] - clo[a]);
          clo[a] = c - h;
          chi[a] = c + h;
        }
      }
      const lsys::tree_detail d1 = rung1Detail();
      cvc::geometry none; // rung 1's leaves are solids in r1: no needle lines
      growNativeTree(pp.recipe, pp, seed, r1, none, &d1);
      const double rTrunk = std::max(0.15, 0.03 * (top - pp.z));
      appendCylinder(r2, Vec3d{pp.x, pp.y, pp.z},
                     Vec3d{pp.x, pp.y, clo[2] + 0.3 * (chi[2] - clo[2])}, rTrunk, 0.7 * rTrunk,
                     solid.colors()[s0], 5); // the trunk is grown first
      appendCrown(r2, clo, chi, pine ? 0.3 : 0.5, crownCol);
      return;
    }
    const std::vector<lsys::structure> &vs = lib.get(pp.recipe);
    if (vs.empty())
      return;
    const lsys::structure &st = vs[i % vs.size()];
    double yaw = pp.yaw_deg * M_PI / 180.0, yc = det::cos(yaw), ys = det::sin(yaw);
    double sc = pp.scale;
    Vec3d org{pp.x, pp.y, pp.z};
    auto place = [&](const lsys::vec3 &p) { return rotZ(fromLsys(p) * sc, yc, ys) + org; };
    // Rung 0 splits the leaves out (w.foliage); rung 1 is the same prop with its leaves in it.
    auto structure = [&](cvc::geometry &wood, cvc::geometry &leaves) {
      for (const lsys::segment &s : st.segments)
        appendCylinder(wood, place(s.a), place(s.b), std::max(0.06, s.r0 * sc * kStem),
                       std::max(0.04, s.r1 * sc * kStem), roleColor(reg, s.rl),
                       s.level >= 2 ? 5 : 6);
      for (const lsys::obox &o : st.boxes)
        appendBox(wood, o, roleColor(reg, o.rl), yc, ys, sc, sc, sc, org);
      for (const lsys::leaf &lf : st.leaves)
        appendLeaf(leaves, place(lf.pos), std::max(1.2, lf.size * sc * kLeaf),
                   roleColor(reg, lf.rl));
    };
    const std::size_t f0 = foliage.points().size();
    structure(solid, foliage);
    structure(r1, r1);
    double lo[3] = {kInf, kInf, kInf}, hi[3] = {-kInf, -kInf, -kInf};
    growBounds(solid, s0, solid.points().size(), lo, hi);
    growBounds(foliage, f0, foliage.points().size(), lo, hi);
    if (hi[2] >= lo[2])
      appendBounds(r2, lo, hi, meanColor(solid, s0, solid.points().size()));
  };

  auto open = [](generated_world::prop_span &s, const cvc::geometry &g, bool lines) {
    s.p0 = g.const_points().size();
    s.c0 = lines ? g.const_lines().size() : g.const_tris().size();
  };
  auto close = [](generated_world::prop_span &s, const cvc::geometry &g, bool lines) {
    s.p1 = g.const_points().size();
    s.c1 = lines ? g.const_lines().size() : g.const_tris().size();
  };
  for (std::size_t k = 0; k < order.size();) {
    const int c = cellOf(props[order[k]]);
    generated_world::prop_cell pc;
    open(pc.props, solid, false);
    open(pc.foliage, foliage, false);
    open(pc.needles, needle, true);
    open(pc.props_r1, r1, false);
    open(pc.props_r2, r2, false);
    for (; k < order.size() && cellOf(props[order[k]]) == c; ++k)
      emit(order[k]);
    close(pc.props, solid, false);
    close(pc.foliage, foliage, false);
    close(pc.needles, needle, true);
    close(pc.props_r1, r1, false);
    close(pc.props_r2, r2, false);
    if (pc.props.empty() && pc.foliage.empty() && pc.needles.empty())
      continue;
    double lo[3] = {kInf, kInf, kInf}, hi[3] = {-kInf, -kInf, -kInf};
    growBounds(solid, pc.props.p0, pc.props.p1, lo, hi);
    growBounds(foliage, pc.foliage.p0, pc.foliage.p1, lo, hi);
    growBounds(needle, pc.needles.p0, pc.needles.p1, lo, hi);
    std::copy(lo, lo + 3, pc.min);
    std::copy(hi, hi + 3, pc.max);
    w.prop_cells.push_back(pc);
  }
}

// ── the city: districts, roads first, lots along them, a building per lot ────
// A district core: an elliptical bump of urbanity (1 at its centre) on dry, gentle ground.
struct District {
  double x = 0, y = 0, r_major = 1, r_minor = 1, c = 1, s = 0, strength = 1;
};

// The urbanity field, in [0, 1]: overlapping districts reinforce without passing 1.
struct Districts {
  std::vector<District> d;
  double operator()(double x, double y) const {
    double keep = 1.0;
    for (const District &k : d) {
      const double dx = x - k.x, dy = y - k.y;
      const double a = (dx * k.c + dy * k.s) / k.r_major, b = (-dx * k.s + dy * k.c) / k.r_minor;
      keep *= 1.0 - k.strength * det::exp(-0.5 * (a * a + b * b));
    }
    return 1.0 - keep;
  }
};

double slopeDeg(const terrain_source &hf, double x, double y) {
  const double e = 4.0;
  const double gx = (hf.sample(x + e, y) - hf.sample(x - e, y)) / (2.0 * e);
  const double gy = (hf.sample(x, y + e) - hf.sample(x, y - e)) / (2.0 * e);
  return det::atan(det::hypot(gx, gy)) * 180.0 / M_PI;
}

// About one district per 600 m of world side. Each centre is the best of a few dozen hashed
// candidates: dry, flat (scored by exp(-(slope / 9 deg)^2)), with dry, gentle ground around it,
// off the edges and away from the centres already placed, with a slight pull to the middle of the
// world.
Districts pickDistricts(const terrain_source &hf, double half, double water, std::uint64_t seed,
                        const road_mask_fn &blocked) {
  using lsys::stream;
  using lsys::uni;
  Districts out;
  const int n = std::max(1, std::min(6, int(std::lround(2.0 * half / 600.0))));
  const double edge = 0.15 * half, apart = 0.9 * half / std::sqrt(double(n));
  for (int k = 0; k < n; ++k) {
    double best = 0.0, bx = 0.0, by = 0.0;
    for (std::uint32_t i = 0; i < 48; ++i) {
      const std::uint64_t el = 0xD157u + std::uint64_t(k) * 1000u + i;
      const double x = uni(seed, stream::terrain, el, 0, -half + edge, half - edge);
      const double y = uni(seed, stream::terrain, el, 1, -half + edge, half - edge);
      if (hf.sample(x, y) < water + 3.0 || (blocked && blocked(x, y)))
        continue;
      // How much of the ground around it a town could use: dry, and gentle enough for streets
      // (a flat flood plain by the shore scores low).
      const double ring = 0.2 * half;
      int usable = 0, total = 0;
      for (int a = 0; a < 8; ++a)
        for (double rr : {0.0, 0.5, 1.0}) {
          if (rr == 0.0 && a > 0)
            continue;
          const double qx = x + rr * ring * det::cos(a * M_PI / 4.0);
          const double qy = y + rr * ring * det::sin(a * M_PI / 4.0);
          ++total;
          usable += hf.sample(qx, qy) > water + 2.0 && slopeDeg(hf, qx, qy) < 16.0 &&
                            !(blocked && blocked(qx, qy))
                        ? 1
                        : 0;
        }
      const double slope = slopeDeg(hf, x, y);
      double sep = 1.0;
      for (const District &o : out.d) {
        const double f = std::min(1.0, det::hypot(x - o.x, y - o.y) / apart);
        sep *= f * f;
      }
      const double score = det::exp(-(slope / 9.0) * (slope / 9.0)) * (double(usable) / total) *
                           sep * (1.0 - 0.3 * det::hypot(x, y) / half);
      if (score > best) {
        best = score;
        bx = x;
        by = y;
      }
    }
    if (best <= 0.0)
      continue; // no dry ground left for another core
    District D;
    D.x = bx;
    D.y = by;
    const std::uint64_t el = 0xD15Cu + std::uint64_t(k);
    D.r_major = half * uni(seed, stream::terrain, el, 0, 0.28, 0.42);
    D.r_minor = D.r_major * uni(seed, stream::terrain, el, 1, 0.55, 0.95);
    const double ang = uni(seed, stream::terrain, el, 2, 0.0, M_PI);
    D.c = det::cos(ang);
    D.s = det::sin(ang);
    D.strength = k == 0 ? 1.0 : uni(seed, stream::terrain, el, 3, 0.7, 1.0);
    out.d.push_back(D);
  }
  return out;
}

// Road-generation parameters scaled to the world size: arterials crossing at each district
// centre, collectors a block apart off them, local streets packed tighter in the cores and fading
// out at the districts' edges; grades held to 35 % (steered along the contours: the
// relief is hilly, its median slope about 33 %) and no road into the water.
road_params cityRoadParams(std::uint64_t seed, double half, const Districts &dist) {
  road_params rp;
  rp.half = half;
  rp.seed = seed;
  rp.branch_chance = 0.6;   // once a block is run: a little irregularity in the blocks
  rp.terrain_weight = 0.35; // bend toward contours, but keep a readable grid
  rp.block_size = std::max(110.0, half * 0.20);
  rp.local_block = std::max(56.0, half * 0.09); // room for two lots back to back
  rp.segment_len = std::max(6.0, half * 0.012);
  // Snap within less than a step, so the arms leaving a centre (a step apart) stay separate roads.
  rp.snap_dist = std::min(10.0, 0.8 * rp.segment_len);
  rp.min_segment = 0.5 * rp.segment_len;
  rp.core_radius = half * 0.35;
  // Two lanes on every street, each room for the widest vehicle the world drives with clearance
  // either side (world_lane_m): two Humvees pass on a local street.
  rp.arterial_width = std::max(9.0, 3.0 * world_lane_m);
  rp.collector_width = std::max(7.0, 2.0 * world_lane_m);
  rp.local_width = 2.0 * world_lane_m;
  rp.max_grade = 0.35; // the network may climb steep ground; the grading holds its surface to 12%
  rp.steer_max_deg = 80.0;
  rp.sparse_spacing = 0.55;
  rp.sparse_branch = 0.45;
  rp.local_min_urbanity = 0.06;
  rp.parallel_gap = 0.5;
  for (const District &d : dist.d)
    rp.centres.push_back(road_centre{d.x, d.y});
  return rp;
}

// The "districts" city: district cores on dry, gentle ground, and a street network grown from them
// (graded, kept off blocked ground, dead-end stubs trimmed).
city_streets districtStreets(const city_context &c) {
  const generated_world_params &p = c.params;
  const terrain_source &ground = c.terrain;
  auto dist = std::make_shared<const Districts>(
      pickDistricts(ground, p.half_m, p.water_level_m, p.seed, c.blocked));
  city_streets out;
  out.roads = generate_roads(
      cityRoadParams(p.seed, p.half_m, *dist),
      [&ground](double x, double y) { return ground.sample(x, y); }, c.blocked,
      [dist](double x, double y) { return (*dist)(x, y); });
  prune_roads(out.roads, 30.0);
  out.urbanity = [dist](double x, double y) { return (*dist)(x, y); };
  out.districts = dist->d.size();
  return out;
}

// A building's footprint, for keeping trees out of it: centre, axes (c, s) and half extents.
struct Footprint {
  double x, y, c, s, hx, hy;
};
struct FootprintIndex {
  double cell = 32.0;
  std::map<std::pair<int, int>, std::vector<Footprint>> cells;
  std::vector<Footprint> all; // in the order added
  void add(const Footprint &f) {
    all.push_back(f);
    const double r = det::hypot(f.hx, f.hy);
    for (int i = int(std::floor((f.x - r) / cell)); i <= int(std::floor((f.x + r) / cell)); ++i)
      for (int j = int(std::floor((f.y - r) / cell)); j <= int(std::floor((f.y + r) / cell)); ++j)
        cells[{i, j}].push_back(f);
  }
  bool contains(double x, double y) const {
    auto it = cells.find({int(std::floor(x / cell)), int(std::floor(y / cell))});
    if (it == cells.end())
      return false;
    for (const Footprint &f : it->second) {
      const double dx = x - f.x, dy = y - f.y;
      if (std::fabs(dx * f.c + dy * f.s) <= f.hx && std::fabs(-dx * f.s + dy * f.c) <= f.hy)
        return true;
    }
    return false;
  }
};

// The buildings into the raster: every cell whose sample point is under a footprint (the
// footprints carry a 1 m tree margin, taken off here), and the cell under each centre, so a
// building smaller than a cell on a coarse raster still blocks it. They take the concrete wall
// class, occupied and hard.
void stampBuildings(const FootprintIndex &fps, const grid_spec &g, const surface_registry &reg,
                    raster_out &out) {
  const std::uint16_t wall = reg.class_for_role(lsys::role::wall_concrete);
  const surface_class &sc = reg[wall];
  const double cw = g.cell_w(), ch = g.cell_h();
  auto mark = [&](int r, int c) {
    const std::size_t i = std::size_t(r) * g.cols + c;
    out.klass[i] = wall;
    out.layer_owner[i] = 1;
    out.risk_raw[i] = sc.rho;
    out.hard[i] = sc.hard ? 1 : 0;
    out.occupancy[i] = 1;
  };
  for (const Footprint &f : fps.all) {
    const double hx = std::max(0.0, f.hx - 1.0), hy = std::max(0.0, f.hy - 1.0);
    const double rad = det::hypot(hx, hy);
    const int c0 = std::max(0, int(std::floor((f.x - rad - g.min_x) / cw)));
    const int c1 = std::min(g.cols - 1, int(std::ceil((f.x + rad - g.min_x) / cw)));
    const int r0 = std::max(0, int(std::floor((f.y - rad - g.min_y) / ch)));
    const int r1 = std::min(g.rows - 1, int(std::ceil((f.y + rad - g.min_y) / ch)));
    for (int r = r0; r <= r1; ++r)
      for (int c = c0; c <= c1; ++c) {
        const double dx = g.world_x(c) - f.x, dy = g.world_y(r) - f.y;
        if (std::fabs(dx * f.c + dy * f.s) <= hx && std::fabs(-dx * f.s + dy * f.c) <= hy)
          mark(r, c);
      }
    const int cc = int(std::lround((f.x - g.min_x) / cw)),
              rc = int(std::lround((f.y - g.min_y) / ch));
    if (cc >= 0 && cc < g.cols && rc >= 0 && rc < g.rows)
      mark(rc, cc);
  }
}

// A flat-shaded convex polygon (its own vertices, so the faces keep crisp edges).
void appendFace(cvc::geometry &g, std::initializer_list<Vec3d> poly,
                const cvc::geometry::color_t &col) {
  const idx_t b = idx_t(g.points().size());
  for (const Vec3d &p : poly) {
    g.points().push_back({p.x, p.y, p.z});
    g.colors().push_back(col);
  }
  for (idx_t i = 1; i + 1 < idx_t(poly.size()); ++i)
    g.tris().push_back({b, b + i, b + i + 1});
}

// A building piece in a lot's frame: a box over [cx +- hx] x [cy +- hy] x [z0, z1], with an
// optional gable roof (ridge along x, `rise` high) instead of a flat top. `to` maps lot-frame
// points to the world.
template <class To>
void appendMass(cvc::geometry &g, const To &to, double cx, double cy, double hx, double hy,
                double z0, double z1, double rise, const cvc::geometry::color_t &wall,
                const cvc::geometry::color_t &roof) {
  const Vec3d a0 = to(cx - hx, cy - hy, z0), b0 = to(cx + hx, cy - hy, z0),
              c0 = to(cx + hx, cy + hy, z0), d0 = to(cx - hx, cy + hy, z0);
  const Vec3d a1 = to(cx - hx, cy - hy, z1), b1 = to(cx + hx, cy - hy, z1),
              c1 = to(cx + hx, cy + hy, z1), d1 = to(cx - hx, cy + hy, z1);
  appendFace(g, {a0, b0, b1, a1}, wall); // -y
  appendFace(g, {c0, d0, d1, c1}, wall); // +y
  appendFace(g, {b0, c0, c1, b1}, wall); // +x
  appendFace(g, {d0, a0, a1, d1}, wall); // -x
  if (rise <= 0.0) {
    appendFace(g, {a1, b1, c1, d1}, roof);
    return;
  }
  const Vec3d r0 = to(cx - hx, cy, z1 + rise), r1 = to(cx + hx, cy, z1 + rise);
  appendFace(g, {a1, b1, r1, r0}, roof); // the -y slope
  appendFace(g, {c1, d1, r0, r1}, roof); // the +y slope
  appendFace(g, {b1, c1, r1}, wall);     // the gable ends
  appendFace(g, {d1, a1, r0}, wall);
}

// Procedural massing for one lot. The footprint fills the frontage (to shared walls in a core,
// with side yards outside one) and sits at the front of the lot; its height is lognormal around a
// storey count that rises with urbanity, a little taller for a bigger footprint, with a rare tall
// tail (a podium and a tower) in the cores. Low houses outside the cores get a gable roof. The
// walls go down to the lot's lowest ground, so no corner floats on a slope. Returns the footprint.
Footprint massLot(const lot &L, std::uint64_t seed, const surface_registry &reg,
                  cvc::geometry &out) {
  using lsys::stream;
  const std::uint64_t el =
      lsys::cell_id(std::int32_t(std::lround(L.x)), std::int32_t(std::lround(L.y)));
  auto U = [&](std::uint32_t d) { return lsys::uni(seed, stream::floorplan, el, d); };
  const double u = L.urbanity;
  const double side_gap = 1.6 * (1.0 - u);
  double w = std::max(5.0, L.frontage - 2.0 * side_gap);
  if (u < 0.6)
    w *= 0.72 + 0.28 * U(0);
  const double ratio = det::exp(det::log(0.6) + det::log(1.6 / 0.6) * U(1));
  const double d = std::max(5.0, std::min(L.depth - 2.0 - 5.0 * (1.0 - u), w * ratio));
  const double area = w * d;
  double h = (4.5 + 8.0 * u) * det::exp(0.15 * det::log(area / 150.0) +
                                        lsys::nrand(seed, stream::floorplan, el, 3, 0.0, 0.28));
  const bool tall = U(8) < 0.08 * u * u && area > 200.0;
  if (tall)
    h = std::max(h, std::min(90.0, 18.0 / std::sqrt(std::max(1e-3, U(9)))));
  h = std::max(3.0, std::min(90.0, h));

  // Materials: glass, metal and concrete in the cores; concrete, brick and plaster outside.
  const lsys::role core[3] = {lsys::role::glass, lsys::role::wall_concrete, lsys::role::metal};
  const lsys::role town[3] = {lsys::role::wall_brick, lsys::role::wall_concrete,
                              lsys::role::wall_brick};
  const lsys::role rl = (U(4) < u ? core : town)[int(U(5) * 3.0) % 3];
  cvc::geometry::color_t wall = roleColor(reg, rl);
  const double tint = 0.9 + 0.2 * U(6);
  for (double &ch : wall)
    ch = std::min(1.0, ch * tint);
  const cvc::geometry::color_t roofFlat = {0.36, 0.36, 0.37}, roofTile = {0.46, 0.24, 0.18};

  const double yc = det::cos(L.yaw), ys = det::sin(L.yaw);
  auto to = [&](double lx, double ly, double z) {
    return Vec3d{L.x + lx * yc - ly * ys, L.y + lx * ys + ly * yc, z};
  };
  const double cy = 0.5 * L.depth - 0.5 * d; // the front wall on the setback line
  const double z0 = L.ground_min - 0.5, top = L.ground_max + h;
  if (tall) {
    const double podium = L.ground_max + 5.0 + 4.0 * U(10);
    appendMass(out, to, 0.0, cy, 0.5 * w, 0.5 * d, z0, podium, 0.0, wall, roofFlat);
    appendMass(out, to, 0.0, cy, 0.34 * w, 0.34 * d, podium, top, 0.0, wall, roofFlat);
  } else {
    const bool gable = h < 9.0 && u < 0.5;
    appendMass(out, to, 0.0, cy, 0.5 * w, 0.5 * d, z0, top, gable ? 0.35 * std::min(w, d) : 0.0,
               wall, gable ? roofTile : roofFlat);
  }
  const Vec3d c = to(0.0, cy, 0.0);
  return Footprint{c.x, c.y, yc, ys, 0.5 * w + 1.0, 0.5 * d + 1.0};
}

// The theme's building for ordered[i] (already marked used), if it takes one. Two candidates are
// drawn: an archetype fitted to the lot alone, and one of the archetypes that span two lots fitted
// to the lot and its nearest unused neighbour on the same street side; when both draw one, a draw
// weighted by the two archetypes' weights picks between them. The model's front stands on the
// setback line, facing the road. On a slope it stands on the site's highest ground over a concrete
// plinth down to its lowest (as the massing's walls go down to it), so no corner floats and none is
// buried; a site whose ground falls more than kModelRelief keeps the massing. Records the instance,
// its plinth (in `out`, with the massing) and its footprint; false leaves the lot to the massing.
constexpr double kModelRelief = 6.0;

// A yard of `a` on the site: the models' long sides across the street (local +Y), in columns
// along the frontage and rows back from the setback line, a 4 m aisle after every second row,
// each spot a stack 1 to rule.max_stack high or (one in eight) empty, its doors drawn front or
// back. All of it stands on the site's highest ground, a concrete pad down to its lowest. Records
// the instances (model_props) and the yard's footprint; false when not one model fits.
bool placeYard(const building_archetype_rule &rule, const model_asset &a, double sc,
               const lot &site, std::uint64_t seed, const surface_registry &reg, generated_world &w,
               cvc::geometry &out, FootprintIndex &fps) {
  using lsys::stream;
  const double len = 2.0 * a.half_x * sc, wid = 2.0 * a.half_y * sc; // the model's long side, short
  const double margin = 1.0, gapCol = 0.3, gapRow = 0.8, aisle = 4.0;
  const double spanX = site.frontage - 2.0 * margin, spanY = site.depth - 2.0 * margin;
  const int cols = int(std::floor((spanX + gapCol) / (wid + gapCol)));
  if (cols < 1 || spanY < len)
    return false;
  // Rows from the front back: two, an aisle, two, ... while they fit.
  std::vector<double> rows; // each row's centre, local y
  for (double y = 0.5 * site.depth - margin;;) {
    if (y - len < -0.5 * site.depth + margin - 1e-9)
      break;
    rows.push_back(y - 0.5 * len);
    y -= len + ((rows.size() % 2) ? gapRow : aisle);
  }
  const double usedX = cols * wid + (cols - 1) * gapCol;
  const double yc = det::cos(site.yaw), ys = det::sin(site.yaw);
  const double base = site.has_ground ? site.ground_max : 0.0;
  const int asset = modelAssetIndex(w, a);
  const double kHalfPi = 1.5707963267948966;
  std::size_t placed = 0;
  for (std::size_t r = 0; r < rows.size(); ++r)
    for (int c = 0; c < cols; ++c) {
      const double lx = -0.5 * usedX + 0.5 * wid + c * (wid + gapCol), ly = rows[r];
      const double gx = site.x + lx * yc - ly * ys, gy = site.y + lx * ys + ly * yc;
      const std::uint64_t el =
          lsys::cell_id(std::int32_t(std::lround(gx * 4.0)), std::int32_t(std::lround(gy * 4.0)));
      const double u = lsys::uni(seed, stream::theme, el, 20);
      if (u < 0.125)
        continue; // an empty spot
      const int high =
          1 + int(std::min(double(rule.max_stack - 1),
                           std::floor(lsys::uni(seed, stream::theme, el, 21) * rule.max_stack)));
      // The model's long side (its x) along the lot's local y: a quarter turn, or three.
      const double yaw =
          site.yaw + (lsys::uni(seed, stream::theme, el, 22) < 0.5 ? kHalfPi : -kHalfPi);
      const double mc = det::cos(yaw), ms = det::sin(yaw);
      for (int k = 0; k < high; ++k) {
        generated_world::model_instance m;
        m.asset = asset;
        m.x = gx - (a.centre_x * mc - a.centre_y * ms) * sc;
        m.y = gy - (a.centre_x * ms + a.centre_y * mc) * sc;
        m.z = base + k * a.height * sc - a.base_z * sc;
        m.yaw = yaw;
        m.scale = sc;
        w.models.push_back(m);
        ++placed;
      }
    }
  if (placed == 0)
    return false;
  w.model_props += placed;
  const double padX = 0.5 * site.frontage - 0.5, padY = 0.5 * site.depth - 0.5;
  if (site.has_ground && site.ground_max - site.ground_min > 0.05) {
    auto to = [&](double lx, double ly, double z) {
      return Vec3d{site.x + lx * yc - ly * ys, site.y + lx * ys + ly * yc, z};
    };
    cvc::geometry::color_t pad = roleColor(reg, lsys::role::wall_concrete);
    for (double &ch : pad)
      ch *= 0.85;
    appendMass(out, to, 0.0, 0.0, padX, padY, site.ground_min - 0.5, base, 0.0, pad, pad);
  }
  fps.add(Footprint{site.x, site.y, yc, ys, padX + 1.0, padY + 1.0});
  return true;
}

bool placeModelBuilding(const world_theme &theme, const model_catalog &catalog,
                        const std::vector<lot> &ordered, std::vector<char> &used, std::size_t i,
                        std::uint64_t seed, const surface_registry &reg, generated_world &w,
                        cvc::geometry &out, FootprintIndex &fps,
                        const std::function<double(double, double)> &waterAt) {
  const lot &L = ordered[i];
  auto relief = [](const lot &a) { return a.has_ground ? a.ground_max - a.ground_min : 0.0; };
  // The lot alone.
  lot_view v1;
  v1.x = L.x;
  v1.y = L.y;
  v1.frontage = L.frontage;
  v1.depth = L.depth;
  v1.urbanity = L.urbanity;
  if (waterAt)
    v1.water_m = waterAt(L.x, L.y);
  const building_pick one =
      relief(L) <= kModelRelief ? pick_building(theme, catalog, v1, seed) : building_pick();
  // The lot and its neighbour, for the archetypes that span two.
  building_pick two;
  lot pair = L;
  std::size_t partner = ordered.size();
  int maxSpan = 1;
  for (const building_archetype_rule &r : theme.buildings)
    maxSpan = std::max(maxSpan, r.span);
  if (maxSpan >= 2) {
    const double c = det::cos(L.yaw), s = det::sin(L.yaw);
    double best = std::numeric_limits<double>::infinity();
    for (std::size_t j = 0; j < ordered.size(); ++j) {
      const lot &M = ordered[j];
      if (used[j] || M.seg != L.seg || M.side != L.side)
        continue;
      const double dx = M.x - L.x, dy = M.y - L.y;
      const double along = dx * c + dy * s, across = -dx * s + dy * c;
      const double reach = 0.5 * (L.frontage + M.frontage) + 4.0;
      if (std::fabs(across) < 3.0 && std::fabs(along) <= reach && std::fabs(along) < best) {
        best = std::fabs(along);
        partner = j;
      }
    }
    if (partner < ordered.size()) {
      const lot &M = ordered[partner];
      pair.ground_min = std::min(L.ground_min, M.ground_min);
      pair.ground_max = std::max(L.ground_max, M.ground_max);
      pair.x = 0.5 * (L.x + M.x);
      pair.y = 0.5 * (L.y + M.y);
      pair.frontage = best + 0.5 * (L.frontage + M.frontage);
      pair.depth = std::min(L.depth, M.depth);
      pair.urbanity = 0.5 * (L.urbanity + M.urbanity);
      if (relief(pair) <= kModelRelief) {
        lot_view v2;
        v2.x = pair.x;
        v2.y = pair.y;
        v2.frontage = pair.frontage;
        v2.depth = pair.depth;
        v2.urbanity = pair.urbanity;
        v2.lots = 2;
        if (waterAt)
          v2.water_m = waterAt(pair.x, pair.y);
        two = pick_building(theme, catalog, v2, seed);
      }
    }
  }
  bool spans = two.archetype >= 0;
  if (spans && one.archetype >= 0) {
    const double w1 = theme.buildings[one.archetype].weight,
                 w2 = theme.buildings[two.archetype].weight;
    const std::uint64_t el =
        lsys::cell_id(std::int32_t(std::lround(L.x)), std::int32_t(std::lround(L.y)));
    spans = lsys::uni(seed, lsys::stream::theme, el, 3) * (w1 + w2) < w2;
  }
  if (!spans && one.archetype < 0)
    return false;
  const building_pick pick = spans ? two : one;
  const lot &site = spans ? pair : L;
  model_asset a;
  const building_archetype_rule &rule = theme.buildings[pick.archetype];
  if (!catalog.find(rule.asset, a))
    return false;
  if (rule.layout == building_layout::yard) {
    if (!placeYard(rule, a, pick.scale, site, seed, reg, w, out, fps))
      return false;
    if (spans)
      used[partner] = 1;
    return true;
  }
  if (spans)
    used[partner] = 1;
  const double sc = pick.scale, yc = det::cos(site.yaw), ys = det::sin(site.yaw);
  // The footprint's centre in the lot's frame: the front wall on the setback line (local +Y is
  // toward the road; the lot's centre is half its depth behind it, as massLot has it).
  const double fy = 0.5 * site.depth - a.half_y * sc;
  // The model's origin, so that its footprint's centre lands there.
  const double ox = -a.centre_x * sc, oy = fy - a.centre_y * sc;
  const double base = site.has_ground ? site.ground_max : 0.0;
  generated_world::model_instance m;
  m.asset = modelAssetIndex(w, a);
  m.x = site.x + ox * yc - oy * ys;
  m.y = site.y + ox * ys + oy * yc;
  m.z = base - a.base_z * sc;
  m.yaw = site.yaw;
  m.scale = sc;
  w.models.push_back(m);
  ++w.model_buildings;
  if (site.has_ground && relief(site) > 0.05) {
    auto to = [&](double lx, double ly, double z) {
      return Vec3d{site.x + lx * yc - ly * ys, site.y + lx * ys + ly * yc, z};
    };
    cvc::geometry::color_t plinth = roleColor(reg, lsys::role::wall_concrete);
    for (double &ch : plinth)
      ch *= 0.85;
    appendMass(out, to, 0.0, fy, a.half_x * sc, a.half_y * sc, site.ground_min - 0.5, base, 0.0,
               plinth, plinth);
  }
  const double cx = site.x - fy * ys, cy = site.y + fy * yc;
  fps.add(Footprint{cx, cy, yc, ys, a.half_x * sc + 1.0, a.half_y * sc + 1.0});
  return true;
}

// Build the city on the network's lots: the most built-up streets first (the urbanity at the lot,
// plus noise shared by a whole street side, so a side is built out or not), up to `cap`
// buildings. With a library the lots take the archetypes at their real size; without, procedural
// massing, or with a theme its building archetypes where they fit (placeModelBuilding) and the
// massing elsewhere. Core lots get a paved forecourt to the kerb. Returns how many buildings.
std::size_t buildCity(const building_library *lib, const road_network &net,
                      const terrain_source &hf, const road_density_fn &urbanity,
                      const surface_registry &reg, std::uint64_t seed, double waterLevel, int cap,
                      cvc::geometry &out, std::vector<generated_world::apron> &aprons,
                      FootprintIndex &fps, const world_theme *theme = nullptr,
                      const model_catalog *catalog = nullptr, generated_world *w = nullptr) {
  using lsys::stream;
  site_params sp;
  sp.seed = seed;
  sp.frontage = 15.0;
  sp.frontage_jitter = 0.35;
  sp.spacing = 3.0;
  sp.lot_depth = 30.0;
  sp.setback = 5.0;
  sp.junction_clear = 10.0;
  sp.block_depth = true;
  sp.min_depth = 9.0;
  sp.max_relief = 10.0;
  sp.min_ground = waterLevel + 1.0;
  sp.core_setback = 0.7;
  sp.road_margin = 0.5; // under the cores' 1.5 m setback
  sp.core_spacing = 1.0;
  sp.sparse_fill = 0.35;
  const auto h = [&hf](double x, double y) { return hf.sample(x, y); };
  std::vector<lot> lots = layout_lots(net, sp, h, urbanity);
  // A generator's own masks overrule the slope and water checks: no lot off its buildable ground
  // or on a channel or cliff.
  const bool buildable = hf.has_mask(terrain_mask::buildable),
             channel = hf.has_mask(terrain_mask::channel), cliff = hf.has_mask(terrain_mask::cliff);
  if (buildable || channel || cliff)
    lots.erase(
        std::remove_if(lots.begin(), lots.end(),
                       [&](const lot &L) {
                         return (buildable && hf.mask(terrain_mask::buildable, L.x, L.y) < 0.5) ||
                                (channel && hf.mask(terrain_mask::channel, L.x, L.y) > 0.5) ||
                                (cliff && hf.mask(terrain_mask::cliff, L.x, L.y) > 0.5);
                       }),
        lots.end());

  auto gumbel = [&](std::uint64_t el, std::uint32_t d) {
    return -det::log(-det::log(std::max(1e-12, lsys::uni(seed, stream::floorplan, el, d))));
  };
  std::vector<std::pair<double, std::size_t>> order;
  order.reserve(lots.size());
  for (std::size_t i = 0; i < lots.size(); ++i) {
    const lot &L = lots[i];
    const std::uint64_t sideEl = 0x51DEu + std::uint64_t(L.seg) * 2u + (L.side > 0 ? 1u : 0u);
    const std::uint64_t lotEl =
        lsys::cell_id(std::int32_t(std::lround(L.x)), std::int32_t(std::lround(L.y)));
    order.push_back({L.urbanity + 0.25 * gumbel(sideEl, 0) + 0.05 * gumbel(lotEl, 1), i});
  }
  std::stable_sort(order.begin(), order.end(),
                   [](const auto &a, const auto &b) { return a.first > b.first; });
  std::vector<lot> ordered;
  ordered.reserve(order.size());
  for (const auto &o : order)
    ordered.push_back(lots[o.second]);

  const std::size_t limit = std::size_t(std::max(0, cap));
  auto setbackOf = [&](const lot &L) { return sp.setback * (1.0 - sp.core_setback * L.urbanity); };
  auto forecourt = [&](const lot &L) {
    if (L.urbanity < 0.55)
      return;
    const double sb = setbackOf(L), yc = det::cos(L.yaw), ys = det::sin(L.yaw);
    const double ly = 0.5 * sb; // reach the kerb: the lot shifted toward the road by half a setback
    aprons.push_back({L.x - ly * ys, L.y + ly * yc, L.ground_min, 0.5 * L.frontage,
                      0.5 * L.depth + 0.5 * sb, L.yaw});
  };

  std::size_t count = 0;
  if (lib && !lib->empty()) {
    fit_params fp;
    fp.seed = seed;
    fp.true_scale = true;
    std::vector<building_instance> inst = fit_buildings(*lib, ordered, fp, h);
    if (inst.size() > limit)
      inst.resize(limit);
    cvc::geometry b = stamp_buildings(*lib, inst);
    if (b.const_points().empty())
      return 0;
    if (b.const_normals().size() != b.const_points().size())
      b.compute_normals();
    // The archetypes carry no material colour: one concrete tone, per vertex.
    b.colors().assign(b.const_points().size(), cvc::geometry::color_t{{0.64, 0.62, 0.59}});
    out.merge(b);
    for (const building_instance &bi : inst) {
      const building_archetype &a = lib->archetypes[bi.archetype];
      fps.add(Footprint{bi.x, bi.y, det::cos(bi.yaw), det::sin(bi.yaw),
                        a.footprint_x * bi.scale + 1.0, a.footprint_y * bi.scale + 1.0});
    }
    // fit_buildings keeps the lots' order, skipping a lot nothing fits: match them up by position.
    std::size_t j = 0;
    for (const lot &L : ordered) {
      if (j >= inst.size())
        break;
      if (std::fabs(inst[j].x - L.x) < 1e-9 && std::fabs(inst[j].y - L.y) < 1e-9) {
        forecourt(L);
        ++j;
      }
    }
    count = inst.size();
  } else {
    const bool themed = theme && catalog && w && !theme->buildings.empty();
    // The lots' distances to the water, when an archetype keeps to the water's edge.
    std::vector<double> water;
    std::function<double(double, double)> waterAt;
    if (themed)
      for (const building_archetype_rule &r : theme->buildings)
        if (std::isfinite(r.max_water_m)) {
          water = waterDistance(*w, water_bodies_params().pond_max_area_m2); // not the ponds
          break;
        }
    if (!water.empty())
      waterAt = [&water, w](double x, double y) {
        const grid_spec &g = w->grid;
        const int c = std::clamp(int(std::lround((x - g.min_x) / g.cell_w())), 0, g.cols - 1);
        const int r = std::clamp(int(std::lround((y - g.min_y) / g.cell_h())), 0, g.rows - 1);
        return water[std::size_t(r) * g.cols + c];
      };
    std::vector<char> used(ordered.size(), 0);
    for (std::size_t i = 0; i < ordered.size(); ++i) {
      if (count >= limit)
        break;
      if (used[i])
        continue;
      const lot &L = ordered[i];
      used[i] = 1;
      if (!(themed && placeModelBuilding(*theme, *catalog, ordered, used, i, seed, reg, *w, out,
                                         fps, waterAt)))
        fps.add(massLot(L, seed, reg, out));
      forecourt(L);
      ++count;
    }
  }
  return count;
}

// A cheap self-contained 2-D value-noise fBm (the ground's dirt / dry-grass breakup).
double gnoise2(double x, double y) {
  auto hsh = [](int a, int b) { // in unsigned arithmetic: a signed product overflows (undefined)
    unsigned u = unsigned(a) * 374761393u + unsigned(b) * 668265263u;
    u = (u ^ (u >> 13)) * 1274126177u;
    return ((u ^ (u >> 16)) & 0xffffffu) / double(0x1000000);
  };
  int xi = int(std::floor(x)), yi = int(std::floor(y));
  double fx = x - xi, fy = y - yi;
  fx = fx * fx * (3 - 2 * fx);
  fy = fy * fy * (3 - 2 * fy);
  double a = hsh(xi, yi), b = hsh(xi + 1, yi), c = hsh(xi, yi + 1), d = hsh(xi + 1, yi + 1);
  return (a + (b - a) * fx) * (1 - fy) + (c + (d - c) * fx) * fy;
}
double gfbm2(double x, double y) {
  double f = 0, amp = 0.5, tot = 0, fr = 1;
  for (int i = 0; i < 4; ++i) {
    f += amp * gnoise2(x * fr, y * fr);
    tot += amp;
    amp *= 0.5;
    fr *= 2.03;
  }
  return f / tot;
}

// The travelling wave's surface height at (x, y) and time t.
double seaSurface(double half, double level, double x, double y, double t) {
  struct Wave {
    double hx, hy, len, omega, amp;
  };
  const double L = std::max(30.0, half * 0.25);
  const Wave W[] = {{0.86, 0.51, L, 0.42, 1.00},
                    {-0.30, 0.95, L * 0.64, 0.73, 0.5},
                    {0.42, 0.91, L * 1.2, 0.31, 0.55}};
  double h = 0.0, peak = 0.0;
  for (const Wave &w : W) {
    double k = 2.0 * M_PI / w.len;
    double s = 0.5 + 0.5 * std::sin(k * (w.hx * x + w.hy * y) - w.omega * t); // libm: render only
    h += w.amp * std::pow(s, 2.2);                                            // libm: render only
    peak = std::max(peak, w.amp);
  }
  double crest = std::min(1.0, h / (peak > 1e-9 ? peak : 1.0));
  return level + 0.9 * (crest - 0.7);
}

} // namespace

const char *world_preset_name(int preset) {
  return kPresetNames[(preset >= 0 && preset < 5) ? preset : 0];
}
const char *world_ontology_name(int ontology) {
  return kOntologyNames[std::max(0, std::min(2, ontology))];
}
int world_preset_from_name(const std::string &n) {
  for (int i = 0; i < 5; ++i)
    if (n == kPresetNames[i])
      return i;
  return 0;
}

namespace {
const char *const kEdgeNames[] = {"wall", "shore", "none"};
} // namespace
const char *world_edge_name(int edge) { return kEdgeNames[(edge >= 0 && edge < 3) ? edge : 0]; }
int world_edge_from_name(const std::string &n) {
  for (int i = 0; i < 3; ++i)
    if (n == kEdgeNames[i])
      return i;
  return -1;
}

double world_shore_band_m(const generated_world_params &p) {
  return std::clamp(0.2 * std::max(50.0, p.half_m), 50.0, 300.0);
}
double world_shore_floor_m(const generated_world_params &p) {
  return p.water_level_m - std::max(6.0, 0.3 * p.amp_m);
}

void apply_world_preset(generated_world_params &p) {
  switch (p.preset) {
  case 1: // forest
    p.trees = 1600;
    p.rocks = 220;
    p.buildings = 8;
    p.amp_m = 26.0;
    break;
  case 2: // urban
    p.trees = 320;
    p.rocks = 40;
    p.buildings = 340;
    p.amp_m = 10.0;
    break;
  case 3: // sparse
    p.trees = 260;
    p.rocks = 140;
    p.buildings = 70;
    p.amp_m = 22.0;
    break;
  case 4: // island
    p.trees = 900;
    p.rocks = 220;
    p.buildings = 60;
    p.amp_m = 46.0;
    break;
  default: // standard
    p.trees = 500;
    p.rocks = 90;
    p.buildings = 110;
    p.amp_m = 36.0;
    break;
  }
  p.water_level_m = 0.0; // sea level: each relief is laid against it (fbm_terrain_params)
}

heightfield_params fbm_terrain_params(const generated_world_params &gp) {
  const double half = std::max(50.0, gp.half_m);
  // Relief scaled for a large world: long base wavelength, deep enough that low ground drops below
  // the water to carve streams and ponds. A shorter base wavelength, more octaves and a higher
  // gain give steeper, more broken relief, so the slopes classify as gravel / scree / bare rock
  // rather than an all-grass plain.
  heightfield_params hp;
  hp.seed = gp.seed;
  hp.amp_m = gp.amp_m;
  hp.sea_level_m = 0.0; // the sea; the land rises from world_sea_share of the relief below it
  hp.base_m = -world_sea_share * gp.amp_m;
  hp.base_wavelength_m = std::max(50.0, half * 0.30);
  hp.octaves = 8;
  hp.gain = 0.55;
  hp.lacunarity = 2.1;
  // No relief finer than the terrain mesh holds (two of its cells; its sample count as the
  // builder's mesh stage picks it): finer octaves only alias into a jitter at every sample.
  const int n = std::max(
      129, std::min(std::max(129, gp.max_terrain_n), int(std::lround(2.0 * half / gp.cell_m)) + 1));
  hp.min_wavelength_m = 2.0 * (2.0 * half / double(n - 1));
  hp.warp_m = 22.0;
  hp.warp_wavelength_m = half * 0.6;
  // The island preset shapes the relief (a central dome dropping below the water line at the rim);
  // every preset's object mix is in the counts (apply_world_preset).
  if (gp.preset == int(world_preset::island)) {
    hp.island = true;
    hp.island_peak_m = std::max(gp.amp_m, 40.0);
    hp.island_radius_m = half * 0.72;
    hp.shelf_m = gp.water_level_m - std::max(6.0, 0.3 * hp.island_peak_m); // under the sea
  }
  return hp;
}

namespace {

template <class G> struct Registry {
  explicit Registry(std::vector<std::pair<std::string, G>> builtins)
      : entries(std::move(builtins)) {}
  std::mutex m;
  std::vector<std::pair<std::string, G>> entries; // the built-ins first, then registration order
  void put(const std::string &name, G g) {
    std::lock_guard<std::mutex> lk(m);
    for (auto &e : entries)
      if (e.first == name) {
        e.second = std::move(g);
        return;
      }
    entries.emplace_back(name, std::move(g));
  }
  G get(const std::string &name, const char *what) {
    std::lock_guard<std::mutex> lk(m);
    for (const auto &e : entries)
      if (e.first == name)
        return e.second;
    std::string known;
    for (const auto &e : entries)
      known += (known.empty() ? "" : ", ") + e.first;
    throw std::invalid_argument(std::string("generate_world: no ") + what + " generator '" + name +
                                "' (known: " + known + ")");
  }
  std::vector<std::string> names() {
    std::lock_guard<std::mutex> lk(m);
    std::vector<std::string> out;
    for (const auto &e : entries)
      out.push_back(e.first);
    return out;
  }
};

// The "dem" generator's relief from its grid: laid over the world and anchored as every relief is.
std::shared_ptr<const terrain_source> demRelief(const generated_world_params &p,
                                                std::vector<float> h, int rows, int cols,
                                                const std::string &name) {
  return std::make_shared<const raster_heightfield>(
      dem_heightfield(std::move(h), rows, cols, std::max(50.0, p.half_m), p.amp_m,
                      -world_sea_share * std::max(0.0, p.amp_m), name));
}

std::vector<std::pair<std::string, terrain_generator>> builtinTerrains() {
  const terrain_generator fbm = [](const generated_world_params &p) {
    return std::shared_ptr<const terrain_source>(
        std::make_shared<const heightfield>(fbm_terrain_params(p)));
  };
  const terrain_generator dem = [](const generated_world_params &p) {
    if (p.terrain_file.empty())
      throw std::invalid_argument("generate_world: the dem terrain needs a terrain_file (.npy)");
    int rows = 0, cols = 0;
    std::vector<float> h = read_npy(p.terrain_file, rows, cols);
    return demRelief(p, std::move(h), rows, cols, p.terrain_file);
  };
  return {{"fbm", fbm}, {"dem", dem}};
}

std::vector<std::pair<std::string, city_generator>> builtinCities() {
  return {{"districts", city_generator(districtStreets)},
          {"none", [](const city_context &) { return city_streets{}; }}};
}

// The generators an app knows: the built-ins, then those registered on it.
struct world_generators {
  static constexpr const char *app_slot = "cvc.world.generators";
  Registry<terrain_generator> terrain{builtinTerrains()};
  Registry<city_generator> city{builtinCities()};
};

world_generators &generators(cvc::app &app) { return app.slot<world_generators>(); }

// The shore edge over any generator's ground, within `band` of the world's rounded edge
// (world_shore_roundness: the corners curve away into the sea). Measured in from that edge, less a
// seeded wobble of up to 35 % of the band that fades out by the band's end (bays and headlands),
// the coast is a beach's profile (coast()): the sea floor (`floor`) shelving up to a surf zone that
// rises to the waterline at 45 % of the band, a beach face up to a berm, and a gentle backshore,
// then the ground eases back to the relief's own by the band's end. Ground lower than that profile
// stays as it is, so inland water keeps its bed.
class shore_terrain : public terrain_source {
public:
  shore_terrain(std::shared_ptr<const terrain_source> inner, double half, double band, double floor,
                double sea, std::uint64_t seed)
      : _inner(std::move(inner)), _half(half), _band(band), _floor(floor), _sea(sea) {
    for (int k = 0; k < 4; ++k) // phases in [0, 2 pi) from the seed
      _phase[k] =
          6.283185307179586 * double((seed * 0x9E3779B97F4A7C15ull >> (8 * k)) & 0xFFu) / 256.0;
  }
  double sample(double x, double y) const override {
    const double h = _inner->sample(x, y), d = from_edge(x, y);
    if (d >= _band)
      return h;
    const double e = coast_distance(x, y, d), b = backshore_end();
    const double z = coast(e);
    const double w = e <= b ? 0.0 : smooth((e - b) / (_band - b));
    return std::min(h, z + (h - z) * w);
  }
  double slope_deg(double x, double y, double h_m) const override {
    return from_edge(x, y) >= _band + h_m ? _inner->slope_deg(x, y, h_m)
                                          : terrain_source::slope_deg(x, y, h_m);
  }
  terrain_bounds bounds() const override { return _inner->bounds(); }
  double sea_level_m() const override { return _inner->sea_level_m(); }
  double relief_m() const override { return _inner->relief_m(); }
  bool has_mask(terrain_mask m) const override {
    return m == terrain_mask::beach || _inner->has_mask(m);
  }
  double mask(terrain_mask m, double x, double y) const override {
    const double v = _inner->mask(m, x, y);
    const double d = from_edge(x, y);
    if (m == terrain_mask::beach) // sand from the sea up to the backshore's end
      return d < _band && coast_distance(x, y, d) <= backshore_end() ? 1.0 : v;
    if (m != terrain_mask::buildable || d >= _band)
      return v;
    const double e = coast_distance(x, y, d), b = backshore_end(); // no lot on the shore
    return e <= b ? 0.0 : v * smooth((e - b) / (_band - b));
  }

private:
  static double smooth(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
  }
  // The beach's profile e metres in from the edge (less the wobble), as fractions of the band: the
  // sea floor at the edge shelves up by 15 % to the foot of a surf zone, which rises at
  // world_surf_slope to the waterline at 45 % (so a swell shoals and breaks across it, and Hunt's
  // runup at the waterline is about the swell's height); the beach face climbs
  // world_beach_face_slope to a berm world_berm_m up (its width at most 20 % of the band), and the
  // backshore goes on at world_beach_slope to backshore_end(), held level past it.
  double coast(double e) const {
    const double toe = 0.15 * _band, wl = 0.45 * _band, deep = _sea - _floor;
    const double foot = std::min(world_surf_slope * (wl - toe), deep);
    if (e < toe)
      return _sea - foot - (deep - foot) * (1.0 - smooth(e / toe));
    if (e < wl)
      return _sea - std::min(foot, world_surf_slope * (wl - e));
    const double face = face_width(), berm = wl + face;
    if (e < berm)
      return _sea + world_beach_face_slope * (e - wl);
    return _sea + world_beach_face_slope * face +
           world_beach_slope * (std::min(e, backshore_end()) - berm);
  }
  double face_width() const { return std::min(world_berm_m / world_beach_face_slope, 0.2 * _band); }
  // Where the relief starts to take over from the beach: 70 % of the band, or the berm if later.
  double backshore_end() const { return std::max(0.45 * _band + face_width(), 0.7 * _band); }
  // In from the rounded edge: half less the world_shore_roundness-norm of (x, y), which is the
  // square's own distance along the edges and less towards the corners. At most the square's.
  // The 4-norm by squares and two square roots, each correctly rounded: the same bits everywhere,
  // and cheaper than pow on every terrain sample.
  double from_edge(double x, double y) const {
    static_assert(world_shore_roundness == 4.0, "from_edge takes the 4-norm");
    const double ax = std::fabs(x) / _half, ay = std::fabs(y) / _half;
    const double a2 = ax * ax, b2 = ay * ay;
    return _half * (1.0 - std::sqrt(std::sqrt(a2 * a2 + b2 * b2)));
  }
  // d less the wobble: a smooth field in [0, 1] (waves 2.5 and 0.8 bands long, at angles), times
  // 35 % of the band, fading to nothing by the band's end. Never more than d, so the edge itself
  // stays the sea floor.
  double coast_distance(double x, double y, double d) const {
    const double l1 = 2.5 * _band, l2 = 0.8 * _band;
    const double wob =
        0.5 + 0.3 * det::sin(x / l1 + _phase[0]) * det::cos(y / l1 + _phase[1]) +
        0.2 * det::sin((x + y) / l2 + _phase[2]) * det::cos((x - y) / l2 + _phase[3]);
    return d - 0.35 * _band * std::clamp(wob, 0.0, 1.0) * (1.0 - smooth(d / _band));
  }
  std::shared_ptr<const terrain_source> _inner;
  double _half, _band, _floor, _sea;
  double _phase[4];
};

// A generator's ground with its sea at the world's water level: the same relief, laid against 0 m,
// but sea_level_m() is water_level_m, where the water is drawn. The raster's water (derived_class)
// and each terrain cell's (cell_class) are taken against sea_level_m(): from the relief's 0 m, a
// -4 m water level left the ground between -4 m and -0.5 m deep water (hard: the navigator kept
// off it, and the physics drove on deep water's grip), dry and drawn dry.
class water_level_terrain : public terrain_source {
public:
  water_level_terrain(std::shared_ptr<const terrain_source> inner, double level)
      : _inner(std::move(inner)), _level(level) {}
  double sample(double x, double y) const override { return _inner->sample(x, y); }
  double slope_deg(double x, double y, double h_m) const override {
    return _inner->slope_deg(x, y, h_m);
  }
  terrain_bounds bounds() const override { return _inner->bounds(); }
  double sea_level_m() const override { return _level; }
  double relief_m() const override { return _inner->relief_m(); }
  bool has_mask(terrain_mask m) const override { return _inner->has_mask(m); }
  double mask(terrain_mask m, double x, double y) const override { return _inner->mask(m, x, y); }

private:
  std::shared_ptr<const terrain_source> _inner;
  double _level;
};

// The ground for p from generator g.
std::shared_ptr<const terrain_source> terrainFrom(const terrain_generator &g,
                                                  const generated_world_params &p) {
  std::shared_ptr<const terrain_source> t = g(p);
  if (!t)
    throw std::invalid_argument("generate_world: terrain generator '" + p.terrain +
                                "' made no terrain");
  if (p.edge == int(world_edge::shore))
    t = std::make_shared<const shore_terrain>(std::move(t), std::max(50.0, p.half_m),
                                              world_shore_band_m(p), world_shore_floor_m(p),
                                              p.water_level_m, p.seed);
  if (t->sea_level_m() != p.water_level_m)
    t = std::make_shared<const water_level_terrain>(std::move(t), p.water_level_m);
  return t;
}

world_params worldParams(const terrain_generator &terrain, const generated_world_params &gp);

} // namespace

void register_terrain_generator(cvc::app &app, const std::string &name, terrain_generator g) {
  generators(app).terrain.put(name, std::move(g));
}
std::vector<std::string> terrain_generator_names(cvc::app &app) {
  return generators(app).terrain.names();
}
std::shared_ptr<const terrain_source> make_terrain(cvc::app &app, const generated_world_params &p) {
  return terrainFrom(generators(app).terrain.get(p.terrain, "terrain"), p);
}
std::shared_ptr<const terrain_source> dem_terrain(const generated_world_params &p,
                                                  std::vector<float> samples, int rows, int cols,
                                                  const std::string &name) {
  generated_world_params q = p;
  q.terrain = "dem";
  return terrainFrom(dem_generator(std::move(samples), rows, cols, name), q);
}
terrain_generator dem_generator(std::vector<float> samples, int rows, int cols, std::string name) {
  auto h = std::make_shared<const std::vector<float>>(std::move(samples));
  return [h, rows, cols, name = std::move(name)](const generated_world_params &at) {
    return demRelief(at, *h, rows, cols, name);
  };
}
void register_city_generator(cvc::app &app, const std::string &name, city_generator g) {
  generators(app).city.put(name, std::move(g));
}
std::vector<std::string> city_generator_names(cvc::app &app) {
  return generators(app).city.names();
}

world_params to_world_params(cvc::app &app, const generated_world_params &gp) {
  return worldParams(generators(app).terrain.get(gp.terrain, "terrain"), gp);
}

namespace {

world_params worldParams(const terrain_generator &terrain, const generated_world_params &gp) {
  const double half = std::max(50.0, gp.half_m);
  world_params wp;
  wp.min_x = wp.min_y = -half;
  wp.max_x = wp.max_y = half;
  wp.seed = gp.seed;
  wp.ontology = world_ontology_name(gp.ontology);
  wp.hf = fbm_terrain_params(gp);
  wp.terrain = terrainFrom(terrain, gp);
  scatter_params &s = wp.sc;
  // Trees are the two PRESERVED demo generators (reserved recipe names, see growNativeTree), an
  // even mix: the conical pine and the recursive broadleaf, the exact look from lsystem_forest.
  s.trees = {{"native_pine", 0.5}, {"native_branchy", 0.5}};
  s.rocks = {{"boulder_cluster", 1.0}};
  s.buildings = {{"office_block", 0.5}, {"brick_house", 0.5}};
  s.tree_count = gp.trees;
  s.rock_count = gp.rocks;
  s.building_count = 0; // the city lays out its own buildings, along its roads
  s.tree_gen = gp.tree_gen;
  s.min_ground_m = gp.water_level_m + 1.0; // props on dry land, above the waterline
  return wp;
}

} // namespace

double generated_world::height(double x, double y) const {
  if (!terrain)
    return 0.0;
  x = std::max(terrain->x0(), std::min(terrain->max_x(), x));
  y = std::max(terrain->y0(), std::min(terrain->max_y(), y));
  const double h = terrain->height(x, y);
  return std::isnan(h) ? 0.0 : h;
}

cvc::geometry prop_span_mesh(const cvc::geometry &g, const generated_world::prop_span &s) {
  cvc::geometry out;
  const auto &P = g.const_points();
  const auto &C = g.const_colors();
  if (s.p1 > P.size() || s.p1 <= s.p0)
    return out;
  out.points().assign(P.begin() + s.p0, P.begin() + s.p1);
  if (C.size() >= s.p1)
    out.colors().assign(C.begin() + s.p0, C.begin() + s.p1);
  const auto p0 = static_cast<cvc::geometry::tri_t::value_type>(s.p0);
  const auto &T = g.const_tris();
  for (std::size_t k = s.c0; k < s.c1 && k < T.size(); ++k)
    out.tris().push_back({T[k][0] - p0, T[k][1] - p0, T[k][2] - p0});
  const auto &L = g.const_lines();
  if (T.empty())
    for (std::size_t k = s.c0; k < s.c1 && k < L.size(); ++k)
      out.lines().push_back({L[k][0] - p0, L[k][1] - p0});
  return out;
}

world_geometry generated_world::geometry() const {
  world_geometry g(model ? model->registry() : surfaces ? *surfaces : surface_registry::builtin());
  g.set_edge_walls(params.edge == int(world_edge::wall));
  if (terrain) {
    geometry_item t;
    t.name = "terrain";
    t.geometry = terrain;
    g.add(std::move(t));
  }
  const surface_registry &reg = g.surfaces();
  auto add_mesh = [&](const char *name, const cvc::geometry &m, std::uint16_t surface,
                      std::uint8_t roles) {
    if (m.const_points().empty())
      return;
    geometry_item it;
    it.name = name;
    it.geometry = std::make_shared<const cvc::geometry>(m);
    it.surface = surface;
    it.roles = roles;
    g.add(std::move(it));
  };
  std::uint16_t asphalt = 0;
  reg.find("asphalt", asphalt);
  add_mesh("buildings", buildings, reg.class_for_role(lsys::role::wall_concrete), role_all);
  add_mesh("roads", roads, asphalt, role_render);
  add_mesh("props", props, 0, role_render);
  add_mesh("foliage", foliage, 0, role_render);
  // The model buildings collide as their boxes: a renderer draws the models themselves.
  cvc::geometry boxes;
  for (const model_instance &m : models) {
    if (m.asset < 0 || m.asset >= int(model_assets.size()) ||
        model_assets[m.asset].kind == model_kind::tree)
      continue;
    const model_asset &a = model_assets[m.asset];
    const double c = det::cos(m.yaw), s = det::sin(m.yaw), k = m.scale;
    const double cx = a.centre_x * k, cy = a.centre_y * k;
    const double z0 = m.z + a.base_z * k, z1 = z0 + a.height * k;
    const idx_t base = idx_t(boxes.const_points().size());
    for (int corner = 0; corner < 8; ++corner) {
      const double lx = cx + ((corner & 1) ? a.half_x : -a.half_x) * k;
      const double ly = cy + ((corner & 2) ? a.half_y : -a.half_y) * k;
      cvc::geometry::point_t p;
      p[0] = m.x + lx * c - ly * s;
      p[1] = m.y + lx * s + ly * c;
      p[2] = (corner & 4) ? z1 : z0;
      boxes.points().push_back(p);
    }
    // Outward-facing: bottom, top, then the four sides.
    const int f[12][3] = {{0, 2, 1}, {1, 2, 3}, {4, 5, 6}, {5, 7, 6}, {0, 1, 4}, {1, 5, 4},
                          {2, 6, 3}, {3, 6, 7}, {0, 4, 2}, {2, 4, 6}, {1, 3, 5}, {3, 7, 5}};
    for (const auto &t : f) {
      cvc::geometry::tri_t tri;
      tri[0] = base + t[0];
      tri[1] = base + t[1];
      tri[2] = base + t[2];
      boxes.tris().push_back(tri);
    }
  }
  add_mesh("model_buildings", boxes, reg.class_for_role(lsys::role::wall_concrete),
           std::uint8_t(role_collide | role_navigate));
  return g;
}

// ── world_builder: generate_world a stage at a time ─────────────────────────────────────────────

namespace {

enum class build_stage {
  terrain,
  scatter,
  raster,
  raster_finish,
  mesh,
  materials,
  streets,
  grade,
  city,
  roads,
  props,
  water,
  shore,
  lod,
  done
};

const char *const kStageNames[] = {"terrain",   "scatter", "raster", "raster", "mesh",
                                   "materials", "streets", "grade",  "city",   "roads",
                                   "props",     "water",   "shore",  "lod",    "done"};
// Each stage's share of the progress, about its share of a 5 km world's time natively.
const double kStageWeight[] = {0.02, 0.06, 0.19, 0.02, 0.22, 0.03, 0.08, 0.03,
                               0.08, 0.05, 0.06, 0.07, 0.03, 0.06, 0.0};

// The raster where the roads graded the ground: its heights, and the cells a bank lifted out of the
// water re-classed as gravel (with their risk, hardness and occupancy), so the ground texture and
// the navigator see the dry bank the road stands on.
void regradeRaster(const graded_terrain &g, const generated_world_params &p, raster_out &ro,
                   const grid_spec &grid, const surface_registry &reg) {
  std::uint16_t shallow = 0, deep = 0, gravel = 0;
  const bool hasShallow = reg.find("water_shallow", shallow),
             hasDeep = reg.find("water_deep", deep);
  if (!reg.find("gravel", gravel))
    return;
  for (int r = 0; r < grid.rows; ++r)
    for (int c = 0; c < grid.cols; ++c) {
      const double x = grid.world_x(c), y = grid.world_y(r);
      if (!g.graded_at(x, y))
        continue;
      const std::size_t i = std::size_t(r) * grid.cols + c;
      const double h = g.sample(x, y);
      if (i < ro.height.size())
        ro.height[i] = float(h);
      if (i >= ro.klass.size() || h < p.water_level_m)
        continue;
      const std::uint16_t k = ro.klass[i];
      if ((hasShallow && k == shallow) || (hasDeep && k == deep)) {
        ro.klass[i] = gravel;
        ro.risk_raw[i] = reg[gravel].rho;
        ro.hard[i] = reg[gravel].hard ? 1 : 0;
        ro.occupancy[i] = reg[gravel].hard ? 1 : 0;
      }
    }
}

// Rows of `cols` samples, `per` units each, that fit in `budget` (at least one).
int rowsFor(std::size_t budget, int cols, int per) {
  const std::size_t row = std::size_t(std::max(1, cols)) * std::size_t(std::max(1, per));
  return int(std::max<std::size_t>(1, std::min<std::size_t>(budget / row, 1u << 20)));
}

} // namespace

struct world_builder::impl {
  generated_world w;
  const building_library *library = nullptr;
  build_stage st = build_stage::terrain;
  std::exception_ptr failed;
  double base = 0.0, frac = 0.0; // progress: the finished stages' share, and of this one
  // The generators, looked up as the builder was made; carried between the stages.
  terrain_generator terrain;
  city_generator city;
  world_params wp;
  int terrainN = 0, rasterN = 0, waterN = 0, next = 0;
  std::vector<float> heights;
  std::vector<cvc::geometry::face_material_t> mats;
  city_streets streets;
  FootprintIndex fps;
  std::shared_ptr<const graded_terrain> graded; // the ground with the roads graded in
  std::vector<std::uint8_t> roadBed; // the mesh samples on a road's bed (never lowered as slivers)
  // The theme (params.theme), and the assets it names that the app's catalog has, as the builder
  // was made: the world is a function of these, not of what is installed later.
  bool themed = false;
  world_theme theme;
  model_catalog catalog;

  // Terrain cell (r, c)'s material: the raster cell's under its centre, but its water from the
  // mesh `hs`: deep water, shallow water or dry by its own height (its corners' mean) against the
  // sea (water_level_m: water_level_terrain), with derived_class's depths. One raster sample
  // stands for the whole cell, and where the raster and the mesh share their samples it is a
  // corner: on a steep shore that corner can be dry or shallow while the cell under it is metres
  // deep, and the navigator and the physics would take that cell for drivable shallow water. A
  // prop's footprint keeps its own.
  std::uint16_t cell_class(int r, int c, const std::vector<float> &hs) const {
    const int cells = terrainN - 1;
    const double u = (c + 0.5) / cells, v = (r + 0.5) / cells;
    // The raster's samples are corner-inclusive: the nearest is at u x (rasterN - 1).
    const int rc = std::min(rasterN - 1, int(std::lround(u * (rasterN - 1))));
    const int rr = std::min(rasterN - 1, int(std::lround(v * (rasterN - 1))));
    const std::size_t ri = std::size_t(rr) * rasterN + rc;
    std::uint16_t k = w.raster.klass[ri];
    const surface_registry &reg = w.model->registry();
    std::uint16_t shallow = 0, deep = 0, sand = 0;
    if (!reg.find("water_shallow", shallow) || !reg.find("water_deep", deep) ||
        !reg.find("sand", sand) || w.raster.layer_owner[ri] != 0)
      return k;
    const double sea = w.model->terrain().sea_level_m();
    const std::size_t i = std::size_t(r) * terrainN + c;
    const double h = 0.25 * (double(hs[i]) + hs[i + 1] + hs[i + terrainN] + hs[i + terrainN + 1]);
    if (h < sea - 0.5)
      return deep;
    if (h < sea)
      return shallow;
    return k == shallow || k == deep ? sand : k; // dry: derived_class's shore band above the sea
  }

  void advance(build_stage s) {
    base += kStageWeight[int(st)];
    frac = 0.0;
    st = s;
    next = 0;
  }

  void run(std::size_t budget) {
    const generated_world_params &p = w.params;
    const double half = p.half_m;
    switch (st) {
    case build_stage::terrain:
      wp = worldParams(terrain, p);
      advance(build_stage::scatter);
      return;
    case build_stage::scatter: {
      w.model = std::make_shared<const world_model>(world_model::generate(wp));
      // The terrain mesh: one sample per cell_m (capped), and a moderate raster decoupled from it,
      // so a huge terrain does not blow up the per-cell raster work (which includes an O(cells x
      // segments) asphalt stamp).
      terrainN = std::max(129, std::min(std::max(129, p.max_terrain_n),
                                        int(std::lround(2.0 * half / p.cell_m)) + 1));
      rasterN = std::max(2, std::min(terrainN, p.raster_n));
      w.grid.rows = w.grid.cols = rasterN;
      w.grid.min_x = w.grid.min_y = -half;
      w.grid.max_x = w.grid.max_y = half;
      raster_begin(w.grid, w.raster);
      advance(build_stage::raster);
      return;
    }
    case build_stage::raster: {
      // A cell is a sample and its slope's four.
      const int n = std::min(rasterN - next, rowsFor(budget, rasterN, 5));
      raster_rows(*w.model, w.grid, w.raster, next, next + n);
      next += n;
      frac = double(next) / rasterN;
      if (next >= rasterN)
        advance(build_stage::raster_finish);
      return;
    }
    case build_stage::raster_finish: {
      raster_finish(*w.model, w.grid, w.raster);
      float hmin = 1e30f, hmax = -1e30f;
      for (float h : w.raster.height) {
        hmin = std::min(hmin, h);
        hmax = std::max(hmax, h);
      }
      w.height_min = hmin;
      w.height_max = hmax;
      heights.assign(std::size_t(terrainN) * terrainN, 0.0f);
      advance(build_stage::mesh);
      return;
    }
    case build_stage::mesh: {
      const terrain_source &hf = w.model->terrain();
      const double step = 2.0 * half / (terrainN - 1);
      const int r0 = next, r1 = next + std::min(terrainN - next, rowsFor(budget, terrainN, 1));
      // Each sample is a pure function of its position: the rows fill in parallel.
#ifdef CVC_USING_OPENMP
#pragma omp parallel for schedule(static)
#endif
      for (int r = r0; r < r1; ++r)
        for (int c = 0; c < terrainN; ++c)
          heights[std::size_t(r) * terrainN + c] =
              float(hf.sample(-half + c * step, -half + r * step));
      next = r1;
      frac = double(next) / terrainN;
      if (next < terrainN)
        return;
      w.terrain = std::make_shared<cvc::height_field>(cvc::height_field::from_bounds(
          terrainN, terrainN, -half, -half, half, half, std::move(heights)));
      heights = std::vector<float>();
      advance(build_stage::materials);
      return;
    }
    case build_stage::materials: {
      // Each terrain cell's material: the raster's, its water the mesh's (cell_class).
      const int cells = terrainN - 1;
      if (next == 0)
        mats.assign(std::size_t(cells) * cells, cvc::geometry::face_material_t(0));
      const std::vector<float> &hs = w.terrain->heights();
      // A cell costs far less than a sample: eight to a unit.
      const int r1 = next + std::min(cells - next, rowsFor(budget * 8, cells, 1));
      for (int r = next; r < r1; ++r)
        for (int c = 0; c < cells; ++c)
          mats[std::size_t(r) * cells + c] = cvc::geometry::face_material_t(cell_class(r, c, hs));
      next = r1;
      frac = double(next) / cells;
      if (next < cells)
        return;
      w.terrain->set_cell_materials(std::move(mats));
      mats = std::vector<cvc::geometry::face_material_t>();
      advance(build_stage::streets);
      return;
    }
    case build_stage::streets: {
      // The city, roads FIRST: the city generator's streets (by default district cores on dry,
      // gentle ground and a graded network grown from them); lots along the streets, filled from
      // the most urban out with the library's archetypes or procedural massing; asphalt burned
      // into the raster and the extruded road surface. Then the trees and rocks, off the roads and
      // buildings.
      const terrain_source &hf = w.model->terrain();
      const double water = p.water_level_m;
      // No street on a beach (a shore edge's): the roads keep behind it.
      const bool channel = hf.has_mask(terrain_mask::channel),
                 cliff = hf.has_mask(terrain_mask::cliff), beach = hf.has_mask(terrain_mask::beach);
      const city_context ctx{p, hf, [&hf, water, channel, cliff, beach](double x, double y) {
                               return hf.sample(x, y) < water + 1.5 ||
                                      (channel && hf.mask(terrain_mask::channel, x, y) > 0.5) ||
                                      (cliff && hf.mask(terrain_mask::cliff, x, y) > 0.5) ||
                                      (beach && hf.mask(terrain_mask::beach, x, y) > 0.5);
                             }};
      streets = city(ctx);
      advance(build_stage::grade);
      return;
    }
    case build_stage::grade: {
      // The roads graded into the ground (road_grade.h): level across, smooth along, held to a 12%
      // climb, and above the water. Everything after this stands on the graded ground: the
      // buildings, the road surface, the trees and rocks, the water, and the terrain mesh, which
      // physics and nav drive on, re-sampled here a few rows a step where a road changed it.
      const int N = w.terrain->rows();
      if (next == 0) {
        road_grade_params gp;
        gp.water_level = p.water_level_m;
        gp.flat_margin = std::max(1.0, 0.75 * w.terrain->dx()); // a mesh cell past each edge
        const std::shared_ptr<const terrain_source> base = w.model->terrain_ptr();
        // Graded on nodes about a mesh cell and a half apart: a larger world's streets have
        // segments tens of metres long, and a segment's surface is straight, so it would bridge a
        // dip or cut a hill whole.
        road_network dense = subdivide_roads(streets.roads, std::max(5.0, 1.5 * w.terrain->dx()));
        std::vector<double> z = grade_road_profile(dense, *base, gp);
        graded = std::make_shared<const graded_terrain>(base, std::move(dense), std::move(z), gp);
        w.model = std::make_shared<const world_model>(w.model->with_terrain(graded));
        regradeRaster(*graded, p, w.raster, w.grid, w.model->registry());
        heights = w.terrain->heights();
        roadBed.assign(heights.size(), 0);
        streets.roads.on_or_near_road(0.0, 0.0); // its index, made here before the rows share it
      }
      const int r1 = next + std::min(N - next, rowsFor(budget, N, 1));
      const double x0 = w.terrain->x0(), y0 = w.terrain->y0(), dx = w.terrain->dx(),
                   dy = w.terrain->dy();
      const double bedMargin = std::max(1.0, 0.75 * dx); // the grade's flat margin past each edge
      // The bed stands kRoadBedRaise above the graded road, just under the road surface the roads
      // stage lifts kRoadLift over it, and eases back to the graded ground over a shoulder at
      // least 3 m (a mesh cell and a half) wide. The mesh is what physics and the navigator drive
      // on, so a vehicle rides at the road's surface, not the lift below it; and from the side the
      // pavement's edge meets a bank of earth rather than standing on the ground like a slab.
      const double shoulder = std::max(3.0, 1.5 * dx);
      const double reach = bedMargin + shoulder;
      double maxRoadWidth = 0.0;
      for (const road_segment &s : streets.roads.segments)
        maxRoadWidth = std::max(maxRoadWidth, s.width);
      const graded_terrain &g = *graded;
#ifdef CVC_USING_OPENMP
#pragma omp parallel for schedule(dynamic, 4)
#endif
      for (int r = next; r < r1; ++r)
        for (int c = 0; c < N; ++c) {
          const double x = x0 + c * dx, y = y0 + r * dy;
          if (g.graded_at(x, y)) {
            const std::size_t i = std::size_t(r) * N + c;
            double z = g.sample(x, y);
            roadBed[i] = streets.roads.on_or_near_road(x, y, bedMargin) ? 1 : 0;
            // How far past the nearest road's edge (negative on it), within the bed and shoulder.
            int seg = -1;
            const double d = streets.roads.distance_within(x, y, 0.5 * maxRoadWidth + reach, &seg);
            if (seg >= 0) {
              const double past = d - 0.5 * streets.roads.segments[std::size_t(seg)].width;
              // Level over the bed, then down to the ground in an S (smoothstep): no crease where
              // the bank leaves the road, nor where it meets the ground.
              const double u = std::clamp((past - bedMargin) / shoulder, 0.0, 1.0);
              z += kRoadBedRaise * (1.0 - u * u * (3.0 - 2.0 * u));
            }
            heights[i] = float(z);
          }
        }
      next = r1;
      frac = double(next) / N;
      if (next < N)
        return;
      // The waterline's one-sample ridges under the water, now the mesh has its final heights (a
      // road's grade re-samples the base relief near it, so this comes after): the ground draws no
      // hairline out of the water. A road's bed is kept.
      if (p.waterline_sliver_m > 0.0)
        w.waterline_slivers =
            lower_waterline_slivers(heights, N, N, p.water_level_m, p.waterline_sliver_m, &roadBed);
      // The cells round a sample the grade or a sliver moved take their class again (cell_class),
      // from the moved ground and the regraded raster: a bank a road lifted out of the water is
      // the raster's dry gravel, not the deep water it was before the grade (hard: the navigator
      // took the road's bank for a lake). The mesh still holds its heights from before.
      std::vector<cvc::geometry::face_material_t> recl;
      const std::vector<float> &before = w.terrain->heights();
      const int cells = N - 1;
      if (terrainN == N && before.size() == heights.size() &&
          w.terrain->cell_materials().size() == std::size_t(cells) * cells) {
        std::vector<std::uint8_t> moved(std::size_t(cells) * cells, 0);
        bool any = false;
        for (int r = 0; r < N; ++r)
          for (int c = 0; c < N; ++c) {
            const std::size_t i = std::size_t(r) * N + c;
            if (heights[i] == before[i])
              continue;
            any = true;
            for (int cr = std::max(0, r - 1); cr <= std::min(cells - 1, r); ++cr)
              for (int cc = std::max(0, c - 1); cc <= std::min(cells - 1, c); ++cc)
                moved[std::size_t(cr) * cells + cc] = 1;
          }
        if (any) {
          recl = w.terrain->cell_materials();
          for (int r = 0; r < cells; ++r)
            for (int c = 0; c < cells; ++c)
              if (moved[std::size_t(r) * cells + c])
                recl[std::size_t(r) * cells + c] =
                    cvc::geometry::face_material_t(cell_class(r, c, heights));
        }
      }
      roadBed = std::vector<std::uint8_t>();
      w.terrain->set_heights(std::move(heights));
      if (!recl.empty())
        w.terrain->set_cell_materials(std::move(recl));
      heights = std::vector<float>();
      advance(build_stage::city);
      return;
    }
    case build_stage::city: {
      const road_network &net = streets.roads;
      w.building_count =
          buildCity(library, net, w.model->terrain(), streets.urbanity, w.model->registry(), p.seed,
                    p.water_level_m, p.buildings, w.buildings, w.aprons, fps,
                    themed ? &theme : nullptr, themed ? &catalog : nullptr, &w);
      w.archetypes = library && !library->empty();
      w.road_length = 0.0;
      for (const road_segment &s : net.segments)
        w.road_length +=
            det::hypot(net.nodes[s.b].x - net.nodes[s.a].x, net.nodes[s.b].y - net.nodes[s.a].y);
      w.districts = streets.districts;
      advance(build_stage::roads);
      return;
    }
    case build_stage::roads: {
      const road_network &net = streets.roads;
      const terrain_source &hf = w.model->terrain();
      const surface_registry &reg = w.model->registry();
      rasterize_roads(net, w.grid, reg, w.raster, 1.0);
      stampBuildings(fps, w.grid, reg, w.raster); // after the asphalt: a building always wins
      road_mesh_params rmp;
      rmp.lift = kRoadLift; // clearly above the graded ground, so the ribbons don't z-fight the
                            // mesh (whose cells are coarser than the road's samples)
      // ... and its edges drop in walls to half a metre below the ground, so from the side a road
      // is a layer of pavement set into the terrain, never a ribbon floating over it.
      rmp.skirt_depth = 0.5;
      // One asphalt for every road (width and the centre stripe tell them apart), so a junction's
      // pad matches every road meeting it; rounder pads at this scale.
      for (int k = 0; k < 3; ++k)
        rmp.local_rgb[k] = rmp.arterial_rgb[k] = 0.27;
      rmp.pad_segments = 24;
      w.roads = extrude_roads(net, rmp, [&hf](double x, double y) { return hf.sample(x, y); });
      // The bed (raised in the grade stage) kept under the road's surface everywhere.
      press_mesh_under_roads(*w.terrain, w.roads, kRoadClear, p.water_level_m);
      w.streets = net;
      advance(build_stage::props);
      return;
    }
    case build_stage::props: {
      const road_network &net = streets.roads;
      PropLib lib;
      lib.build(wp);
      TreeThemer themer;
      if (themed && !theme.trees.empty()) {
        themer.theme = &theme;
        themer.catalog = &catalog;
        themer.water = waterDistance(w);
      }
      buildProps(
          *w.model, w.model->registry(), lib,
          [&](double x, double y) {
            return !net.on_or_near_road(x, y, 1.5) && !fps.contains(x, y);
          },
          w.params.half_m, w, themer);
      waterN = water_resolution(w);
      w.water_ground.assign(std::size_t(waterN) * waterN, 0.0f);
      advance(build_stage::water);
      return;
    }
    case build_stage::water: {
      const terrain_source &hf = w.model->terrain();
      const int r1 = next + std::min(waterN - next, rowsFor(budget, waterN, 1));
      for (int j = next; j < r1; ++j) {
        const double y = -half + 2.0 * half * j / (waterN - 1);
        for (int i = 0; i < waterN; ++i)
          w.water_ground[std::size_t(j) * waterN + i] =
              float(hf.sample(-half + 2.0 * half * i / (waterN - 1), y));
      }
      next = r1;
      frac = double(next) / waterN;
      if (next >= waterN) {
        streets = city_streets();
        fps = FootprintIndex();
        advance(build_stage::shore);
      }
      return;
    }
    case build_stage::shore: {
      // The bodies of water and the shore grid, from the terrain mesh's samples (the roads graded
      // in), every stride-th one: the shore the mesh draws.
      w.water = terrain_water_bodies(*w.terrain, p.water_level_m);
      w.terrain_layout = plan_terrain_chunks(*w.terrain);
      w.terrain_chunks.reserve(std::size_t(w.terrain_layout.chunk_rows) *
                               w.terrain_layout.chunk_cols);
      advance(build_stage::lod);
      return;
    }
    case build_stage::lod: {
      // The ground's LOD chunks, whole chunks at a time: a chunk's samples, once per rung.
      const terrain_chunk_layout &L = w.terrain_layout;
      const int n = L.chunk_rows * L.chunk_cols;
      if (next >= n) {
        advance(build_stage::done);
        return;
      }
      const std::size_t per = std::size_t(L.cells + 1) * (L.cells + 1) * std::max(1, L.rungs);
      const int m = int(std::max<std::size_t>(1, std::min<std::size_t>(n - next, budget / per)));
      w.terrain_chunks.resize(std::size_t(next + m));
      // Each chunk reads only the terrain: they build in parallel.
#ifdef CVC_USING_OPENMP
#pragma omp parallel for schedule(dynamic)
#endif
      for (int i = next; i < next + m; ++i) {
        terrain_chunk &ch = w.terrain_chunks[std::size_t(i)];
        ch = make_terrain_chunk(*w.terrain, L, i / L.chunk_cols, i % L.chunk_cols);
        ch.water = make_water_rungs(*w.terrain, L, ch, p.water_level_m); // its water, if any
      }
      next += m;
      frac = n > 0 ? double(next) / n : 1.0;
      if (next >= n)
        advance(build_stage::done);
      return;
    }
    case build_stage::done:
      return;
    }
  }
};

world_builder::world_builder(cvc::app &app, const generated_world_params &p,
                             const building_library *library, terrain_generator terrain)
    : d_(std::make_unique<impl>()) {
  d_->w.params = p;
  d_->w.params.half_m = std::max(50.0, p.half_m);
  d_->library = library;
  // Both generators are looked up first, from the app's, so an unknown name fails before any
  // work: at the first step, and every later one.
  try {
    // Every real param finite and the mesh's cell positive, so what the stages compute from them
    // is finite: a NaN or an infinity converted to an integer (a cell, a sample count) gives a
    // different one on each CPU.
    const std::pair<const char *, double> reals[] = {{"half_m", p.half_m},
                                                     {"amp_m", p.amp_m},
                                                     {"water_level_m", p.water_level_m},
                                                     {"cell_m", p.cell_m},
                                                     {"waterline_sliver_m", p.waterline_sliver_m}};
    for (const auto &[name, v] : reals)
      if (!std::isfinite(v))
        throw std::invalid_argument(std::string("generate_world: ") + name + " is not finite");
    if (!(p.cell_m > 0.0))
      throw std::invalid_argument("generate_world: cell_m must be positive");
    world_generators &g = generators(app);
    d_->city = g.city.get(p.city, "city");
    d_->terrain = terrain ? std::move(terrain) : g.terrain.get(p.terrain, "terrain");
    if (!p.theme.empty()) {
      if (!find_world_theme(app, p.theme, d_->theme))
        throw std::invalid_argument("generate_world: unknown world theme '" + p.theme + "'");
      d_->themed = true;
      const model_catalog &installed = model_catalog_of(app);
      model_asset a;
      for (const building_archetype_rule &r : d_->theme.buildings)
        if (installed.find(r.asset, a))
          d_->catalog.add(a);
      for (const tree_archetype_rule &r : d_->theme.trees)
        if (installed.find(r.asset, a))
          d_->catalog.add(a);
    }
  } catch (...) {
    d_->failed = std::current_exception();
  }
}

world_builder::~world_builder() = default;

bool world_builder::step(std::size_t budget) {
  if (d_->failed)
    std::rethrow_exception(d_->failed);
  try {
    if (budget == 0)
      while (d_->st != build_stage::done)
        d_->run(std::numeric_limits<std::size_t>::max());
    else
      d_->run(budget);
  } catch (...) {
    d_->failed = std::current_exception();
    throw;
  }
  return done();
}

bool world_builder::done() const { return d_->st == build_stage::done; }

const char *world_builder::phase() const { return kStageNames[int(d_->st)]; }

double world_builder::progress() const {
  return done() ? 1.0
                : std::min(0.999, d_->base + kStageWeight[int(d_->st)] * std::min(1.0, d_->frac));
}

generated_world world_builder::take() {
  if (!done())
    throw std::logic_error("world_builder::take: the world is not done");
  return std::move(d_->w);
}

generated_world generate_world(cvc::app &app, const generated_world_params &p,
                               const building_library *library, terrain_generator terrain) {
  world_builder b(app, p, library, std::move(terrain));
  b.step(0);
  return b.take();
}

namespace {

void putTexel(std::vector<unsigned char> &img, int T, int tx, int ty,
              const cvc::geometry::color_t &c) {
  std::size_t o = (std::size_t(ty) * T + tx) * 3;
  img[o] = (unsigned char)std::min(255.0, std::max(0.0, c[0] * 255.0));
  img[o + 1] = (unsigned char)std::min(255.0, std::max(0.0, c[1] * 255.0));
  img[o + 2] = (unsigned char)std::min(255.0, std::max(0.0, c[2] * 255.0));
}

// Rows [ty0, ty1) of paint_surface's T x T texture, into img (T x T x 3 bytes).
void paintRows(const generated_world &w, surface_color mode, int T, int ty0, int ty1,
               std::vector<unsigned char> &img) {
  const raster_out &ro = w.raster;
  const grid_spec &g = w.grid;
  const surface_registry &reg = w.model ? w.model->registry() : surface_registry::builtin();
  const int m = int(mode);
  if (ro.klass.empty())
    return;
  const float hmin = float(w.height_min), hmax = float(w.height_max);
  const double spanx = g.max_x - g.min_x, spany = g.max_y - g.min_y;
  const cvc::geometry::color_t dirt = {0.42, 0.34, 0.23}, dryGrass = {0.45, 0.47, 0.24};
  auto put = [&](int tx, int ty, const cvc::geometry::color_t &c) { putTexel(img, T, tx, ty, c); };
  // The raster is coarse (a few metres a cell) and the texture fine, so a texel does not take its
  // nearest cell's colour, which paints the grid. Material mode blends the four cells around it,
  // at a position pushed about a cell by low-frequency noise (domain warping), with the blend's
  // fractions jittered by finer noise and eased: class boundaries wander and fray like real ground
  // cover instead of following the grid, and a lone cell is a soft patch, not a square. An asphalt
  // cell shows the ground of its nearest cell that is not asphalt: the roads are painted
  // afterwards from their centrelines at their own width (paintStreets). A cell is a few metres on
  // the default world but 26 m on a 10 km one, so painting the cells laid a dark, blurred band
  // tens of metres wide along every road. Risk and height, continuous fields, are interpolated;
  // occupancy, a yes/no QA view, keeps its cells.
  const int maxc = g.cols - 1, maxr = g.rows - 1;
  const double cellx = spanx / std::max(1, maxc), celly = spany / std::max(1, maxr);
  const double warpAmp = 0.9 * std::max(cellx, celly),
               warpFreq = 1.0 / (3.0 * std::max(cellx, celly));
  const double jitterFreq = 1.0 / std::max(0.5, 0.35 * std::max(cellx, celly));
  std::uint16_t asphalt = 0;
  const bool hasAsphalt = reg.find("asphalt", asphalt);
  // Water follows the terrain mesh, not the raster. A texel the mesh holds under the water takes
  // the water surface's own colour for the column above it (water_colour, as make_water_rungs):
  // a coarse LOD rung whose ground rises over a submerged texel then shows the colour its water
  // would have had there. A dry texel is never painted as water: where its raster cells say water
  // (the raster is ~385 cells a side whatever the world, so 26 m cells on a 10 km world, their
  // edges warped about a cell more), they paint the shore it is on instead, sand within
  // sandBand metres of the water and grass above. Classed from the raster, the painted shore lay
  // tens of metres off the mesh's on a large world: a band of water colour on the dry bank.
  std::uint16_t shallow = 0, deep = 0, sandK = 0, grassK = 0;
  const bool hasShallow = reg.find("water_shallow", shallow),
             hasDeep = reg.find("water_deep", deep);
  const bool hasSand = reg.find("sand", sandK), hasGrass = reg.find("grass", grassK);
  auto isWater = [&](std::uint16_t k) {
    return (hasShallow && k == shallow) || (hasDeep && k == deep);
  };
  const cvc::height_field *hf = w.terrain.get();
  const double sea = w.params.water_level_m, sandBand = 0.6; // derived_class's shore band
  auto isGrass = [](std::uint16_t k) { return k == 6 || k == 7 || k == 8; }; // grass/tall/bush
  auto ease = [](double t) { return t * t * (3.0 - 2.0 * t); };
  auto cell = [&](int r, int c) { return std::size_t(r) * g.cols + c; };
  // The cell whose ground an asphalt cell shows: the nearest one in the rings round it that is not
  // asphalt (itself, when it is not), or kNoGround.
  constexpr std::size_t kNoGround = std::numeric_limits<std::size_t>::max();
  auto groundOf = [&](std::size_t i) -> std::size_t {
    if (!hasAsphalt || ro.klass[i] != asphalt)
      return i;
    const int r = int(i / std::size_t(g.cols)), c = int(i % std::size_t(g.cols));
    for (int ring = 1; ring <= 2; ++ring)
      for (int dr = -ring; dr <= ring; ++dr)
        for (int dc = -ring; dc <= ring; ++dc) {
          if (std::max(std::abs(dr), std::abs(dc)) != ring)
            continue;
          const int rr = r + dr, cc = c + dc;
          if (rr < 0 || rr > maxr || cc < 0 || cc > maxc)
            continue;
          if (ro.klass[cell(rr, cc)] != asphalt)
            return cell(rr, cc);
        }
    return kNoGround;
  };
  // Each texel is a pure function of its position, so the rows paint in parallel (the same
  // bytes on any thread count).
#ifdef CVC_USING_OPENMP
#pragma omp parallel for schedule(static)
#endif
  for (int ty = ty0; ty < ty1; ++ty) {
    double v = double(ty) / (T - 1), wy = g.min_y + v * spany;
    for (int tx = 0; tx < T; ++tx) {
      double u = double(tx) / (T - 1), wx = g.min_x + u * spanx;
      double fx = u * maxc, fy = v * maxr;
      if (m == 2) { // occupancy: its cells, as they are
        const int c = std::min(maxc, std::max(0, int(std::lround(fx))));
        const int r = std::min(maxr, std::max(0, int(std::lround(fy))));
        put(tx, ty, cellColor(ro, reg, cell(r, c), m, hmin, hmax));
        continue;
      }
      if (m == int(surface_color::water)) { // the water bodies, contoured every 25 m from shore
        unsigned char rgb[3];
        water_bodies_debug_rgb(w.water, wx, wy, 25.0, rgb);
        const std::size_t o = (std::size_t(ty) * T + tx) * 3;
        img[o] = rgb[0];
        img[o + 1] = rgb[1];
        img[o + 2] = rgb[2];
        continue;
      }
      // The mesh's height at the texel (NaN off it, or over a hole): material mode's water line.
      double h = std::numeric_limits<double>::quiet_NaN();
      if (m == 0 && hf) {
        h = hf->height(wx, wy);
        if (h < sea) {
          put(tx, ty, water_colour(sea - h));
          continue;
        }
      }
      int c0 = std::min(std::max(0, maxc - 1), int(std::floor(fx)));
      int r0 = std::min(std::max(0, maxr - 1), int(std::floor(fy)));
      double fu = fx - c0, fv = fy - r0;
      if (m == 0) {
        const double qx =
            wx + warpAmp * (2.0 * gfbm2(wx * warpFreq + 3.1, wy * warpFreq + 7.7) - 1.0);
        const double qy =
            wy + warpAmp * (2.0 * gfbm2(wx * warpFreq + 13.9, wy * warpFreq + 1.3) - 1.0);
        fx = std::min(double(maxc), std::max(0.0, (qx - g.min_x) / cellx));
        fy = std::min(double(maxr), std::max(0.0, (qy - g.min_y) / celly));
        c0 = std::min(std::max(0, maxc - 1), int(std::floor(fx)));
        r0 = std::min(std::max(0, maxr - 1), int(std::floor(fy)));
        fu = fx - c0;
        fv = fy - r0;
        fu = ease(std::min(
            1.0, std::max(0.0, fu + 0.6 * (gnoise2(wx * jitterFreq, wy * jitterFreq) - 0.5))));
        fv = ease(std::min(
            1.0, std::max(0.0, fv + 0.6 * (gnoise2(wx * jitterFreq + 5.3, wy * jitterFreq + 9.1) -
                                           0.5))));
      }
      const int c1 = std::min(maxc, c0 + 1), r1 = std::min(maxr, r0 + 1);
      const std::size_t idx[4] = {cell(r0, c0), cell(r0, c1), cell(r1, c0), cell(r1, c1)};
      const double wt[4] = {(1 - fu) * (1 - fv), fu * (1 - fv), (1 - fu) * fv, fu * fv};
      if (m != 0) { // risk / height: the field interpolated, then coloured
        double s = 0.0;
        for (int k = 0; k < 4; ++k)
          s += wt[k] * (m == 1 ? ro.risk_raw[idx[k]] : ro.height[idx[k]]);
        put(tx, ty, heat(m == 1 ? s : (hmax > hmin ? (s - hmin) / (hmax - hmin) : 0.0)));
        continue;
      }
      cvc::geometry::color_t col{0.0, 0.0, 0.0};
      double grass = 0.0;
      for (int k = 0; k < 4; ++k) {
        const std::size_t at = groundOf(idx[k]);
        if (at == kNoGround) { // asphalt all round (a junction): bare dirt, a street covers it
          for (int q = 0; q < 3; ++q)
            col[q] += wt[k] * dirt[q];
          continue;
        }
        std::uint16_t kk = ro.klass[at];
        if (isWater(kk)) {
          if (std::isnan(h)) { // no mesh here: the raster's own depth
            const cvc::geometry::color_t wc = water_colour(sea - ro.height[at]);
            for (int q = 0; q < 3; ++q)
              col[q] += wt[k] * wc[std::size_t(q)];
            continue;
          }
          const bool beach = h - sea < sandBand; // the dry shore under a wet raster cell
          if (beach ? hasSand : hasGrass)
            kk = beach ? sandK : grassK;
        }
        const surface_class &sc = reg[kk];
        for (int q = 0; q < 3; ++q)
          col[q] += wt[k] * sc.albedo[q];
        if (isGrass(kk))
          grass += wt[k];
      }
      if (grass > 0.0) { // grass broken up by dirt and dry patches, as much as the texel is grass
        double n1 = gfbm2(wx * 0.020, wy * 0.020), n2 = gfbm2(wx * 0.006 + 11, wy * 0.006 + 7);
        double dfac = grass * std::min(1.0, std::max(0.0, (n1 - 0.52) / 0.30));
        double gfac = grass * std::min(1.0, std::max(0.0, (n2 - 0.55) / 0.30));
        for (int q = 0; q < 3; ++q)
          col[q] = col[q] * (1 - dfac) + dirt[q] * dfac;
        for (int q = 0; q < 3; ++q)
          col[q] = col[q] * (1 - 0.5 * gfac) + dryGrass[q] * 0.5 * gfac;
      }
      put(tx, ty, col);
    }
  }
}

// Rows [ty0, ty1) of paint_water's T x T RGBA texture, into img (T x T x 4 bytes). With `bodies`
// (the water colour mode) the water takes the water bodies' debug colours, as the ground does, so
// the sea, the lakes and the ponds tell apart where the water surfaces cover the ground.
void paintWaterRows(const generated_world &w, int T, int ty0, int ty1,
                    std::vector<unsigned char> &img, bool bodies = false) {
  const grid_spec &g = w.grid;
  const cvc::height_field *hf = w.terrain.get();
  const double sea = w.params.water_level_m;
  const double spanx = g.max_x - g.min_x, spany = g.max_y - g.min_y;
  const cvc::geometry::color_t shore = water_colour(0.0);
#ifdef CVC_USING_OPENMP
#pragma omp parallel for schedule(static)
#endif
  for (int ty = ty0; ty < ty1; ++ty) {
    const double wy = g.min_y + double(ty) / (T - 1) * spany;
    for (int tx = 0; tx < T; ++tx) {
      const double wx = g.min_x + double(tx) / (T - 1) * spanx;
      const double h = hf ? hf->height(wx, wy) : std::numeric_limits<double>::quiet_NaN();
      const bool wet = h < sea; // false off the mesh or over a hole
      const cvc::geometry::color_t c = wet ? water_colour(sea - h) : shore;
      const std::size_t o = (std::size_t(ty) * T + tx) * 4;
      for (int q = 0; q < 3; ++q)
        img[o + q] = (unsigned char)std::lround(
            std::min(1.0, std::max(0.0, double(c[std::size_t(q)]))) * 255.0);
      if (bodies && wet)
        water_bodies_debug_rgb(w.water, wx, wy, 25.0, &img[o]);
      img[o + 3] = wet ? 255 : 0;
    }
  }
}

// The core lots' paved forecourts, over the material texture.
void paintAprons(const generated_world &w, int T, std::vector<unsigned char> &img) {
  const grid_spec &g = w.grid;
  const double spanx = g.max_x - g.min_x, spany = g.max_y - g.min_y;
  auto put = [&](int tx, int ty, const cvc::geometry::color_t &c) { putTexel(img, T, tx, ty, c); };
  double sx = (T - 1) / spanx, sy = (T - 1) / spany;
  auto W2Tx = [&](double x) { return (x - g.min_x) * sx; };
  auto W2Ty = [&](double y) { return (y - g.min_y) * sy; };
  const cvc::geometry::color_t pave = {0.52, 0.51, 0.49};
  for (const generated_world::apron &a : w.aprons) {
    double cx = W2Tx(a.x), cy = W2Ty(a.y);
    double hxT = a.hx * sx, hyT = a.hy * sy, R = std::sqrt(hxT * hxT + hyT * hyT);
    double c = det::cos(a.yaw), s = det::sin(a.yaw);
    int x0 = std::max(0, int(std::floor(cx - R))), x1 = std::min(T - 1, int(std::ceil(cx + R)));
    int y0 = std::max(0, int(std::floor(cy - R))), y1 = std::min(T - 1, int(std::ceil(cy + R)));
    for (int ty = y0; ty <= y1; ++ty)
      for (int tx = x0; tx <= x1; ++tx) {
        double dx = tx - cx, dy = ty - cy;
        double lx = dx * c + dy * s, ly = -dx * s + dy * c;
        // A forecourt reaching over a bank into the water paints none of it: the texel keeps the
        // water's colour (paintRows).
        if (std::fabs(lx) <= hxT && std::fabs(ly) <= hyT &&
            !(w.terrain &&
              w.terrain->height(g.min_x + tx / sx, g.min_y + ty / sy) < w.params.water_level_m))
          put(tx, ty, pave);
      }
  }
}

// street_verge's noise at (x, y), which depends on nothing but where: whether the ground there has
// a verge (present, 0 to 1), and how far past the pavement its frayed edge lies (edge, in metres;
// left 0 where present is 0). paintStreets makes it once for a texel that several roads reach.
struct verge_noise {
  double present = 0.0, edge = 0.0;
};

verge_noise verge_noise_at(double x, double y) {
  verge_noise v;
  // Where: a low-frequency field picks the stretches (a few hundred metres each) that have one.
  const double where = gfbm2(x / 380.0 + 17.3, y / 380.0 + 4.1);
  v.present = std::clamp((where - 0.47) / 0.08, 0.0, 1.0);
  if (v.present <= 0.0)
    return v;
  // How wide: 1 to 3.5 m past the pavement, wandering along the road over tens of metres.
  const double width = 1.0 + (street_verge_max_m - 1.0) * gfbm2(x / 24.0 + 5.7, y / 24.0 + 9.2);
  // The edge frays into the grass: finer noise moves it by up to a metre either way.
  v.edge = width + 1.0 * (2.0 * gnoise2(x * 0.7 + 1.9, y * 0.7 + 7.3) - 1.0);
  return v;
}

// street_verge from its noise there: the texel's share of the band from the pavement's edge out to
// the verge's, none under the pavement, so a road whose texel is wider than it still darkens it.
double verge_cover(const verge_noise &v, double from_edge_m, double texel_m) {
  if (v.present <= 0.0)
    return 0.0;
  const double soft = std::max(texel_m, 0.8);
  const double out = std::clamp((v.edge - from_edge_m) / soft + 0.5, 0.0, 1.0);
  const double in = std::clamp(-from_edge_m / soft + 0.5, 0.0, 1.0);
  return 0.85 * v.present * std::max(0.0, out - in);
}

// The streets over the material texture, from their centrelines (generated_world::streets): each
// road's asphalt a little narrower than its mesh, and along some stretches a verge of light dirt.
// Both are coverages per texel, the largest of any road there, antialiased over a texel, so a road
// is as wide on a 10 km world as on a 1 km one: the mesh draws over the asphalt, which shows where
// a coarse terrain rung rises over the mesh. The verge eases the dark pavement into the grass. It
// comes and goes along the roads with low-frequency noise (about half their length has one), its
// width wanders, and its edge frays into the ground.
//
// A road reaches the texels in a box around it, and on a small world those are many (a texel is
// 10 cm on a 200 m world) and shared: the roads meet, and a short road's box is mostly its ends'.
// So the rows paint in parallel, each one the roads over it in their order, and the verge's noise,
// which depends on nothing but where, is made once a texel. Every texel takes the same roads'
// coverages in the same order as one road at a time would, so the bytes are the same on any thread
// count.
void paintStreets(const generated_world &w, int T, std::vector<unsigned char> &img) {
  const road_network &net = w.streets;
  if (net.segments.empty())
    return;
  const grid_spec &g = w.grid;
  const surface_registry &reg = w.model ? w.model->registry() : surface_registry::builtin();
  std::uint16_t asphaltId = 0;
  cvc::geometry::color_t asphalt = {0.16, 0.16, 0.17};
  if (reg.find("asphalt", asphaltId))
    for (int q = 0; q < 3; ++q)
      asphalt[q] = reg[asphaltId].albedo[q];
  const double spanx = g.max_x - g.min_x, spany = g.max_y - g.min_y;
  const double tx_m = spanx / (T - 1), ty_m = spany / (T - 1), texel = std::max(tx_m, ty_m);
  // Each road: its centreline, its half width, its asphalt's, how far it reaches, and the box of
  // texels that reach takes in.
  struct road_reach {
    double ax, ay, dx, dy, len2, hw, paintHw, reach;
    int x0, x1, y0, y1;
  };
  std::vector<road_reach> roads;
  roads.reserve(net.segments.size());
  for (const road_segment &s : net.segments) {
    if (s.a < 0 || s.b < 0 || s.a >= int(net.nodes.size()) || s.b >= int(net.nodes.size()))
      continue;
    road_reach r;
    r.ax = net.nodes[s.a].x;
    r.ay = net.nodes[s.a].y;
    const double bx = net.nodes[s.b].x, by = net.nodes[s.b].y;
    r.hw = 0.5 * s.width;
    // Inset by up to half a texel, so the asphalt's filtered edge stays under the mesh.
    r.paintHw = r.hw - std::min(0.5 * texel, 0.5 * r.hw);
    r.reach = r.hw + street_verge_max_m + 1.0 + texel; // the verge's frayed edge too
    r.x0 = std::max(0, int(std::floor((std::min(r.ax, bx) - r.reach - g.min_x) / tx_m)));
    r.x1 = std::min(T - 1, int(std::ceil((std::max(r.ax, bx) + r.reach - g.min_x) / tx_m)));
    r.y0 = std::max(0, int(std::floor((std::min(r.ay, by) - r.reach - g.min_y) / ty_m)));
    r.y1 = std::min(T - 1, int(std::ceil((std::max(r.ay, by) + r.reach - g.min_y) / ty_m)));
    r.dx = bx - r.ax;
    r.dy = by - r.ay;
    r.len2 = r.dx * r.dx + r.dy * r.dy;
    if (r.x0 <= r.x1 && r.y0 <= r.y1)
      roads.push_back(r);
  }
  // The roads over each row, in their order: row ty's are rowRoads from rowAt[ty] to rowAt[ty + 1].
  std::vector<std::size_t> rowAt(std::size_t(T) + 1, 0);
  for (const road_reach &r : roads)
    for (int ty = r.y0; ty <= r.y1; ++ty)
      ++rowAt[std::size_t(ty) + 1];
  for (int ty = 0; ty < T; ++ty)
    rowAt[std::size_t(ty) + 1] += rowAt[std::size_t(ty)];
  std::vector<std::size_t> rowRoads(rowAt.back());
  {
    std::vector<std::size_t> next(rowAt.begin(), rowAt.end() - 1);
    for (std::size_t k = 0; k < roads.size(); ++k)
      for (int ty = roads[k].y0; ty <= roads[k].y1; ++ty)
        rowRoads[next[std::size_t(ty)]++] = k;
  }
  const std::size_t n = std::size_t(T) * T;
  std::vector<float> road(n, 0.0f), verge(n, 0.0f);
#ifdef CVC_USING_OPENMP
#pragma omp parallel
#endif
  {
    // This thread's verge noise for the row it paints, by column, and the row each was made for.
    std::vector<verge_noise> noise(static_cast<std::size_t>(T));
    std::vector<int> noiseRow(static_cast<std::size_t>(T), -1);
#ifdef CVC_USING_OPENMP
#pragma omp for schedule(dynamic, 8)
#endif
    for (int ty = 0; ty < T; ++ty) {
      const double wy = g.min_y + ty * ty_m;
      for (std::size_t k = rowAt[std::size_t(ty)]; k < rowAt[std::size_t(ty) + 1]; ++k) {
        const road_reach &r = roads[rowRoads[k]];
        for (int tx = r.x0; tx <= r.x1; ++tx) {
          const double wx = g.min_x + tx * tx_m;
          const double t =
              r.len2 > 1e-12
                  ? std::clamp(((wx - r.ax) * r.dx + (wy - r.ay) * r.dy) / r.len2, 0.0, 1.0)
                  : 0.0;
          const double d = det::hypot(wx - (r.ax + t * r.dx), wy - (r.ay + t * r.dy));
          if (d > r.reach)
            continue;
          const std::size_t i = std::size_t(ty) * T + tx;
          const double rc = std::clamp((r.paintHw - d) / texel + 0.5, 0.0, 1.0);
          road[i] = std::max(road[i], float(rc));
          if (noiseRow[std::size_t(tx)] != ty) {
            noise[std::size_t(tx)] = verge_noise_at(wx, wy);
            noiseRow[std::size_t(tx)] = ty;
          }
          const double vc = verge_cover(noise[std::size_t(tx)], d - r.hw, texel);
          verge[i] = std::max(verge[i], float(vc));
        }
      }
    }
  }
  const cvc::geometry::color_t light = {0.64, 0.57, 0.44}, dark = {0.50, 0.42, 0.30};
#ifdef CVC_USING_OPENMP
#pragma omp parallel for schedule(static)
#endif
  for (int ty = 0; ty < T; ++ty)
    for (int tx = 0; tx < T; ++tx) {
      const std::size_t i = std::size_t(ty) * T + tx;
      if (road[i] <= 0.0f && verge[i] <= 0.0f)
        continue;
      unsigned char *p = &img[i * 3];
      const double wx = g.min_x + tx * tx_m, wy = g.min_y + ty * ty_m;
      // Under the water the texel keeps the water's colour (paintRows): a road's verge or edge
      // reaching over a bank into the water paints none of its dust there.
      if (w.terrain && w.terrain->height(wx, wy) < w.params.water_level_m)
        continue;
      // Dust mottled light and darker, so the verge is not one flat tone. Under no verge the soil
      // adds nothing (c moves by (soil - c) * 0), so its noise is not made.
      const double mott = verge[i] > 0.0f ? gfbm2(wx * 0.35 + 41.0, wy * 0.35 + 3.0) : 0.0;
      for (int q = 0; q < 3; ++q) {
        const double soil = light[q] + (dark[q] - light[q]) * mott;
        double c = p[q] / 255.0;
        c += (soil - c) * verge[i];
        c += (asphalt[q] - c) * road[i];
        p[q] = (unsigned char)std::lround(std::clamp(c, 0.0, 1.0) * 255.0);
      }
    }
}

// The material mode's paved ground over its painted rows: the core lots' forecourts, then the
// streets. The QA modes show the raw raster.
void paintPaved(const generated_world &w, surface_color mode, int T,
                std::vector<unsigned char> &img) {
  if (mode == surface_color::material && !w.raster.klass.empty()) {
    paintAprons(w, T, img);
    paintStreets(w, T, img);
  }
}

} // namespace

double street_verge(double x, double y, double from_edge_m, double texel_m) {
  return verge_cover(verge_noise_at(x, y), from_edge_m, texel_m);
}

std::vector<unsigned char> paint_surface(const generated_world &w, surface_color mode, int size) {
  // surface_painter's texture, all at once, without the water's (paint_water) beside it, which
  // nothing here reads.
  const int T = std::max(2, size);
  std::vector<unsigned char> img(std::size_t(T) * T * 3, 0);
  paintRows(w, mode, T, 0, T, img);
  paintPaved(w, mode, T, img);
  return img;
}

surface_painter::surface_painter(const generated_world &w, surface_color mode, int size)
    : w_(w), mode_(mode), size_(std::max(2, size)), img_(std::size_t(size_) * size_ * 3, 0),
      water_(std::size_t(size_) * size_ * 4, 0) {}

bool surface_painter::step(std::size_t budget) {
  if (next_ < size_) {
    const int n = budget == 0 ? size_ : rowsFor(budget, size_, 1);
    const int r1 = std::min(size_, next_ + n);
    paintRows(w_, mode_, size_, next_, r1, img_);
    paintWaterRows(w_, size_, next_, r1, water_, mode_ == surface_color::water);
    next_ = r1;
    if (next_ < size_)
      return false;
  }
  if (!finished_) {
    paintPaved(w_, mode_, size_, img_);
    finished_ = true;
  }
  return true;
}

std::vector<unsigned char> surface_painter::take() {
  if (!done())
    throw std::logic_error("surface_painter::take: the texture is not done");
  return std::move(img_);
}

std::vector<unsigned char> surface_painter::take_water() {
  if (!done())
    throw std::logic_error("surface_painter::take_water: the texture is not done");
  return std::move(water_);
}

cvc::geometry outer_sea(const generated_world &w, double reach_m) {
  cvc::geometry g;
  if (w.params.edge != int(world_edge::shore) || !(reach_m > 0.0))
    return g;
  const double h = std::max(50.0, w.params.half_m), r = h + reach_m, z = w.params.water_level_m;
  const cvc::geometry::color_t deep = water_colour(z - world_shore_floor_m(w.params));
  // The inner square (0-3) and the outer (4-7), counter-clockwise from (-, -).
  const double sx[4] = {-1, 1, 1, -1}, sy[4] = {-1, -1, 1, 1};
  for (const double s : {h, r})
    for (int k = 0; k < 4; ++k) {
      g.points().push_back({sx[k] * s, sy[k] * s, z});
      g.normals().push_back({0.0, 0.0, 1.0});
      g.colors().push_back(deep);
    }
  using idx = cvc::geometry::tri_t::value_type;
  for (idx k = 0; k < 4; ++k) {
    const idx n = (k + 1) % 4;
    g.tris().push_back({k, idx(4 + k), idx(4 + n)}); // up-facing: counter-clockwise from above
    g.tris().push_back({k, idx(4 + n), n});
  }
  return g;
}

cvc::geometry world_underside(const generated_world &w) {
  cvc::geometry g;
  if (w.params.edge == int(world_edge::shore) || !w.terrain)
    return g;
  const cvc::height_field &hf = *w.terrain;
  const int R = hf.rows(), C = hf.cols();
  if (R < 2 || C < 2)
    return g;
  // The terrain mesh's rim, counter-clockwise from above: the south row west to east, the east
  // column south to north, the north row east to west, the west column north to south.
  std::vector<cvc::geometry::point_t> rim;
  rim.reserve(std::size_t(2 * (R + C)));
  const auto add = [&](int r, int c) {
    const std::int64_t v = hf.vertex_of(r, c);
    if (v >= 0)
      rim.push_back(hf.const_points()[std::size_t(v)]);
  };
  for (int c = 0; c < C - 1; ++c)
    add(0, c);
  for (int r = 0; r < R - 1; ++r)
    add(r, C - 1);
  for (int c = C - 1; c > 0; --c)
    add(R - 1, c);
  for (int r = R - 1; r > 0; --r)
    add(r, 0);
  const std::size_t N = rim.size();
  if (N < 8)
    return g;

  const double cx = 0.5 * (hf.x0() + hf.max_x()), cy = 0.5 * (hf.y0() + hf.max_y());
  const double half = 0.5 * std::min(hf.max_x() - hf.x0(), hf.max_y() - hf.y0());
  // How far the rock reaches below its cliffs: about half the world's half-size, more for a
  // taller relief.
  const double depth = 0.55 * half + 0.5 * std::max(0.0, w.height_max - w.height_min);
  // Smooth, seeded, periodic round the rim: a sum of a few angular waves drifting with depth u,
  // in [-1, 1].
  double phase[12];
  for (int i = 0; i < 12; ++i)
    phase[i] =
        6.283185307179586 *
        double(cvc::lsys::detail::splitmix(w.params.seed ^ (0x0DD5u + std::uint64_t(i))) >> 11) /
        9007199254740992.0;
  const auto wave = [&phase](double th, double u, int set) {
    constexpr int m[4] = {3, 5, 9, 14};
    constexpr double a[4] = {1.0, 0.6, 0.35, 0.2};
    double s = 0.0;
    for (int i = 0; i < 4; ++i)
      s += a[i] * det::sin(m[i] * th + phase[4 * set + i] + (2.0 + i) * u);
    return s / 2.15;
  };

  // The rings: 0 the rim itself (so the two meshes meet), 1 a sheer cliff below it (the ground's
  // cut edge, 2.5-6.5 % of the half-size tall), then kTaper rings that narrow from the square
  // toward a rounded, jagged cone, and an apex at the bottom.
  constexpr int kTaper = 9, kRings = 2 + kTaper;
  std::vector<double> theta(N), cliff(N);
  double base = std::numeric_limits<double>::infinity();
  for (std::size_t j = 0; j < N; ++j) {
    theta[j] = det::atan2(rim[j][1] - cy, rim[j][0] - cx);
    cliff[j] = half * (0.045 + 0.02 * wave(theta[j], 0.0, 0));
    base = std::min(base, rim[j][2] - cliff[j]);
  }
  const double round_r = 1.06 * half; // the cone's rounded section, between the square's radii
  cvc::geometry::points_t &P = g.points();
  P.reserve(N * kRings + 1);
  P.insert(P.end(), rim.begin(), rim.end());
  for (std::size_t j = 0; j < N; ++j)
    P.push_back({rim[j][0], rim[j][1], rim[j][2] - cliff[j]});
  std::vector<double> ringU(kRings, 0.0), prev(N);
  for (std::size_t j = 0; j < N; ++j)
    prev[j] = det::hypot(rim[j][0] - cx, rim[j][1] - cy);
  for (int k = 1; k <= kTaper; ++k) {
    const double u = double(k) / (kTaper + 1); // 0.1 .. 0.9 of the way down
    ringU[std::size_t(1 + k)] = u;
    const double shrink = det::pow(1.0 - u, 0.6);  // wide near the top, a point below
    const double toRound = std::min(1.0, 1.7 * u); // the square's corners go first
    const double rough = 0.08 + 0.1 * u;           // more ragged further down
    for (std::size_t j = 0; j < N; ++j) {
      const double sx = rim[j][0] - cx, sy = rim[j][1] - cy;
      const double sr = std::max(1e-9, det::hypot(sx, sy));
      // Never out past the ring above, so no ledge stands out beyond the ground's edge.
      const double rr =
          std::min((sr + (round_r - sr) * toRound) * shrink * (1.0 + rough * wave(theta[j], u, 1)),
                   0.97 * prev[j]);
      prev[j] = rr;
      const double z = base - depth * det::pow(u, 1.1) + 0.03 * depth * wave(theta[j], u, 2) * u;
      P.push_back({cx + sx / sr * rr, cy + sy / sr * rr, z});
    }
  }
  P.push_back({cx + 0.03 * half * wave(0.7, 1.0, 1), cy + 0.03 * half * wave(2.1, 1.0, 2),
               base - 1.05 * depth});
  const std::size_t apex = P.size() - 1;

  // Faces outward: a quad between rings k and k + 1 is (top j, low j, low j+1), (top j, low j+1,
  // top j+1), as the terrain's skirts are; the bottom fans to the apex.
  using idx = cvc::geometry::tri_t::value_type;
  cvc::geometry::tris_t &T = g.tris();
  T.reserve(2 * N * (kRings - 1) + N);
  for (int k = 0; k + 1 < kRings; ++k)
    for (std::size_t j = 0; j < N; ++j) {
      const std::size_t j1 = (j + 1) % N;
      const idx a = idx(k * N + j), b = idx(k * N + j1), c = idx((k + 1) * N + j1),
                d = idx((k + 1) * N + j);
      T.push_back({a, d, c});
      T.push_back({a, c, b});
    }
  for (std::size_t j = 0; j < N; ++j)
    T.push_back({idx((kRings - 1) * N + j), idx(apex), idx((kRings - 1) * N + (j + 1) % N)});

  // Normals: each vertex its faces' (area-weighted).
  cvc::geometry::normals_t &Nm = g.normals();
  Nm.assign(P.size(), {0.0, 0.0, 0.0});
  for (const cvc::geometry::tri_t &t : T) {
    const auto &p0 = P[t[0]], &p1 = P[t[1]], &p2 = P[t[2]];
    const double ux = p1[0] - p0[0], uy = p1[1] - p0[1], uz = p1[2] - p0[2];
    const double vx = p2[0] - p0[0], vy = p2[1] - p0[1], vz = p2[2] - p0[2];
    const double n[3] = {uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx};
    for (const idx v : t)
      for (int q = 0; q < 3; ++q)
        Nm[v][q] += n[q];
  }
  for (auto &n : Nm) {
    const double l = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    if (l > 0.0)
      for (int q = 0; q < 3; ++q)
        n[q] /= l;
  }

  // Colours: soil along the cut edge, then rock in strata a few metres thick that waver round the
  // rim, darker toward the bottom.
  constexpr double soil[3] = {0.44, 0.36, 0.27}, light[3] = {0.62, 0.56, 0.49},
                   dark[3] = {0.34, 0.31, 0.28};
  cvc::geometry::colors_t &Cl = g.colors();
  Cl.reserve(P.size());
  for (std::size_t v = 0; v < P.size(); ++v) {
    const std::size_t k = v == apex ? std::size_t(kRings) : v / N;
    const double th = v == apex ? 0.0 : theta[v % N];
    if (k == 0) {
      Cl.push_back({soil[0], soil[1], soil[2]});
      continue;
    }
    const double u = k >= std::size_t(kRings) ? 1.0 : ringU[k];
    const double strata =
        0.5 + 0.5 * det::sin(6.283185307179586 * P[v][2] / 9.0 + 2.0 * wave(th, 0.0, 2));
    const double f = std::clamp(0.3 * strata + 0.6 * u, 0.0, 1.0);
    Cl.push_back({light[0] + (dark[0] - light[0]) * f, light[1] + (dark[1] - light[1]) * f,
                  light[2] + (dark[2] - light[2]) * f});
  }
  return g;
}

std::vector<unsigned char> paint_water(const generated_world &w, int size) {
  size = std::max(2, size);
  std::vector<unsigned char> img(std::size_t(size) * size * 4, 0);
  paintWaterRows(w, size, 0, size, img);
  return img;
}

double water_floor(const generated_world &w) {
  return std::min(w.height_min - 2.0, w.params.water_level_m - 6.0);
}
double water_top(const generated_world &w) { return w.params.water_level_m + 4.0; }
int water_resolution(const generated_world &w) {
  return std::max(80, std::min(320, int(std::lround(2.0 * w.params.half_m / 8.0))));
}
int water_bodies_stride(int n) { return std::max(1, (n - 1 + 1023) / 1024); }

water_bodies terrain_water_bodies(const cvc::height_field &t, double level) {
  const int R = t.rows(), C = t.cols(), s = water_bodies_stride(std::max(R, C));
  const int nr = (R - 1) / s + 1, nc = (C - 1) / s + 1;
  grid_spec g;
  g.rows = nr;
  g.cols = nc;
  g.min_x = t.x0();
  g.min_y = t.y0();
  g.max_x = t.x0() + t.dx() * (nc - 1) * s;
  g.max_y = t.y0() + t.dy() * (nr - 1) * s;
  std::vector<float> ground(g.count());
  const std::vector<float> &hs = t.heights();
  for (int r = 0; r < nr; ++r)
    for (int c = 0; c < nc; ++c)
      ground[std::size_t(r) * nc + c] = hs[std::size_t(r) * s * C + std::size_t(c) * s];
  water_bodies_params wbp;
  wbp.level_m = level;
  return build_water_bodies(std::move(ground), g, wbp);
}

std::vector<float> water_field(const generated_world &w, double t, int n, int nz) {
  n = std::max(2, n);
  nz = std::max(2, nz);
  const double half = w.params.half_m, level = w.params.water_level_m;
  const double z0 = water_floor(w), z1 = water_top(w);
  const terrain_source *hf = w.model ? &w.model->terrain() : nullptr;
  // The ground under the columns was sampled with the world when n is its water resolution.
  const bool cached = w.water_ground.size() == std::size_t(n) * n;
  // The ground and the wave's surface per column, then the depth down each column.
  std::vector<float> f(std::size_t(n) * n * nz, 0.0f);
  std::vector<double> ground(std::size_t(n) * n), surf(std::size_t(n) * n);
  for (int j = 0; j < n; ++j) {
    const double y = -half + 2.0 * half * j / (n - 1);
    for (int i = 0; i < n; ++i) {
      const double x = -half + 2.0 * half * i / (n - 1);
      const std::size_t c = std::size_t(j) * n + i;
      ground[c] = cached ? w.water_ground[c] : hf ? hf->sample(x, y) : 0.0;
      surf[c] = seaSurface(half, level, x, y, t);
    }
  }
  for (int k = 0; k < nz; ++k) {
    const double z = z0 + (z1 - z0) * k / (nz - 1);
    for (std::size_t c = 0; c < std::size_t(n) * n; ++c) {
      const double below = surf[c] - z, above = z - ground[c];
      const double depth = (below > 0.0 && above > 0.0) ? std::min(1.0, below / 5.0) : 0.0;
      f[std::size_t(k) * n * n + c] = float(depth);
    }
  }
  return f;
}

void water_transfer(double t, std::vector<double> &color, std::vector<double> &opacity) {
  double k = 0.0110 + 0.0016 * std::sin(t * 0.9); // libm: render only (a transfer function)
  color = {0.00, 0.40, 0.74, 0.72, 0.25, 0.13, 0.52, 0.64,
           0.60, 0.05, 0.24, 0.44, 1.00, 0.02, 0.10, 0.24};
  opacity = {0.00, 0.0, 0.14, k * 0.5, 0.55, k, 1.00, k * 2.2};
}

} // namespace world
} // namespace cvc
