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

// cvc::mol::pockets (cvc/mol/pockets.h): the morphological closing of a molecular surface on
// cvc::sdf's distance fields and cvc::iso's isosurfaces, and what it adds to the molecule.

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cvc/core/app.h>
#include <cvc/mol/pockets.h>
#include <cvc/utility/algorithm.h>
#include <cvc/volume/contour_spectrum.h>
#include <exception>
#include <limits>
#include <optional>
#include <stdexcept>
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

// Six times the signed volume a triangle closes with the origin (as cvc/mol/surface.cpp).
double signed_volume6(const geometry::point_t &a, const geometry::point_t &b,
                      const geometry::point_t &c) {
  return a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) +
         a[2] * (b[0] * c[1] - b[1] * c[0]);
}

// TexMol's 256-level copy of a field, which its contourer worked on
// (SimpleVolumeData::getNormalizedUnsignedCharData's FLOAT case: the cast truncates), and the
// isovalue that goes with it (SimpleVolumeDataIsocontourer::getIsocontour). `lo` and `hi` are the
// field's own extrema; with hi <= lo TexMol clamped the value itself, which a distance field of one
// value only can reach, so that case is kept too.
volume quantised(app &ctx, const volume &f, double lo, double hi, double iso, double &iso_out) {
  volume q(ctx, f.voxel_dimensions(), UChar, f.boundingBox());
  unsigned char *out = reinterpret_cast<unsigned char *>(*q);
  const uint64 n = f.XDim() * f.YDim() * f.ZDim();
  const bool spread = hi > lo;
  for (uint64 i = 0; i < n; ++i) {
    const double v = f(i);
    const double s = spread ? (v - lo) * 255.0 / (hi - lo) : std::clamp(v, 0.0, 255.0);
    out[i] = static_cast<unsigned char>(s);
  }
  iso_out = spread ? (iso - lo) / (hi - lo) * 255.0 : iso;
  q.desc(f.desc());
  return q;
}

} // namespace

bool pockets_available() {
#if defined(CVC_ENABLE_SDF) && defined(CVC_ENABLE_MESHER)
  return true;
#else
  return false;
#endif
}

struct pocket_stepper::impl {
  enum class stage {
    checking,
    surface_distances,
    shell,
    shell_distances,
    closing,
    meshing,
    orienting,
    measuring,
    done,
    failed,
    cancelled
  };

  app *ctx = nullptr;
  std::shared_ptr<const geometry> surface;
  pocket_params p;
  stage st = stage::checking;
  std::exception_ptr error;
  std::atomic<bool> cancel_requested{false};

  dimension dim{4, 4, 4};
  bounding_box box;
#ifdef CVC_ENABLE_SDF
  std::optional<sdf_stepper> sdf1, sdf2;
#endif
#ifdef CVC_ENABLE_MESHER
  std::optional<mesher_stepper> mesher;
#endif
  std::optional<contour_spectrum_builder> spectrum;
  std::optional<volume> v1;    // the surface's field, held until the closing
  std::optional<volume> field; // the pockets'
  geometry shell, mesh;
  std::shared_ptr<const geometry> shell_held; // sdf2 shares it
  std::size_t cursor = 0;                     // "closing": a grid point; "orienting": a triangle
  int pass = 0;                               // "orienting": 0 measures, 1 turns
  double volume6 = 0.0, normal_dot = 0.0;     // "orienting"
  double area = 0.0, enclosed = 0.0;
  std::size_t tri_count = 0; // the pockets', kept so status() reads the same after take()
  bool clipped = false;
  bool taken = false;

  impl(app &c, std::shared_ptr<const geometry> s, pocket_params params)
      : ctx(&c), surface(std::move(s)), p(std::move(params)) {}

  // The level the pocket surfaces are contoured at: TexMol's chain ended at 1.5 of its own field.
  double level() const { return p.texmol_quirks ? 1.5 : p.isovalue; }

