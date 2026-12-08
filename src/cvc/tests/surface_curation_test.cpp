/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::surface_curation (cvc/geometry/surface_curation.h), the Curation port
// (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V2): legacy parity (T1, against
// tools/volrover-goldens), known shapes (T3), invariants of the output (T4), bad input (T5), no
// singletons, two apps at once (T6), resumable (T7), the parameter table and its keys on the state
// tree (T8). Runs natively and under node (the ports lane).

#include "../geometry/curation/surface_curation_marked.h"
#include "resumable_harness.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/core/job_keys.h>
#include <cvc/core/sliced_task.h>
#include <cvc/geometry/pocket_tunnel.h>
#include <cvc/geometry/surface_curation.h>
#include <cvc/geometry/surface_curation_params.h>
#include <cvc/geometry/tet_complex.h>
#include <cvc/state/state.h>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

#ifndef CVC_REPO_DIR
#define CVC_REPO_DIR "."
#endif

namespace {

using pts_t = std::vector<std::array<double, 3>>;

// The committed inputs: PocketTunnel's balls with chambers and necks cut out
// (tools/volrover-goldens/inputs/pockettunnel, make_inputs.py says how), float-exact; the curation
// cases (inputs/curation/<case>.json) name one of them.
pts_t read_case(const std::string &name) {
  std::ifstream in(std::string(CVC_REPO_DIR) + "/tools/volrover-goldens/inputs/pockettunnel/" +
                   name + ".pts");
  pts_t p;
  double x, y, z;
  while (in >> x >> y >> z)
    p.push_back({x, y, z});
  return p;
}

std::string describe(const cvc::surface_curation_result &r) {
  std::ostringstream d;
  d << r.points << " points: " << r.pockets << " pockets, " << r.tunnels << " tunnels, " << r.voids
    << " voids, " << r.filled << " filled (" << r.filled_cells << " cells); "
    << r.surface.const_tris().size() << " triangles";
  for (std::size_t k = 0; k < std::min<std::size_t>(r.features.size(), 6); ++k) {
    const cvc::curation_feature &f = r.features[k];
    d << "\n  " << k << ": " << cvc::to_string(f.kind) << ", " << f.mouths << " mouths, volume "
      << f.volume << ", " << f.cells << " cells, " << f.maxima << " maxima, "
      << (f.kept ? "kept" : "filled");
  }
  for (const std::string &w : r.warnings)
    d << "\n  warning: " << w;
  return d.str();
}

class SurfaceCuration : public ::testing::Test {
protected:
  void SetUp() override {
    if (!cvc::tet_complex_available())
      GTEST_SKIP() << "libcvc built without Shewchuk's predicates (CVC_WITH_SHEWCHUK)";
  }
};

// ---- T4: the output's invariants ------------------------------------------------------------

double det3(const cvc::geometry::point_t &a, const cvc::geometry::point_t &b,
            const cvc::geometry::point_t &c) {
  return a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) +
         a[2] * (b[0] * c[1] - b[1] * c[0]);
}

// The signed volume the surface's triangles enclose (positive when they face out).
double enclosed(const cvc::geometry &g) {
  double v = 0.0;
  for (const auto &t : g.const_tris())
    v += det3(g.const_points()[t[0]], g.const_points()[t[1]], g.const_points()[t[2]]) / 6.0;
  return v;
}

