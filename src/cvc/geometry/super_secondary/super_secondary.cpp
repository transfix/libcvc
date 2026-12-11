/*
  Copyright 2002-2008, 2026 The University of Texas at Austin

        Authors: Samrat Goswami <samrat@ices.utexas.edu> (SuperSecondaryStructures)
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

// cvc::super_secondary_structures and super_secondary_stepper (cvc/geometry/super_secondary.h):
// SuperSecondaryStructures' surfaceReconstruction(const cvcgeom_t &, const Parameters &)
// (src/SuperSecondaryStructures/supersecondary_structures.cpp:194-362) as one coroutine over the
// shared cocone core, with the call's own context in place of the legacy globals:
//   - Robust Cocone, the triangulation and Tight Cocone (../cocone/tight_cocone_stages.h), which
//     the legacy rcocone.cpp, init.cpp and tcocone.cpp are copies of;
//   - smax.cpp's compute_smax: the inside maxima by radius, grow_maximum up to the surface, and
//     club_segment, from the stable manifolds PocketTunnel and Curation share
//     (../cocone/stable_manifolds.h);
//   - op.cpp's write_wt (the surface, extract_surface) and write_smax (the segments), here.
// medax.cpp's medial axis (its call commented out), segment.cpp.unused and main.cpp.unused were
// never on surfaceReconstruction's path, and stay behind; so does the volume entry
// (surfaceReconstruction(const Volume &), "don't use this one!").

#include "../cocone/stable_manifolds.h"
#include "../cocone/tight_cocone_stages.h"
#include "super_secondary_marked.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cvc/geometry/super_secondary.h>
#include <cvc/geometry/super_secondary_params.h>
#include <optional>

namespace cvc {

namespace {

std::string fmt_count(const char *what, std::size_t n) {
  char buf[256];
  std::snprintf(buf, sizeof buf, what, n);
  return buf;
}

// The k-th segment's colour: hues a golden ratio apart, so neighbours in size differ, bright and
// saturated enough to read on a dark or light background.
geometry::color_t segment_color(std::size_t k) {
  const double h = std::fmod(0.12 + 0.6180339887498949 * double(k), 1.0) * 6.0;
  const double s = 0.65, v = 0.95, c = v * s;
  const double x = c * (1.0 - std::fabs(std::fmod(h, 2.0) - 1.0)), m = v - c;
  double r = 0, g = 0, b = 0;
  switch (int(h)) {
  case 0:
    r = c, g = x;
    break;
  case 1:
    r = x, g = c;
    break;
  case 2:
    g = c, b = x;
    break;
  case 3:
    g = x, b = c;
    break;
  case 4:
    r = x, b = c;
    break;
  default:
    r = c, b = x;
    break;
  }
  return geometry::color_t{{r + m, g + m, b + m}};
}

} // namespace

// The per-call context of §1.3: what the legacy surfaceReconstruction() kept in its locals and
// globals, and the coroutine that runs it.
struct super_secondary_stepper::impl : cocone::stage_progress {
  std::vector<std::array<double, 3>> points;
  std::optional<geometry> source; // the geometry to read the points from, until they are read
  super_secondary_params params;
  std::optional<cocone::marking> given; // Tight Cocone's marking, for the legacy A/B

  std::atomic<bool> cancel{false};
  bool finished = false, failed = false;
  std::exception_ptr error;

  // the context
  cocone::Triangulation triang;
  cocone::diagnostics diag;
  cocone::front_counts front;
  cocone::cluster_set cl;
  cocone::cluster_table clusters; // the inside clusters, their volumes and order
  cocone::surface_counts surf;
  super_secondary_result result;

  cocone::step_task task;

  cocone::step_task run();
  cocone::step_task segments();
};

// ---------------------------------------------------------
// write_smax (op.cpp)
// ---------------------
// Every segment, the largest first, and the largest `segments` as their boundary facets: the
// finite facets between two clusters one of which is the segment, each facing away from the
// segment's cell. A unit is a facet or a point.
// ---------------------------------------------------------
cocone::step_task super_secondary_stepper::impl::segments() {
  using namespace cvc::cocone;
  super_secondary_result &r = result;
  const std::vector<int> &sorted = clusters.sorted;
  const std::size_t shown = std::min<std::size_t>(sorted.size(), std::size_t(params.segments));
  std::vector<int> rank_of_root(triang.num_cells(), -1);
  r.features.reserve(sorted.size());
  for (std::size_t k = 0; k < sorted.size(); ++k) {
    const std::size_t p = std::size_t(sorted[k]);
    const int root = clusters.roots[p];
    super_secondary_segment f;
    f.volume = clusters.volume[p];
    f.cells = clusters.cells[p];
    f.maxima = std::size_t(cl.maxima[std::size_t(root)]);
    if (k < shown) {
      f.shown = int(k);
      f.color = segment_color(k);
      rank_of_root[std::size_t(root)] = int(k);
    }
    r.segmented_cells += f.cells;
    r.features.push_back(f);
  }

  // The shown segments' facets, a list per segment in facet order.
  std::vector<std::vector<std::array<int, 3>>> facets(shown);
  for (FFI fit = triang.finite_facets_begin(); fit != triang.finite_facets_end(); fit++) {
    SK_UNIT;
    Cell_handle c[2] = {(*fit).first, (*fit).first->neighbor((*fit).second)};
    const int id[2] = {(*fit).second, c[1]->index(c[0])};
    const int root[2] = {cl.find(c[0]->id), cl.find(c[1]->id)};
    if (root[0] == root[1])
      continue;
    for (int s = 0; s < 2; ++s) {
      const int rank = rank_of_root[std::size_t(root[s])];
      if (rank < 0)
        continue;
      Vertex_handle fv[3] = {c[s]->vertex((id[s] + 1) % 4), c[s]->vertex((id[s] + 2) % 4),
                             c[s]->vertex((id[s] + 3) % 4)};
      // point the facet away from the segment's cell.
      const bool positive = cg::orientation(fv[0]->point(), fv[1]->point(), fv[2]->point(),
                                            c[s]->vertex(id[s])->point()) == cg::POSITIVE;
      facets[std::size_t(rank)].push_back(
          {fv[0]->tc, positive ? fv[2]->tc : fv[1]->tc, positive ? fv[1]->tc : fv[2]->tc});
    }
  }

  // Each as a geometry over the points it uses, in point order, every point in its colour.
  const tet_complex &tc = triang.complex();
  const std::size_t n = tc.points().size();
  std::vector<int> used(n, -1);
  r.segments.resize(shown);
  r.segment_point_index.resize(shown);
  for (std::size_t k = 0; k < shown; ++k) {
    for (const std::array<int, 3> &t : facets[k])
      for (int v : t)
        used[std::size_t(v)] = 0;
    geometry &g = r.segments[k];
    std::vector<std::size_t> &index = r.segment_point_index[k];
    const geometry::color_t color = r.features[k].color;
    for (std::size_t i = 0; i < n; ++i) {
      if (i % 64 == 63)
        SK_UNIT;
      if (used[i] < 0)
        continue;
      used[i] = int(g.points().size());
      const tet_complex::point &p = tc.points()[i];
      g.points().push_back(geometry::point_t{{p[0], p[1], p[2]}});
      g.colors().push_back(color);
      index.push_back(front.input_of_point.empty() ? i : front.input_of_point[i]);
    }
    g.tris().reserve(facets[k].size());
    for (const std::array<int, 3> &t : facets[k])
      g.tris().push_back(geometry::tri_t{{geometry::index_t(used[std::size_t(t[0])]),
                                          geometry::index_t(used[std::size_t(t[1])]),
                                          geometry::index_t(used[std::size_t(t[2])])}});
    for (const std::array<int, 3> &t : facets[k])
      for (int v : t)
        used[std::size_t(v)] = -1;
  }
}

cocone::step_task super_secondary_stepper::impl::run() {
  using namespace cvc::cocone;
  // ---- the input and the parameters ----
  {
    const std::vector<std::string> problems = params_validate(params);
    if (!problems.empty()) {
      std::string m = "super_secondary_structures: invalid parameters: ";
      for (std::size_t i = 0; i < problems.size(); ++i)
        m += (i ? "; " : "") + problems[i];
      throw super_secondary_error(m);
    }
  }
  if (!tet_complex_available())
    throw super_secondary_error("super_secondary_structures: libcvc was built without "
                                "Shewchuk's predicates (CVC_WITH_SHEWCHUK), which the "
                                "triangulation needs");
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
  const super_secondary_params &P = params;
  result.points = points.size();

  // ---- 1-3. Robust Cocone (optional), the triangulation and Tight Cocone's marking ----
  const char *who = "super_secondary_structures";
  if (given) {
    if (P.robust)
      throw super_secondary_error(std::string(who) +
                                  ": a given marking is for the points as they are, not robust");
    SK_RUN(triangulate<super_secondary_error>(std::exchange(points, {}), who, triang, *this, 0.0,
                                              0.25, front.duplicates));
    const std::size_t C = triang.num_cells(), V = triang.number_of_vertices();
    stage("voronoi", 0.27, 0.32, C + V);
    SK_RUN(initialize(triang));
    SK_RUN(compute_voronoi_vertex_and_cell_radius(triang, diag));
    stage("tight cocone", 0.32, 0.62, 16 * C);
    std::size_t unmatched = 0;
    SK_RUN(apply_marking(triang, *given, unmatched));
    if (unmatched)
      throw super_secondary_error(std::string(who) + ": the given marking names " +
                                  std::to_string(unmatched) +
                                  " cells or facets that are not in the triangulation");
  } else {
    tight_cocone_params tp;
    tp.robust = P.robust;
    tp.big_ball_ratio = P.big_ball_ratio;
    tp.theta_if = P.theta_if;
    tp.theta_ff = P.theta_ff;
    tp.cocone_phi = P.cocone_phi;
    tp.sharp_phi = P.sharp_phi;
    tp.flat_phi = P.flat_phi;
    tp.flatness_ratio = P.flatness_ratio;
    SK_RUN(tight_cocone_front<super_secondary_error>(std::exchange(points, {}), tp, who, triang,
                                                     diag, *this, 0.0, 0.62, front));
  }
  double at = 0.62;
  const std::size_t C = triang.num_cells();

  // ---- 4. S_max: the inside maxima's stable manifolds, merged by the merge ratio ----
  stage("maxima", at, at + 0.12, 2 * C);
  SK_RUN(reset_clusters(triang, cl));
  grow_rules rules;
  rules.stop_at_surface = true;
  rules.skip_outflowing_source = false;
  SK_RUN(grow_maxima(triang, cl, side::inside, true, rules));
  at += 0.12;
  stage("merging", at, at + 0.05, C);
  SK_RUN(club_segment(triang, cl, P.merge_ratio * P.merge_ratio, side::inside));
  at += 0.05;
  stage("volumes", at, at + 0.03, C);
  SK_RUN(cluster_volumes(triang, cl, side::inside, clusters));
  at += 0.03;
  stage("sorting", at, at + 0.02, clusters.roots.size() / 16 + 1);
  SK_RUN(sort_clusters(clusters));
  at += 0.02;

  // ---- 5. the surface (write_wt) and the segments (write_smax) ----
  stage("surface", at, at + 0.06, 2 * C + triang.complex().points().size());
  SK_RUN(extract_surface(triang, front.input_of_point, result.surface, result.point_index, surf));
  at += 0.06;
  stage("segments", at, 1.0, C + triang.complex().points().size());
  SK_RUN(segments());

  super_secondary_result &r = result;
  r.duplicates = front.duplicates;
  r.robust_dropped = front.robust_dropped;
  r.cells = triang.num_finite_cells();
  r.inside_cells = surf.inside_cells;
  triang.reset(tet_complex{}); // the result holds everything

  // Warnings: what the legacy code wrote to the console or did silently.
  auto warn = [&](std::size_t n, const char *what) {
    if (n)
      r.warnings.push_back(fmt_count(what, n));
  };
  warn(r.duplicates, "%zu duplicate points were merged");
  warn(r.robust_dropped, "Robust Cocone left out %zu points");
  warn(diag.dirty_cells, "%zu cells' circumcentres or radii were not finite (approximated by a "
                         "facet's circumcentre)");
  warn(surf.one_sided, "%zu surface facets have the same side of the surface on both sides");
  if (r.surface.num_tris() == 0)
    r.warnings.push_back("Tight Cocone found no surface");
  if (r.features.size() < std::size_t(P.segments))
    r.warnings.push_back("found " + std::to_string(r.features.size()) +
                         " segments, fewer than the " + std::to_string(P.segments) + " asked for");
}

super_secondary_stepper::super_secondary_stepper(std::vector<std::array<double, 3>> points,
                                                 super_secondary_params params)
    : _impl(std::make_unique<impl>()) {
  _impl->points = std::move(points);
  _impl->params = params;
}

super_secondary_stepper::super_secondary_stepper(const geometry &points_or_mesh,
                                                 super_secondary_params params)
    : _impl(std::make_unique<impl>()) {
  _impl->source.emplace(points_or_mesh); // shares the arrays; the points are read in the first step
  _impl->params = params;
}

super_secondary_stepper::~super_secondary_stepper() = default;
super_secondary_stepper::super_secondary_stepper(super_secondary_stepper &&) noexcept = default;
super_secondary_stepper &
super_secondary_stepper::operator=(super_secondary_stepper &&) noexcept = default;

bool super_secondary_stepper::step(std::size_t budget) {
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
      m.error =
          std::make_exception_ptr(super_secondary_error("super_secondary_structures: cancelled"));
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

bool super_secondary_stepper::done() const { return !_impl || _impl->finished || _impl->failed; }
const char *super_secondary_stepper::phase() const { return _impl ? _impl->phase_name : "done"; }
double super_secondary_stepper::progress() const { return _impl ? _impl->prog : 1.0; }

std::string super_secondary_stepper::status() const {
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
    std::snprintf(buf, sizeof buf, "done: %zu segments (%zu shown), %zu surface triangles",
                  _impl->result.features.size(), _impl->result.segments.size(),
                  _impl->result.surface.num_tris());
    return buf;
  }
  char buf[96];
  std::snprintf(buf, sizeof buf, "%s %d%%", _impl->phase_name, int(_impl->prog * 100));
  return buf;
}

void super_secondary_stepper::cancel() {
  if (_impl)
    _impl->cancel.store(true, std::memory_order_release);
}

super_secondary_result super_secondary_stepper::take() {
  if (_impl && _impl->failed)
    std::rethrow_exception(_impl->error);
  if (!_impl || !_impl->finished)
    throw super_secondary_error("super_secondary_structures: take() before the stepper is done");
  super_secondary_result r = std::move(_impl->result);
  _impl.reset();
  return r;
}

super_secondary_result super_secondary_structures(const std::vector<std::array<double, 3>> &points,
                                                  const super_secondary_params &params) {
  super_secondary_stepper s(points, params);
  s.step(0);
  return s.take();
}

super_secondary_result super_secondary_structures(const geometry &points_or_mesh,
                                                  const super_secondary_params &params) {
  super_secondary_stepper s(points_or_mesh, params);
  s.step(0);
  return s.take();
}

struct super_secondary_stepper_access {
  static void give(super_secondary_stepper &s, cocone::marking m) {
    s._impl->given.emplace(std::move(m));
  }
};

super_secondary_result
super_secondary_detail::super_secondary_marked(const std::vector<std::array<double, 3>> &points,
                                               const super_secondary_params &params,
                                               cocone::marking given) {
  super_secondary_stepper s(points, params);
  super_secondary_stepper_access::give(s, std::move(given));
  s.step(0);
  return s.take();
}

std::unique_ptr<result_job<super_secondary_result>>
super_secondary_job(std::vector<std::array<double, 3>> points, super_secondary_params params) {
  return make_result_job(std::make_unique<super_secondary_stepper>(std::move(points), params));
}

std::unique_ptr<result_job<super_secondary_result>>
super_secondary_job(const geometry &points_or_mesh, super_secondary_params params) {
  return make_result_job(std::make_unique<super_secondary_stepper>(points_or_mesh, params));
}

} // namespace cvc