  // "checking": the parameters, the surface and the grid.
  void check_step(std::size_t &budget) {
    const std::vector<std::string> bad = params_validate(p);
    if (!bad.empty())
      throw std::invalid_argument("pockets: " + join(bad, "; "));
    if (!pockets_available())
      throw std::runtime_error(
          "pockets: this build has neither the distance fields (CVC_ENABLE_SDF) nor the "
          "isosurfacer (CVC_ENABLE_MESHER) it needs, or is missing one of them");
    if (!surface || surface->num_tris() == 0)
      throw std::invalid_argument("pockets: the surface has no triangles; it is the molecular "
                                  "surface the closing grows (cvc::mol::surface's mesh)");
    if (p.box.size() == 6) {
      box = bounding_box(p.box[0], p.box[1], p.box[2], p.box[3], p.box[4], p.box[5]);
    } else {
      // TexMol's DistanceTransform grid: the surface's centre, the factor below times its largest
      // extent a side, the same on all three axes.
      const geometry::point_t lo = surface->min_point(), hi = surface->max_point();
      double extent = 0;
      for (int i = 0; i < 3; ++i)
        extent = std::max(extent, hi[i] - lo[i]);
      if (!(extent > 0))
        throw std::invalid_argument("pockets: the surface has no extent (every point is in one "
                                    "place), so there is no grid to put a field on");
      // `scale` is a floor, grown until the box holds the dilation's edge: DistanceTransform's own
      // rule, whatever the quirks say, because it is the grid TexMol's Pocket ran on --
      //     const float DISTANCE = dist * 1.1;
      //     if (max_ext * (factor[i] - 1) < 2.2 * DISTANCE) factor[i] = 1 + 2.2 * DISTANCE/max_ext;
      // -- with its default factor of 2, which is `scale`'s. The goldens show it live: a 50 Å ball
      // closed at 40 Å gets a box of 2.936 * 50, and at 4 Å the floor wins and it gets 2 * 50.
      const double factor = std::max(p.scale, 1.0 + 2.2 * 1.1 * p.distance / extent);
      const double half = factor * extent / 2.0;
      box = bounding_box((lo[0] + hi[0]) / 2 - half, (lo[1] + hi[1]) / 2 - half,
                         (lo[2] + hi[2]) / 2 - half, (lo[0] + hi[0]) / 2 + half,
                         (lo[1] + hi[1]) / 2 + half, (lo[2] + hi[2]) / 2 + half);
    }
    dim = dimension(static_cast<uint64>(p.dims[0]), static_cast<uint64>(p.dims[1]),
                    static_cast<uint64>(p.dims[2]));
    budget = budget > 1 ? budget - 1 : 0;
#ifdef CVC_ENABLE_SDF
    // The surface faces out (cvc::mol::surface turns it so), which is the sign SDF_V2 reads.
    sdf1.emplace(*ctx, surface, dim, box, SDF_V2, false);
#endif
    st = stage::surface_distances;
  }

  void surface_distance_step(std::size_t &budget) {
#ifdef CVC_ENABLE_SDF
    if (sdf1->step(budget)) {
      v1 = sdf1->take();
      sdf1.reset();
      start_shell();
    }
#endif
    budget = 0; // the sub-stepper spent what it was given
  }

  // A field's extrema, which TexMol's quantisation needs (one pass, at once: 65^3 reads).
  static void range_of(const volume &f, double &lo, double &hi) {
    lo = std::numeric_limits<double>::max();
    hi = -std::numeric_limits<double>::max();
    const uint64 n = f.XDim() * f.YDim() * f.ZDim();
    for (uint64 i = 0; i < n; ++i) {
      const double v = f(i);
      lo = std::min(lo, v);
      hi = std::max(hi, v);
    }
  }

