/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::super_secondary_structures (cvc/geometry/super_secondary.h), the SuperSecondaryStructures
// port (docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V3): legacy parity (T1, against
// tools/volrover-goldens), known shapes (T3), invariants of the output (T4), bad input (T5), no
// singletons, two apps at once (T6), resumable (T7), the parameter table and its keys on the state
// tree (T8). Runs natively and under node (the ports lane).

#include "../geometry/super_secondary/super_secondary_marked.h"
#include "resumable_harness.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/core/job_keys.h>
#include <cvc/core/sliced_task.h>
#include <cvc/geometry/super_secondary.h>
#include <cvc/geometry/super_secondary_params.h>
#include <cvc/geometry/tet_complex.h>
#include <cvc/geometry/tight_cocone.h>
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

// A committed input of tools/volrover-goldens (inputs/<rel>, a point a line), float-exact.
pts_t read_pts(const std::string &rel) {
  std::ifstream in(std::string(CVC_REPO_DIR) + "/tools/volrover-goldens/inputs/" + rel);
  pts_t p;
  double x, y, z;
  while (in >> x >> y >> z)
    p.push_back({x, y, z});
  return p;
}

std::string describe(const cvc::super_secondary_result &r) {
  std::ostringstream d;
  d << r.points << " points: " << r.features.size() << " segments, " << r.segments.size()
    << " shown; " << r.surface.num_tris() << " surface triangles; " << r.segmented_cells << " of "
    << r.inside_cells << " inside cells segmented";
  for (std::size_t k = 0; k < std::min<std::size_t>(r.features.size(), 6); ++k) {
    const cvc::super_secondary_segment &f = r.features[k];
    d << "\n  " << k << ": volume " << f.volume << ", " << f.cells << " cells, " << f.maxima
      << " maxima, shown " << f.shown;
  }
  for (const std::string &w : r.warnings)
    d << "\n  warning: " << w;
  return d.str();
}

