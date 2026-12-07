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

// cvc::mol::surface (cvc/mol/surface.h): a field's isosurface by mesher_stepper::iso, turned to
// face out, and its area and enclosed volume by contour_spectrum_builder at the isovalue.

#include <atomic>
#include <cstdio>
#include <cvc/mol/surface.h>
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

// Six times the signed volume a triangle closes with the origin.
double signed_volume6(const geometry::point_t &a, const geometry::point_t &b,
                      const geometry::point_t &c) {
  return a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) +
         a[2] * (b[0] * c[1] - b[1] * c[0]);
}

} // namespace

bool surface_meshing_available() {
#ifdef CVC_ENABLE_MESHER
  return true;
#else
  return false;
#endif
}

struct surface_stepper::impl {
  enum class stage { checking, meshing, orienting, measuring, done, failed, cancelled };

  std::optional<volume> field; // held until measured
  surface_params p;
  stage st = stage::checking;
  std::exception_ptr error;
  std::atomic<bool> cancel_requested{false};

#ifdef CVC_ENABLE_MESHER
  std::optional<mesher_stepper> mesher;
#endif
  std::optional<contour_spectrum_builder> spectrum;
  geometry mesh;
  std::size_t cursor = 0;  // "orienting": the triangle it is on
  int pass = 0;            // "orienting": 0 sums the signed volume, 1 turns the triangles
  double volume6 = 0.0;    // "orienting": six times the mesh's signed volume
  double normal_dot = 0.0; // "orienting": how far the vertex normals agree with the triangles'
  double area = 0.0, enclosed = 0.0;
  bool taken = false;

  impl(const volume &f, surface_params params) : field(f), p(std::move(params)) {}

  // "checking": the parameters and the field.
  void check_step(std::size_t &budget) {
    const std::vector<std::string> bad = params_validate(p);
    if (!bad.empty())
      throw std::invalid_argument("surface: " + join(bad, "; "));
    if (field->XDim() < 2 || field->YDim() < 2 || field->ZDim() < 2)
      throw std::invalid_argument("surface: the field is " + std::to_string(field->XDim()) + "x" +
                                  std::to_string(field->YDim()) + "x" +
                                  std::to_string(field->ZDim()) +
                                  ": each axis needs at least 2 points");
    if (field->voxelType() == Undefined)
      throw std::invalid_argument("surface: the field has no voxel type");
    if (p.mesh && !surface_meshing_available())
      throw std::runtime_error("surface: this build has no isosurfacing (CVC_ENABLE_MESHER), so "
                               "it can't mesh a surface; set mesh false to measure it only");
    budget = budget > 1 ? budget - 1 : 0;
    if (p.mesh) {
#ifdef CVC_ENABLE_MESHER
      mesher.emplace(mesher_stepper::iso(*field, p.isovalue));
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
    budget = 0; // the mesher spent what it was given
  }

  // "orienting": LBIE winds its triangles one way for every isosurface; turn them (and the vertex
  // normals) to face out of where the field is at least the isovalue, so a closed surface encloses
  // a positive volume.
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
          const double n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2],
                               u[0] * v[1] - u[1] * v[0]};
          for (int k = 0; k < 3; ++k) {
            const geometry::vector_t &vn = mesh.const_normals()[t[k]];
            normal_dot += n[0] * vn[0] + n[1] * vn[1] + n[2] * vn[2];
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
    // The vertex normals face the way the triangles now do.
    const bool turned = volume6 < 0.0;
    if (has_normals && ((normal_dot < 0.0) != turned))
      for (geometry::vector_t &n : mesh.normals())
        n = {-n[0], -n[1], -n[2]};
    start_measuring();
  }

  void start_measuring() {
    contour_spectrum_options o;
    o.samples = 2; // the first sample is the isovalue itself
    o.has_domain = true;
    o.domain_min = p.isovalue;
    o.domain_max = p.isovalue + 1.0; // any width: only the first sample is read
    spectrum.emplace(*field, o);
    st = stage::measuring;
  }

  void measure_step(std::size_t &budget) {
    if (spectrum->step(budget)) {
      const contour_spectrum c = spectrum->take();
      area = c.surface_area.front();
      enclosed = c.max_volume.front();
      spectrum.reset();
      field.reset(); // done with it
      st = stage::done;
    }
    budget = 0;
  }

  void release() {
#ifdef CVC_ENABLE_MESHER
    mesher.reset();
#endif
    spectrum.reset();
    mesh = geometry();
    field.reset();
  }

  void must_be_done(const char *what) const {
    if (st == stage::failed)
      std::rethrow_exception(error);
    if (st != stage::done)
      throw std::logic_error(std::string("surface_stepper::") + what + ": not done");
  }
};

surface_stepper::surface_stepper(const volume &field, surface_params params)
    : _impl(std::make_unique<impl>(field, std::move(params))) {}
surface_stepper::~surface_stepper() = default;
surface_stepper::surface_stepper(surface_stepper &&) noexcept = default;
surface_stepper &surface_stepper::operator=(surface_stepper &&) noexcept = default;

bool surface_stepper::step(std::size_t budget) {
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

bool surface_stepper::done() const { return _impl->st == impl::stage::done; }

const char *surface_stepper::phase() const {
  switch (_impl->st) {
  case impl::stage::checking:
    return "checking";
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

double surface_stepper::progress() const {
  const impl &d = *_impl;
  // With a mesh: meshing to 0.8, orienting to 0.85, measuring to 1; without, measuring is all.
  const double m0 = d.p.mesh ? 0.85 : 0.0;
  switch (d.st) {
  case impl::stage::checking:
    return 0.0;
  case impl::stage::meshing:
#ifdef CVC_ENABLE_MESHER
    return 0.8 * d.mesher->progress();
#else
    return 0.0;
#endif
  case impl::stage::orienting: {
    const std::size_t n = d.mesh.num_tris();
    const double f = n == 0 ? 1.0 : (d.pass + static_cast<double>(d.cursor) / n) / 2.0;
    return 0.8 + 0.05 * f;
  }
  case impl::stage::measuring:
    return m0 + (1.0 - m0) * d.spectrum->progress();
  case impl::stage::done:
    return 1.0;
  default:
    return 0.0;
  }
}

std::string surface_stepper::status() const {
  const impl &d = *_impl;
  if (d.st == impl::stage::done) {
    char b[160];
    std::snprintf(b, sizeof b, "area %.6g, volume %.6g at isovalue %.6g", d.area, d.enclosed,
                  d.p.isovalue);
    std::string s = b;
    if (d.p.mesh)
      s = std::to_string(d.mesh.num_tris()) + " triangles, " + s;
    return s;
  }
  return phase();
}

void surface_stepper::cancel() { _impl->cancel_requested.store(true, std::memory_order_release); }

molecular_surface surface_stepper::take() {
  impl &d = *_impl;
  d.must_be_done("take");
  if (d.taken)
    throw std::logic_error("surface_stepper::take: already taken");
  d.taken = true;
  molecular_surface out;
  out.mesh = std::move(d.mesh);
  d.mesh = geometry();
  out.isovalue = d.p.isovalue;
  out.area = d.area;
  out.volume = d.enclosed;
  return out;
}

molecular_surface surface(const volume &field, const surface_params &params) {
  surface_stepper s(field, params);
  s.step(0);
  return s.take();
}

std::unique_ptr<result_job<molecular_surface>> surface_job(const volume &field,
                                                           const surface_params &params) {
  return make_result_job(std::make_unique<surface_stepper>(field, params));
}

} // namespace mol
} // namespace cvc
