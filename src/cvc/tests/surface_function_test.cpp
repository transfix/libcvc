/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol::surface_function (cvc/mol/surface_function.h, the roadmap's T6: TexMol's Curvatures and
// ColorSurfaceByFunction). The port-test matrix (VOLROVER plan §1.7): T2 known shapes -- a sphere's
// curvature is 1/R in size -- T3 the colours, T5 bad input, T6 two apps at once, T7 budgets,
// progress, cancel and the job form, plus the component and its document.
//
// The A/B against TexMol's own numbers is in tools/texmol-goldens (curvature_legacy), whose goldens
// this file reads where they are there.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/uri.h>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/geometry_file_io.h>
#include <cvc/mol/molecule.h>
#include <cvc/mol/molecule_intrinsics.h>
#include <cvc/mol/surface_function.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace cvc;
namespace fs = std::filesystem;

namespace {

// A molecule of the atoms given: x, y, z, radius, charge.
mol::molecule atoms(const std::vector<std::array<double, 5>> &list) {
  mol::molecule m;
  int serial = 1;
  for (const std::array<double, 5> &a : list) {
    mol::atom at;
    at.serial = serial++;
    at.name = "C";
    at.element = "C";
    at.residue = "UNK";
    at.chain = "A";
    at.residue_seq = 1;
    at.x = a[0];
    at.y = a[1];
    at.z = a[2];
    at.radius = a[3];
    at.charge = a[4];
    at.table_row = -1; // a PQR's own charge: blur_weight takes the atom's
    m.atoms.push_back(at);
  }
  return m;
}

// A geometry of the points given, with no triangles: all surface_function reads is the points.
std::shared_ptr<const geometry> points_of(const std::vector<std::array<double, 3>> &list) {
  auto g = std::make_shared<geometry>();
  for (const std::array<double, 3> &p : list)
    g->points().push_back({p[0], p[1], p[2]});
  return g;
}

// Points on a sphere of radius `r` about the origin, spread over it (a Fibonacci spiral).
std::vector<std::array<double, 3>> sphere_points(double r, int n) {
  std::vector<std::array<double, 3>> out;
  const double golden = 3.14159265358979323846 * (3.0 - std::sqrt(5.0));
  for (int i = 0; i < n; ++i) {
    const double y = 1.0 - 2.0 * (static_cast<double>(i) + 0.5) / static_cast<double>(n);
    const double rad = std::sqrt(std::max(1.0 - y * y, 0.0));
    const double th = golden * static_cast<double>(i);
    out.push_back({r * std::cos(th) * rad, r * y, r * std::sin(th) * rad});
  }
  return out;
}

} // namespace

// ---- T2: known shapes ---------------------------------------------------------------------

// One atom's Gaussian is a function of |x| alone, so its level sets are spheres and the curvature
// at radius R is a sphere's magnitude: 1/R for the mean, 1/R^2 for the Gaussian, k1 = k2. The sign
// is the gradient's, and phi falls outward (B is negative), so the normal grad phi / |grad phi|
// points IN, at the atom -- which turns the mean and the principal curvatures negative and leaves
// the Gaussian one, a product of two, positive. That is TexMol's own convention
// (cvc/mol/surface_function.h), and the A/B at the foot of this file holds the port to it.
TEST(MolSurfaceFunction, OneAtomsLevelSetIsASphere) {
  app app;
  const mol::molecule m = atoms({{0, 0, 0, 2.0, 0.0}});
  const double radius = 2.0;
  const std::shared_ptr<const geometry> s = points_of(sphere_points(radius, 64));
  mol::surface_function_params p;
  p.value = mol::surface_value::mean_curvature;
  p.cutoff = 1e-20; // TexMol's own floor: the whole blob
  const mol::surface_function_result r = mol::surface_function(app, m, s, p);
  ASSERT_EQ(r.values.size(), 64u);
  EXPECT_EQ(r.flat, 0u);
  for (const double h : r.values)
    EXPECT_NEAR(h, -1.0 / radius, 1e-9) << "a sphere of radius " << radius;

  mol::surface_function_params q = p;
  q.value = mol::surface_value::gaussian_curvature;
  const mol::surface_function_result g = mol::surface_function(app, m, s, q);
  for (const double k : g.values)
    EXPECT_NEAR(k, 1.0 / (radius * radius), 1e-9);

  // k1 and k2 are both -1/R there, so H^2 - K is 0 and neither is the other's mirror.
  for (const mol::surface_value which : {mol::surface_value::k1, mol::surface_value::k2}) {
    mol::surface_function_params k = p;
    k.value = which;
    const mol::surface_function_result kr = mol::surface_function(app, m, s, k);
    for (const double v : kr.values)
      EXPECT_NEAR(v, -1.0 / radius, 1e-7);
  }
}

// Further out the same atom's level set is a wider sphere: the curvature falls as 1/R.
TEST(MolSurfaceFunction, CurvatureFallsWithTheRadius) {
  app app;
  const mol::molecule m = atoms({{0, 0, 0, 2.0, 0.0}});
  mol::surface_function_params p;
  p.value = mol::surface_value::mean_curvature;
  p.cutoff = 1e-20;
  for (const double radius : {1.0, 2.0, 4.0, 6.0}) {
    const mol::surface_function_result r =
        mol::surface_function(app, m, points_of(sphere_points(radius, 16)), p);
    for (const double h : r.values)
      EXPECT_NEAR(h, -1.0 / radius, 1e-8) << "at radius " << radius;
  }
}

// The charge values are the charges': a positive atom gives a positive density nearby, a negative
// one a negative density, and the average is the mean of the atoms in range, whatever their
// distance.
TEST(MolSurfaceFunction, ChargesKeepTheirSign) {
  app app;
  const mol::molecule m = atoms({{-3, 0, 0, 2.0, +1.0}, {3, 0, 0, 2.0, -2.0}});
  const std::shared_ptr<const geometry> s = points_of({{-3, 0, 2.0}, {3, 0, 2.0}, {0, 0, 0}});
  mol::surface_function_params p;
  p.value = mol::surface_value::charge_density;
  p.distance = 12.5;
  const mol::surface_function_result d = mol::surface_function(app, m, s, p);
  ASSERT_EQ(d.values.size(), 3u);
  EXPECT_GT(d.values[0], 0.0) << "beside the positive atom";
  EXPECT_LT(d.values[1], 0.0) << "beside the negative atom";
  EXPECT_LT(d.values[2], 0.0) << "in the middle, the larger charge wins";
  // The density at a point on an atom's own radius is its charge times exp(0) = its charge, plus
  // whatever the far atom adds (little, six Å away).
  EXPECT_NEAR(d.values[0], 1.0, 0.05);

  mol::surface_function_params q = p;
  q.value = mol::surface_value::charge_average;
  const mol::surface_function_result a = mol::surface_function(app, m, s, q);
  for (const double v : a.values)
    EXPECT_NEAR(v, (1.0 - 2.0) / 2.0, 1e-12) << "both atoms are within 12.5 Å of every point";
}

// A point no atom reaches has no value, and says so rather than making one up.
TEST(MolSurfaceFunction, PointsNoAtomReachesAreCounted) {
  app app;
  const mol::molecule m = atoms({{0, 0, 0, 2.0, 1.0}});
  const std::shared_ptr<const geometry> s = points_of({{0, 0, 2.0}, {500, 0, 0}});
  mol::surface_function_params p;
  p.value = mol::surface_value::mean_curvature;
  const mol::surface_function_result r = mol::surface_function(app, m, s, p);
  ASSERT_EQ(r.values.size(), 2u);
  EXPECT_LT(r.values[0], 0.0) << "the mean curvature of a level set whose normal points in";
  EXPECT_DOUBLE_EQ(r.values[1], 0.0);
  EXPECT_EQ(r.flat, 1u);
}

// ---- T3: the colours and the channels ------------------------------------------------------

TEST(MolSurfaceFunction, ColoursTheVerticesAndCarriesTheValues) {
  app app;
  const mol::molecule m = atoms({{-3, 0, 0, 2.0, +1.0}, {3, 0, 0, 2.0, -1.0}});
  const std::shared_ptr<const geometry> s = points_of({{-3, 0, 2.0}, {0, 0, 0}, {3, 0, 2.0}});
  mol::surface_function_params p;
  p.value = mol::surface_value::charge_density;
  p.colormap = "jet";
  const mol::surface_function_result r = mol::surface_function(app, m, s, p);
  ASSERT_EQ(r.surface.points().size(), 3u);
  ASSERT_EQ(r.surface.const_colors().size(), 3u);
  // The values themselves ride on the scalar channel, colours or no colours.
  ASSERT_EQ(r.surface.const_functions().size(), 3u);
  for (std::size_t i = 0; i < 3; ++i)
    EXPECT_DOUBLE_EQ(r.surface.const_functions()[i], r.values[i]);
  // jet runs blue to red: the lowest value is bluer than the highest, and the highest redder.
  const geometry::color_t lo = r.surface.const_colors()[2]; // the negative atom's point
  const geometry::color_t hi = r.surface.const_colors()[0]; // the positive one's
  EXPECT_GT(lo[2], hi[2]) << "the low end is the blue one";
  EXPECT_GT(hi[0], lo[0]) << "the high end is the red one";
  EXPECT_DOUBLE_EQ(r.low, r.min);
  EXPECT_DOUBLE_EQ(r.high, r.max);
  for (const geometry::color_t &c : r.surface.const_colors())
    for (int a = 0; a < 3; ++a) {
      EXPECT_GE(c[a], 0.0) << "colours are 0..1 in a cvc::geometry";
      EXPECT_LE(c[a], 1.0) << "colours are 0..1 in a cvc::geometry";
    }
}

// No colormap: no colours written, and the surface comes back as it went in but for the values.
TEST(MolSurfaceFunction, WithoutAColormapNothingIsColoured) {
  app app;
  const mol::molecule m = atoms({{0, 0, 0, 2.0, 1.0}});
  const std::shared_ptr<const geometry> s = points_of({{0, 0, 2.0}});
  const mol::surface_function_result r = mol::surface_function(app, m, s, {});
  EXPECT_TRUE(r.surface.const_colors().empty());
  EXPECT_EQ(r.surface.const_functions().size(), 1u);
}

// `range` fixes what the colours' ends stand for. The values are untouched.
TEST(MolSurfaceFunction, TheColourRangeIsTheParametersToSet) {
  app app;
  const mol::molecule m = atoms({{0, 0, 0, 2.0, 1.0}});
  const std::shared_ptr<const geometry> s = points_of(sphere_points(2.0, 32));
  mol::surface_function_params p;
  p.value = mol::surface_value::charge_density;
  p.colormap = "viridis";
  p.range = {-5.0, 5.0};
  const mol::surface_function_result r = mol::surface_function(app, m, s, p);
  EXPECT_DOUBLE_EQ(r.low, -5.0);
  EXPECT_DOUBLE_EQ(r.high, 5.0);
  EXPECT_NE(r.min, -5.0) << "the values' own bounds are still reported";
}

// `robust` takes the 2nd and 98th percentiles for the colours' ends instead of the values' own
// extremes, which is what a curvature with one pinched outlier wants. The values stay as they are,
// and the ends close in on them from both sides.
TEST(MolSurfaceFunction, RobustPullsTheColoursEndsOffTheOutliers) {
  app app;
  // One big atom, and a small one well out of its reach carrying twenty times the charge. Points
  // march out from the big atom, so the densities fall away over a range, and one point sits on the
  // small atom, where the density is twenty times anything else: the outlier the percentiles are
  // for. There are 31, which is enough for the 98th to leave the largest out (the index it takes is
  // floor(0.98 (n - 1) + 0.5), which is below n - 1 only once n is 27).
  const mol::molecule m = atoms({{0, 0, 0, 8.0, 1.0}, {40.0, 0, 0, 0.5, 20.0}});
  std::vector<std::array<double, 3>> pts;
  for (int i = 0; i < 30; ++i)
    pts.push_back({8.0 + i * (7.0 / 29.0), 0.0, 0.0}); // 8 to 15 Å, all inside the 1e-3 reach
  pts.push_back({40.5, 0.0, 0.0}); // on the small atom, and out of the big one's reach
  mol::surface_function_params p;
  p.value = mol::surface_value::charge_density;
  p.colormap = "viridis";
  p.robust = true;
  mol::surface_function_params without = p;
  without.robust = false;
  const mol::surface_function_result r = mol::surface_function(app, m, points_of(pts), p);
  const mol::surface_function_result n = mol::surface_function(app, m, points_of(pts), without);
  EXPECT_DOUBLE_EQ(r.min, n.min) << "the values themselves do not move";
  EXPECT_DOUBLE_EQ(r.max, n.max);
  EXPECT_DOUBLE_EQ(n.low, n.min) << "without robust the ends are the values' own";
  EXPECT_DOUBLE_EQ(n.high, n.max);
  EXPECT_LT(r.high, n.high) << "the 98th percentile is below the outlier";
  EXPECT_GE(r.low, n.low);
  EXPECT_LT(r.low, r.high) << "and the ends are still a range";
}

// The blobs are looked up through a cell grid, which is only the same answer as every atom in turn
// if a point sees all twenty-seven cells around it. Atoms spread far enough apart to fill several
// cells, with one point beside each: every point gets its own atom's charge and nothing else.
TEST(MolSurfaceFunction, TheCellGridFindsTheAtomsAroundAPoint) {
  app app;
  std::vector<std::array<double, 5>> spread;
  std::vector<std::array<double, 3>> pts;
  int n = 0;
  for (int i = 0; i < 4; ++i)
    for (int j = 0; j < 4; ++j)
      for (int k = 0; k < 4; ++k) {
        const double x = i * 9.0, y = j * 9.0, z = k * 9.0;
        spread.push_back({x, y, z, 1.6, 1.0 + n});
        pts.push_back({x + 1.6, y, z});
        ++n;
      }
  const mol::molecule m = atoms(spread);
  mol::surface_function_params p;
  p.value = mol::surface_value::charge_average;
  p.distance = 3.0; // under the 9 Å spacing: one atom in reach of each point
  const mol::surface_function_result r = mol::surface_function(app, m, points_of(pts), p);
  ASSERT_EQ(r.values.size(), pts.size());
  EXPECT_EQ(r.flat, 0u) << "every point has its own atom in reach";
  for (std::size_t i = 0; i < pts.size(); ++i)
    EXPECT_DOUBLE_EQ(r.values[i], 1.0 + static_cast<double>(i))
        << "point " << i << " takes the charge of the atom beside it, and of no other";
}

// The molecule's own normals and curvatures, beside the values.
TEST(MolSurfaceFunction, WritesTheNormalsAndTheCurvaturesWhenAsked) {
  app app;
  const mol::molecule m = atoms({{0, 0, 0, 2.0, 0.0}});
  const std::vector<std::array<double, 3>> pts = sphere_points(2.0, 12);
  mol::surface_function_params p;
  p.value = mol::surface_value::mean_curvature;
  p.cutoff = 1e-20;
  p.normals = true;
  p.curvatures = true;
  const mol::surface_function_result r = mol::surface_function(app, m, points_of(pts), p);
  ASSERT_EQ(r.surface.const_normals().size(), pts.size());
  ASSERT_EQ(r.surface.const_curvatures().size(), pts.size());
  for (std::size_t i = 0; i < pts.size(); ++i) {
    // On one atom the normal points straight at it -- grad phi, of a blob that falls outward --
    // and is a unit vector.
    const geometry::vector_t &n = r.surface.const_normals()[i];
    const double len = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    EXPECT_NEAR(len, 1.0, 1e-9);
    for (int a = 0; a < 3; ++a)
      EXPECT_NEAR(n[a], -pts[i][a] / 2.0, 1e-9) << "axis " << a;
    // k1 and k2 of a sphere of radius 2, by that normal.
    EXPECT_NEAR(r.surface.const_curvatures()[i][0], -0.5, 1e-7);
    EXPECT_NEAR(r.surface.const_curvatures()[i][1], -0.5, 1e-7);
  }
}

// ---- T5: bad input ------------------------------------------------------------------------

TEST(MolSurfaceFunction, BadParametersAndEmptyInput) {
  app app;
  const mol::molecule m = atoms({{0, 0, 0, 2.0, 1.0}});
  const std::shared_ptr<const geometry> s = points_of({{0, 0, 2.0}});

  mol::surface_function_params positive;
  positive.blobbiness = 1.0; // must be negative
  EXPECT_THROW(mol::surface_function(app, m, s, positive), std::invalid_argument);

  mol::surface_function_params wide;
  wide.cutoff = 2.0; // must lie in (0, 1)
  EXPECT_THROW(mol::surface_function(app, m, s, wide), std::invalid_argument);

  mol::surface_function_params backwards;
  backwards.range = {1.0, -1.0};
  EXPECT_THROW(mol::surface_function(app, m, s, backwards), std::invalid_argument);

  mol::surface_function_params named;
  named.colormap = "chartreuse";
  EXPECT_THROW(mol::surface_function(app, m, s, named), std::invalid_argument);

  EXPECT_THROW(mol::surface_function(app, mol::molecule(), s, {}), std::invalid_argument);
  EXPECT_THROW(mol::surface_function(app, m, std::make_shared<const geometry>(), {}),
               std::invalid_argument);
  EXPECT_THROW(mol::surface_function(app, m, nullptr, {}), std::invalid_argument);

  // An atom with no radius has no blob, so a molecule of those has nothing to sum.
  EXPECT_THROW(mol::surface_function(app, atoms({{0, 0, 0, 0.0, 1.0}}), s, {}),
               std::invalid_argument);
}

// ---- T6: two apps at once ---------------------------------------------------------------

TEST(MolSurfaceFunction, TwoAppsAtOnce) {
  app one, two;
  const mol::molecule m = atoms({{0, 0, 0, 2.0, 1.0}});
  const std::shared_ptr<const geometry> s = points_of(sphere_points(2.0, 24));
  mol::surface_function_params p;
  p.value = mol::surface_value::mean_curvature;
  p.cutoff = 1e-20;
  mol::surface_function_stepper a(one, m, s, p), b(two, m, s, p);
  // Interleaved, so neither can be finishing the other's work.
  while (!a.done() || !b.done()) {
    if (!a.done())
      a.step(3);
    if (!b.done())
      b.step(7);
  }
  const mol::surface_function_result ra = a.take(), rb = b.take();
  ASSERT_EQ(ra.values.size(), rb.values.size());
  for (std::size_t i = 0; i < ra.values.size(); ++i)
    EXPECT_DOUBLE_EQ(ra.values[i], rb.values[i]);
}

// ---- T7: budgets, progress, cancel, the job form ------------------------------------------

TEST(MolSurfaceFunction, BudgetsGiveTheSameValuesAndProgressIsMonotone) {
  app app;
  const mol::molecule m = atoms({{-3, 0, 0, 2.0, 1.0}, {3, 0, 0, 2.0, -1.0}});
  const std::shared_ptr<const geometry> s = points_of(sphere_points(4.0, 200));
  mol::surface_function_params p;
  p.value = mol::surface_value::charge_density;
  p.colormap = "turbo";

  std::vector<double> at_once;
  {
    mol::surface_function_stepper st(app, m, s, p);
    EXPECT_FALSE(st.done());
    EXPECT_STREQ(st.phase(), "checking");
    st.step(0);
    ASSERT_TRUE(st.done());
    EXPECT_DOUBLE_EQ(st.progress(), 1.0);
    at_once = st.take().values;
  }
  for (const std::size_t budget : {std::size_t(1), std::size_t(7), std::size_t(4096)}) {
    mol::surface_function_stepper st(app, m, s, p);
    double last = -1.0;
    int guard = 0;
    while (!st.step(budget)) {
      const double now = st.progress();
      EXPECT_GE(now, last) << "progress went back at budget " << budget;
      last = now;
      ASSERT_LT(++guard, 100000) << "budget " << budget << " is not finishing";
    }
    ASSERT_TRUE(st.done());
    const mol::surface_function_result r = st.take();
    ASSERT_EQ(r.values.size(), at_once.size()) << "budget " << budget;
    for (std::size_t i = 0; i < at_once.size(); ++i)
      EXPECT_DOUBLE_EQ(r.values[i], at_once[i]) << "point " << i << " at budget " << budget;
  }

  // Cancel: the stepper ends where it is and take() refuses.
  {
    mol::surface_function_stepper st(app, m, s, p);
    st.step(2);
    st.cancel();
    EXPECT_TRUE(st.step(2));
    EXPECT_FALSE(st.done());
    EXPECT_STREQ(st.phase(), "cancelled");
    EXPECT_THROW(st.take(), std::logic_error);
  }

  // And the job form, which is what the intrinsic and the component run.
  {
    std::unique_ptr<result_job<mol::surface_function_result>> job =
        mol::surface_function_job(app, m, s, p);
    ASSERT_TRUE(job);
    while (!job->done())
      job->step(64);
    const mol::surface_function_result r = job->take_result();
    ASSERT_EQ(r.values.size(), at_once.size());
    for (std::size_t i = 0; i < at_once.size(); ++i)
      EXPECT_DOUBLE_EQ(r.values[i], at_once[i]);
  }
}

// take() twice, and before the end, are the caller's mistakes.
TEST(MolSurfaceFunction, TakeIsOnce) {
  app app;
  const mol::molecule m = atoms({{0, 0, 0, 2.0, 1.0}});
  mol::surface_function_stepper st(app, m, points_of({{0, 0, 2.0}}), {});
  EXPECT_THROW(st.take(), std::logic_error);
  st.step(0);
  (void)st.take();
  EXPECT_THROW(st.take(), std::logic_error);
}

TEST(MolSurfaceFunction, ItIsAlwaysAvailable) { EXPECT_TRUE(mol::surface_function_available()); }

// ---- The component (cvc://components/mol/surface_function.ari) ------------------------------

namespace {

bool have_yaml() {
  cvc::app probe;
  return cvc::ariadne::load_string(probe, "meta: { min_libcvc: \"0.0.0\" }\n").ok;
}

fs::path ariadne_dir() { return fs::path(CVC_REPO_DIR) / "src" / "cvc" / "ariadne"; }

} // namespace

// Its own check beside ShippedComponentsLoadClean: the unit is a window and loads with no warning,
// bare and with every arg given.
TEST(MolSurfaceFunctionComponent, LoadsClean) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const fs::path file = ariadne_dir() / "components" / "mol" / "surface_function.ari";
  if (!fs::is_regular_file(file))
    GTEST_SKIP() << "component sources not found at " << file.string();
  cvc::app app;
  cvc::ariadne::register_cvc_uri_handler(app, {ariadne_dir().string()});
  const cvc::ariadne::UriResult src =
      cvc::ariadne::resolve(app, "cvc://components/mol/surface_function.ari");
  std::error_code ec;
  ASSERT_TRUE(src.ok) << src.error;
  EXPECT_TRUE(fs::equivalent(fs::path(src.canonical), file, ec)) << src.canonical;
  for (const char *args :
       {"", "\n    args: { source: d0, item: surface, result: sf_out, job: app.sf, title: "
            "Numbers, id: sf }"}) {
    const cvc::ariadne::LoadResult r = cvc::ariadne::load_string(
        app, std::string("meta: { min_libcvc: \"0.0.0\" }\n"
                         "import: cvc://components/mol/surface_function.ari\n"
                         "windows:\n  - include: surface_function") +
                 args + "\n");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.schema_issues.empty()) << r.schema_issues.front().text();
    for (const std::string &w : r.warnings)
      ADD_FAILURE() << w;
    ASSERT_FALSE(r.root.children.empty());
    EXPECT_EQ(r.root.children.front().kind, cvc::ariadne::Kind::Window);
  }
}