class SuperSecondary : public ::testing::Test {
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

double enclosed(const cvc::geometry &g) {
  double v = 0.0;
  for (const auto &t : g.const_tris())
    v += det3(g.const_points()[t[0]], g.const_points()[t[1]], g.const_points()[t[2]]) / 6.0;
  return v;
}

// Each directed edge matched by its reverse: closed and consistently oriented.
::testing::AssertionResult closed(const cvc::geometry &g) {
  std::map<std::pair<int, int>, int> edges;
  for (const auto &t : g.const_tris())
    for (int k = 0; k < 3; ++k)
      edges[{int(t[std::size_t(k)]), int(t[std::size_t((k + 1) % 3)])}]++;
  for (const auto &[uv, n] : edges) {
    auto back = edges.find({uv.second, uv.first});
    if (back == edges.end() || back->second != n)
      return ::testing::AssertionFailure()
             << "edge " << uv.first << "-" << uv.second << " is not matched";
  }
  return ::testing::AssertionSuccess();
}

// Points: input points in input order (index), each used.
void check_points(const pts_t &in, const cvc::geometry &g, const std::vector<std::size_t> &index) {
  ASSERT_EQ(index.size(), g.const_points().size());
  std::vector<bool> used(index.size(), false);
  for (std::size_t i = 0; i < index.size(); ++i) {
    ASSERT_LT(index[i], in.size());
    if (i)
      EXPECT_LT(index[i - 1], index[i]) << "in input order";
    for (int k = 0; k < 3; ++k)
      ASSERT_EQ(g.const_points()[i][std::size_t(k)], in[index[i]][std::size_t(k)]);
  }
  for (const auto &t : g.const_tris())
    for (int k = 0; k < 3; ++k) {
      ASSERT_LT(t[std::size_t(k)], index.size());
      used[t[std::size_t(k)]] = true;
    }
  EXPECT_TRUE(std::all_of(used.begin(), used.end(), [](bool u) { return u; }));
}

// The surface is closed, faces out; each shown segment is closed, faces out of itself and encloses
// its volume, every point in its colour; the segments are sorted and the first `segments` shown.
void check_output(const pts_t &in, const cvc::super_secondary_params &p,
                  const cvc::super_secondary_result &r) {
  ASSERT_EQ(r.points, in.size());
  check_points(in, r.surface, r.point_index);
  EXPECT_TRUE(closed(r.surface));
  if (r.surface.num_tris())
    EXPECT_GT(enclosed(r.surface), 0.0) << "the surface faces out";
  const std::size_t shown = std::min<std::size_t>(r.features.size(), std::size_t(p.segments));
  ASSERT_EQ(r.segments.size(), shown);
  ASSERT_EQ(r.segment_point_index.size(), shown);
  std::size_t cells = 0;
  for (std::size_t k = 0; k < r.features.size(); ++k) {
    const cvc::super_secondary_segment &f = r.features[k];
    if (k)
      EXPECT_LE(f.volume, r.features[k - 1].volume) << "largest first";
    EXPECT_GT(f.volume, 0.0);
    EXPECT_GE(f.cells, 1u);
    EXPECT_GE(f.maxima, 1u);
    EXPECT_EQ(f.shown, k < shown ? int(k) : -1);
    cells += f.cells;
  }
  EXPECT_EQ(cells, r.segmented_cells);
  EXPECT_LE(r.segmented_cells, r.inside_cells);
  EXPECT_LE(r.inside_cells, r.cells);
  for (std::size_t k = 0; k < shown; ++k) {
    SCOPED_TRACE(k);
    const cvc::geometry &g = r.segments[k];
    check_points(in, g, r.segment_point_index[k]);
    EXPECT_GT(g.num_tris(), 0u);
    EXPECT_TRUE(closed(g));
    EXPECT_NEAR(enclosed(g), r.features[k].volume, 1e-9 * std::max(1.0, r.features[k].volume))
        << "a segment's facets face out of it and enclose its cells";
    ASSERT_EQ(g.const_colors().size(), g.num_points());
    for (const auto &c : g.const_colors())
      EXPECT_EQ(c, r.features[k].color);
    if (k)
      EXPECT_NE(r.features[k].color, r.features[k - 1].color);
  }
}

// ---- T3: known shapes -------------------------------------------------------------------------

TEST_F(SuperSecondary, TheDumbbellsBallsAreItsLargestSegments) {
  // Two balls joined by a narrow neck: each ball's maxima merge (their facets are wide), the
  // neck's small facets keep the two apart, so the two largest segments are the balls, of the
  // same size, most of the inside between them.
  const pts_t in = read_pts("skeleton/dumbbell.pts");
  ASSERT_FALSE(in.empty());
  const cvc::super_secondary_result r = cvc::super_secondary_structures(in);
  check_output(in, {}, r);
  ASSERT_GE(r.features.size(), 2u) << describe(r);
  const double a = r.features[0].volume, b = r.features[1].volume;
  EXPECT_NEAR(b, a, 0.15 * a) << describe(r);
  EXPECT_GT(a + b, 0.6 * enclosed(r.surface)) << describe(r);
  std::cout << "dumbbell: " << describe(r) << "\n";
}

TEST_F(SuperSecondary, TheMergeRatioMergesWideNeighbours) {
  // A merge ratio of 0 merges nothing: every maximum inside the surface is a segment of its own.
  // Raising it merges, the cells and maxima the same, grouped differently; the legacy default
  // (0.3 * 0.3, squared again) merges nothing either.
  const pts_t in = read_pts("secondary/helices_and_sheet.pts");
  ASSERT_FALSE(in.empty());
  std::size_t most = 0, cells = 0, maxima = 0;
  for (double mr : {0.0, 0.09, 1.2, 2.0}) {
    SCOPED_TRACE(mr);
    cvc::super_secondary_params p;
    p.merge_ratio = mr;
    const cvc::super_secondary_result r = cvc::super_secondary_structures(in, p);
    check_output(in, p, r);
    std::size_t n = 0, m = 0;
    for (const cvc::super_secondary_segment &f : r.features) {
      n += f.cells;
      m += f.maxima;
    }
    if (mr == 0.0) {
      for (const cvc::super_secondary_segment &f : r.features)
        EXPECT_EQ(f.maxima, 1u);
      most = r.features.size();
      cells = n;
      maxima = m;
    } else if (mr == 0.09) {
      EXPECT_EQ(r.features.size(), most) << "0.09 squared merges nothing";
    } else {
      EXPECT_LT(r.features.size(), most);
    }
    EXPECT_EQ(n, cells);
    EXPECT_EQ(m, maxima);
    std::cout << "merge ratio " << mr << ": " << r.features.size() << " segments\n";
  }
}

TEST_F(SuperSecondary, UsesTheTightCoconeParameters) {
  // The legacy library read flatness_ratio, cocone_phi and flat_phi and ran Tight Cocone with its
  // constants; the port uses them. With the constants the surface is Tight Cocone's, triangle for
  // triangle; with others it is Tight Cocone's with those, and on a noisy sample some of them
  // change it.
  const pts_t in = read_pts("tightcocone/noisy_sphere.pts");
  ASSERT_FALSE(in.empty());
  const cvc::super_secondary_result r = cvc::super_secondary_structures(in);
  const cvc::tight_cocone_result tc = cvc::tight_cocone(in);
  EXPECT_EQ(r.surface.const_tris(), tc.surface.const_tris());
  EXPECT_EQ(r.surface.const_points(), tc.surface.const_points());
  EXPECT_EQ(r.point_index, tc.point_index);
  struct angles {
    double cocone_phi, flat_phi, flatness_ratio;
  };
  int changed = 0;
  for (const angles a :
       {angles{0.1, 1.0471975511965976, 1.44}, angles{1.2, 1.0471975511965976, 1.44},
        angles{0.39269908169872414, 0.3, 1.44},
        angles{0.39269908169872414, 1.0471975511965976, 4.0}}) {
    SCOPED_TRACE(a.cocone_phi);
    cvc::super_secondary_params p;
    cvc::tight_cocone_params tp;
    p.cocone_phi = tp.cocone_phi = a.cocone_phi;
    p.flat_phi = tp.flat_phi = a.flat_phi;
    p.flatness_ratio = tp.flatness_ratio = a.flatness_ratio;
    const cvc::super_secondary_result q = cvc::super_secondary_structures(in, p);
    check_output(in, p, q);
    EXPECT_EQ(q.surface.const_tris(), cvc::tight_cocone(in, tp).surface.const_tris());
    changed += q.surface.const_tris() != r.surface.const_tris();
  }
  EXPECT_GT(changed, 0) << "some of these angles change the noisy sphere's surface";
}

TEST_F(SuperSecondary, RobustCoconeFirst) {
  // A noisy sphere: Robust Cocone leaves out the points off the surface, and the segments are of
  // the shape through the rest, as Tight Cocone's robust surface is. (The legacy library ran
  // Robust Cocone before computing the cells' Voronoi vertices, so it measured the big balls from
  // unset points: MatchesTheLegacyLibrary says what that gave.)
  const pts_t in = read_pts("tightcocone/noisy_sphere.pts");
  ASSERT_FALSE(in.empty());
  cvc::super_secondary_params p;
  p.robust = true;
  const cvc::super_secondary_result r = cvc::super_secondary_structures(in, p);
  check_output(in, p, r);
  cvc::tight_cocone_params tp;
  tp.robust = true;
  const cvc::tight_cocone_result tc = cvc::tight_cocone(in, tp);
  EXPECT_EQ(r.robust_dropped, tc.robust_dropped);
  EXPECT_GT(r.robust_dropped, 0u);
  EXPECT_EQ(r.surface.const_tris(), tc.surface.const_tris());
  EXPECT_FALSE(r.features.empty()) << describe(r);
}

TEST_F(SuperSecondary, ShowsTheCountAskedFor) {
  const pts_t in = read_pts("secondary/helices_and_sheet.pts");
  cvc::super_secondary_params p;
  p.segments = 2;
  const cvc::super_secondary_result r = cvc::super_secondary_structures(in, p);
  check_output(in, p, r);
  EXPECT_EQ(r.segments.size(), std::min<std::size_t>(2, r.features.size()));
  p.segments = 0;
  const cvc::super_secondary_result none = cvc::super_secondary_structures(in, p);
  check_output(in, p, none);
  EXPECT_TRUE(none.segments.empty());
  ASSERT_EQ(none.features.size(), r.features.size());
  for (std::size_t k = 0; k < r.features.size(); ++k)
    EXPECT_EQ(none.features[k].volume, r.features[k].volume) << k;
}

// ---- T5: bad and degenerate input --------------------------------------------------------------

template <class F> std::string error_of(F f) {
  try {
    f();
  } catch (const cvc::super_secondary_error &e) {
    return e.what();
  }
  return "";
}

TEST_F(SuperSecondary, BadInputThrowsWithAReason) {
  EXPECT_NE(error_of([] {
              cvc::super_secondary_structures(pts_t{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}});
            }).find("3"),
            std::string::npos);
  pts_t plane;
  for (int i = 0; i < 30; ++i)
    plane.push_back({double(i % 6), double(i / 6), 1.0});
  EXPECT_NE(error_of([&] { cvc::super_secondary_structures(plane); }).find("one plane"),
            std::string::npos);
  pts_t bad = read_pts("skeleton/capsule.pts");
  bad[5][1] = std::nan("");
  EXPECT_FALSE(error_of([&] { cvc::super_secondary_structures(bad); }).empty());
  cvc::super_secondary_params p;
  p.merge_ratio = -1.0;
  EXPECT_NE(error_of([&] {
              cvc::super_secondary_structures(read_pts("skeleton/capsule.pts"), p);
            }).find("merge_ratio"),
            std::string::npos);
  p = {};
  p.segments = -1;
  EXPECT_NE(error_of([&] {
              cvc::super_secondary_structures(read_pts("skeleton/capsule.pts"), p);
            }).find("segments"),
            std::string::npos);
}