  // The dilation's edge: V1's isosurface at `distance`.
  void start_shell() {
    double lo = 0, hi = 0;
    range_of(*v1, lo, hi);
    if (p.distance > hi)
      throw std::invalid_argument(
          "pockets: no point of the grid is " + std::to_string(p.distance) +
          " Å out from the surface (the field reaches " + std::to_string(hi) +
          " Å), so the closing has no shell: give a smaller distance or a larger box");
#ifdef CVC_ENABLE_MESHER
    if (p.texmol_quirks) {
      // TexMol's own contourer, over its own quantisation: the legacy chain end to end. The copy is
      // made first, on a line of its own, because it is what sets `iso`.
      double iso = 0;
      const volume q = quantised(*ctx, *v1, lo, hi, p.distance, iso);
      mesher.emplace(mesher_stepper::iso(q, iso, cvc::FASTCONTOURING));
    } else {
      mesher.emplace(mesher_stepper::iso(*v1, p.distance));
    }
#endif
    st = stage::shell;
  }

  void shell_step(std::size_t &budget) {
#ifdef CVC_ENABLE_MESHER
    if (mesher->step(budget)) {
      shell = mesher->take();
      mesher.reset();
      if (shell.num_tris() == 0)
        throw std::invalid_argument("pockets: the shell came out empty at distance " +
                                    std::to_string(p.distance) +
                                    " Å; give a smaller distance or more grid points");
      note_clipping();
      shell_held = std::make_shared<const geometry>(shell);
#ifdef CVC_ENABLE_SDF
      sdf2.emplace(*ctx, shell_held, dim, box, SDF_V2, false);
#endif
      st = stage::shell_distances;
    }
#endif
    budget = 0;
  }

  // Whether the shell reaches the grid's faces, where the closing is cut off: any of its points
  // within half a grid step of a face.
  void note_clipping() {
    const double ex = v1->XSpan() / 2, ey = v1->YSpan() / 2, ez = v1->ZSpan() / 2;
    for (const geometry::point_t &q : shell.const_points())
      if (q[0] <= box.minx + ex || q[0] >= box.maxx - ex || q[1] <= box.miny + ey ||
          q[1] >= box.maxy - ey || q[2] <= box.minz + ez || q[2] >= box.maxz - ez) {
        clipped = true;
        return;
      }
  }

  void shell_distance_step(std::size_t &budget) {
#ifdef CVC_ENABLE_SDF
    if (sdf2->step(budget)) {
      field = sdf2->take();
      sdf2.reset();
      shell_held.reset();
      cursor = 0;
      st = stage::closing;
    }
#endif
    budget = 0;
  }