namespace {

using steady = std::chrono::steady_clock;

// A backend that draws nothing and clicks the button named `click` once (pockets_test's).
struct ClickBackend : cvc::ariadne::Backend {
  std::string click;
  cvc::ariadne::Capabilities capabilities() const override {
    cvc::ariadne::Capabilities c;
    c.windows = true;
    return c;
  }
  bool begin_main_menu_bar() override { return false; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return false; }
  void end_menu() override {}
  bool begin_window(const char *, const char *, const cvc::ariadne::Size &, float,
                    bool *) override {
    return true;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const cvc::ariadne::Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *) override {}
  void text_value(const char *, const std::string &) override {}
  void separator() override {}
  bool button(const char *l) override {
    if (click == l) {
      click.clear();
      return true;
    }
    return false;
  }
  bool menu_item_action(const char *) override { return false; }
  cvc::ariadne::BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  cvc::ariadne::BoolEdit checkbox(const char *, bool) override { return {}; }
  cvc::ariadne::IntEdit slider_int(const char *, const char *, int, int, int) override {
    return {};
  }
  cvc::ariadne::DoubleEdit slider_double(const char *, const char *, double, double, double,
                                         const char *) override {
    return {};
  }
  cvc::ariadne::IndexEdit combo(const char *, int, const std::vector<std::string> &) override {
    return {};
  }
  cvc::ariadne::StringEdit input_text(const char *, const char *, const std::string &,
                                      bool) override {
    return {};
  }
};

template <class T> std::shared_ptr<const T> payload(const boost::any &a) {
  if (const auto *p = boost::any_cast<std::shared_ptr<const T>>(&a))
    return *p;
  if (const auto *p = boost::any_cast<std::shared_ptr<T>>(&a))
    return *p;
  if (const T *p = boost::any_cast<T>(&a))
    return std::make_shared<const T>(*p);
  return nullptr;
}

// One app running the component headless over a molecule and a surface the app holds, as
// component_run.ari has it: its job under ui.sf.sf, the data in the dataset ui.sf.data.mol.
struct ComponentRun {
  cvc::app app;
  ClickBackend be;
  std::unique_ptr<cvc::ariadne::AppRuntime> art;
  std::vector<std::string> problems;

