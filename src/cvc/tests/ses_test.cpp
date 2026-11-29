/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol::ses, TexMol's SkinRegion2 (cvc/mol/ses.h; TexMol roadmap T1 part 2):
//   - sphere_patch_distance: a patch's nearest point on the sphere, on a face's circle, on an
//     edge; the z faces TexMol never tested, and the edge crossing it dropped;
//   - one atom: the field is 10 probe radii inside it, -probe outside its SAS, and between, its
//     distance to the SAS, so its isosurface at the probe radius is the atom's own sphere;
//   - two atoms close together: the SES fills the crevice the probe can't reach;
//   - the regions, colours, a box, bad parameters;
//   - T7: budgets 1, 97 and 0 give the same field; progress is monotone; cancel; the job;
//   - T6: two apps at once on two threads;
//   - T1: 1GRL's field at 48^3 is TexMol's (tools/texmol-goldens) with texmol_quirks, the atoms
//     in TexMol's order: bit for bit with MSVC; without the quirks it differs only where a z face
//     or a dropped crossing holds the nearer point.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/mol/groups.h>
#include <cvc/mol/molecule.h>
#include <cvc/mol/ses.h>
#include <fstream>
#include <gtest/gtest.h>
#include <thread>

namespace mol = cvc::mol;

namespace {

const std::string kRepo = CVC_REPO_DIR;
const std::string k1grl = kRepo + "/examples/data/molecules/1grl.pdb";
const std::string kGoldens = kRepo + "/src/cvc/tests/data/texmol-goldens/ses/";

mol::molecule atoms(std::initializer_list<std::array<double, 4>> xyzr) {
  mol::molecule m;
  for (const auto &a : xyzr) {
    mol::atom at;
    at.x = a[0];
    at.y = a[1];
    at.z = a[2];
    at.radius = a[3];
    m.atoms.push_back(at);
  }
  return m;
}

double at(const cvc::volume &v, std::uint64_t i, std::uint64_t j, std::uint64_t k) {
  return v(i, j, k);
}

bool same(const cvc::volume &a, const cvc::volume &b) {
  if (a.XDim() != b.XDim() || a.YDim() != b.YDim() || a.ZDim() != b.ZDim())
    return false;
  for (std::uint64_t k = 0; k < a.ZDim(); ++k)
    for (std::uint64_t j = 0; j < a.YDim(); ++j)
      for (std::uint64_t i = 0; i < a.XDim(); ++i)
        if (at(a, i, j, k) != at(b, i, j, k))
          return false;
  return true;
}

// A grid point's position (float, as ses computes it).
double pos(const cvc::volume &v, int axis, std::uint64_t i) {
  const auto &b = v.boundingBox();
  const float lo[3] = {static_cast<float>(b.minx), static_cast<float>(b.miny),
                       static_cast<float>(b.minz)};
  const float hi[3] = {static_cast<float>(b.maxx), static_cast<float>(b.maxy),
                       static_cast<float>(b.maxz)};
  const std::uint64_t d[3] = {v.XDim(), v.YDim(), v.ZDim()};
  const float span = (hi[axis] - lo[axis]) / static_cast<float>(d[axis] - 1);
  return lo[axis] + static_cast<float>(i) * span;
}

// 1GRL in TexMol's atom order (SkinRegion2 flattens it so); van der Waals radii, 1.0 for an atom
// the table lacks, as TexMol's parser read it.
mol::molecule texmol_1grl(cvc::app &app) {
  mol::molecule_read_params p;
  p.unknown_radius = 1.0;
  const mol::molecule m = mol::read_molecule(app, k1grl, p);
  mol::molecule out = m;
  out.atoms.clear();
  for (std::size_t i : mol::flatten_atoms(mol::build_group_tree(m)))
    out.atoms.push_back(m.atoms[i]);
  return out;
}

} // namespace