// The surface is closed and consistently oriented (each directed edge matched by its reverse) and
// faces out (a positive enclosed volume); its points are input points, in input order, each used;
// the features are sorted, their kinds follow their mouths, and the kept ones are the largest of
// each kind.
void check_output(const pts_t &in, const cvc::surface_curation_params &p,
                  const cvc::surface_curation_result &r) {
  const cvc::geometry &g = r.surface;
  ASSERT_EQ(r.points, in.size());
  ASSERT_EQ(r.point_index.size(), g.const_points().size());
  for (std::size_t i = 0; i < r.point_index.size(); ++i) {
    ASSERT_LT(r.point_index[i], in.size());
    if (i)
      EXPECT_LT(r.point_index[i - 1], r.point_index[i]) << "in input order";
    for (int k = 0; k < 3; ++k)
      ASSERT_EQ(g.const_points()[i][std::size_t(k)], in[r.point_index[i]][std::size_t(k)]);
  }
  std::map<std::pair<int, int>, int> edges;
  std::vector<bool> used(g.const_points().size(), false);
  for (const auto &t : g.const_tris())
    for (int k = 0; k < 3; ++k) {
      ASSERT_LT(t[std::size_t(k)], g.const_points().size());
      used[t[std::size_t(k)]] = true;
      edges[{int(t[std::size_t(k)]), int(t[std::size_t((k + 1) % 3)])}]++;
    }
  for (const auto &[uv, n] : edges) {
    auto back = edges.find({uv.second, uv.first});
    ASSERT_TRUE(back != edges.end() && back->second == n)
        << "edge " << uv.first << "-" << uv.second << " is not matched";
  }
  EXPECT_TRUE(std::all_of(used.begin(), used.end(), [](bool u) { return u; }));
  if (!g.const_tris().empty())
    EXPECT_GT(enclosed(g), 0.0) << "the surface faces out";

  int pockets = 0, tunnels = 0, voids = 0, filled = 0, pockets_kept = 0, tunnels_kept = 0;
  for (std::size_t k = 0; k < r.features.size(); ++k) {
    const cvc::curation_feature &f = r.features[k];
    if (k)
      EXPECT_LE(f.volume, r.features[k - 1].volume) << "largest first";
    EXPECT_EQ(f.kind, f.mouths == 0   ? cvc::curation_feature_kind::void_
                      : f.mouths == 1 ? cvc::curation_feature_kind::pocket
                                      : cvc::curation_feature_kind::tunnel);
    EXPECT_GT(f.volume, 0.0);
    EXPECT_GE(f.cells, 1u);
    EXPECT_GE(f.maxima, 1u);
    (f.kind == cvc::curation_feature_kind::pocket   ? pockets
     : f.kind == cvc::curation_feature_kind::tunnel ? tunnels
                                                    : voids)++;
    if (f.kind == cvc::curation_feature_kind::pocket)
      EXPECT_EQ(f.kept, ++pockets_kept <= p.pockets) << k;
    else
      EXPECT_EQ(f.kept, ++tunnels_kept <= p.tunnels) << k;
    filled += !f.kept;
  }
  EXPECT_EQ(pockets, r.pockets);
  EXPECT_EQ(tunnels, r.tunnels);
  EXPECT_EQ(voids, r.voids);
  EXPECT_EQ(filled, r.filled);
  EXPECT_EQ(filled == 0, r.filled_cells == 0);
  EXPECT_LE(r.inside_cells + r.filled_cells, r.cells);
}

// ---- T3: known shapes -------------------------------------------------------------------------

TEST_F(SurfaceCuration, FillsAllButTheLargest) {
  // A chamber with two necks is a tunnel, the largest feature: kept by default (3 tunnels), filled
  // with tunnels = 0. Filled, its walls and necks go: fewer triangles over fewer points, and the
  // surface encloses more.
  const pts_t in = read_case("tunnel");
  cvc::surface_curation_params keep, fill;
  fill.tunnels = 0;
  fill.pockets = 0;
  const cvc::surface_curation_result k = cvc::surface_curation(in, keep);
  const cvc::surface_curation_result f = cvc::surface_curation(in, fill);
  check_output(in, keep, k);
  check_output(in, fill, f);
  ASSERT_FALSE(k.features.empty()) << describe(k);
  EXPECT_EQ(k.features[0].kind, cvc::curation_feature_kind::tunnel) << describe(k);
  EXPECT_EQ(k.features[0].mouths, 2) << describe(k);
  EXPECT_TRUE(k.features[0].kept);
  EXPECT_FALSE(f.features[0].kept);
  EXPECT_EQ(f.filled, int(f.features.size())) << describe(f);
  EXPECT_LT(f.surface.num_tris(), k.surface.num_tris());
  EXPECT_LT(f.point_index.size(), k.point_index.size());
  EXPECT_GT(enclosed(f.surface), enclosed(k.surface));
  // The features are found before curation, so both runs list the same ones.
  ASSERT_EQ(f.features.size(), k.features.size());
  for (std::size_t i = 0; i < f.features.size(); ++i)
    EXPECT_EQ(f.features[i].volume, k.features[i].volume) << i;
  std::cout << "tunnel, kept: " << describe(k) << "\ntunnel, filled: " << describe(f) << "\n";
}

TEST_F(SurfaceCuration, KeepsTheCountsOfEachKind) {
  // Three chambers: a tunnel and two pockets of different sizes. Keeping one pocket and no tunnel
  // keeps the largest pocket only; the rest are filled.
  const pts_t in = read_case("three_chambers");
  cvc::surface_curation_params p;
  p.pockets = 1;
  p.tunnels = 0;
  const cvc::surface_curation_result r = cvc::surface_curation(in, p);
  check_output(in, p, r);
  int kept_pockets = 0, kept_tunnels = 0;
  for (const cvc::curation_feature &f : r.features)
    if (f.kept)
      (f.kind == cvc::curation_feature_kind::pocket ? kept_pockets : kept_tunnels)++;
  EXPECT_EQ(kept_pockets, std::min(1, r.pockets)) << describe(r);
  EXPECT_EQ(kept_tunnels, 0) << describe(r);
  EXPECT_GE(r.pockets, 2) << describe(r);
  EXPECT_GE(r.tunnels, 1) << describe(r);
}