TEST_F(SuperSecondary, DuplicatesAreMergedAndCounted) {
  pts_t in = read_pts("skeleton/capsule.pts");
  const std::size_t n = in.size();
  in.push_back(in[3]);
  in.push_back(in[10]);
  const cvc::super_secondary_result r = cvc::super_secondary_structures(in);
  check_output(in, {}, r);
  EXPECT_EQ(r.duplicates, 2u);
  for (std::size_t i : r.point_index)
    EXPECT_LT(i, n) << "a duplicate is never a surface point: its first occurrence is";
}

// ---- T6: no singletons -----------------------------------------------------------------------

bool same(const cvc::super_secondary_result &a, const cvc::super_secondary_result &b) {
  if (a.features.size() != b.features.size() || a.segments.size() != b.segments.size())
    return false;
  for (std::size_t k = 0; k < a.features.size(); ++k) {
    const cvc::super_secondary_segment &x = a.features[k], &y = b.features[k];
    if (x.volume != y.volume || x.cells != y.cells || x.maxima != y.maxima || x.shown != y.shown ||
        x.color != y.color)
      return false;
  }
  for (std::size_t k = 0; k < a.segments.size(); ++k)
    if (a.segments[k].const_points() != b.segments[k].const_points() ||
        a.segments[k].const_tris() != b.segments[k].const_tris() ||
        a.segments[k].const_colors() != b.segments[k].const_colors())
      return false;
  return a.surface.const_points() == b.surface.const_points() &&
         a.surface.const_tris() == b.surface.const_tris() && a.point_index == b.point_index &&
         a.segment_point_index == b.segment_point_index && a.points == b.points &&
         a.duplicates == b.duplicates && a.robust_dropped == b.robust_dropped &&
         a.cells == b.cells && a.inside_cells == b.inside_cells &&
         a.segmented_cells == b.segmented_cells && a.warnings == b.warnings;
}