  // "closing", a grid point a unit: the pocket field, in place over V2.
  //   max(V2 + distance, -V1)   -- at most 0 inside the closing and outside the molecule
  // where V2's sign is V1's own: the shell is V1's level set, so a point is inside it exactly where
  // V1 < distance, and the contourer's winding does not come into the answer.
  //
  // TexMol's chain (texmol_quirks) is min(V1, V2 - distance) at 1.5, and there V2 is taken as the
  // distance transform of the shell mesh hands it over, winding and all -- Pocket.cpp did no more
  // than subtract, and the shell its contourer makes is wound the other way from the molecular
  // surface, so its V2 is negative outside the shell. Its 1.5 level is then "at least 1.5 Å outside
  // the molecule and at least distance + 1.5 Å inside the dilation's edge", which cvc/mol/pockets.h
  // sets against the closing.
  //
  // And that chain's minimum is an integer one. Pocket.cpp says `f1 = minimum(f1, f2);` over two
  // doubles, with `using namespace CVCUtility;` above it and `int minimum(int a, int b);` the only
  // minimum that header declares (Utility/utility.h:130), so both values are truncated towards zero
  // to whole Ångströms and the field TexMol contoured at 1.5 holds nothing else. Truncating is
  // monotone, so truncating the minimum is the same number as the minimum of the truncations. The
  // field's own goldens are what caught this: every voxel of all three cases is a whole number.
  void closing_step(std::size_t &budget) {
    const uint64 n = field->XDim() * field->YDim() * field->ZDim();
    float *f2 = reinterpret_cast<float *>(**field);
    const float *f1 = reinterpret_cast<const float *>(**v1);
    const uint64 end = budget >= n - cursor ? n : cursor + budget;
    for (uint64 i = cursor; i < end; ++i) {
      const double a = f1[i];
      if (p.texmol_quirks) {
        // std::trunc, not a cast to int: the same whole number over any grid a field fits on,
        // and still a number past 2^31 Å, where the legacy's cast would be undefined.
        const double m = std::min(a, static_cast<double>(f2[i]) - p.distance);
        f2[i] = static_cast<float>(std::trunc(m));
        continue;
      }
      const double d = std::fabs(static_cast<double>(f2[i])); // the shell is |V2| away
      const double v2 = a < p.distance ? -d : d;              // inside the shell where V1 < it
      f2[i] = static_cast<float>(std::max(v2 + p.distance, -a));
    }
    budget -= static_cast<std::size_t>(end - cursor);
    cursor = end;
    if (cursor < n)
      return;
    field->desc(p.texmol_quirks ? "TexMol's pocket field (min(V1, V2 - distance), whole Å)"
                                : "Pocket field (the closing, outside the molecule)");
    v1.reset(); // done with it
    if (p.mesh) {
#ifdef CVC_ENABLE_MESHER
      if (p.texmol_quirks) {
        // As TexMol meshed it: its 256-level copy of the field, its own contourer. The measures
        // below are of the field itself, not of the copy.
        double iso = 0, lo = 0, hi = 0;
        range_of(*field, lo, hi);
        const volume q = quantised(*ctx, *field, lo, hi, level(), iso);
        mesher.emplace(mesher_stepper::iso(q, iso, cvc::FASTCONTOURING));
      } else {
        mesher.emplace(mesher_stepper::iso(*field, level()));
      }
#endif
      st = stage::meshing;
    } else {
      start_measuring();
    }
  }

  void mesh_step(std::size_t &budget) {
#ifdef CVC_ENABLE_MESHER
    if (mesher->step(budget)) {
      mesh = mesher->take();
      mesher.reset();
      cursor = 0;
      pass = 0;
      st = stage::orienting;
    }
#endif
    budget = 0;
  }

  // "orienting": the isosurfacer winds its triangles one way whatever the field; turn them (and the
  // vertex normals) so they face out of the pockets, as cvc/mol/surface.cpp does for a surface. The
  // field is at most the isovalue inside a pocket, so "out" is where it grows.
  void orient_step(std::size_t &budget) {
    geometry::tris_t &tris = mesh.tris();
    const geometry::points_t &pts = mesh.const_points();
    const bool has_normals = mesh.num_points() > 0 && mesh.const_normals().size() == pts.size();
    while (budget > 0 && cursor < tris.size()) {
      geometry::tri_t &t = tris[cursor];
      if (pass == 0) {
        volume6 += signed_volume6(pts[t[0]], pts[t[1]], pts[t[2]]);
        if (has_normals) {
          const geometry::point_t &a = pts[t[0]], &b = pts[t[1]], &c = pts[t[2]];
          const double u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
          const double v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
          const double nr[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2],
                                u[0] * v[1] - u[1] * v[0]};
          for (int k = 0; k < 3; ++k) {
            const geometry::vector_t &vn = mesh.const_normals()[t[k]];
            normal_dot += nr[0] * vn[0] + nr[1] * vn[1] + nr[2] * vn[2];
          }
        }
      } else if (volume6 < 0.0) {
        std::swap(t[1], t[2]);
      }
      ++cursor;
      --budget;
    }
    if (cursor < tris.size())
      return;
    if (pass == 0) {
      pass = 1;
      cursor = 0;
      return;
    }
    const bool turned = volume6 < 0.0;
    if (has_normals && ((normal_dot < 0.0) != turned))
      for (geometry::vector_t &nr : mesh.normals())
        nr = {-nr[0], -nr[1], -nr[2]};
    start_measuring();
  }

  void start_measuring() {
    tri_count = mesh.num_tris(); // before take() empties it
    contour_spectrum_options o;
    o.samples = 2; // the first sample is the isovalue itself
    o.has_domain = true;
    o.domain_min = level();
    o.domain_max = level() + 1.0; // any width: only the first sample is read
    spectrum.emplace(*field, o);
    st = stage::measuring;
  }

  void measure_step(std::size_t &budget) {
    if (spectrum->step(budget)) {
      const contour_spectrum c = spectrum->take();
      area = c.surface_area.front();
      // A pocket is where the closing's field is at most the isovalue, so the volume below it --
      // but TexMol's field is the other way up (a pocket is where min(V1, V2 - distance) is 1.5 or
      // more), so under the quirks it is the volume above.
      enclosed = p.texmol_quirks ? c.max_volume.front() : c.min_volume.front();
      spectrum.reset();
      st = stage::done;
    }
    budget = 0;
  }

  void release() {
#ifdef CVC_ENABLE_SDF
    sdf1.reset();
    sdf2.reset();
#endif
#ifdef CVC_ENABLE_MESHER
    mesher.reset();
#endif
    spectrum.reset();
    mesh = geometry();
    shell = geometry();
    shell_held.reset();
    v1.reset();
    field.reset();
  }

  void must_be_done(const char *what) const {
    if (st == stage::failed && error)
      std::rethrow_exception(error);
    if (st != stage::done)
      throw std::logic_error(std::string("pocket_stepper::") + what + ": not done");
  }
};