TEST_F(SurfaceCuration, AHugeMergeRatioIsPocketTunnelsClusters) {
  // With a merge ratio no pair of maxima reaches, club_segment merges every two touching clusters
  // outside the surface, as PocketTunnel's club_contiguous_segment does: the same features, cell
  // for cell, and so the same volumes bit for bit (summed over the same cells in the same order).
  for (const char *name : {"pocket", "tunnel", "three_chambers"}) {
    SCOPED_TRACE(name);
    const pts_t in = read_case(name);
    cvc::surface_curation_params p;
    p.merge_ratio = 1e300;
    const cvc::surface_curation_result c = cvc::surface_curation(in, p);
    const cvc::pocket_tunnels t = cvc::pocket_tunnel(in);
    ASSERT_EQ(c.features.size(), t.features.size()) << describe(c);
    for (std::size_t k = 0; k < c.features.size(); ++k) {
      EXPECT_EQ(int(c.features[k].kind), int(t.features[k].kind)) << k;
      EXPECT_EQ(c.features[k].mouths, t.features[k].mouths) << k;
      EXPECT_EQ(c.features[k].cells, t.features[k].cells) << k;
      EXPECT_EQ(c.features[k].maxima, t.features[k].maxima) << k;
      EXPECT_EQ(c.features[k].volume, t.features[k].volume) << k;
    }
  }
}

TEST_F(SurfaceCuration, TheMergeRatioMergesWideNeighbours) {
  // A merge ratio of 0 merges nothing: every maximum outside the surface is a feature of its own.
  // One no pair reaches merges every touching pair, the fewest features there can be. Between
  // them the features are the same cells and maxima, grouped differently.
  const pts_t in = read_case("three_chambers");
  std::size_t most = 0, fewest = 0, cells = 0, maxima = 0;
  for (double mr : {0.0, 1e300, 1.0, 4.0, 9999.0}) {
    SCOPED_TRACE(mr);
    cvc::surface_curation_params p;
    p.merge_ratio = mr;
    const cvc::surface_curation_result r = cvc::surface_curation(in, p);
    check_output(in, p, r);
    std::size_t n = 0, m = 0;
    for (const cvc::curation_feature &f : r.features) {
      n += f.cells;
      m += f.maxima;
    }
    if (mr == 0.0) {
      for (const cvc::curation_feature &f : r.features)
        EXPECT_EQ(f.maxima, 1u);
      most = r.features.size();
      cells = n;
      maxima = m;
    } else if (mr == 1e300) {
      fewest = r.features.size();
      EXPECT_LT(fewest, most);
    } else {
      EXPECT_LE(r.features.size(), most);
      EXPECT_GE(r.features.size(), fewest);
    }
    EXPECT_EQ(n, cells);
    EXPECT_EQ(m, maxima);
    std::cout << "merge ratio " << mr << ": " << r.features.size() << " features\n";
  }
}

TEST_F(SurfaceCuration, AConvexSurfaceKeepsItsShape) {
  // Points on a sphere: nothing outside the surface is large, so filling every feature changes the
  // surface by at most the few cells at its skin.
  pts_t in;
  const double golden = 3.14159265358979323846 * (3.0 - std::sqrt(5.0));
  const int n = 800;
  for (int i = 0; i < n; ++i) {
    const double z = 1.0 - 2.0 * (i + 0.5) / n, s = std::sqrt(1.0 - z * z);
    const double a = golden * i + 0.1 * std::sin(7.0 * i);
    in.push_back({s * std::cos(a), s * std::sin(a), z});
  }
  cvc::surface_curation_params keep, fill;
  fill.pockets = 0;
  fill.tunnels = 0;
  const cvc::surface_curation_result k = cvc::surface_curation(in, keep);
  const cvc::surface_curation_result f = cvc::surface_curation(in, fill);
  check_output(in, keep, k);
  check_output(in, fill, f);
  const double ball = 4.0 / 3.0 * 3.14159265358979323846;
  EXPECT_NEAR(enclosed(k.surface), ball, 0.05 * ball);
  EXPECT_NEAR(enclosed(f.surface), ball, 0.05 * ball);
  // Every point is on the hull, and the cells at infinity are never filled, so no point the kept
  // surface uses goes inside.
  EXPECT_GE(f.point_index.size(), k.point_index.size()) << describe(f);
}

// ---- T5: bad and degenerate input --------------------------------------------------------------

template <class F> std::string error_of(F f) {
  try {
    f();
  } catch (const cvc::surface_curation_error &e) {
    return e.what();
  }
  return "";
}

TEST_F(SurfaceCuration, BadInputThrowsWithAReason) {
  EXPECT_NE(
      error_of([] { cvc::surface_curation(pts_t{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}}); }).find("3"),
      std::string::npos);
  pts_t plane;
  for (int i = 0; i < 30; ++i)
    plane.push_back({double(i % 6), double(i / 6), 1.0});
  EXPECT_NE(error_of([&] { cvc::surface_curation(plane); }).find("one plane"), std::string::npos);
  pts_t bad = read_case("pocket");
  bad[5][1] = std::nan("");
  EXPECT_FALSE(error_of([&] { cvc::surface_curation(bad); }).empty());
  cvc::surface_curation_params p;
  p.merge_ratio = -1.0;
  EXPECT_NE(error_of([&] { cvc::surface_curation(read_case("pocket"), p); }).find("merge_ratio"),
            std::string::npos);
  p = {};
  p.pockets = -1;
  EXPECT_NE(error_of([&] { cvc::surface_curation(read_case("pocket"), p); }).find("pockets"),
            std::string::npos);
}