TEST_F(SuperSecondary, CallsAreIndependent) {
  const pts_t a = read_pts("skeleton/dumbbell.pts"), b = read_pts("skeleton/capsule.pts");
  cvc::super_secondary_params pa, pb;
  pb.merge_ratio = 2.0;
  pb.segments = 3;
  pb.flatness_ratio = 1.3;
  const cvc::super_secondary_result ra = cvc::super_secondary_structures(a, pa),
                                    rb = cvc::super_secondary_structures(b, pb);
  EXPECT_TRUE(same(cvc::super_secondary_structures(b, pb), rb));
  EXPECT_TRUE(same(cvc::super_secondary_structures(a, pa), ra));
  cvc::super_secondary_result ta, tb;
  std::thread t1([&] { ta = cvc::super_secondary_structures(a, pa); });
  std::thread t2([&] { tb = cvc::super_secondary_structures(b, pb); });
  t1.join();
  t2.join();
  EXPECT_TRUE(same(ta, ra));
  EXPECT_TRUE(same(tb, rb));
}

TEST_F(SuperSecondary, TwoAppsAtOnce) {
  cvc::app a1, a2;
  const pts_t in = read_pts("secondary/helices_and_sheet.pts");
  cvc::super_secondary_params p1, p2;
  p1.segments = 2;
  p2.segments = 5;
  p2.merge_ratio = 2.0;
  cvc::params_to_state(p1, cvc::state::instance(a1)("doc.shape.super_secondary"));
  cvc::params_to_state(p2, cvc::state::instance(a2)("doc.shape.super_secondary"));

  struct run {
    cvc::app *app;
    cvc::super_secondary_params params;
    cvc::super_secondary_result result;
    int pid = -1;
  } runs[2] = {{&a1, {}, {}}, {&a2, {}, {}}};
  for (run &r : runs) {
    const auto read = cvc::params_from_state<cvc::super_secondary_params>(
        cvc::state::instance(*r.app)("doc.shape.super_secondary"));
    ASSERT_TRUE(read.ok()) << read.message();
    r.params = read.value;
    std::shared_ptr<cvc::result_job<cvc::super_secondary_result>> job(
        cvc::super_secondary_job(in, r.params));
    auto keys = std::make_shared<cvc::job_keys>(r.app->root(), "doc.shape.job");
    cvc::sliced_task_options o;
    o.kind = "super_secondary";
    o.threading = cvc::sliced_threading::cooperative;
    r.pid = cvc::schedule_published_job(
        *r.app, job, o, keys, "segmenting...", [&r](cvc::sliced_job &j) {
          r.result = static_cast<cvc::result_job<cvc::super_secondary_result> &>(j).take_result();
        });
    ASSERT_GE(r.pid, 0);
  }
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
  EXPECT_EQ(runs[0].params.segments, 2);
  EXPECT_EQ(runs[1].params.segments, 5);
  EXPECT_TRUE(same(runs[0].result, cvc::super_secondary_structures(in, p1)));
  EXPECT_TRUE(same(runs[1].result, cvc::super_secondary_structures(in, p2)));
  for (cvc::app *a : {&a1, &a2})
    EXPECT_EQ(a->root()("doc.shape.job")("status").value().rfind("done", 0), 0u)
        << a->root()("doc.shape.job")("status").value();
}