pocket_stepper::pocket_stepper(app &ctx, std::shared_ptr<const geometry> surface,
                               pocket_params params)
    : _impl(std::make_unique<impl>(ctx, std::move(surface), std::move(params))) {}
pocket_stepper::~pocket_stepper() = default;
pocket_stepper::pocket_stepper(pocket_stepper &&) noexcept = default;
pocket_stepper &pocket_stepper::operator=(pocket_stepper &&) noexcept = default;

bool pocket_stepper::step(std::size_t budget) {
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
  const bool to_the_end = budget == 0;
  std::size_t left = to_the_end ? std::numeric_limits<std::size_t>::max() : budget;
  try {
    while ((to_the_end || left > 0) && d.st != impl::stage::done) {
      // A sub-stepper takes 0 as "to the end": give it the step's own budget, which it spends.
      std::size_t give = to_the_end ? 0 : left;
      switch (d.st) {
      case impl::stage::checking:
        d.check_step(left);
        break;
      case impl::stage::surface_distances:
        d.surface_distance_step(give);
        if (!to_the_end)
          left = 0;
        break;
      case impl::stage::shell:
        d.shell_step(give);
        if (!to_the_end)
          left = 0;
        break;
      case impl::stage::shell_distances:
        d.shell_distance_step(give);
        if (!to_the_end)
          left = 0;
        break;
      case impl::stage::closing:
        d.closing_step(left);
        break;
      case impl::stage::meshing:
        d.mesh_step(give);
        if (!to_the_end)
          left = 0;
        break;
      case impl::stage::orienting:
        d.orient_step(left);
        break;
      case impl::stage::measuring:
        d.measure_step(give);
        if (!to_the_end)
          left = 0;
        break;
      default:
        break;
      }
      if (!to_the_end && left == 0)
        break;
    }
  } catch (...) {
    d.error = std::current_exception();
    d.st = impl::stage::failed;
    d.release();
    throw;
  }
  return d.st == impl::stage::done;
}

bool pocket_stepper::done() const { return _impl->st == impl::stage::done; }