  ComponentRun(std::shared_ptr<const mol::molecule> m, std::shared_ptr<const cvc::geometry> s) {
    cvc::install_molecule_intrinsics(app);
    cvc::ariadne::register_data_generator(
        app, "mol_surface_function_test_data", [m, s](cvc::ariadne::DataDecode &d) {
          d.out("molecule").value(std::to_string(m->atoms.size()));
          d.out("molecule").data(boost::any(m));
          d.out("surface").value(std::to_string(s->points().size()));
          d.out("surface").data(boost::any(s));
          return std::vector<cvc::archive::file>();
        });
    art = std::make_unique<cvc::ariadne::AppRuntime>(app, "ui.sf");
    art->set_backend(be);
    art->add_component_path(ariadne_dir().string());
    const fs::path doc = fs::path(CVC_REPO_DIR) / "src" / "cvc" / "tests" / "data" /
                         "mol_surface_function" / "component_run.ari";
    for (const std::string &w : art->load(doc.string()))
      problems.push_back("load: " + w);
  }
  ~ComponentRun() {
    art.reset();
    cvc::ariadne::clear_action_intrinsics(app);
  }
  std::string at(const std::string &k) { return app.root()("ui.sf.sf." + k).value(); }
  void set(const std::string &k, const std::string &v) { app.root()("ui.sf.sf." + k).value(v); }
  cvc::state *output(const std::string &k) {
    const std::string store = art->data_store()->resolve("ui.sf.data.mol");
    return store.empty() ? nullptr : app.root().findDescendant(store + cvc::state::SEPARATOR + k);
  }
  std::string dataset(const std::string &k) {
    cvc::state *s = output(k);
    return s ? s->value() : std::string();
  }
  void frame() {
    art->runtime().render();
    art->drain();
  }
  void take_warnings() {
    for (const std::string &w : art->take_warnings())
      problems.push_back("runtime: " + w);
  }
};

// Frames until done(run) or SECONDS pass.
template <class F> bool until(ComponentRun &run, F done, double seconds) {
  const auto t0 = steady::now();
  while (std::chrono::duration<double>(steady::now() - t0).count() < seconds) {
    run.frame();
    if (done(run))
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
}

} // namespace

// The component headless (an AppRuntime and a backend that clicks), over a molecule and a surface
// the app holds: Run values the surface, and mol-surface-function-step puts it beside the original
// with the numbers under info.*, which are the core's.
TEST(MolSurfaceFunctionComponent, RunsOnTheAppsSurfaceAndPutsTheValuedOneBeside) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  if (!fs::is_regular_file(ariadne_dir() / "components" / "mol" / "surface_function.ari"))
    GTEST_SKIP() << "component sources not found";
  const auto m =
      std::make_shared<const mol::molecule>(atoms({{-3, 0, 0, 2.0, +1.0}, {3, 0, 0, 2.0, -1.0}}));
  const auto pts = sphere_points(5.0, 400);
  auto g = std::make_shared<cvc::geometry>();
  for (const std::array<double, 3> &q : pts)
    g->points().push_back({q[0], q[1], q[2]});
  const std::shared_ptr<const cvc::geometry> s = g;