// ---- T7: resumable -------------------------------------------------------------------------

TEST_F(SuperSecondary, StepperIsResumable) {
  const pts_t p = read_pts("skeleton/capsule.pts");
  cvc::test::t7_subject<cvc::super_secondary_stepper, cvc::super_secondary_result> s;
  s.name = "super_secondary capsule";
  s.make = [p] { return std::make_unique<cvc::super_secondary_stepper>(p); };
  s.take = [](cvc::super_secondary_stepper &st) { return st.take(); };
  s.equal = same;
  s.blocking = [p] { return cvc::super_secondary_structures(p); };
  const cvc::test::t7_report r = cvc::test::run_t7(s);
  for (const char *phase :
       {"checking", "ordering", "inserting", "compacting", "circumcentres", "building", "voronoi",
        "tight cocone", "maxima", "merging", "volumes", "sorting", "surface", "segments"})
    EXPECT_NE(std::find(r.phases.begin(), r.phases.end(), phase), r.phases.end()) << phase;
  EXPECT_LT(r.slowest_step_ms, 1000.0);
}

TEST_F(SuperSecondary, ACancelledJobGivesNothing) {
  auto job = cvc::super_secondary_job(read_pts("skeleton/dumbbell.pts"));
  for (int i = 0; i < 40; ++i)
    job->step(64);
  job->cancel();
  job->step(64);
  EXPECT_TRUE(job->done());
  EXPECT_TRUE(job->cancelled());
  EXPECT_FALSE(job->has_result());
}

// ---- T8: the parameter table -------------------------------------------------------------------

TEST(SuperSecondaryParams, OnTheStateTree) {
  cvc::app app;
  cvc::state &node = cvc::state::instance(app)("doc.mesh.super_secondary");
  cvc::super_secondary_params p;
  p.robust = true;
  p.big_ball_ratio = 0.5;
  p.theta_if = 0.1;
  p.theta_ff = 0.2;
  p.cocone_phi = 1.0 / 3.0;
  p.sharp_phi = 2.0;
  p.flat_phi = 0.9;
  p.flatness_ratio = 1.7;
  p.merge_ratio = 0.75;
  p.segments = 4;
  ASSERT_TRUE(cvc::params_validate(p).empty());
  cvc::params_to_state(p, node);
  const auto back = cvc::params_from_state<cvc::super_secondary_params>(node);
  ASSERT_TRUE(back.ok()) << back.message();
  std::size_t fields = 0;
  cvc::for_each_param<cvc::super_secondary_params>([&](const auto &f) {
    EXPECT_EQ(back.value.*(f.member), p.*(f.member)) << f.name;
    EXPECT_FALSE(node(f.name).property("doc").empty()) << f.name;
    ++fields;
  });
  EXPECT_EQ(fields, 10u);

  cvc::state &fresh = cvc::state::instance(app)("doc.other.super_secondary");
  const auto seeded = cvc::params_from_state<cvc::super_secondary_params>(fresh);
  EXPECT_TRUE(seeded.ok()) << seeded.message();
  EXPECT_EQ(fresh("merge_ratio").value(), "1.2");
  EXPECT_EQ(fresh("segments").value(), "10");
  EXPECT_EQ(fresh("robust").value(), "0");
  EXPECT_EQ(fresh("cocone_phi").property("unit"), "rad");
  fresh("segments").value("several");
  const auto bad = cvc::params_from_state<cvc::super_secondary_params>(fresh);
  EXPECT_FALSE(bad.ok());
  EXPECT_NE(bad.message().find("segments"), std::string::npos) << bad.message();
}