// The nearest point of a unit sphere's patch in a box.
TEST(MolSes, SpherePatchDistance) {
  const double c[3] = {0, 0, 0};
  // The point's nearest point on the sphere, (1, 0, 0), lies in the box.
  {
    const double point[3] = {3, 0, 0}, lo[3] = {0.5, -1, -1}, hi[3] = {1.5, 1, 1};
    EXPECT_DOUBLE_EQ(mol::sphere_patch_distance(1.0, c, point, lo, hi), 2.0);
  }
  // It doesn't; the patch's nearest point is on the face x = 0.8, a circle of radius 0.6: the
  // point's nearest point on that circle, (0.8, 0.6 (3, 0.1) / |(3, 0.1)|).
  const double q = std::hypot(3.0, 0.1);
  const double want = std::sqrt(0.5 * 0.5 + (q - 0.6) * (q - 0.6));
  {
    const double point[3] = {0.3, 3, 0.1}, lo[3] = {0.8, -1, -1}, hi[3] = {1.5, 1, 1};
    EXPECT_NEAR(mol::sphere_patch_distance(1.0, c, point, lo, hi), want, 1e-12);
    EXPECT_NEAR(mol::sphere_patch_distance(1.0, c, point, lo, hi, true), want, 1e-12);
  }
  // The same on a z face: TexMol never tested those (quirks), and nothing else in this box holds
  // a point of the sphere.
  {
    const double point[3] = {0.1, 3, 0.3}, lo[3] = {-1, -1, 0.8}, hi[3] = {1, 1, 1.5};
    EXPECT_NEAR(mol::sphere_patch_distance(1.0, c, point, lo, hi), want, 1e-12);
    EXPECT_EQ(mol::sphere_patch_distance(1.0, c, point, lo, hi, true), -1.0);
  }
  // Over a face's circle of radius 0 (the sphere just touching x = 1, at (1, 0, 0), which this
  // box's y range leaves out): TexMol divided by zero and took the tangent point as in the box.
  {
    const double point[3] = {3, 0, 0}, lo[3] = {1, 0.5, -1}, hi[3] = {1.5, 1, 1};
    EXPECT_EQ(mol::sphere_patch_distance(1.0, c, point, lo, hi), -1.0);
    EXPECT_EQ(mol::sphere_patch_distance(1.0, c, point, lo, hi, true), 2.0);
  }
  // No patch in the box: -1.
  {
    const double point[3] = {3, 0, 0}, lo[3] = {2, 2, 2}, hi[3] = {3, 3, 3};
    EXPECT_EQ(mol::sphere_patch_distance(1.0, c, point, lo, hi), -1.0);
  }
  // At the centre: the radius. TexMol took any point with the centre's x for it.
  {
    const double lo[3] = {0.5, -1, -1}, hi[3] = {1.5, 1, 1};
    EXPECT_EQ(mol::sphere_patch_distance(1.0, c, c, lo, hi), 1.0);
    const double same_x[3] = {0, 5, 0};
    EXPECT_EQ(mol::sphere_patch_distance(1.0, c, same_x, lo, hi, true), 1.0);
    EXPECT_NE(mol::sphere_patch_distance(1.0, c, same_x, lo, hi), 1.0);
  }
}

// One atom: its SES is its own sphere.
TEST(MolSes, OneAtomsSesIsItsSphere) {
  cvc::app app;
  const double R = 1.7, probe = 1.4;
  const mol::molecule m = atoms({{0.3, -0.2, 0.1, R}});
  mol::ses_params p;
  p.dims = {57, 57, 57};
  const cvc::volume f = mol::ses(app, m, p);
  ASSERT_EQ(f.XDim(), 57u);
  const double cell = std::sqrt(3.0) * (pos(f, 0, 1) - pos(f, 0, 0));
  std::size_t between = 0, exact = 0;
  for (std::uint64_t k = 0; k < f.ZDim(); ++k)
    for (std::uint64_t j = 0; j < f.YDim(); ++j)
      for (std::uint64_t i = 0; i < f.XDim(); ++i) {
        const double dx = pos(f, 0, i) - static_cast<float>(0.3);
        const double dy = pos(f, 1, j) - static_cast<float>(-0.2);
        const double dz = pos(f, 2, k) - static_cast<float>(0.1);
        const double d = std::sqrt(dx * dx + dy * dy + dz * dz);
        const double v = at(f, i, j, k);
        // Deep inside: 10 probe radii. (A point within a cell of the atom's surface is on a cell
        // the sphere crosses, and gets its distance to the SAS as the points outside do.)
        if (d < R - cell)
          EXPECT_FLOAT_EQ(static_cast<float>(v), static_cast<float>(10 * probe));
        else if (d > R + probe + 1e-4)
          EXPECT_FLOAT_EQ(static_cast<float>(v), static_cast<float>(-probe));
        else if (d > R + 1e-4 && d < R + probe - 1e-4) {
          // Between: the distance to the SAS sphere, R + probe - d. It is never less, and exact
          // where the SAS's nearest point lies in a cell the SAS crosses at a corner.
          EXPECT_GE(v, R + probe - d - 1e-4) << i << " " << j << " " << k;
          exact += std::abs(v - (R + probe - d)) < 1e-4;
          ++between;
        }
      }
  EXPECT_GT(between, 100u);
  EXPECT_GT(exact, between * 9 / 10);
}