TEST_F(SurfaceCuration, DuplicatesAreMergedAndCounted) {
  pts_t in = read_case("pocket");
  const std::size_t n = in.size();
  in.push_back(in[3]);
  in.push_back(in[10]);
  const cvc::surface_curation_result r = cvc::surface_curation(in);
  check_output(in, {}, r);
  EXPECT_EQ(r.duplicates, 2u);
  EXPECT_EQ(r.points, n + 2);
  for (std::size_t i : r.point_index)
    EXPECT_LT(i, n) << "a duplicate is never a surface point: its first occurrence is";
  EXPECT_NE(std::find_if(r.warnings.begin(), r.warnings.end(),
                         [](const std::string &w) { return w.find("duplicate") != w.npos; }),
            r.warnings.end());
}

// ---- T6: no singletons -----------------------------------------------------------------------

bool same(const cvc::surface_curation_result &a, const cvc::surface_curation_result &b) {
  if (a.features.size() != b.features.size())
    return false;
  for (std::size_t k = 0; k < a.features.size(); ++k) {
    const cvc::curation_feature &x = a.features[k], &y = b.features[k];
    if (x.kind != y.kind || x.mouths != y.mouths || x.volume != y.volume || x.cells != y.cells ||
        x.maxima != y.maxima || x.kept != y.kept)
      return false;
  }
  return a.surface.const_points() == b.surface.const_points() &&
         a.surface.const_tris() == b.surface.const_tris() && a.point_index == b.point_index &&
         a.pockets == b.pockets && a.tunnels == b.tunnels && a.voids == b.voids &&
         a.filled == b.filled && a.points == b.points && a.duplicates == b.duplicates &&
         a.cells == b.cells && a.inside_cells == b.inside_cells &&
         a.filled_cells == b.filled_cells && a.warnings == b.warnings;
}

TEST_F(SurfaceCuration, CallsAreIndependent) {
  const pts_t a = read_case("pocket"), b = read_case("tunnel");
  cvc::surface_curation_params pa, pb;
  pb.pockets = 0;
  pb.tunnels = 0;
  pb.merge_ratio = 3.0;
  pb.flatness_ratio = 1.3;
  const cvc::surface_curation_result ra = cvc::surface_curation(a, pa),
                                     rb = cvc::surface_curation(b, pb);
  EXPECT_TRUE(same(cvc::surface_curation(b, pb), rb));
  EXPECT_TRUE(same(cvc::surface_curation(a, pa), ra));
  cvc::surface_curation_result ta, tb;
  std::thread t1([&] { ta = cvc::surface_curation(a, pa); });
  std::thread t2([&] { tb = cvc::surface_curation(b, pb); });
  t1.join();
  t2.join();
  EXPECT_TRUE(same(ta, ra));
  EXPECT_TRUE(same(tb, rb));
}