  ComponentRun run(m, s);
  ASSERT_TRUE(until(
      run, [](ComponentRun &r) { return r.dataset("status") == "ready"; }, 60.0))
      << "the data never got ready: '" << run.dataset("status") << "'";
  // The window's keys hold the table's defaults (PP1's panel's def: values are the table's).
  EXPECT_EQ(run.at("params.value"), "charge_density");
  EXPECT_EQ(run.at("params.robust"), "0");
  EXPECT_EQ(run.at("params.colormap"), "");
  const auto got =
      cvc::params_from_state<mol::surface_function_params>(run.app.root()("ui.sf.sf.params"));
  ASSERT_TRUE(got.ok()) << got.message();
  EXPECT_EQ(got.value.value, mol::surface_function_params().value);
  EXPECT_EQ(got.value.cutoff, mol::surface_function_params().cutoff);

  run.set("params.value", "mean_curvature");
  run.set("params.colormap", "turbo");
  run.be.click = "Run";
  ASSERT_TRUE(until(
      run, [](ComponentRun &r) { return !r.at("info.max").empty() && r.at("busy") == "0"; }, 300.0))
      << "status '" << run.at("status") << "', phase '" << run.at("phase") << "'";

  mol::surface_function_params p;
  p.value = mol::surface_value::mean_curvature;
  p.colormap = "turbo";
  const mol::surface_function_result want = mol::surface_function(run.app, *m, s, p);
  EXPECT_EQ(run.at("info.flat"), std::to_string(want.flat));
  EXPECT_NEAR(std::stod(run.at("info.max")), want.max, 0.0006); // rounded to thousandths
  EXPECT_NEAR(std::stod(run.at("info.min")), want.min, 0.0006);
  EXPECT_NEAR(std::stod(run.at("info.low")), want.low, 0.0006);
  // Beside the surface: the valued one, coloured.
  cvc::state *out = run.output("valued_surface");
  ASSERT_NE(out, nullptr);
  const auto valued = payload<cvc::geometry>(out->data());
  ASSERT_TRUE(valued);
  ASSERT_EQ(valued->const_points().size(), pts.size());
  ASSERT_EQ(valued->const_colors().size(), pts.size());
  ASSERT_EQ(valued->const_functions().size(), pts.size());
  for (std::size_t i = 0; i < pts.size(); ++i)
    EXPECT_DOUBLE_EQ(valued->const_functions()[i], want.values[i]) << "point " << i;
  cvc::state *in = run.output("surface");
  ASSERT_NE(in, nullptr);
  EXPECT_FALSE(in->data().empty()) << "the surface given is still there beside it";
  run.take_warnings();
  for (const std::string &problem : run.problems)
    ADD_FAILURE() << problem;
}