// Two atoms close together: the probe can't reach the crevice between them, so points there lie
// in the SES (further than the probe from the SAS) though outside both atoms.
TEST(MolSes, TheSesFillsACrevice) {
  cvc::app app;
  const mol::molecule m = atoms({{-1.6, 0, 0, 1.5}, {1.6, 0, 0, 1.5}});
  mol::ses_params p;
  p.dims = {81, 61, 61};
  mol::ses_stepper s(app, m, p);
  s.step(0);
  const cvc::volume regions = s.take_regions();
  const cvc::volume f = s.take();
  // The point midway between the atoms, 0.5 off the axis: outside both (1.68 from each centre),
  // and 1.9 from the SAS, the circle where the two SAS spheres meet (y = 2.42).
  const auto &b = f.boundingBox();
  const auto nearest = [&](int axis, double x, double lo) {
    const std::uint64_t d[3] = {f.XDim(), f.YDim(), f.ZDim()};
    const double hi[3] = {b.maxx, b.maxy, b.maxz};
    const double step = (hi[axis] - lo) / static_cast<double>(d[axis] - 1);
    return static_cast<std::uint64_t>(std::lround((x - lo) / step));
  };
  const std::uint64_t i = nearest(0, 0.0, b.minx), j = nearest(1, 0.5, b.miny),
                      k = nearest(2, 0.0, b.minz);
  EXPECT_GT(at(f, i, j, k), p.probe_radius) << "the crevice is in the SES";
  EXPECT_EQ(at(regions, i, j, k), static_cast<double>(mol::ses_region::ses_volume));
  // Far above the pair: exterior.
  EXPECT_EQ(at(regions, i, f.YDim() - 1, k), static_cast<double>(mol::ses_region::exterior));
  EXPECT_FLOAT_EQ(static_cast<float>(at(f, i, f.YDim() - 1, k)), static_cast<float>(-1.4));
}

TEST(MolSes, ColoursRegionsBoxAndBadParameters) {
  cvc::app app;
  const mol::molecule m = atoms({{-1.6, 0, 0, 1.5}, {1.6, 0, 0, 1.5}});
  mol::ses_params p;
  p.dims = {31, 21, 21};
  const std::vector<mol::rgb8> c = {{{255, 0, 0}}, {{0, 0, 255}}};
  mol::ses_stepper s(app, m, p, c);
  s.step(0);
  const cvc::volume f = s.take();
  const mol::blur_colors colours = s.take_colors();
  std::size_t red = 0, blue = 0, other = 0;
  for (std::uint64_t k = 0; k < f.ZDim(); ++k)
    for (std::uint64_t j = 0; j < f.YDim(); ++j)
      for (std::uint64_t i = 0; i < f.XDim(); ++i) {
        const double r = at(colours.red, i, j, k), bl = at(colours.blue, i, j, k);
        const double v = at(f, i, j, k);
        const bool between = v != -1.4f && v != static_cast<float>(14.0);
        if (!between)
          continue;
        if (r == 255 && bl == 0)
          ++red;
        else if (r == 0 && bl == 255)
          ++blue;
        else
          ++other;
      }
  EXPECT_GT(red, 10u);
  EXPECT_GT(blue, 10u);
  EXPECT_EQ(other, 0u);
  EXPECT_THROW(s.take(), std::logic_error);
  EXPECT_THROW(s.take_colors(), std::logic_error);

  // A box.
  mol::ses_params boxed = p;
  boxed.box = {-6, -4, -4, 6, 4, 4};
  const cvc::volume fb = mol::ses(app, m, boxed);
  EXPECT_FLOAT_EQ(static_cast<float>(fb.boundingBox().minx), -6.0f);
  EXPECT_FLOAT_EQ(static_cast<float>(fb.boundingBox().maxz), 4.0f);

  // What fails.
  const auto fails = [&](mol::ses_params q) {
    EXPECT_THROW(mol::ses(app, m, q), std::invalid_argument);
  };
  mol::ses_params q = p;
  q.probe_radius = 0;
  fails(q);
  q = p;
  q.dims = {10, 10};
  fails(q);
  q = p;
  q.depth = 0;
  fails(q);
  q = p;
  q.color_by = "rainbow";
  fails(q);
  EXPECT_THROW(mol::ses(app, mol::molecule{}, p), std::invalid_argument);
  mol::ses_stepper wrong(app, m, p, {{{1, 2, 3}}});
  EXPECT_THROW(wrong.step(0), std::invalid_argument);
  mol::ses_stepper plain(app, m, p);
  plain.step(0);
  EXPECT_THROW(plain.take_colors(), std::logic_error);
}