// ---- T1: legacy parity (tools/volrover-goldens) ---------------------------------------------

// A case of inputs/supersecondary/<case>.json: its points' file and the legacy Parameters it ran
// with (the dialog's names: merge_ratio, seg_number, robust, bb_ratio, theta_if, theta_ff).
struct legacy_case {
  std::string input;
  cvc::super_secondary_params params;
};

legacy_case read_case_json(const std::string &name) {
  std::ifstream in(std::string(CVC_REPO_DIR) + "/tools/volrover-goldens/inputs/supersecondary/" +
                   name + ".json");
  std::stringstream ss;
  ss << in.rdbuf();
  const std::string text = ss.str();
  legacy_case c;
  auto has = [&](const char *key) {
    return text.find(std::string("\"") + key + "\"") != std::string::npos;
  };
  auto number = [&](const char *key) {
    const std::size_t at = text.find(std::string("\"") + key + "\"");
    return std::stod(text.substr(text.find(':', at) + 1));
  };
  const std::size_t at = text.find("\"input\"");
  if (at != std::string::npos) {
    const std::size_t a = text.find('"', text.find(':', at) + 1) + 1;
    c.input = text.substr(a, text.find('"', a) - a);
  }
  // The legacy Parameters' defaults where the case leaves a field out.
  c.params.merge_ratio = has("merge_ratio") ? number("merge_ratio") : 0.3 * 0.3;
  c.params.segments = has("seg_number") ? int(number("seg_number")) : 30;
  c.params.robust = has("robust") && number("robust") != 0;
  if (has("bb_ratio"))
    c.params.big_ball_ratio = number("bb_ratio");
  if (has("theta_if"))
    c.params.theta_if = number("theta_if");
  if (has("theta_ff"))
    c.params.theta_ff = number("theta_ff");
  return c;
}

// A golden: what supersecondary_driver.cpp wrote for the legacy library's run.
struct golden {
  struct segment {
    double volume;
    long cells, maxima;
  };
  std::vector<segment> segments;
  pts_t points;
  std::vector<std::array<int, 3>> surface;
  std::vector<std::array<int, 4>> segment_tris; // k, a, b, c
  std::vector<std::array<int, 4>> outside;
  std::vector<std::array<int, 3>> cocone;
};