TEST_F(SurfaceCuration, TwoAppsAtOnce) {
  // Two apps in one process, each with its own parameters on its own state tree and its own job
  // on its own scheduler, both running at once: each gets the blocking call's result for its own
  // parameters, publishes to its own keys, and neither sees the other's.
  cvc::app a1, a2;
  const pts_t in = read_case("three_chambers");
  cvc::surface_curation_params p1, p2;
  p1.pockets = 1;
  p1.tunnels = 0;
  p2.pockets = 3;
  p2.tunnels = 2;
  p2.merge_ratio = 2.0;
  cvc::params_to_state(p1, cvc::state::instance(a1)("doc.ball.curation"));
  cvc::params_to_state(p2, cvc::state::instance(a2)("doc.ball.curation"));

  struct run {
    cvc::app *app;
    cvc::surface_curation_params params;
    cvc::surface_curation_result result;
    int pid = -1;
  } runs[2] = {{&a1, {}, {}}, {&a2, {}, {}}};
  for (run &r : runs) {
    const auto read = cvc::params_from_state<cvc::surface_curation_params>(
        cvc::state::instance(*r.app)("doc.ball.curation"));
    ASSERT_TRUE(read.ok()) << read.message();
    r.params = read.value;
    std::shared_ptr<cvc::result_job<cvc::surface_curation_result>> job(
        cvc::surface_curation_job(in, r.params));
    auto keys = std::make_shared<cvc::job_keys>(r.app->root(), "doc.ball.job");
    cvc::sliced_task_options o;
    o.kind = "surface_curation";
    o.threading = cvc::sliced_threading::cooperative;
    r.pid =
        cvc::schedule_published_job(*r.app, job, o, keys, "curating...", [&r](cvc::sliced_job &j) {
          r.result = static_cast<cvc::result_job<cvc::surface_curation_result> &>(j).take_result();
        });
    ASSERT_GE(r.pid, 0);
  }
  // Pump both schedulers in turn, so both jobs are part-way at once.
  bool saw_both_running = false;
  for (int frame = 0; frame < 1000000; ++frame) {
    const bool r1 = cvc::sliced_job_running(a1, runs[0].pid),
               r2 = cvc::sliced_job_running(a2, runs[1].pid);
    saw_both_running |= r1 && r2;
    if (!r1 && !r2)
      break;
    if (r1)
      cvc::test::detail::pump_frame(a1);
    if (r2)
      cvc::test::detail::pump_frame(a2);
  }
  EXPECT_TRUE(saw_both_running);
  EXPECT_EQ(runs[0].params.pockets, 1);
  EXPECT_EQ(runs[1].params.pockets, 3);
  EXPECT_EQ(runs[1].params.merge_ratio, 2.0);
  EXPECT_TRUE(same(runs[0].result, cvc::surface_curation(in, p1)));
  EXPECT_TRUE(same(runs[1].result, cvc::surface_curation(in, p2)));
  for (cvc::app *a : {&a1, &a2})
    EXPECT_EQ(a->root()("doc.ball.job")("status").value().rfind("done", 0), 0u)
        << a->root()("doc.ball.job")("status").value();
  EXPECT_EQ(cvc::state::instance(a1)("doc.ball.curation")("pockets").value(), "1");
  EXPECT_EQ(cvc::state::instance(a2)("doc.ball.curation")("pockets").value(), "3");
}

// ---- T7: resumable -------------------------------------------------------------------------

TEST_F(SurfaceCuration, StepperIsResumable) {
  const pts_t p = read_case("pocket");
  cvc::surface_curation_params params;
  params.pockets = 0;
  cvc::test::t7_subject<cvc::surface_curation_stepper, cvc::surface_curation_result> s;
  s.name = "surface_curation pocket";
  s.make = [p, params] { return std::make_unique<cvc::surface_curation_stepper>(p, params); };
  s.take = [](cvc::surface_curation_stepper &st) { return st.take(); };
  s.equal = same;
  s.blocking = [p, params] { return cvc::surface_curation(p, params); };
  const cvc::test::t7_report r = cvc::test::run_t7(s);
  for (const char *phase :
       {"checking", "ordering", "inserting", "compacting", "circumcentres", "building", "voronoi",
        "tight cocone", "maxima", "merging", "volumes", "sorting", "mouths", "curation", "surface"})
    EXPECT_NE(std::find(r.phases.begin(), r.phases.end(), phase), r.phases.end()) << phase;
  EXPECT_LT(r.slowest_step_ms, 1000.0);
}

TEST_F(SurfaceCuration, ACancelledJobGivesNothing) {
  auto job = cvc::surface_curation_job(read_case("tunnel"));
  for (int i = 0; i < 40; ++i)
    job->step(64);
  job->cancel();
  job->step(64);
  EXPECT_TRUE(job->done());
  EXPECT_TRUE(job->cancelled());
  EXPECT_FALSE(job->has_result());
}

// ---- T8: the parameter table -------------------------------------------------------------------

TEST(SurfaceCurationParams, OnTheStateTree) {
  cvc::app app;
  cvc::state &node = cvc::state::instance(app)("doc.mesh.curation");
  cvc::surface_curation_params p;
  p.merge_ratio = 2.25;
  p.pockets = 7;
  p.tunnels = 0;
  p.cocone_phi = 1.0 / 3.0;
  p.sharp_phi = 2.0;
  p.flat_phi = 0.9;
  p.flatness_ratio = 1.7;
  ASSERT_TRUE(cvc::params_validate(p).empty());
  cvc::params_to_state(p, node);
  const auto back = cvc::params_from_state<cvc::surface_curation_params>(node);
  ASSERT_TRUE(back.ok()) << back.message();
  std::size_t fields = 0;
  cvc::for_each_param<cvc::surface_curation_params>([&](const auto &f) {
    EXPECT_EQ(back.value.*(f.member), p.*(f.member)) << f.name;
    EXPECT_FALSE(node(f.name).property("doc").empty()) << f.name;
    ++fields;
  });
  EXPECT_EQ(fields, 7u);

  cvc::state &fresh = cvc::state::instance(app)("doc.other.curation");
  const auto seeded = cvc::params_from_state<cvc::surface_curation_params>(fresh);
  EXPECT_TRUE(seeded.ok()) << seeded.message();
  EXPECT_EQ(fresh("merge_ratio").value(), "9999");
  EXPECT_EQ(fresh("pockets").value(), "3");
  EXPECT_EQ(fresh("tunnels").value(), "3");
  EXPECT_EQ(fresh("pockets").property("default"), "3");
  EXPECT_EQ(fresh("cocone_phi").property("unit"), "rad");
  EXPECT_EQ(fresh("merge_ratio").property("min"), "0");

  // The legacy dialog took the merge ratio as an int: here a fraction is kept.
  fresh("merge_ratio").value("1.5");
  const auto frac = cvc::params_from_state<cvc::surface_curation_params>(fresh);
  ASSERT_TRUE(frac.ok()) << frac.message();
  EXPECT_EQ(frac.value.merge_ratio, 1.5);
  fresh("tunnels").value("several");
  const auto bad = cvc::params_from_state<cvc::surface_curation_params>(fresh);
  EXPECT_FALSE(bad.ok());
  EXPECT_NE(bad.message().find("tunnels"), std::string::npos) << bad.message();
}