// ── T6's A/B: TexMol's own Curvatures and ColorSurfaceByFunction ─────────────────────────────────
//
// The goldens (tools/texmol-goldens, curvature_legacy) are those two libraries' own numbers at
// every point of one surface, over atoms both sides read from one .pqr: H and K from
// SumOfGaussiansCurvature with the level set's normal, and ColorSurfaceByCharge's two modes, the
// charges read back out of the colours it wrote. The port is run at the legacy's own cutoff, not
// its own default -- TexMol cut a per-atom term at 1e-20 where this port cuts at 1e-3, which
// cvc/mol/surface_function.h gives its reasons for -- so what is compared is the arithmetic.
//
// The goldens also carry the atoms TexMol's loader read, so a difference in the parse shows up as
// itself rather than as a wrong curvature everywhere. The principal *directions* the legacy solved
// for are not compared: this port gives k1 and k2 as numbers (from H and K), TexMol's glyphs being
// the one thing that wanted their directions, so its driver writes them into its scratch directory
// and the goldens do not keep them.

namespace {

const std::string kCurvatureGoldens =
    std::string(CVC_REPO_DIR) + "/src/cvc/tests/data/texmol-goldens/curvature/";

bool have_curvature_goldens() {
  return fs::is_regular_file(kCurvatureGoldens + "atoms.pqr") &&
         fs::is_regular_file(kCurvatureGoldens + "points.rawn") &&
         fs::is_regular_file(kCurvatureGoldens + "case.handk.f32") &&
         fs::is_regular_file(kCurvatureGoldens + "case.params.txt") &&
         fs::is_regular_file(kCurvatureGoldens + "case.atoms.txt");
}

std::vector<float> read_curvature_f32(const std::string &name, std::size_t n) {
  std::vector<float> v(n);
  std::ifstream in(kCurvatureGoldens + name, std::ios::binary);
  in.read(reinterpret_cast<char *>(v.data()), static_cast<std::streamsize>(n * sizeof(float)));
  EXPECT_TRUE(in) << name;
  return v;
}

// "points N" or "atoms N" out of case.counts.txt.
int read_curvature_count(const std::string &what) {
  std::ifstream in(kCurvatureGoldens + "case.counts.txt");
  std::string word;
  int n = -2;
  while (in >> word >> n)
    if (word == what)
      return n;
  ADD_FAILURE() << "case.counts.txt has no '" << what << "' line";
  return -2;
}

// The parameters the legacy ran the case under, out of case.params.txt, so the two sides cannot
// drift apart. `cutoff` is not among them: it stands for TexMol's own hard-coded floor on a
// per-atom term, 1e-20, where this port's default is 1e-3 (cvc/mol/surface_function.h says why).
mol::surface_function_params legacy_params() {
  mol::surface_function_params p;
  p.cutoff = 1e-20;
  p.colormap = ""; // the numbers are what is compared, not a colour scheme
  std::ifstream in(kCurvatureGoldens + "case.params.txt");
  std::string name;
  double value = 0;
  int seen = 0;
  while (in >> name >> value) {
    if (name == "blobbiness") {
      p.blobbiness = value;
      ++seen;
    } else if (name == "distance") {
      p.distance = value;
      ++seen;
    }
  }
  EXPECT_EQ(seen, 2) << "case.params.txt wants a blobbiness and a distance";
  return p;
}

// H and K to 1e-5 (make_goldens.py's CURVATURE_TOLERANCE), and the charges to the same: they are
// read back out of colours the legacy printed with "%lf" and doubled, so each carries 2e-6 of its
// own rounding, and a last digit that differs between platforms is another.
constexpr double kCurvatureTolerance = 1e-5;
constexpr double kChargeTolerance = 1e-5;

} // namespace

