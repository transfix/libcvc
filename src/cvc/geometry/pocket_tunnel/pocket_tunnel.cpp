/*
  Copyright 2008, 2026 The University of Texas at Austin

        Authors: Samrat Goswami <samrat@ices.utexas.edu> (PocketTunnel)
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

// cvc::pocket_tunnel and pocket_tunnel_stepper (cvc/geometry/pocket_tunnel.h): PocketTunnel's
// pocket_tunnel_fromsurf() as one coroutine over the shared cocone core (../cocone/cocone.h), with
// its stages from the legacy files:
//   - smax.cpp: compute_smax, grow_maximum, club_contiguous_segment, the cluster volumes and their
//     sort, and handle.cpp's detect_handle (the mouths), which surface curation and super-secondary
//     structures share (../cocone/stable_manifolds.h);
//   - op.cpp: convert_pocket_tunnel_to_rawc_geometry, the output.
// The legacy init.cpp, tcocone.cpp and the hfn_util.cpp predicates it uses (is_maxima,
// is_outflow) are the cocone core's; its robust_cc.cpp and rcocone.cpp were never called by
// pocket_tunnel_fromsurf (its Robust Cocone constants were unused), so they stay out.
//
// What changed on the way in (stable_manifolds.cpp lists the clusters' and the sort's changes):
//   - the output scanned every facet once for each feature shown; here once in all;
//   - a facet faces away from its cluster's cell by an exact orientation test, where the legacy
//     compared a determinant in doubles with 0;
//   - progress went to stderr and debug files to debug_output/; here a stepper's phase and
//     progress, and warnings;
//   - the legacy read the points as floats; here they stay doubles.

#include "../cocone/cocone.h"
#include "../cocone/stable_manifolds.h"
#include "../cocone/tight_cocone_stages.h"
#include "pocket_tunnel_marked.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cvc/geometry/pocket_tunnel.h>
#include <cvc/geometry/pocket_tunnel_params.h>
#include <optional>

namespace cvc {

const char *to_string(pocket_kind k) {
  switch (k) {
  case pocket_kind::void_:
    return "void";
  case pocket_kind::pocket:
    return "pocket";
  case pocket_kind::tunnel:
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

// The legacy colours (op.cpp), as codes, and their RGB.
enum colour_code : std::uint8_t { COL_WHITE, COL_YELLOW, COL_RED, COL_PURPLE, COL_BLUE, COL_GREEN };
geometry::color_t rgb(std::uint8_t c) {
  switch (c) {
  case COL_YELLOW:
    return geometry::color_t{{1.0, 1.0, 0.0}};
  case COL_RED:
    return geometry::color_t{{1.0, 0.0, 0.0}};
  case COL_PURPLE:
    return geometry::color_t{{1.0, 0.0, 1.0}};
  case COL_BLUE:
    return geometry::color_t{{0.0, 0.0, 1.0}};
  case COL_GREEN:
    return geometry::color_t{{0.0, 1.0, 0.0}};
  default:
    return geometry::color_t{{1.0, 1.0, 1.0}};
  }
}

} // namespace

// The per-call context of §1.3: what the legacy pocket_tunnel_fromsurf() kept in its locals, and
// the coroutine that runs it.
struct pocket_tunnel_stepper::impl : cocone::stage_progress {
  std::vector<std::array<double, 3>> points;
  std::optional<geometry> source; // the geometry to read the points from, until they are read
  pocket_tunnel_params params;
  std::optional<pocket_tunnel_detail::marking> given; // Tight Cocone's marking, for the legacy A/B

  std::atomic<bool> cancel{false};
  bool finished = false, failed = false;
  std::exception_ptr error;

  // the context
  cocone::Triangulation triang;
  cocone::diagnostics diag;
  cocone::cluster_set cl;
  cocone::cluster_table clusters; // the outside clusters, their volumes and order
  std::size_t duplicates = 0;
  pocket_tunnels result;

  cocone::step_task task;

  cocone::step_task run();
  cocone::step_task output();
};

cocone::step_task pocket_tunnel_stepper::impl::run() {
  using namespace cvc::cocone;
  // ---- the input and the parameters ----
  {
    const std::vector<std::string> problems = params_validate(params);
    if (!problems.empty()) {
      std::string m = "pocket_tunnel: invalid parameters: ";
      for (std::size_t i = 0; i < problems.size(); ++i)
        m += (i ? "; " : "") + problems[i];
      throw pocket_tunnel_error(m);
    }
  }
  if (!tet_complex_available())
    throw pocket_tunnel_error("pocket_tunnel: libcvc was built without Shewchuk's predicates "
                              "(CVC_WITH_SHEWCHUK), which the triangulation needs");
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
  const pocket_tunnel_params &P = params;

  // ---- 1. the Delaunay triangulation ----
  SK_RUN(triangulate<pocket_tunnel_error>(std::exchange(points, {}), "pocket_tunnel", triang, *this,
                                          0.0, 0.25, duplicates));
  double at = 0.27;
  const std::size_t C = triang.num_cells(), V = triang.number_of_vertices();

  // ---- the attributes, the Voronoi vertices and the cell radii ----
  stage("voronoi", at, at + 0.05, C + V);
  SK_RUN(initialize(triang));
  SK_RUN(compute_voronoi_vertex_and_cell_radius(triang, diag));
  at += 0.05;

  // ---- 2. Tight Cocone ----
  stage("tight cocone", at, at + 0.35, 16 * C);
  if (given) {
    std::size_t unmatched = 0;
    SK_RUN(apply_marking(triang, *given, unmatched));
    if (unmatched)
      throw pocket_tunnel_error("pocket_tunnel: the given marking names " +
                                std::to_string(unmatched) +
                                " cells or facets that are not in the triangulation");
  } else
    SK_RUN(tcocone(P.cocone_phi, P.sharp_phi, P.flat_phi, P.flatness_ratio, triang));
  at += 0.35;

  // ---- 3. S_max: the maxima's stable manifolds (compute_smax) ----
  stage("maxima", at, at + 0.10, 2 * C);
  SK_RUN(reset_clusters(triang, cl));
  SK_RUN(grow_maxima(triang, cl, side::both, false, grow_rules{}));
  at += 0.10;
  stage("merging", at, at + 0.05, 2 * C);
  SK_RUN(club_contiguous_segment(triang, cl));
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

  // ---- 5. the output ----
  stage("output", at, 1.0, 2 * C + triang.complex().num_points());
  SK_RUN(output());
}

// convert_pocket_tunnel_to_rawc_geometry (op.cpp): the features, and the shown ones' facets.
cocone::step_task pocket_tunnel_stepper::impl::output() {
  using namespace cvc::cocone;
  pocket_tunnels &r = result;
  const tet_complex &tc = triang.complex();
  r.points = tc.num_vertices();

  // Every outside cluster, the largest first, with its kind.
  std::vector<int> rank_of_root(triang.num_cells(), -1); // shown rank, by cluster root
  const std::vector<int> &sorted = clusters.sorted;
  r.features.reserve(sorted.size());
  for (std::size_t k = 0; k < sorted.size(); ++k) {
    const std::size_t p = std::size_t(sorted[k]);
    const int root = clusters.roots[p];
    pocket_feature f;
    f.mouths = cl.mouth_cnt[std::size_t(root)];
    f.kind = f.mouths < 1   ? pocket_kind::void_
             : f.mouths > 1 ? pocket_kind::tunnel
                            : pocket_kind::pocket;
    f.volume = clusters.volume[p];
    f.cells = clusters.cells[p];
    f.maxima = std::size_t(cl.maxima[std::size_t(root)]);
    (f.kind == pocket_kind::void_    ? r.voids
     : f.kind == pocket_kind::tunnel ? r.tunnels
                                     : r.pockets)++;
    r.features.push_back(f);
  }
  // Shown: the largest tunnels and voids, then the largest pockets.
  std::vector<int> shown; // feature indices, in rank order
  for (int pass = 0; pass < 2; ++pass) {
    const int want = pass == 0 ? params.tunnels : params.pockets;
    int got = 0;
    for (std::size_t k = 0; k < r.features.size() && got < want; ++k) {
      const bool is_pocket = r.features[k].kind == pocket_kind::pocket;
      if (is_pocket != (pass == 1))
        continue;
      r.features[k].shown = int(shown.size());
      shown.push_back(int(k));
      ++got;
    }
  }
  for (std::size_t k = 0; k < sorted.size(); ++k)
    if (r.features[k].shown >= 0)
      rank_of_root[std::size_t(clusters.roots[std::size_t(sorted[k])])] = r.features[k].shown;

  // The shown features' boundary facets, a list per feature in facet order, each facing away
  // from the feature's cell.
  struct facet_out {
    int v[3];
    bool on_surface;
  };
  std::vector<std::vector<facet_out>> facets(shown.size());
  for (FFI fit = triang.finite_facets_begin(); fit != triang.finite_facets_end(); fit++) {
    SK_UNIT;
    Cell_handle c[2] = {(*fit).first, (*fit).first->neighbor((*fit).second)};
    int id[2] = {c[0]->index(c[1]), c[1]->index(c[0])};
    const int root[2] = {cl.find(c[0]->id), cl.find(c[1]->id)};
    if (root[0] == root[1])
      continue;
    for (int s = 0; s < 2; ++s) {
      const int rank = rank_of_root[std::size_t(root[s])];
      if (rank < 0)
        continue;
      Cell_handle temp_c = c[s];
      const int temp_id = id[s];
      Vertex_handle fv[3] = {temp_c->vertex((temp_id + 1) % 4), temp_c->vertex((temp_id + 2) % 4),
                             temp_c->vertex((temp_id + 3) % 4)};
      facet_out o;
      // point the facet away from the cell which is in this cluster.
      const bool positive = cg::orientation(fv[0]->point(), fv[1]->point(), fv[2]->point(),
                                            temp_c->vertex(temp_id)->point()) == cg::POSITIVE;
      o.v[0] = fv[0]->tc;
      o.v[1] = positive ? fv[2]->tc : fv[1]->tc;
      o.v[2] = positive ? fv[1]->tc : fv[2]->tc;
      const pocket_feature &f = r.features[std::size_t(shown[std::size_t(rank)])];
      if (f.kind == pocket_kind::void_)
        o.on_surface = c[0]->cocone_flag(id[0]);
      else
        o.on_surface = cl.outside[std::size_t(c[0]->id)] != cl.outside[std::size_t(c[1]->id)];
      facets[std::size_t(rank)].push_back(o);
    }
  }

  // The colours: per feature shown, in order, its colour at each of its points (red and purple
  // win within it), then applied as the legacy library applied them: red keeps among the tunnels
  // and voids, purple among the pockets.
  const std::size_t NP = std::size_t(tc.num_points());
  std::vector<std::uint8_t> colour(NP, COL_WHITE), mine(NP, COL_WHITE);
  std::vector<int> touched;
  geometry &g = r.surface;
  for (std::size_t rank = 0; rank < shown.size(); ++rank) {
    SK_UNIT;
    const pocket_feature &f = r.features[std::size_t(shown[rank])];
    for (const facet_out &o : facets[rank]) {
      std::uint8_t c;
      switch (f.kind) {
      case pocket_kind::tunnel:
        c = o.on_surface ? COL_YELLOW : COL_RED;
        break;
      case pocket_kind::void_:
        c = o.on_surface ? COL_PURPLE : COL_BLUE;
        break;
      default:
        c = o.on_surface ? COL_GREEN : COL_PURPLE;
        break;
      }
      for (int j = 0; j < 3; ++j) {
        std::uint8_t &m = mine[std::size_t(o.v[j])];
        if (m == COL_WHITE)
          touched.push_back(o.v[j]);
        if (m == COL_WHITE || c == COL_RED || c == COL_PURPLE)
          m = c;
      }
      g.tris().push_back(geometry::tri_t{
          {geometry::index_t(o.v[0]), geometry::index_t(o.v[1]), geometry::index_t(o.v[2])}});
      r.feature_of_tri.push_back(shown[rank]);
      r.tri_on_surface.push_back(o.on_surface);
    }
    const std::uint8_t sticky = f.kind == pocket_kind::pocket ? COL_PURPLE : COL_RED;
    for (int v : touched) {
      std::uint8_t &m = mine[std::size_t(v)];
      if (colour[std::size_t(v)] != sticky)
        colour[std::size_t(v)] = m;
      m = COL_WHITE;
    }
    touched.clear();
  }

  // Every input point, a duplicate coloured as the point it repeats.
  g.points().reserve(NP);
  g.colors().reserve(NP);
  for (std::size_t i = 0; i < NP; ++i) {
    const tet_complex::point &p = tc.points()[i];
    g.points().push_back(geometry::point_t{{p[0], p[1], p[2]}});
    g.colors().push_back(rgb(colour[std::size_t(tc.duplicate_of(int(i)))]));
    if (i % 64 == 63)
      SK_UNIT;
  }

  // Warnings: what the legacy library printed.
  auto warn = [&](std::size_t n, const char *what) {
    if (n)
      r.warnings.push_back(fmt_count(what, n));
  };
  warn(duplicates, "%zu duplicate points were merged");
  warn(diag.dirty_cells, "%zu cells' circumcentres or radii were not finite (approximated by a "
                         "facet's circumcentre)");
  const int want_t = params.tunnels, want_p = params.pockets;
  if (r.tunnels + r.voids < want_t)
    r.warnings.push_back("found " + std::to_string(r.tunnels + r.voids) +
                         " tunnels and voids, fewer than the " + std::to_string(want_t) +
                         " asked for");
  if (r.pockets < want_p)
    r.warnings.push_back("found " + std::to_string(r.pockets) + " pockets, fewer than the " +
                         std::to_string(want_p) + " asked for");
}

pocket_tunnel_stepper::pocket_tunnel_stepper(std::vector<std::array<double, 3>> points,
                                             pocket_tunnel_params params)
    : _impl(std::make_unique<impl>()) {
  _impl->points = std::move(points);
  _impl->params = params;
}

pocket_tunnel_stepper::pocket_tunnel_stepper(const geometry &surface, pocket_tunnel_params params)
    : _impl(std::make_unique<impl>()) {
  _impl->source.emplace(surface); // shares the arrays; the points are read in the first step
  _impl->params = params;
}

pocket_tunnel_stepper::~pocket_tunnel_stepper() = default;
pocket_tunnel_stepper::pocket_tunnel_stepper(pocket_tunnel_stepper &&) noexcept = default;
pocket_tunnel_stepper &
pocket_tunnel_stepper::operator=(pocket_tunnel_stepper &&) noexcept = default;

bool pocket_tunnel_stepper::step(std::size_t budget) {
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
        m.triang.reset(tet_complex{});
        return true;
      }
      if (++m.stage_units % 64 == 0)
        m.note_progress(double(m.stage_units) / double(m.stage_estimate));
    }
    if (m.cancel.load(std::memory_order_acquire)) {
      m.error = std::make_exception_ptr(pocket_tunnel_error("pocket_tunnel: cancelled"));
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

bool pocket_tunnel_stepper::done() const { return !_impl || _impl->finished || _impl->failed; }
const char *pocket_tunnel_stepper::phase() const { return _impl ? _impl->phase_name : "done"; }
double pocket_tunnel_stepper::progress() const { return _impl ? _impl->prog : 1.0; }

std::string pocket_tunnel_stepper::status() const {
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
    std::snprintf(buf, sizeof buf, "done: %d pockets, %d tunnels, %d voids", _impl->result.pockets,
                  _impl->result.tunnels, _impl->result.voids);
    return buf;
  }
  char buf[96];
  std::snprintf(buf, sizeof buf, "%s %d%%", _impl->phase_name, int(_impl->prog * 100));
  return buf;
}

void pocket_tunnel_stepper::cancel() {
  if (_impl)
    _impl->cancel.store(true, std::memory_order_release);
}

pocket_tunnels pocket_tunnel_stepper::take() {
  if (_impl && _impl->failed)
    std::rethrow_exception(_impl->error);
  if (!_impl || !_impl->finished)
    throw pocket_tunnel_error("pocket_tunnel: take() before the stepper is done");
  pocket_tunnels r = std::move(_impl->result);
  _impl.reset();
  return r;
}

pocket_tunnels pocket_tunnel(const std::vector<std::array<double, 3>> &points,
                             const pocket_tunnel_params &params) {
  pocket_tunnel_stepper s(points, params);
  s.step(0);
  return s.take();
}

pocket_tunnels pocket_tunnel(const geometry &surface, const pocket_tunnel_params &params) {
  pocket_tunnel_stepper s(surface, params);
  s.step(0);
  return s.take();
}

struct pocket_tunnel_stepper_access {
  static void give(pocket_tunnel_stepper &s, pocket_tunnel_detail::marking m) {
    s._impl->given.emplace(std::move(m));
  }
};

pocket_tunnels
pocket_tunnel_detail::pocket_tunnel_marked(const std::vector<std::array<double, 3>> &points,
                                           const pocket_tunnel_params &params, marking given) {
  pocket_tunnel_stepper s(points, params);
  pocket_tunnel_stepper_access::give(s, std::move(given));
  s.step(0);
  return s.take();
}

std::unique_ptr<pocket_tunnel_stepper>
pocket_tunnel_stepper_for(std::vector<std::array<double, 3>> points, pocket_tunnel_params params) {
  return std::make_unique<pocket_tunnel_stepper>(std::move(points), params);
}

std::unique_ptr<result_job<pocket_tunnels>>
pocket_tunnel_job(std::vector<std::array<double, 3>> points, pocket_tunnel_params params) {
  return make_result_job(std::make_unique<pocket_tunnel_stepper>(std::move(points), params));
}

std::unique_ptr<result_job<pocket_tunnels>> pocket_tunnel_job(const geometry &surface,
                                                              pocket_tunnel_params params) {
  return make_result_job(std::make_unique<pocket_tunnel_stepper>(surface, params));
}

} // namespace cvc