// ---- T1: legacy parity (tools/volrover-goldens) ---------------------------------------------

// A case of inputs/curation/<case>.json: its points' file (one of PocketTunnel's inputs) and the
// parameters the legacy curate() was called with.
struct legacy_case {
  std::string points;
  double merge_ratio = 9999.0;
  int pockets = 3, tunnels = 3;
};

legacy_case read_case_json(const std::string &name) {
  std::ifstream in(std::string(CVC_REPO_DIR) + "/tools/volrover-goldens/inputs/curation/" + name +
                   ".json");
  std::stringstream ss;
  ss << in.rdbuf();
  const std::string text = ss.str();
  legacy_case c;
  auto number = [&](const char *key, double def) {
    const std::size_t at = text.find(std::string("\"") + key + "\"");
    if (at == std::string::npos)
      return def;
    return std::stod(text.substr(text.find(':', at) + 1));
  };
  auto string = [&](const char *key) {
    const std::size_t at = text.find(std::string("\"") + key + "\"");
    if (at == std::string::npos)
      return std::string();
    const std::size_t a = text.find('"', text.find(':', at) + 1) + 1;
    return text.substr(a, text.find('"', a) - a);
  };
  // "input": "pockettunnel/<name>.pts"
  const std::string input = string("input");
  const std::size_t slash = input.rfind('/'), dot = input.rfind(".pts");
  if (slash != std::string::npos && dot != std::string::npos && dot > slash)
    c.points = input.substr(slash + 1, dot - slash - 1);
  c.merge_ratio = number("mr", c.merge_ratio);
  c.pockets = int(number("keep_pockets_count", c.pockets));
  c.tunnels = int(number("keep_tunnels_count", c.tunnels));
  return c;
}

// A golden: what curation_driver.cpp wrote for the legacy library's run on a committed input.
struct golden {
  struct feature {
    char kind;
    int mouths;
    double volume;
    long cells, maxima;
    int kept;
  };
  std::vector<feature> features;
  pts_t points;                         // the legacy vertices, in CGAL's order
  std::vector<std::array<int, 3>> tris; // the curated surface
  std::vector<std::array<int, 4>> outside;
  std::vector<std::array<int, 3>> cocone;
};

golden read_golden(const std::string &name) {
  std::ifstream in(std::string(CVC_REPO_DIR) + "/src/cvc/tests/data/volrover-goldens/curation/" +
                   name + ".cur.txt");
  golden g;
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream s(line);
    char tag = 0;
    s >> tag;
    if (tag == 'F') {
      golden::feature f{};
      s >> f.kind >> f.mouths >> f.volume >> f.cells >> f.maxima >> f.kept;
      g.features.push_back(f);
    } else if (tag == 'V') {
      std::array<double, 3> p;
      s >> p[0] >> p[1] >> p[2];
      g.points.push_back(p);
    } else if (tag == 'T') {
      std::array<int, 3> t;
      s >> t[0] >> t[1] >> t[2];
      g.tris.push_back(t);
    } else if (tag == 'O') {
      std::array<int, 4> c;
      s >> c[0] >> c[1] >> c[2] >> c[3];
      g.outside.push_back(c);
    } else if (tag == 'K') {
      std::array<int, 3> f;
      s >> f[0] >> f[1] >> f[2];
      g.cocone.push_back(f);
    }
  }
  return g;
}

// Each legacy vertex's index in the input (its first occurrence): the legacy library read the
// input as floats, and the committed inputs are float-exact, so the coordinates are the same.
std::vector<int> input_index(const golden &g, const pts_t &in) {
  std::map<std::array<double, 3>, int> first;
  for (std::size_t i = 0; i < in.size(); ++i)
    first.try_emplace(in[i], int(i));
  std::vector<int> idx;
  for (const auto &p : g.points) {
    auto it = first.find(p);
    idx.push_back(it == first.end() ? -1 : it->second);
  }
  return idx;
}