golden read_golden(const std::string &name) {
  std::ifstream in(std::string(CVC_REPO_DIR) +
                   "/src/cvc/tests/data/volrover-goldens/supersecondary/" + name + ".sss.txt");
  golden g;
  std::string line;
  while (std::getline(in, line)) {
    std::istringstream s(line);
    char tag = 0;
    s >> tag;
    if (tag == 'F') {
      golden::segment f{};
      s >> f.volume >> f.cells >> f.maxima;
      g.segments.push_back(f);
    } else if (tag == 'V') {
      std::array<double, 3> p;
      s >> p[0] >> p[1] >> p[2];
      g.points.push_back(p);
    } else if (tag == 'S') {
      std::array<int, 3> t;
      s >> t[0] >> t[1] >> t[2];
      g.surface.push_back(t);
    } else if (tag == 'G') {
      std::array<int, 4> t;
      s >> t[0] >> t[1] >> t[2] >> t[3];
      g.segment_tris.push_back(t);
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

// A triangle by its corners' coordinates, sorted: the legacy facets face either way.
using tri_key = std::array<std::array<double, 3>, 3>;
tri_key key_of(std::array<double, 3> a, std::array<double, 3> b, std::array<double, 3> c) {
  tri_key k{{a, b, c}};
  std::sort(k.begin(), k.end());
  return k;
}
std::multiset<tri_key> tris_of(const pts_t &pts, const std::vector<std::array<int, 3>> &tris) {
  std::multiset<tri_key> s;
  for (const auto &t : tris)
    s.insert(key_of(pts[std::size_t(t[0])], pts[std::size_t(t[1])], pts[std::size_t(t[2])]));
  return s;
}
std::multiset<tri_key> tris_of(const cvc::geometry &g) {
  std::multiset<tri_key> s;
  const auto &p = g.const_points();
  auto at = [&](std::size_t i) { return std::array<double, 3>{p[i][0], p[i][1], p[i][2]}; };
  for (const auto &t : g.const_tris())
    s.insert(key_of(at(t[0]), at(t[1]), at(t[2])));
  return s;
}
std::vector<std::multiset<tri_key>> segments_of(const golden &g) {
  std::vector<std::multiset<tri_key>> out;
  for (const auto &t : g.segment_tris) {
    if (out.size() <= std::size_t(t[0]))
      out.resize(std::size_t(t[0]) + 1);
    out[std::size_t(t[0])].insert(key_of(g.points[std::size_t(t[1])], g.points[std::size_t(t[2])],
                                         g.points[std::size_t(t[3])]));
  }
  return out;
}

const char *const legacy_cases[] = {"dumbbell", "capsule", "helices_and_sheet",
                                    "helices_and_sheet_legacy_defaults", "1grl"};
// The cases whose segments do not depend on the order the merges are tried in: compared exactly
// after Tight Cocone. 1GRL's largest segments merge 140 and more maxima.
bool order_free(const std::string &name) { return name != "1grl"; }

// The port's stages after Tight Cocone, on the legacy library's marking: the surface, as sets of
// corners; and every segment (cells, maxima, volume to 1e-12 of it: summed in another order) and
// every returned segment's facets, where `exact`. Not exact: club_segment compares a merged
// segment by its larger maximum, so which neighbours merge depends on the order it meets their
// facets in, CGAL's cell order in the legacy and tet_complex's in the port. Then the segments are
// the same cells grouped differently: the same segmented cells, total volume (to 1e-9) and
// maxima, and as many segments to 5%.
void check_stages(const std::string &name, bool exact) {
  SCOPED_TRACE(name);
  const legacy_case c = read_case_json(name);
  ASSERT_FALSE(c.input.empty()) << "no case " << name;
  const pts_t in = read_pts(c.input);
  const golden g = read_golden(name);
  ASSERT_FALSE(g.points.empty()) << "no golden for " << name;
  const std::vector<int> idx = input_index(g, in);
  ASSERT_TRUE(std::find(idx.begin(), idx.end(), -1) == idx.end());
  const cvc::super_secondary_result r =
      cvc::super_secondary_detail::super_secondary_marked(in, c.params, marking_of(g, idx));
  check_output(in, c.params, r);
  EXPECT_TRUE(tris_of(r.surface) == tris_of(g.points, g.surface)) << "the surfaces differ";
  if (!exact) {
    long cells_g = 0, cells_r = 0, maxima_g = 0, maxima_r = 0;
    double volume_g = 0, volume_r = 0;
    for (const golden::segment &f : g.segments) {
      cells_g += f.cells;
      maxima_g += f.maxima;
      volume_g += f.volume;
    }
    for (const cvc::super_secondary_segment &f : r.features) {
      cells_r += long(f.cells);
      maxima_r += long(f.maxima);
      volume_r += f.volume;
    }
    EXPECT_EQ(cells_r, cells_g);
    EXPECT_EQ(maxima_r, maxima_g);
    EXPECT_NEAR(volume_r, volume_g, 1e-9 * volume_g);
    EXPECT_NEAR(double(r.features.size()), double(g.segments.size()),
                0.05 * double(g.segments.size()));
    std::cout << name << ": the legacy marking gives " << g.segments.size()
              << " segments, the port " << r.features.size() << ": the same " << cells_g
              << " cells, " << maxima_g << " maxima and volume " << volume_g
              << ", merged in another order\n";
    return;
  }
  ASSERT_EQ(r.features.size(), g.segments.size()) << describe(r);
  for (std::size_t k = 0; k < g.segments.size(); ++k) {
    EXPECT_EQ(long(r.features[k].cells), g.segments[k].cells) << k;
    EXPECT_EQ(long(r.features[k].maxima), g.segments[k].maxima) << k;
    EXPECT_NEAR(r.features[k].volume, g.segments[k].volume, 1e-12 * g.segments[k].volume) << k;
  }
  const std::vector<std::multiset<tri_key>> want = segments_of(g);
  const std::size_t shown = std::min<std::size_t>(r.segments.size(), 100);
  ASSERT_EQ(want.size(), shown);
  for (std::size_t k = 0; k < shown; ++k)
    EXPECT_TRUE(tris_of(r.segments[k]) == want[k]) << "segment " << k << "'s facets differ";
  std::cout << name << ": the legacy marking gives " << g.segments.size() << " segments, " << shown
            << " returned, all equal\n";
}

TEST_F(SuperSecondary, MatchesTheLegacyLibraryAfterTightCocone) {
  // SuperSecondaryStructures' own stages (S_max inside the surface, by radius, with the merge
  // ratio; the surface; the segments), from the legacy library's Tight Cocone marking: the same
  // segments, surface and facets.
  for (const char *name : legacy_cases)
    check_stages(name, order_free(name));
}

TEST_F(SuperSecondary, MatchesTheLegacyLibrary) {
  // The whole pipeline, with the legacy constants (the defaults) for Tight Cocone. On the four
  // small cases the port's Tight Cocone marks the legacy's cells and the result is the legacy's:
  // the same surface, and every segment of more than a hundred cells with its cells and volume
  // (to 5%, as the other ports' A/Bs allow for Tight Cocone's cell order). On 1GRL a few cells by
  // the surface are marked differently, and the merges meet their facets in another order
  // (check_stages): the segmented volume is the legacy's to 1%, and there are as many segments to
  // 10%. On noisy_sphere_robust the legacy ran Robust Cocone before computing the cells' Voronoi
  // vertices (supersecondary_structures.cpp:273, initialize() and the Voronoi vertices only at 315;
  // TightCocone computes them first, tight_cocone.cpp:643-652), so it measured the big balls from
  // unset points and kept other points; the port's is Tight Cocone's robust surface
  // (RobustCoconeFirst), and only the legacy's numbers are printed.
  for (const char *name : {"dumbbell", "capsule", "helices_and_sheet",
                           "helices_and_sheet_legacy_defaults", "1grl", "noisy_sphere_robust"}) {
    SCOPED_TRACE(name);
    const legacy_case c = read_case_json(name);
    ASSERT_FALSE(c.input.empty()) << "no case " << name;
    const pts_t in = read_pts(c.input);
    const golden g = read_golden(name);
    ASSERT_FALSE(g.points.empty()) << "no golden for " << name;
    const cvc::super_secondary_result r = cvc::super_secondary_structures(in, c.params);
    check_output(in, c.params, r);
    const std::string n = name;
    double volume_g = 0, volume_r = 0;
    for (const golden::segment &f : g.segments)
      volume_g += f.volume;
    for (const cvc::super_secondary_segment &f : r.features)
      volume_r += f.volume;
    const bool same_surface = tris_of(r.surface) == tris_of(g.points, g.surface);
    std::cout << name << ": legacy " << g.segments.size() << " segments, volume " << volume_g
              << ", surface " << g.surface.size() << " triangles; port " << r.features.size()
              << ", volume " << volume_r << ", " << r.surface.num_tris() << " triangles"
              << (same_surface ? ", the same surface" : "") << "\n";
    if (n == "noisy_sphere_robust")
      continue;
    if (n == "1grl") {
      EXPECT_NEAR(volume_r, volume_g, 0.01 * volume_g);
      EXPECT_NEAR(double(r.features.size()), double(g.segments.size()),
                  0.10 * double(g.segments.size()));
      continue;
    }
    EXPECT_TRUE(same_surface);
    std::vector<golden::segment> big_g, big_r;
    for (const golden::segment &f : g.segments)
      if (f.cells > 100)
        big_g.push_back(f);
    for (const cvc::super_secondary_segment &f : r.features)
      if (f.cells > 100)
        big_r.push_back({f.volume, long(f.cells), long(f.maxima)});
    ASSERT_EQ(big_r.size(), big_g.size());
    for (std::size_t k = 0; k < big_g.size(); ++k) {
      EXPECT_NEAR(double(big_r[k].cells), double(big_g[k].cells), 0.05 * big_g[k].cells) << k;
      EXPECT_NEAR(big_r[k].volume, big_g[k].volume, 0.05 * big_g[k].volume) << k;
    }
  }
}

} // namespace