// The atoms first: a difference in the parse would be a difference in every number after it.
TEST(MolSurfaceFunctionGoldens, TheAtomsBothSidesRead) {
  if (!have_curvature_goldens())
    GTEST_SKIP() << "no curvature goldens in " << kCurvatureGoldens;
  cvc::app app;
  const mol::molecule m = mol::read_molecule(app, kCurvatureGoldens + "atoms.pqr");
  ASSERT_EQ(static_cast<int>(m.atoms.size()), read_curvature_count("atoms"));
  std::ifstream in(kCurvatureGoldens + "case.atoms.txt");
  for (const mol::atom &a : m.atoms) {
    double x = 0, y = 0, z = 0, r = 0;
    ASSERT_TRUE(in >> x >> y >> z >> r) << "case.atoms.txt is short";
    EXPECT_NEAR(a.x, x, 1e-6);
    EXPECT_NEAR(a.y, y, 1e-6);
    EXPECT_NEAR(a.z, z, 1e-6);
    EXPECT_NEAR(a.radius, r, 1e-6) << "the radius TexMol's loader took from the PQR";
  }
}

// H, K, k1, k2 and the normals, at all 162 points.
TEST(MolSurfaceFunctionGoldens, TexMolsCurvaturesAtEveryPoint) {
  if (!have_curvature_goldens())
    GTEST_SKIP() << "no curvature goldens in " << kCurvatureGoldens;
  cvc::app app;
  const mol::molecule m = mol::read_molecule(app, kCurvatureGoldens + "atoms.pqr");
  const auto surface = std::make_shared<const cvc::geometry>(
      cvc::read_geometry(app, kCurvatureGoldens + "points.rawn"));
  const std::size_t n = surface->const_points().size();
  ASSERT_EQ(static_cast<int>(n), read_curvature_count("points"));
  const std::vector<float> handk = read_curvature_f32("case.handk.f32", n * 2);
  const std::vector<float> normals = read_curvature_f32("case.normals.f32", n * 3);

  mol::surface_function_params p = legacy_params();
  p.value = mol::surface_value::mean_curvature;
  p.normals = true;
  const mol::surface_function_result h = mol::surface_function(app, m, surface, p);
  ASSERT_EQ(h.values.size(), n);
  p.value = mol::surface_value::gaussian_curvature;
  const mol::surface_function_result k = mol::surface_function(app, m, surface, p);
  p.value = mol::surface_value::k1;
  const mol::surface_function_result one = mol::surface_function(app, m, surface, p);
  p.value = mol::surface_value::k2;
  const mol::surface_function_result two = mol::surface_function(app, m, surface, p);

  const geometry::normals_t &got_normals = h.surface.const_normals();
  ASSERT_EQ(got_normals.size(), n) << "normals true writes one for each point";
  for (std::size_t i = 0; i < n; ++i) {
    SCOPED_TRACE(i);
    const double H = handk[i * 2], K = handk[i * 2 + 1];
    EXPECT_NEAR(h.values[i], H, kCurvatureTolerance) << "mean curvature";
    EXPECT_NEAR(k.values[i], K, kCurvatureTolerance) << "Gaussian curvature";
    // k1 and k2 are H -+ sqrt(H^2 - K), which is not how to check them: on this surface H^2 and K
    // agree to four figures, so taking their difference from the goldens' own float32 loses three
    // of them. Their sum and their product are the same statement without the cancellation.
    EXPECT_NEAR((one.values[i] + two.values[i]) / 2, H, kCurvatureTolerance)
        << "(k1 + k2) / 2 is H";
    EXPECT_NEAR(one.values[i] * two.values[i], K, kCurvatureTolerance) << "k1 k2 is K";
    EXPECT_LE(one.values[i], two.values[i]) << "k1 is the smaller";
    for (int j = 0; j < 3; ++j)
      EXPECT_NEAR(got_normals[i][j], normals[i * 3 + static_cast<std::size_t>(j)],
                  kCurvatureTolerance)
          << "the level set's normal, " << j;
  }
}