cvc::cocone::marking marking_of(const golden &g, const std::vector<int> &idx) {
  cvc::cocone::marking m;
  for (const auto &c : g.outside) {
    std::array<int, 4> k = {idx[std::size_t(c[0])], idx[std::size_t(c[1])], idx[std::size_t(c[2])],
                            idx[std::size_t(c[3])]};
    std::sort(k.begin(), k.end());
    m.outside.insert(k);
  }
  for (const auto &f : g.cocone) {
    std::array<int, 3> k = {idx[std::size_t(f[0])], idx[std::size_t(f[1])], idx[std::size_t(f[2])]};
    std::sort(k.begin(), k.end());
    m.cocone.insert(k);
  }
  return m;
}

// A triangle by its corners' coordinates, rotated to start at the least (orientation kept).
std::array<double, 9> key_of(const std::array<std::array<double, 3>, 3> &c) {
  int s = 0;
  for (int k = 1; k < 3; ++k)
    if (c[std::size_t(k)] < c[std::size_t(s)])
      s = k;
  std::array<double, 9> key;
  for (int k = 0; k < 3; ++k)
    for (int d = 0; d < 3; ++d)
      key[std::size_t(3 * k + d)] = c[std::size_t((s + k) % 3)][std::size_t(d)];
  return key;
}
std::multiset<std::array<double, 9>> tris_of(const golden &g) {
  std::multiset<std::array<double, 9>> s;
  for (const auto &t : g.tris)
    s.insert(key_of(
        {g.points[std::size_t(t[0])], g.points[std::size_t(t[1])], g.points[std::size_t(t[2])]}));
  return s;
}
std::multiset<std::array<double, 9>> tris_of(const cvc::surface_curation_result &r) {
  std::multiset<std::array<double, 9>> s;
  const auto &p = r.surface.const_points();
  auto at = [&](std::size_t i) { return std::array<double, 3>{p[i][0], p[i][1], p[i][2]}; };
  for (const auto &t : r.surface.const_tris())
    s.insert(key_of({at(t[0]), at(t[1]), at(t[2])}));
  return s;
}

char kind_char(cvc::curation_feature_kind k) {
  return k == cvc::curation_feature_kind::void_    ? 'V'
         : k == cvc::curation_feature_kind::pocket ? 'P'
                                                   : 'T';
}

const char *const legacy_cases[] = {"tunnel_kept",       "tunnel_filled", "three_chambers",
                                    "three_chambers_mr", "pocket_filled", "1grl"};
// The cases whose touching clusters all merge (the default merge ratio, 9999), so the order the
// maxima grow in changes no feature: compared exactly after Tight Cocone.
bool merges_every_touching_pair(const std::string &name) { return name != "three_chambers_mr"; }

// The port's stages after Tight Cocone, on the legacy library's marking: every feature (kind,
// mouths, cells, maxima, kept, volume to 1e-12 of it: summed in another order) and every triangle
// of the curated surface, by its corners' coordinates and orientation. Not `exact`: a cell that
// flows into two maxima joins the one that grows first, in the legacy library's cell order
// (CGAL's, the cells' addresses) or the port's (tet_complex's); where the merge ratio keeps those
// maxima's clusters apart, a few cells move between neighbouring features. Then every feature
// keeps its kind, mouths, maxima and whether it is kept, and its cells to 2% and volume to 1%.
void check_stages(const std::string &name, bool exact) {
  SCOPED_TRACE(name);
  const legacy_case c = read_case_json(name);
  ASSERT_FALSE(c.points.empty()) << "no case " << name;
  const pts_t in = read_case(c.points);
  const golden g = read_golden(name);
  ASSERT_FALSE(g.points.empty()) << "no golden for " << name;
  const std::vector<int> idx = input_index(g, in);
  ASSERT_TRUE(std::find(idx.begin(), idx.end(), -1) == idx.end());
  cvc::surface_curation_params p;
  p.merge_ratio = c.merge_ratio;
  p.pockets = c.pockets;
  p.tunnels = c.tunnels;
  const cvc::surface_curation_result r =
      cvc::surface_curation_detail::surface_curation_marked(in, p, marking_of(g, idx));
  check_output(in, p, r);
  ASSERT_EQ(r.features.size(), g.features.size()) << describe(r);
  double worst_cells = 0, worst_volume = 0;
  for (std::size_t k = 0; k < g.features.size(); ++k) {
    const cvc::curation_feature &f = r.features[k];
    const golden::feature &w = g.features[k];
    EXPECT_EQ(kind_char(f.kind), w.kind) << k;
    EXPECT_EQ(f.mouths, w.mouths) << k;
    EXPECT_EQ(long(f.maxima), w.maxima) << k;
    EXPECT_EQ(int(f.kept), w.kept) << k;
    if (exact) {
      EXPECT_EQ(long(f.cells), w.cells) << k;
      EXPECT_NEAR(f.volume, w.volume, 1e-12 * w.volume) << k;
    } else {
      EXPECT_NEAR(double(f.cells), double(w.cells), 0.02 * double(w.cells)) << k;
      EXPECT_NEAR(f.volume, w.volume, 0.01 * w.volume) << k;
      worst_cells =
          std::max(worst_cells, std::abs(double(f.cells) - double(w.cells)) / double(w.cells));
      worst_volume = std::max(worst_volume, std::abs(f.volume - w.volume) / w.volume);
    }
  }
  if (exact) {
    EXPECT_TRUE(tris_of(r) == tris_of(g)) << "the curated surfaces differ";
    std::cout << name << ": the legacy marking gives " << g.features.size() << " features, "
              << r.filled << " filled, " << g.tris.size() << " triangles, all equal\n";
  } else {
    cvc::geometry legacy;
    for (const auto &q : g.points)
      legacy.points().push_back(cvc::geometry::point_t{{q[0], q[1], q[2]}});
    for (const auto &t : g.tris)
      legacy.tris().push_back(
          cvc::geometry::tri_t{{cvc::geometry::index_t(t[0]), cvc::geometry::index_t(t[1]),
                                cvc::geometry::index_t(t[2])}});
    EXPECT_NEAR(enclosed(r.surface), enclosed(legacy), 0.01 * enclosed(legacy));
    std::cout << name << ": the legacy marking gives " << g.features.size() << " features, "
              << r.filled << " filled, the same kinds, mouths, maxima and kept; cells within "
              << 100 * worst_cells << "%, volumes within " << 100 * worst_volume << "%\n";
  }
}