// T7: budgets 1, 97 and 0 give the same field; progress is monotone; cancel; the job.
TEST(MolSes, BudgetsGiveTheSameField) {
  cvc::app app;
  mol::molecule_read_params rp;
  rp.hydrogens = false;
  const mol::molecule m = mol::read_molecule(app, k1grl, rp);
  mol::ses_params p;
  p.dims = {24, 24, 24};
  const auto run = [&](std::size_t budget) {
    mol::ses_stepper s(app, m, p);
    double last = 0;
    std::string phase = s.phase();
    while (!s.step(budget)) {
      EXPECT_GE(s.progress(), last);
      last = s.progress();
    }
    EXPECT_EQ(s.progress(), 1.0);
    return s.take();
  };
  const cvc::volume whole = run(0);
  EXPECT_TRUE(same(whole, run(1)));
  EXPECT_TRUE(same(whole, run(97)));
  auto job = mol::ses_job(app, m, p);
  while (!job->step(1000)) {
  }
  EXPECT_TRUE(same(job->take_result(), whole));
  mol::ses_stepper c(app, m, p);
  c.step(50);
  c.cancel();
  EXPECT_TRUE(c.step(1));
  EXPECT_STREQ(c.phase(), "cancelled");
  EXPECT_THROW(c.take(), std::logic_error);
}

TEST(MolSes, TwoAppsAtOnce) {
  cvc::app a, b;
  const mol::molecule m = atoms({{-1.6, 0, 0, 1.5}, {1.6, 0, 0, 1.5}, {0, 2.2, 0.5, 1.7}});
  mol::ses_params p;
  p.dims = {32, 32, 32};
  cvc::volume va(a), vb(b);
  std::thread ta([&] { va = mol::ses(a, m, p); });
  std::thread tb([&] { vb = mol::ses(b, m, p); });
  ta.join();
  tb.join();
  EXPECT_TRUE(same(va, vb));
}

// ---- T1: TexMol's own field (tools/texmol-goldens, ses_legacy) ----

TEST(MolSesLegacy, TexMolsField) {
  cvc::app app;
  const mol::molecule m = texmol_1grl(app);
  mol::ses_params p;
  p.dims = {48, 48, 48};
  p.texmol_quirks = true;
  const cvc::volume f = mol::ses(app, m, p);
  std::ifstream grid(kGoldens + "1grl_ses48.grid.txt");
  int dims[3];
  float lo[3], hi[3];
  grid >> dims[0] >> dims[1] >> dims[2] >> lo[0] >> lo[1] >> lo[2] >> hi[0] >> hi[1] >> hi[2];
  ASSERT_TRUE(grid);
  ASSERT_EQ(f.XDim(), static_cast<std::uint64_t>(dims[0]));
  const auto &b = f.boundingBox();
  EXPECT_FLOAT_EQ(static_cast<float>(b.minx), lo[0]);
  EXPECT_FLOAT_EQ(static_cast<float>(b.maxz), hi[2]);
  const std::size_t n = f.XDim() * f.YDim() * f.ZDim();
  std::vector<float> want(n);
  std::ifstream in(kGoldens + "1grl_ses48.f32", std::ios::binary);
  in.read(reinterpret_cast<char *>(want.data()), static_cast<std::streamsize>(n * sizeof(float)));
  ASSERT_TRUE(in);
  // Bit for bit with MSVC (which made the golden); another libm's sqrt is exact too, so the rest
  // allow only a rounding.
  std::size_t inexact = 0, off = 0, i = 0;
  for (std::uint64_t z = 0; z < f.ZDim(); ++z)
    for (std::uint64_t y = 0; y < f.YDim(); ++y)
      for (std::uint64_t x = 0; x < f.XDim(); ++x, ++i) {
        const float got = static_cast<float>(at(f, x, y, z));
        if (got == want[i])
          continue;
        ++inexact;
        off += std::abs(double(got) - want[i]) > 1e-5;
      }
  std::printf("  1grl_ses48: %zu of %zu points not bit for bit TexMol's\n", inexact, n);
  EXPECT_EQ(off, 0u);
  EXPECT_LT(inexact, n / 1000);

  // Without the quirks a point's distance can only shrink where a z face or a dropped edge
  // crossing held the nearer point; count them.
  p.texmol_quirks = false;
  const cvc::volume fixed = mol::ses(app, m, p);
  std::size_t smaller = 0, larger = 0;
  for (std::uint64_t z = 0; z < f.ZDim(); ++z)
    for (std::uint64_t y = 0; y < f.YDim(); ++y)
      for (std::uint64_t x = 0; x < f.XDim(); ++x) {
        const double a = at(fixed, x, y, z), q = at(f, x, y, z);
        smaller += a < q;
        larger += a > q;
      }
  std::printf("  without the quirks: %zu points nearer the SAS, %zu further\n", smaller, larger);
  EXPECT_LT(larger, n / 10000 + 1); // only where a point shared a centre's x
}
