/*
  Copyright 2008, 2026 The University of Texas at Austin

        Authors: Samrat Goswami <samrat@ices.utexas.edu> (Curation)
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

// cvc::surface_curation and surface_curation_stepper (cvc/geometry/surface_curation.h): Curation's
// curate() (src/Curation/main.cpp:72-201) as one coroutine over the shared cocone core, with the
// call's own context in place of the legacy globals:
//   - the triangulation, the Voronoi vertices and Tight Cocone (../cocone/cocone.h,
//     triangulate.h), which the legacy init.cpp and tcocone.cpp are copies of;
//   - smax.cpp's compute_smax with club_segment, the merge-ratio clubbing (smax.cpp:139-170), and
//     handle.cpp's detect_handle, from the stable manifolds PocketTunnel shares
//     (../cocone/stable_manifolds.h);
//   - curat.cpp's curate_tr, here;
//   - op.cpp's write_smax_to_geom, extract_surface (tight_cocone_stages.h) on the facets between
//     inside and outside cells.
// The legacy files' other code (the BCC volume curation, the medial axis, Robust Cocone, the mesh
// alignment and normals) was never on curate()'s path to its result, and stays behind.

#include "../cocone/stable_manifolds.h"
#include "../cocone/tight_cocone_stages.h"
#include "surface_curation_marked.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cvc/geometry/surface_curation.h>
#include <cvc/geometry/surface_curation_params.h>
#include <optional>

namespace cvc {

const char *to_string(curation_feature_kind k) {
  switch (k) {
  case curation_feature_kind::void_:
    return "void";
  case curation_feature_kind::pocket:
    return "pocket";
  case curation_feature_kind::tunnel:
    return "tunnel";
  }
  return "?";
}

namespace {

std::string fmt_count(const char *what, std::size_t n) {
  char buf[256];
  std::snprintf(buf, sizeof buf, what, n);
  return buf;
}

} // namespace

// The per-call context of §1.3: what the legacy curate() kept in its locals and globals, and the
// coroutine that runs it.
struct surface_curation_stepper::impl : cocone::stage_progress {
  std::vector<std::array<double, 3>> points;
  std::optional<geometry> source; // the geometry to read the points from, until they are read
  surface_curation_params params;
  std::optional<cocone::marking> given; // Tight Cocone's marking, for the legacy A/B

  std::atomic<bool> cancel{false};
  bool finished = false, failed = false;
  std::exception_ptr error;

  // the context
  cocone::Triangulation triang;
  cocone::diagnostics diag;
  cocone::cluster_set cl;
  cocone::cluster_table clusters; // the outside clusters, their volumes and order
  cocone::surface_counts surf;
  // extract_surface's map from points to the input: empty, the two are the same. A member, as a
  // coroutine keeps its reference parameters past the call.
  std::vector<std::size_t> input_of_point;
  std::size_t duplicates = 0;
  surface_curation_result result;

  cocone::step_task task;

  cocone::step_task run();
  cocone::step_task curate();
};

// ---------------------------------------------------------
// curate_tr (curat.cpp)
// -----------------------
// Every outside cluster as a feature, by its mouths; the largest `tunnels` tunnels and voids and
// the largest `pockets` pockets kept, and the cells of every other moved inside. A unit is a cell.
// ---------------------------------------------------------
cocone::step_task surface_curation_stepper::impl::curate() {
  using namespace cvc::cocone;
  surface_curation_result &r = result;
  const std::vector<int> &sorted = clusters.sorted;
  std::vector<char> fill(triang.num_cells(), 0); // by cluster root
  int tunnels_kept = 0, pockets_kept = 0;
  r.features.reserve(sorted.size());
  for (std::size_t k = 0; k < sorted.size(); ++k) {
    const std::size_t p = std::size_t(sorted[k]);
    const int root = clusters.roots[p];
    curation_feature f;
    f.mouths = cl.mouth_cnt[std::size_t(root)];
    f.kind = f.mouths < 1   ? curation_feature_kind::void_
             : f.mouths > 1 ? curation_feature_kind::tunnel
                            : curation_feature_kind::pocket;
    f.volume = clusters.volume[p];
    f.cells = clusters.cells[p];
    f.maxima = std::size_t(cl.maxima[std::size_t(root)]);
    (f.kind == curation_feature_kind::void_    ? r.voids
     : f.kind == curation_feature_kind::tunnel ? r.tunnels
                                               : r.pockets)++;
    if (f.kind == curation_feature_kind::pocket)
      f.kept = ++pockets_kept <= params.pockets;
    else
      f.kept = ++tunnels_kept <= params.tunnels;
    if (!f.kept) {
      fill[std::size_t(root)] = 1;
      ++r.filled;
    }
    r.features.push_back(f);
  }

  for (FCI cit = triang.finite_cells_begin(); cit != triang.finite_cells_end(); cit++) {
    SK_UNIT;
    if (!cit->outside) {
      ++r.inside_cells;
      continue;
    }
    if (!fill[std::size_t(cl.find(cit->id))])
      continue;
    cit->outside = false;
    ++r.filled_cells;
  }
  // A filled cluster's inside cells (its maxima's flow can cross the surface) were inside already.
}

cocone::step_task surface_curation_stepper::impl::run() {
  using namespace cvc::cocone;
  // ---- the input and the parameters ----
  {
    const std::vector<std::string> problems = params_validate(params);
    if (!problems.empty()) {
      std::string m = "surface_curation: invalid parameters: ";
      for (std::size_t i = 0; i < problems.size(); ++i)
        m += (i ? "; " : "") + problems[i];
      throw surface_curation_error(m);
    }
  }
  if (!tet_complex_available())
    throw surface_curation_error("surface_curation: libcvc was built without Shewchuk's "
                                 "predicates (CVC_WITH_SHEWCHUK), which the triangulation needs");
  if (source) {
    const geometry::points_t &gp = source->const_points();
    points.reserve(gp.size());
    for (std::size_t i = 0; i < gp.size(); ++i) {
      points.push_back({gp[i][0], gp[i][1], gp[i][2]});
      if (i % 1024 == 1023)
        SK_UNIT;
    }
    source.reset();
  }
  const surface_curation_params &P = params;
  result.points = points.size();

  // ---- 1. the Delaunay triangulation ----
  SK_RUN(triangulate<surface_curation_error>(std::exchange(points, {}), "surface_curation", triang,
                                             *this, 0.0, 0.25, duplicates));
  double at = 0.27;
  const std::size_t C = triang.num_cells(), V = triang.number_of_vertices();

  // ---- the attributes, the Voronoi vertices and the cell radii ----
  stage("voronoi", at, at + 0.05, C + V);
  SK_RUN(initialize(triang));
  SK_RUN(compute_voronoi_vertex_and_cell_radius(triang, diag));
  at += 0.05;

  // ---- 2. Tight Cocone ----
  stage("tight cocone", at, at + 0.30, 16 * C);
  if (given) {
    std::size_t unmatched = 0;
    SK_RUN(apply_marking(triang, *given, unmatched));
    if (unmatched)
      throw surface_curation_error("surface_curation: the given marking names " +
                                   std::to_string(unmatched) +
                                   " cells or facets that are not in the triangulation");
  } else {
    SK_RUN(tcocone(P.cocone_phi, P.sharp_phi, P.flat_phi, P.flatness_ratio, triang));
  }
  at += 0.30;

  // ---- 3. S_max: the maxima's stable manifolds, merged by the merge ratio (compute_smax) ----
  stage("maxima", at, at + 0.10, 2 * C);
  SK_RUN(reset_clusters(triang, cl));
  SK_RUN(grow_maxima(triang, cl, side::both, false, grow_rules{}));
  at += 0.10;
  stage("merging", at, at + 0.05, C);
  SK_RUN(club_segment(triang, cl, P.merge_ratio, side::outside));
  at += 0.05;
  stage("volumes", at, at + 0.03, C);
  SK_RUN(cluster_volumes(triang, cl, side::outside, clusters));
  at += 0.03;
  stage("sorting", at, at + 0.02, clusters.roots.size() / 16 + 1);
  SK_RUN(sort_clusters(clusters));
  at += 0.02;

  // ---- 4. the mouths ----
  stage("mouths", at, at + 0.08, 3 * C);
  SK_RUN(detect_handle(triang, cl));
  at += 0.08;

  // ---- 5. curation ----
  stage("curation", at, at + 0.03, C);
  SK_RUN(curate());
  at += 0.03;

  // ---- 6. the surface ----
  stage("surface", at, 1.0, 2 * C + triang.complex().points().size());
  SK_RUN(extract_surface(triang, input_of_point, result.surface, result.point_index, surf,
                         surface_facets::sides));

  surface_curation_result &r = result;
  r.duplicates = duplicates;
  r.cells = triang.num_finite_cells();
  triang.reset(tet_complex{}); // the result holds everything

  // Warnings: what the legacy code wrote to the console or did silently.
  auto warn = [&](std::size_t n, const char *what) {
    if (n)
      r.warnings.push_back(fmt_count(what, n));
  };
  warn(r.duplicates, "%zu duplicate points were merged");
  warn(diag.dirty_cells, "%zu cells' circumcentres or radii were not finite (approximated by a "
                         "facet's circumcentre)");
  const std::size_t distinct = r.points - r.duplicates;
  if (r.surface.num_tris() == 0)
    r.warnings.push_back("the curated surface is empty");
  else
    warn(distinct - std::min(distinct, r.point_index.size()),
         "%zu points are on no surface triangle");
}

surface_curation_stepper::surface_curation_stepper(std::vector<std::array<double, 3>> points,
                                                   surface_curation_params params)
    : _impl(std::make_unique<impl>()) {
  _impl->points = std::move(points);
  _impl->params = params;
}

surface_curation_stepper::surface_curation_stepper(const geometry &surface,
                                                   surface_curation_params params)
    : _impl(std::make_unique<impl>()) {
  _impl->source.emplace(surface); // shares the arrays; the points are read in the first step
  _impl->params = params;
}

surface_curation_stepper::~surface_curation_stepper() = default;
surface_curation_stepper::surface_curation_stepper(surface_curation_stepper &&) noexcept = default;
surface_curation_stepper &
surface_curation_stepper::operator=(surface_curation_stepper &&) noexcept = default;

bool surface_curation_stepper::step(std::size_t budget) {
  if (!_impl)
    return true;
  impl &m = *_impl;
  if (m.failed) {
    if (m.cancel.load(std::memory_order_acquire))
      return true;
    std::rethrow_exception(m.error);
  }
  if (m.finished)
    return true;
  try {
    if (!m.task)
      m.task = m.run();
    for (std::size_t n = 0; budget == 0 || n < budget; ++n) {
      if (m.cancel.load(std::memory_order_acquire))
        break;
      if (m.task.resume()) {
        m.finished = true;
        m.phase_name = "done";
        m.prog = 1.0;
        m.task = cocone::step_task();
        return true;
      }
      if (++m.stage_units % 64 == 0)
        m.note_progress(double(m.stage_units) / double(m.stage_estimate));
    }
    if (m.cancel.load(std::memory_order_acquire)) {
      m.error = std::make_exception_ptr(surface_curation_error("surface_curation: cancelled"));
      m.failed = true;
      m.phase_name = "failed";
      m.task = cocone::step_task(); // frees every frame, the triangulation and the clusters
      m.triang.reset(tet_complex{});
      return true;
    }
    return false;
  } catch (...) {
    m.error = std::current_exception();
    m.failed = true;
    m.phase_name = "failed";
    m.task = cocone::step_task();
    throw;
  }
}

bool surface_curation_stepper::done() const { return !_impl || _impl->finished || _impl->failed; }
const char *surface_curation_stepper::phase() const { return _impl ? _impl->phase_name : "done"; }
double surface_curation_stepper::progress() const { return _impl ? _impl->prog : 1.0; }

std::string surface_curation_stepper::status() const {
  if (!_impl)
    return "done";
  if (_impl->failed) {
    try {
      std::rethrow_exception(_impl->error);
    } catch (const std::exception &e) {
      return std::string("failed: ") + e.what();
    } catch (...) {
      return "failed";
    }
  }
  if (_impl->finished) {
    char buf[160];
    std::snprintf(buf, sizeof buf, "done: %zu triangles, %d of %zu features filled",
                  _impl->result.surface.num_tris(), _impl->result.filled,
                  _impl->result.features.size());
    return buf;
  }
  char buf[96];
  std::snprintf(buf, sizeof buf, "%s %d%%", _impl->phase_name, int(_impl->prog * 100));
  return buf;
}

void surface_curation_stepper::cancel() {
  if (_impl)
    _impl->cancel.store(true, std::memory_order_release);
}

surface_curation_result surface_curation_stepper::take() {
  if (_impl && _impl->failed)
    std::rethrow_exception(_impl->error);
  if (!_impl || !_impl->finished)
    throw surface_curation_error("surface_curation: take() before the stepper is done");
  surface_curation_result r = std::move(_impl->result);
  _impl.reset();
  return r;
}

surface_curation_result surface_curation(const std::vector<std::array<double, 3>> &points,
                                         const surface_curation_params &params) {
  surface_curation_stepper s(points, params);
  s.step(0);
  return s.take();
}

surface_curation_result surface_curation(const geometry &surface,
                                         const surface_curation_params &params) {
  surface_curation_stepper s(surface, params);
  s.step(0);
  return s.take();
}

struct surface_curation_stepper_access {
  static void give(surface_curation_stepper &s, cocone::marking m) {
    s._impl->given.emplace(std::move(m));
  }
};

surface_curation_result
surface_curation_detail::surface_curation_marked(const std::vector<std::array<double, 3>> &points,
                                                 const surface_curation_params &params,
                                                 cocone::marking given) {
  surface_curation_stepper s(points, params);
  surface_curation_stepper_access::give(s, std::move(given));
  s.step(0);
  return s.take();
}

std::unique_ptr<result_job<surface_curation_result>>
surface_curation_job(std::vector<std::array<double, 3>> points, surface_curation_params params) {
  return make_result_job(std::make_unique<surface_curation_stepper>(std::move(points), params));
}

std::unique_ptr<result_job<surface_curation_result>>
surface_curation_job(const geometry &surface, surface_curation_params params) {
  return make_result_job(std::make_unique<surface_curation_stepper>(surface, params));
}

} // namespace cvc