TEST_F(SurfaceCuration, MatchesTheLegacyLibraryAfterTightCocone) {
  // Curation's own stages (S_max with the merge ratio, the mouths, curate_tr, the surface), from
  // the legacy library's Tight Cocone marking: the same features and the same curated surface,
  // exactly where every touching pair of clusters merges (check_stages says why not otherwise).
  for (const char *name : legacy_cases)
    check_stages(name, merges_every_touching_pair(name));
}

TEST_F(SurfaceCuration, MatchesTheLegacyLibrary) {
  // The whole pipeline. Tight Cocone walks in the cells' order, which differs between the legacy
  // library (CGAL's, the cells' addresses) and the port (tet_complex's), so a few cells by the
  // surface can be marked differently (../geometry/cocone/marking.h), as PocketTunnel's A/B found
  // on the same inputs. Every feature of more than a hundred cells keeps its kind, mouths and
  // whether it is kept, and its cells and volume to 5%; the curated surfaces enclose the same
  // volume to 2%.
  for (const char *name : legacy_cases) {
    SCOPED_TRACE(name);
    const legacy_case c = read_case_json(name);
    ASSERT_FALSE(c.points.empty()) << "no case " << name;
    const pts_t in = read_case(c.points);
    const golden g = read_golden(name);
    ASSERT_FALSE(g.points.empty()) << "no golden for " << name;
    cvc::surface_curation_params p;
    p.merge_ratio = c.merge_ratio;
    p.pockets = c.pockets;
    p.tunnels = c.tunnels;
    const cvc::surface_curation_result r = cvc::surface_curation(in, p);
    check_output(in, p, r);
    std::vector<golden::feature> big_g, big_r;
    for (const golden::feature &f : g.features)
      if (f.cells > 100)
        big_g.push_back(f);
    for (const cvc::curation_feature &f : r.features)
      if (f.cells > 100)
        big_r.push_back(
            {kind_char(f.kind), f.mouths, f.volume, long(f.cells), long(f.maxima), int(f.kept)});
    const bool same_tris = tris_of(r) == tris_of(g);
    std::cout << name << ": legacy " << g.features.size() << " features (" << big_g.size()
              << " of more than 100 cells), port " << r.features.size() << " (" << big_r.size()
              << "); " << g.tris.size() << " and " << r.surface.num_tris() << " triangles"
              << (same_tris ? ", the same" : "") << "\n";
    ASSERT_EQ(big_r.size(), big_g.size());
    for (std::size_t k = 0; k < big_g.size(); ++k) {
      EXPECT_EQ(big_r[k].kind, big_g[k].kind) << k;
      EXPECT_EQ(big_r[k].mouths, big_g[k].mouths) << k;
      EXPECT_EQ(big_r[k].kept, big_g[k].kept) << k;
      EXPECT_NEAR(double(big_r[k].cells), double(big_g[k].cells), 0.05 * big_g[k].cells) << k;
      EXPECT_NEAR(big_r[k].volume, big_g[k].volume, 0.05 * big_g[k].volume) << k;
    }
    cvc::geometry legacy;
    for (const auto &q : g.points)
      legacy.points().push_back(cvc::geometry::point_t{{q[0], q[1], q[2]}});
    for (const auto &t : g.tris)
      legacy.tris().push_back(
          cvc::geometry::tri_t{{cvc::geometry::index_t(t[0]), cvc::geometry::index_t(t[1]),
                                cvc::geometry::index_t(t[2])}});
    const double want = enclosed(legacy);
    EXPECT_NEAR(enclosed(r.surface), want, 0.02 * std::abs(want));
  }
}

} // namespace
