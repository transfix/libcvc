/*
  Copyright 2006-2007, 2011, 2026 The University of Texas at Austin

        Authors: Dr. Xu Guo Liang <xuguo@ices.utexas.edu> (HLevelSet)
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

// cvc::hls_surface (cvc/volume/hls_surface.h): the stepper over the two methods' passes
// (hls_kernels.h), the one-shot calls and the jobs.

#include "hls_kernels.h"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cstdio>
#include <cstring>
#include <cvc/geometry/geometry.h>
#include <cvc/mol/groups.h>
#include <cvc/mol/molecule.h>
#include <cvc/volume/hls_surface.h>
#include <cvc/volume/hls_surface_params.h>
#include <exception>
#include <optional>
#include <string>
#include <utility>

namespace cvc {

namespace {

// Units between two looks at cancel() inside one step.
constexpr std::size_t slice_units = 256;

std::vector<std::array<double, 3>> points_of(const geometry &g) {
  std::vector<std::array<double, 3>> out;
  const geometry::points_t &pts = g.points();
  out.reserve(pts.size());
  for (const geometry::point_t &p : pts)
    out.push_back({p[0], p[1], p[2]});
  return out;
}

} // namespace

const char *to_string(hls_source s) { return s == hls_source::atoms ? "atoms" : "points"; }

std::vector<hls_atom> hls_atoms(const mol::molecule &m) {
  std::vector<hls_atom> out;
  if (m.atoms.empty())
    return out;
  const std::vector<std::size_t> order = mol::flatten_atoms(mol::build_group_tree(m));
  out.reserve(order.size());
  for (std::size_t i : order) {
    const mol::atom &a = m.atoms[i];
    out.push_back({a.x, a.y, a.z, a.radius});
  }
  return out;
}

struct hls_surface_stepper::impl {
  app *ctx;
  hls_surface_params params;
  hls_source source;
  std::size_t inputs;
  std::unique_ptr<hls_detail::run> run;
  hls_detail::machine m;
  bool started = false;

  std::atomic<bool> cancel{false};
  bool failed = false;
  std::exception_ptr error;
  std::size_t units = 0;
  double prog = 0.0;
  std::optional<hls_surface_result> result;

  impl(app &c, hls_surface_params p, hls_source s, std::size_t n,
       std::unique_ptr<hls_detail::run> r)
      : ctx(&c), params(std::move(p)), source(s), inputs(n), run(std::move(r)) {}

  // One unit; true once the run is done.
  bool unit() {
    if (!started) {
      const std::vector<std::string> problems = params_validate(params);
      if (!problems.empty()) {
        std::string msg = "hls_surface: ";
        for (std::size_t q = 0; q < problems.size(); ++q)
          msg += (q ? "; " : "") + problems[q];
        throw hls_surface_error(msg);
      }
      started = true;
      run->start(m);
    }
    return m.unit();
  }

  void finish() {
    hls_detail::run_output o = run->take();
    volume field(
        *ctx, reinterpret_cast<const unsigned char *>(o.field.data()),
        dimension(std::uint64_t(o.dims[0]), std::uint64_t(o.dims[1]), std::uint64_t(o.dims[2])),
        Float, bounding_box(o.lo[0], o.lo[1], o.lo[2], o.hi[0], o.hi[1], o.hi[2]));
    field.desc("HOrderLevelSet");
    hls_surface_result r{.field = std::move(field),
                         .isovalue = o.isovalue,
                         .source = source,
                         .inputs = inputs,
                         .iterations = params.iterations,
                         .offset = o.offset,
                         .min_value = o.min_value,
                         .max_value = o.max_value,
                         .band = o.band,
                         .time = o.time};
    result.emplace(std::move(r));
    run.reset();
    prog = 1.0;
  }

  void note_progress() {
    const double total = std::max(1.0, run ? run->expected_units() : 1.0);
    prog = std::max(prog, std::min(0.99, double(units) / total));
  }

  const char *phase() const {
    if (failed)
      return "failed";
    if (result)
      return "done";
    if (!started)
      return "checking";
    return m.phase();
  }
};

hls_surface_stepper::hls_surface_stepper(app &ctx, std::vector<std::array<double, 3>> points,
                                         hls_surface_params params) {
  const std::size_t n = points.size();
  _impl = std::make_unique<impl>(ctx, params, hls_source::points, n,
                                 hls_detail::make_points_run(std::move(points), params));
}

hls_surface_stepper::hls_surface_stepper(app &ctx, const geometry &g, hls_surface_params params)
    : hls_surface_stepper(ctx, points_of(g), std::move(params)) {}

hls_surface_stepper::hls_surface_stepper(app &ctx, std::vector<hls_atom> atoms,
                                         hls_surface_params params) {
  const std::size_t n = atoms.size();
  _impl = std::make_unique<impl>(ctx, params, hls_source::atoms, n,
                                 hls_detail::make_atoms_run(std::move(atoms), params));
}

hls_surface_stepper::hls_surface_stepper(app &ctx, const mol::molecule &m,
                                         hls_surface_params params)
    : hls_surface_stepper(ctx, hls_atoms(m), std::move(params)) {}

hls_surface_stepper::~hls_surface_stepper() = default;
hls_surface_stepper::hls_surface_stepper(hls_surface_stepper &&) noexcept = default;
hls_surface_stepper &hls_surface_stepper::operator=(hls_surface_stepper &&) noexcept = default;

bool hls_surface_stepper::step(std::size_t budget) {
  if (!_impl)
    return true;
  impl &m = *_impl;
  if (m.failed) {
    if (m.cancel.load(std::memory_order_acquire))
      return true;
    std::rethrow_exception(m.error);
  }
  if (m.result)
    return true;
  try {
    std::size_t left = budget == 0 ? SIZE_MAX : budget;
    while (left > 0) {
      if (m.cancel.load(std::memory_order_acquire))
        break;
      const std::size_t slice = std::min(left, slice_units);
      for (std::size_t s = 0; s < slice; ++s) {
        ++m.units;
        if (m.unit()) {
          m.finish();
          return true;
        }
      }
      if (left != SIZE_MAX)
        left -= slice;
      m.note_progress();
    }
    if (m.cancel.load(std::memory_order_acquire)) {
      m.error = std::make_exception_ptr(hls_surface_error("hls_surface: cancelled"));
      m.failed = true;
      m.run.reset();
      return true;
    }
    return false;
  } catch (...) {
    m.error = std::current_exception();
    m.failed = true;
    m.run.reset();
    throw;
  }
}

bool hls_surface_stepper::done() const {
  return !_impl || _impl->result.has_value() || _impl->failed;
}
const char *hls_surface_stepper::phase() const { return _impl ? _impl->phase() : "done"; }
double hls_surface_stepper::progress() const { return _impl ? _impl->prog : 1.0; }
std::size_t hls_surface_stepper::units() const { return _impl ? _impl->units : 0; }

std::string hls_surface_stepper::status() const {
  if (!_impl)
    return "done";
  const impl &m = *_impl;
  if (m.failed) {
    try {
      std::rethrow_exception(m.error);
    } catch (const std::exception &e) {
      return std::string("failed: ") + e.what();
    } catch (...) {
      return "failed";
    }
  }
  char buf[200];
  if (m.result) {
    const volume &f = m.result->field;
    std::snprintf(buf, sizeof buf, "done: %s, %zu %s, %llux%llux%llu field, %d iterations",
                  to_string(m.source), m.inputs, m.source == hls_source::atoms ? "atoms" : "points",
                  (unsigned long long)f.XDim(), (unsigned long long)f.YDim(),
                  (unsigned long long)f.ZDim(), m.params.iterations);
    return buf;
  }
  const char *ph = m.phase();
  if (m.run && m.params.iterations > 0 &&
      (std::strcmp(ph, "flow") == 0 ||
       (std::strcmp(ph, "reinitialising") == 0 && m.run->iteration() > 0) ||
       (std::strcmp(ph, "coefficients") == 0 && m.run->iteration() > 0)))
    std::snprintf(buf, sizeof buf, "%s (step %d of %d) %d%%", ph,
                  std::min(m.run->iteration() + 1, m.params.iterations), m.params.iterations,
                  int(m.prog * 100));
  else
    std::snprintf(buf, sizeof buf, "%s %d%%", ph, int(m.prog * 100));
  return buf;
}

void hls_surface_stepper::cancel() {
  if (_impl)
    _impl->cancel.store(true, std::memory_order_release);
}

hls_surface_result hls_surface_stepper::take() {
  if (_impl && _impl->failed)
    std::rethrow_exception(_impl->error);
  if (!_impl || !_impl->result)
    throw hls_surface_error("hls_surface: take() before the stepper is done");
  hls_surface_result r = std::move(*_impl->result);
  _impl.reset();
  return r;
}

hls_surface_result hls_surface(app &ctx, const std::vector<std::array<double, 3>> &points,
                               const hls_surface_params &params) {
  hls_surface_stepper s(ctx, points, params);
  s.step(0);
  return s.take();
}

hls_surface_result hls_surface(app &ctx, const geometry &g, const hls_surface_params &params) {
  hls_surface_stepper s(ctx, g, params);
  s.step(0);
  return s.take();
}

hls_surface_result hls_surface(app &ctx, const std::vector<hls_atom> &atoms,
                               const hls_surface_params &params) {
  hls_surface_stepper s(ctx, atoms, params);
  s.step(0);
  return s.take();
}

hls_surface_result hls_surface(app &ctx, const mol::molecule &m, const hls_surface_params &params) {
  hls_surface_stepper s(ctx, m, params);
  s.step(0);
  return s.take();
}

std::unique_ptr<result_job<hls_surface_result>>
hls_surface_job(app &ctx, std::vector<std::array<double, 3>> points, hls_surface_params params) {
  return make_result_job(
      std::make_unique<hls_surface_stepper>(ctx, std::move(points), std::move(params)));
}

std::unique_ptr<result_job<hls_surface_result>> hls_surface_job(app &ctx, const geometry &g,
                                                                hls_surface_params params) {
  return make_result_job(std::make_unique<hls_surface_stepper>(ctx, g, std::move(params)));
}

std::unique_ptr<result_job<hls_surface_result>>
hls_surface_job(app &ctx, std::vector<hls_atom> atoms, hls_surface_params params) {
  return make_result_job(
      std::make_unique<hls_surface_stepper>(ctx, std::move(atoms), std::move(params)));
}

std::unique_ptr<result_job<hls_surface_result>> hls_surface_job(app &ctx, const mol::molecule &m,
                                                                hls_surface_params params) {
  return make_result_job(std::make_unique<hls_surface_stepper>(ctx, m, std::move(params)));
}

} // namespace cvc