// ColorSurfaceByCharge's two modes: the charge density and the mean charge within the reach.
TEST(MolSurfaceFunctionGoldens, TexMolsChargesInBothModes) {
  if (!have_curvature_goldens())
    GTEST_SKIP() << "no curvature goldens in " << kCurvatureGoldens;
  cvc::app app;
  const mol::molecule m = mol::read_molecule(app, kCurvatureGoldens + "atoms.pqr");
  const auto surface = std::make_shared<const cvc::geometry>(
      cvc::read_geometry(app, kCurvatureGoldens + "points.rawn"));
  const std::size_t n = surface->const_points().size();
  const std::vector<float> q0 = read_curvature_f32("case.q0.f32", n);
  const std::vector<float> q1 = read_curvature_f32("case.q1.f32", n);

  mol::surface_function_params p = legacy_params();
  p.value = mol::surface_value::charge_density;
  const mol::surface_function_result density = mol::surface_function(app, m, surface, p);
  p.value = mol::surface_value::charge_average;
  const mol::surface_function_result average = mol::surface_function(app, m, surface, p);
  ASSERT_EQ(density.values.size(), n);
  ASSERT_EQ(average.values.size(), n);
  for (std::size_t i = 0; i < n; ++i) {
    SCOPED_TRACE(i);
    EXPECT_NEAR(density.values[i], q0[i], kChargeTolerance) << "mode 0, the charge density";
    EXPECT_NEAR(average.values[i], q1[i], kChargeTolerance) << "mode 1, the mean charge";
  }
}