const char *pocket_stepper::phase() const {
  switch (_impl->st) {
  case impl::stage::checking:
    return "checking";
  case impl::stage::surface_distances:
    return "surface distances";
  case impl::stage::shell:
    return "shell";
  case impl::stage::shell_distances:
    return "shell distances";
  case impl::stage::closing:
    return "closing";
  case impl::stage::meshing:
    return "meshing";
  case impl::stage::orienting:
    return "orienting";
  case impl::stage::measuring:
    return "measuring";
  case impl::stage::done:
    return "done";
  case impl::stage::failed:
    return "failed";
  case impl::stage::cancelled:
    return "cancelled";
  }
  return "failed";
}

double pocket_stepper::progress() const {
  const impl &d = *_impl;
  // The two distance fields are most of the work; the closing and the measuring are a sliver.
  const auto grid = [&d]() -> double {
    const uint64 n = d.dim.xdim * d.dim.ydim * d.dim.zdim;
    return n == 0 ? 1.0 : static_cast<double>(d.cursor) / static_cast<double>(n);
  };
  switch (d.st) {
  case impl::stage::checking:
    return 0.0;
#ifdef CVC_ENABLE_SDF
  case impl::stage::surface_distances:
    return 0.35 * d.sdf1->progress();
  case impl::stage::shell_distances:
    return 0.45 + 0.35 * d.sdf2->progress();
#else
  case impl::stage::surface_distances:
  case impl::stage::shell_distances:
    return 0.0;
#endif
#ifdef CVC_ENABLE_MESHER
  case impl::stage::shell:
    return 0.35 + 0.10 * d.mesher->progress();
  case impl::stage::meshing:
    return 0.85 + 0.10 * d.mesher->progress();
#else
  case impl::stage::shell:
  case impl::stage::meshing:
    return 0.0;
#endif
  case impl::stage::closing:
    return 0.80 + 0.05 * grid();
  case impl::stage::orienting: {
    const std::size_t n = d.mesh.num_tris();
    const double f = n == 0 ? 1.0 : (d.pass + static_cast<double>(d.cursor) / n) / 2.0;
    return 0.95 + 0.02 * f;
  }
  case impl::stage::measuring:
    return 0.97 + 0.03 * d.spectrum->progress();
  case impl::stage::done:
    return 1.0;
  default:
    return 0.0;
  }
}

std::string pocket_stepper::status() const {
  const impl &d = *_impl;
  if (d.st == impl::stage::done) {
    char b[256];
    std::snprintf(b, sizeof b, "%s%.6g Å³ in the pockets, area %.6g Å², at %.6g%s",
                  d.p.mesh ? "" : "measured only: ", d.enclosed, d.area, d.level(),
                  d.clipped ? "; the shell reached the grid's faces, so the closing is cut off "
                              "there: give a larger box or scale"
                            : "");
    std::string s = b;
    if (d.p.mesh)
      s = std::to_string(d.tri_count) + " triangles, " + s;
    return s;
  }
  return phase();
}

void pocket_stepper::cancel() { _impl->cancel_requested.store(true, std::memory_order_release); }

pocket_result pocket_stepper::take() {
  impl &d = *_impl;
  d.must_be_done("take");
  if (d.taken)
    throw std::logic_error("pocket_stepper::take: already taken");
  d.taken = true;
  pocket_result out{std::move(d.mesh),
                    std::move(*d.field),
                    std::move(d.shell),
                    d.level(),
                    d.area,
                    d.enclosed,
                    {d.box.minx, d.box.miny, d.box.minz, d.box.maxx, d.box.maxy, d.box.maxz},
                    d.clipped};
  d.mesh = geometry();
  d.shell = geometry();
  d.field.reset();
  return out;
}

pocket_result pockets(app &ctx, const geometry &surface, const pocket_params &params) {
  pocket_stepper s(ctx, std::make_shared<const geometry>(surface), params);
  s.step(0);
  return s.take();
}

std::unique_ptr<result_job<pocket_result>>
pockets_job(app &ctx, std::shared_ptr<const geometry> surface, const pocket_params &params) {
  return make_result_job(std::make_unique<pocket_stepper>(ctx, std::move(surface), params));
}

} // namespace mol
} // namespace cvc
