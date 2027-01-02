/*
  Copyright 2027 The University of Texas at Austin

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

// cvc::mol::surface_function (cvc/mol/surface_function.h): a molecule's charge or curvature at the
// points of a surface, and the colours for it -- TexMol's Curvatures (Curvature.cpp's implicit
// curvature of a sum of Gaussians) and ColorSurfaceByFunction (colorSurfaceByCharge.cpp).

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cvc/core/app.h>
#include <cvc/geometry/mesh_ops.h>
#include <cvc/mol/blur.h>
#include <cvc/mol/surface_function.h>
#include <exception>
#include <limits>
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

bool wants_curvature(surface_value v) {
  return v != surface_value::charge_density && v != surface_value::charge_average;
}

// An atom as this port holds it: where it is, how wide its blob is, what it carries and how far it
// reaches. Doubles throughout -- Curvature.cpp summed in double from float points, and the points
// here are the surface's own.
struct blob {
  double x = 0, y = 0, z = 0;
  double inv_r2 = 0; // 1 / R^2
  double weight = 0; // the charge, for the charge values; 1 for curvature (phi is the density)
  double reach2 = 0; // the square of how far it is summed
};

// A cell list over the blobs: the points of a surface are near their own atoms, so each point sums
// the blobs of its own cell and the twenty-six around it. The cell is the largest reach, which
// makes that neighbourhood the exact set of blobs that can reach the point.
struct cells {
  double lo[3] = {0, 0, 0};
  double side = 1.0;
  int n[3] = {1, 1, 1};
  std::vector<std::vector<std::uint32_t>> at;

  void build(const std::vector<blob> &blobs, double largest_reach) {
    double hi[3] = {0, 0, 0};
    for (int a = 0; a < 3; ++a) {
      lo[a] = std::numeric_limits<double>::max();
      hi[a] = -std::numeric_limits<double>::max();
    }
    for (const blob &b : blobs) {
      const double c[3] = {b.x, b.y, b.z};
      for (int a = 0; a < 3; ++a) {
        lo[a] = std::min(lo[a], c[a]);
        hi[a] = std::max(hi[a], c[a]);
      }
    }
    side = std::max(largest_reach, 1e-6);
    // A molecule is a few hundred Å across and the reach a few Å, so this is thousands of cells.
    // A tiny reach (a cutoff near 0, or a `distance` of a thousandth) would ask for billions, so
    // the cells are widened until there are at most a few million of them: wider cells only hand
    // `around` more blobs to reject, while narrower ones than the reach would lose pairs.
    const double span[3] = {std::max(hi[0] - lo[0], 0.0), std::max(hi[1] - lo[1], 0.0),
                            std::max(hi[2] - lo[2], 0.0)};
    for (int round = 0; round < 64; ++round) {
      double cells = 1.0;
      for (int a = 0; a < 3; ++a)
        cells *= std::floor(span[a] / side) + 1.0;
      if (cells <= 4.0e6)
        break;
      side *= 2.0;
    }
    for (int a = 0; a < 3; ++a) {
      n[a] = static_cast<int>(std::floor(span[a] / side) + 1.0);
      n[a] = std::max(n[a], 1);
    }
    at.assign(static_cast<std::size_t>(n[0]) * n[1] * n[2], {});
    for (std::uint32_t i = 0; i < blobs.size(); ++i) {
      int c[3];
      index_of(blobs[i].x, blobs[i].y, blobs[i].z, c);
      at[flat(c)].push_back(i);
    }
  }

  void index_of(double x, double y, double z, int out[3]) const {
    const double p[3] = {x, y, z};
    for (int a = 0; a < 3; ++a) {
      const int i = static_cast<int>(std::floor((p[a] - lo[a]) / side));
      out[a] = std::min(std::max(i, 0), n[a] - 1);
    }
  }

  std::size_t flat(const int c[3]) const {
    return static_cast<std::size_t>(c[0]) + static_cast<std::size_t>(c[1]) * n[0] +
           static_cast<std::size_t>(c[2]) * n[0] * n[1];
  }

  // Every blob that may reach (x, y, z), to `f`.
  template <class F> void around(double x, double y, double z, F &&f) const {
    int c[3];
    index_of(x, y, z, c);
    for (int k = std::max(c[2] - 1, 0); k <= std::min(c[2] + 1, n[2] - 1); ++k)
      for (int j = std::max(c[1] - 1, 0); j <= std::min(c[1] + 1, n[1] - 1); ++j)
        for (int i = std::max(c[0] - 1, 0); i <= std::min(c[0] + 1, n[0] - 1); ++i) {
          const int q[3] = {i, j, k};
          for (const std::uint32_t b : at[flat(q)])
            f(b);
        }
  }
};

// phi and its first and second derivatives at a point, summed over the blobs that reach it.
// Curvature.cpp's evalCurvatureDueToOneAtom, atom for atom: f = 2B/R^2, phi_x = f (x - xc) phi,
// phi_xx = f^2 (x - xc)^2 phi + f phi, and the mixed ones f^2 (x - xc)(y - yc) phi.
struct derivatives {
  double x = 0, y = 0, z = 0;
  double xx = 0, yy = 0, zz = 0, xy = 0, xz = 0, yz = 0;
  std::size_t atoms = 0;
};

derivatives derivatives_at(const std::vector<blob> &blobs, const cells &grid, double blobbiness,
                           double px, double py, double pz) {
  derivatives d;
  grid.around(px, py, pz, [&](std::uint32_t i) {
    const blob &b = blobs[i];
    const double dx = px - b.x, dy = py - b.y, dz = pz - b.z;
    const double r2 = dx * dx + dy * dy + dz * dz;
    if (r2 > b.reach2)
      return;
    ++d.atoms;
    const double phi = std::exp(blobbiness * r2 * b.inv_r2 - blobbiness);
    const double f = 2.0 * blobbiness * b.inv_r2;
    d.x += f * dx * phi;
    d.y += f * dy * phi;
    d.z += f * dz * phi;
    d.xy += f * f * dx * dy * phi;
    d.xz += f * f * dx * dz * phi;
    d.yz += f * f * dy * dz * phi;
    d.xx += f * f * dx * dx * phi + f * phi;
    d.yy += f * f * dy * dy * phi + f * phi;
    d.zz += f * f * dz * dz * phi + f * phi;
  });
  return d;
}

// H, K, k1, k2 and the normal from those derivatives: Curvature::getCurvatures' own formulas. False
// where the gradient vanishes (TexMol's 1e-30 floor on its square), which leaves the point flat.
struct curvature_at {
  double mean = 0, gaussian = 0, k1 = 0, k2 = 0;
  double normal[3] = {0, 0, 0};
};

bool curvature_of(const derivatives &d, curvature_at &out) {
  const double gx = d.x, gy = d.y, gz = d.z;
  const double g2 = gx * gx + gy * gy + gz * gz;
  if (g2 < 1e-30)
    return false;
  const double g = std::sqrt(g2);
  out.mean = (gx * gx * (d.yy + d.zz) + gy * gy * (d.xx + d.zz) + gz * gz * (d.xx + d.yy) -
              2 * gx * gy * d.xy - 2 * gy * gz * d.yz - 2 * gx * gz * d.xz) /
             (2 * std::pow(g2, 1.5));
  out.gaussian =
      (gz * gz * (d.xx * d.yy - d.xy * d.xy) + gy * gy * (d.xx * d.zz - d.xz * d.xz) +
       gx * gx * (d.yy * d.zz - d.yz * d.yz) + 2 * gx * gy * (d.xz * d.yz - d.xy * d.zz) +
       2 * gx * gz * (d.xy * d.yz - d.xz * d.yy) + 2 * gy * gz * (d.xy * d.xz - d.yz * d.xx)) /
      std::pow(g2, 2.0);
  const double under = std::max(out.mean * out.mean - out.gaussian, 0.0);
  out.k1 = out.mean - std::sqrt(under);
  out.k2 = out.mean + std::sqrt(under);
  out.normal[0] = gx / g;
  out.normal[1] = gy / g;
  out.normal[2] = gz / g;
  return true;
}

} // namespace

bool surface_function_available() { return true; }

struct surface_function_stepper::impl {
  enum class stage { checking, valuing, colouring, done, failed, cancelled };

  app *ctx = nullptr;
  std::shared_ptr<const geometry> surface;
  surface_function_params p;
  stage st = stage::checking;
  std::exception_ptr error;
  std::atomic<bool> cancel_requested{false};

  std::vector<blob> blobs;
  cells grid;
  std::vector<double> values;
  std::vector<double> k1, k2; // kept only for `curvatures`
  std::vector<double> normals;
  std::size_t cursor = 0;
  std::size_t points = 0;
  std::size_t flat = 0;
  double lowest = 0, highest = 0;
  double low = 0, high = 0;
  geometry out;
  bool coloured = false;
  bool taken = false;

  impl(app &c, std::shared_ptr<const geometry> s, surface_function_params params)
      : ctx(&c), surface(std::move(s)), p(std::move(params)) {}

  void must_be_done(const char *what) const {
    if (st == stage::failed && error)
      std::rethrow_exception(error);
    if (st != stage::done)
      throw std::logic_error(std::string("surface_function_stepper::") + what +
                             ": the run is not done (" + phase_name() + ")");
  }

  const char *phase_name() const {
    switch (st) {
    case stage::checking:
      return "checking";
    case stage::valuing:
      return "valuing";
    case stage::colouring:
      return "colouring";
    case stage::done:
      return "done";
    case stage::failed:
      return "failed";
    case stage::cancelled:
      return "cancelled";
    }
    return "done";
  }
};

surface_function_stepper::surface_function_stepper(app &ctx, const molecule &m,
                                                   std::shared_ptr<const geometry> surface,
                                                   surface_function_params params)
    : _impl(std::make_unique<impl>(ctx, std::move(surface), std::move(params))) {
  // The atoms are read here, as blur's stepper reads them: the molecule need not outlive the run.
  impl &d = *_impl;
  const bool curvature = wants_curvature(d.p.value);
  d.blobs.reserve(m.atoms.size());
  for (const atom &a : m.atoms) {
    if (!(a.radius > 0))
      continue; // no radius, no blob: TexMol's FlattenGOA dropped these too
    blob b;
    b.x = a.x;
    b.y = a.y;
    b.z = a.z;
    b.inv_r2 = 1.0 / (a.radius * a.radius);
    b.weight = curvature ? 1.0 : blur_weight(a, blur_function::charge);
    d.blobs.push_back(b);
  }
}

surface_function_stepper::~surface_function_stepper() = default;
surface_function_stepper::surface_function_stepper(surface_function_stepper &&) noexcept = default;
surface_function_stepper &
surface_function_stepper::operator=(surface_function_stepper &&) noexcept = default;

bool surface_function_stepper::step(std::size_t budget) {
  impl &d = *_impl;
  if (d.st == impl::stage::failed && d.error)
    std::rethrow_exception(d.error);
  if (d.st == impl::stage::done || d.st == impl::stage::cancelled)
    return true;
  if (d.cancel_requested.load(std::memory_order_acquire)) {
    d.st = impl::stage::cancelled;
    return true;
  }
  const bool all = budget == 0;
  std::size_t left = budget;
  try {
    while (true) {
      if (!all && left == 0)
        return false;
      if (d.cancel_requested.load(std::memory_order_acquire)) {
        d.st = impl::stage::cancelled;
        return true;
      }
      switch (d.st) {
      case impl::stage::checking: {
        const std::vector<std::string> problems = params_validate(d.p);
        if (!problems.empty())
          throw std::invalid_argument("surface_function: " + join(problems, "; "));
        if (!d.surface)
          throw std::invalid_argument("surface_function: no surface");
        if (d.blobs.empty())
          throw std::invalid_argument("surface_function: the molecule has no atoms with a radius");
        d.points = d.surface->points().size();
        if (d.points == 0)
          throw std::invalid_argument("surface_function: the surface has no points");
        colormap_kind unused{};
        if (!d.p.colormap.empty() && !colormap_from_string(d.p.colormap, unused))
          throw std::invalid_argument("surface_function: '" + d.p.colormap +
                                      "' is not one of viridis, magma, plasma, inferno, turbo, "
                                      "jet, parula or gray");
        // How far each blob is summed. For the charge values it is `distance` (charge_average's
        // own reach, and the same for the density, which TexMol also cut at distanceCutoff);
        // for curvature it is where the blob has fallen to `cutoff`, R sqrt(1 + ln(cutoff)/B).
        const bool curvature = wants_curvature(d.p.value);
        const double factor2 = 1.0 + std::log(d.p.cutoff) / d.p.blobbiness;
        double largest = 0;
        for (blob &b : d.blobs) {
          const double r = std::sqrt(1.0 / b.inv_r2);
          const double reach = curvature ? r * std::sqrt(std::max(factor2, 0.0)) : d.p.distance;
          b.reach2 = reach * reach;
          largest = std::max(largest, reach);
        }
        d.grid.build(d.blobs, largest);
        d.values.assign(d.points, 0.0);
        if (d.p.normals)
          d.normals.assign(d.points * 3, 0.0);
        if (d.p.curvatures) {
          d.k1.assign(d.points, 0.0);
          d.k2.assign(d.points, 0.0);
        }
        d.cursor = 0;
        d.st = impl::stage::valuing;
        if (!all)
          --left;
        break;
      }
      case impl::stage::valuing: {
        const geometry::points_t &pts = d.surface->points();
        const std::size_t take = all ? d.points - d.cursor : std::min(left, d.points - d.cursor);
        const std::size_t end = d.cursor + take;
        const bool curvature = wants_curvature(d.p.value);
        for (; d.cursor < end; ++d.cursor) {
          const geometry::point_t &q = pts[d.cursor];
          const double px = q[0], py = q[1], pz = q[2];
          // The normals and the principal curvatures are the molecule's own level set's, so they
          // are there whatever `value` asked for -- over the neighbourhood that value works on,
          // which for a charge is `distance` rather than the blobs' own reach.
          curvature_at c;
          bool have_c = false;
          if (curvature || d.p.normals || d.p.curvatures) {
            const derivatives der = derivatives_at(d.blobs, d.grid, d.p.blobbiness, px, py, pz);
            have_c = der.atoms != 0 && curvature_of(der, c);
            if (have_c) {
              if (d.p.normals) {
                d.normals[d.cursor * 3 + 0] = c.normal[0];
                d.normals[d.cursor * 3 + 1] = c.normal[1];
                d.normals[d.cursor * 3 + 2] = c.normal[2];
              }
              if (d.p.curvatures) {
                d.k1[d.cursor] = c.k1;
                d.k2[d.cursor] = c.k2;
              }
            }
          }
          double value = 0;
          if (d.p.value == surface_value::charge_average) {
            // TexMol's mode 1: the mean charge of the atoms in range, the Gaussians unused.
            double sum = 0;
            std::size_t n = 0;
            d.grid.around(px, py, pz, [&](std::uint32_t i) {
              const blob &b = d.blobs[i];
              const double dx = px - b.x, dy = py - b.y, dz = pz - b.z;
              if (dx * dx + dy * dy + dz * dz <= b.reach2) {
                sum += b.weight;
                ++n;
              }
            });
            if (n == 0)
              ++d.flat;
            else
              value = sum / static_cast<double>(n);
          } else if (d.p.value == surface_value::charge_density) {
            // Its mode 0: sum q exp(B (r^2/R^2 - 1)), the charge-weighted blobs.
            double sum = 0;
            std::size_t n = 0;
            d.grid.around(px, py, pz, [&](std::uint32_t i) {
              const blob &b = d.blobs[i];
              const double dx = px - b.x, dy = py - b.y, dz = pz - b.z;
              const double r2 = dx * dx + dy * dy + dz * dz;
              if (r2 > b.reach2)
                return;
              ++n;
              sum += b.weight * std::exp(d.p.blobbiness * r2 * b.inv_r2 - d.p.blobbiness);
            });
            if (n == 0)
              ++d.flat;
            value = sum;
          } else if (!have_c) {
            ++d.flat; // no atom reaches it, or the level set has no normal there
          } else {
            switch (d.p.value) {
            case surface_value::mean_curvature:
              value = c.mean;
              break;
            case surface_value::gaussian_curvature:
              value = c.gaussian;
              break;
            case surface_value::k1:
              value = c.k1;
              break;
            default:
              value = c.k2;
              break;
            }
          }
          d.values[d.cursor] = value;
        }
        if (!all)
          left -= take;
        if (d.cursor >= d.points) {
          const auto bounds = std::minmax_element(d.values.begin(), d.values.end());
          d.lowest = *bounds.first;
          d.highest = *bounds.second;
          d.cursor = 0;
          d.st = impl::stage::colouring;
        }
        break;
      }
      case impl::stage::colouring: {
        // One step: the colours are one pass over the values, and the geometry is copied once.
        d.out = *d.surface;
        // The numbers themselves go onto the surface's scalar channel, whatever the colours do:
        // what a "surface function" is in libcvc's own vocabulary (geometry::functions()).
        {
          geometry::functions_t &fn = d.out.functions();
          fn.assign(d.values.begin(), d.values.end());
        }
        d.low = d.lowest;
        d.high = d.highest;
        if (d.p.range.size() == 2) {
          d.low = d.p.range[0];
          d.high = d.p.range[1];
        } else if (d.p.robust) {
          const std::pair<double, double> r = robust_range(d.values);
          if (std::isfinite(r.first) && std::isfinite(r.second) && r.first < r.second) {
            d.low = r.first;
            d.high = r.second;
          }
        }
        if (!d.p.colormap.empty()) {
          colormap_kind kind{};
          colormap_from_string(d.p.colormap, kind);
          const std::vector<unsigned char> rgb = colormap_rgb(d.values, kind, d.low, d.high);
          geometry::colors_t &colors = d.out.colors();
          colors.resize(d.points);
          for (std::size_t i = 0; i < d.points; ++i)
            for (int a = 0; a < 3; ++a)
              colors[i][a] = static_cast<double>(rgb[i * 3 + static_cast<std::size_t>(a)]) / 255.0;
          d.coloured = true;
        }
        if (d.p.normals && !d.normals.empty()) {
          geometry::normals_t &ns = d.out.normals();
          const bool had = ns.size() == d.points; // the surface brought its own
          ns.resize(d.points);
          for (std::size_t i = 0; i < d.points; ++i) {
            // Where no atom reached the point there is no level set and no normal: leave the one
            // the surface came with rather than flattening it to nothing.
            const double x = d.normals[i * 3], y = d.normals[i * 3 + 1], z = d.normals[i * 3 + 2];
            if (x == 0.0 && y == 0.0 && z == 0.0 && had)
              continue;
            ns[i] = {x, y, z};
          }
        }
        if (d.p.curvatures) {
          geometry::curvatures_t &cs = d.out.curvatures();
          cs.resize(d.points);
          for (std::size_t i = 0; i < d.points; ++i) {
            cs[i][0] = d.k1[i];
            cs[i][1] = d.k2[i];
          }
        }
        d.st = impl::stage::done;
        if (!all)
          --left;
        return true;
      }
      case impl::stage::done:
      case impl::stage::failed:
      case impl::stage::cancelled:
        return true;
      }
    }
  } catch (...) {
    d.error = std::current_exception();
    d.st = impl::stage::failed;
    std::rethrow_exception(d.error);
  }
}

bool surface_function_stepper::done() const { return _impl->st == impl::stage::done; }

const char *surface_function_stepper::phase() const { return _impl->phase_name(); }

double surface_function_stepper::progress() const {
  const impl &d = *_impl;
  switch (d.st) {
  case impl::stage::checking:
    return 0.0;
  case impl::stage::valuing:
    return d.points ? 0.95 * static_cast<double>(d.cursor) / static_cast<double>(d.points) : 0.0;
  case impl::stage::colouring:
    return 0.95;
  case impl::stage::done:
    return 1.0;
  case impl::stage::failed:
  case impl::stage::cancelled:
    return 0.0;
  }
  return 0.0;
}

std::string surface_function_stepper::status() const {
  const impl &d = *_impl;
  if (d.st == impl::stage::valuing)
    return "valuing " + std::to_string(d.cursor) + " of " + std::to_string(d.points) + " points";
  if (d.st == impl::stage::done)
    return "done: " + std::to_string(d.points) + " points, " + std::to_string(d.flat) +
           " without a value";
  return phase();
}

void surface_function_stepper::cancel() {
  _impl->cancel_requested.store(true, std::memory_order_release);
}

surface_function_result surface_function_stepper::take() {
  impl &d = *_impl;
  d.must_be_done("take");
  if (d.taken)
    throw std::logic_error("surface_function_stepper::take: already taken");
  d.taken = true;
  surface_function_result out{
      std::move(d.out), std::move(d.values), d.lowest, d.highest, d.low, d.high, d.flat};
  d.out = geometry();
  return out;
}

surface_function_result surface_function(app &ctx, const molecule &m,
                                         std::shared_ptr<const geometry> surface,
                                         const surface_function_params &params) {
  surface_function_stepper s(ctx, m, std::move(surface), params);
  s.step(0);
  return s.take();
}

std::unique_ptr<result_job<surface_function_result>>
surface_function_job(app &ctx, const molecule &m, std::shared_ptr<const geometry> surface,
                     const surface_function_params &params) {
  return make_result_job(
      std::make_unique<surface_function_stepper>(ctx, m, std::move(surface), params));
}

} // namespace mol
} // namespace cvc
