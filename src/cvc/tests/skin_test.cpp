/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol skin points, TexMol's SkinGenerator and AtomPopulator (cvc/mol/skin.h; TexMol roadmap
// T1 part 2):
//   - from a surface: the atoms first, then each vertex moved along its normal unless it lands
//     within the clash distance of one taken (inclusive); normals made from triangles and quads;
//   - from a grid: every skin point a boundary cell's centre, none within another's window, every
//     boundary cell left out within one's; a seed gives the same skin;
//   - T1: chain N of 1PNX (a PQR file) against TexMol's own SkinGenerator (a surface made by a
//     fixed rule) and AtomPopulator (its rand() the port's generator), point for point
//     (tools/texmol-goldens);
//   - budgets give the same points, progress is monotone, cancel; the jobs;
//   - bad parameters, molecules and surfaces;
//   - two threads at once.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/mol/f2d_io.h>
#include <cvc/mol/molecule.h>
#include <cvc/mol/skin.h>
#include <fstream>
#include <gtest/gtest.h>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace mol = cvc::mol;

namespace {

const std::string kRepo = CVC_REPO_DIR;
const std::string kGoldens = kRepo + "/src/cvc/tests/data/texmol-goldens/skin/";
const std::string kPqr = kRepo + "/examples/data/molecules/1pnx_n.pqr";

mol::atom make_atom(double x, double y, double z, double r) {
  mol::atom a;
  a.name = "C";
  a.residue = "ALA";
  a.residue_seq = 1;
  a.x = x;
  a.y = y;
  a.z = z;
  a.radius = r;
  return a;
}

mol::molecule two_atoms() {
  mol::molecule m;
  m.atoms = {make_atom(0.1, 0.2, 0.3, 1.7), make_atom(1.6, 0.2, 0.3, 1.5)};
  return m;
}

// A mesh of points with normals and no faces.
cvc::geometry points_with_normals(const std::vector<std::array<double, 6>> &rows) {
  cvc::geometry g;
  for (const auto &r : rows) {
    g.points().push_back({{r[0], r[1], r[2]}});
    g.normals().push_back({{r[3], r[4], r[5]}});
  }
  return g;
}

// The octahedron with its vertices on the axes at distance s from c, its triangles wound
// counter-clockwise seen from outside.
cvc::geometry octahedron(double s, double cx = 0, double cy = 0, double cz = 0) {
  cvc::geometry g;
  const double v[6][3] = {{s, 0, 0}, {-s, 0, 0}, {0, s, 0}, {0, -s, 0}, {0, 0, s}, {0, 0, -s}};
  for (const auto &p : v)
    g.points().push_back({{cx + p[0], cy + p[1], cz + p[2]}});
  const int t[8][3] = {{0, 2, 4}, {2, 1, 4}, {1, 3, 4}, {3, 0, 4},
                       {2, 0, 5}, {1, 2, 5}, {3, 1, 5}, {0, 3, 5}};
  for (const auto &f : t)
    g.tris().push_back(
        {{static_cast<cvc::geometry::index_t>(f[0]), static_cast<cvc::geometry::index_t>(f[1]),
          static_cast<cvc::geometry::index_t>(f[2])}});
  return g;
}

// tools/texmol-goldens/make_goldens.py's mesh_for_skin: for each atom, in order, and each
// direction d, a vertex at the atom's centre plus its radius times d (both as floats), normal d.
cvc::geometry mesh_for_skin(const mol::molecule &m) {
  std::vector<std::array<double, 3>> dirs = {{1, 0, 0},  {-1, 0, 0}, {0, 1, 0},
                                             {0, -1, 0}, {0, 0, 1},  {0, 0, -1}};
  for (double sx : {1.0, -1.0})
    for (double sy : {1.0, -1.0})
      for (double sz : {1.0, -1.0})
        dirs.push_back({sx * 0.5, sy * 0.5, sz * 0.5});
  cvc::geometry g;
  for (const mol::atom &a : m.atoms) {
    const double c[3] = {static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(a.z)};
    const double r = static_cast<float>(a.radius);
    for (const auto &d : dirs) {
      g.points().push_back({{c[0] + r * d[0], c[1] + r * d[1], c[2] + r * d[2]}});
      g.normals().push_back({{d[0], d[1], d[2]}});
    }
  }
  return g;
}

std::size_t count_skin(const mol::f2d_points &p) {
  std::size_t n = 0;
  for (const mol::f2d_point &q : p.points)
    n += q.interior ? 0 : 1;
  return n;
}

bool same(const mol::f2d_points &a, const mol::f2d_points &b) {
  if (a.points.size() != b.points.size())
    return false;
  for (std::size_t i = 0; i < a.points.size(); ++i) {
    const mol::f2d_point &p = a.points[i], &q = b.points[i];
    if (p.interior != q.interior || p.x != q.x || p.y != q.y || p.z != q.z)
      return false;
  }
  return true;
}

bool same(const mol::populated_skin &a, const mol::populated_skin &b) {
  return same(a.points, b.points) && a.dims == b.dims && a.box == b.box &&
         a.boundary == b.boundary && a.skin == b.skin;
}

// The I points are the molecule's atoms, in order, as floats.
void expect_atoms_first(const mol::molecule &m, const mol::f2d_points &p) {
  ASSERT_GE(p.points.size(), m.atoms.size());
  for (std::size_t i = 0; i < m.atoms.size(); ++i) {
    const mol::f2d_point &q = p.points[i];
    EXPECT_TRUE(q.interior);
    EXPECT_EQ(q.x, static_cast<double>(static_cast<float>(m.atoms[i].x)));
    EXPECT_EQ(q.y, static_cast<double>(static_cast<float>(m.atoms[i].y)));
    EXPECT_EQ(q.z, static_cast<double>(static_cast<float>(m.atoms[i].z)));
  }
  for (std::size_t i = m.atoms.size(); i < p.points.size(); ++i)
    EXPECT_FALSE(p.points[i].interior);
}

} // namespace

TEST(MolSkin, FromASurface) {
  const mol::molecule m = two_atoms();
  mol::skin_params p;
  p.probe_radius = 0.75;
  p.band_width = 0.25; // each vertex moves 1 along its normal
  p.clash_distance = 1.0;
  const cvc::geometry g = points_with_normals({
      {0, 0, 0, 1, 0, 0},  // (1, 0, 0): taken
      {2, 0, 0, 0, 0, 0},  // (2, 0, 0): 1 from the first, rejected (the distance is inclusive)
      {4, 0, 0, -1, 0, 0}, // (3, 0, 0): 2 from the first; taken
      {0, 1, 0, 0, 0.5, 0} // (0, 1.5, 0): 1.80 from (1, 0, 0); taken
  });
  const mol::f2d_points pts = mol::skin_points(m, g, p);
  expect_atoms_first(m, pts);
  ASSERT_EQ(pts.points.size(), 5u);
  const mol::f2d_point *s = &pts.points[2];
  EXPECT_EQ(s[0].x, 1.0);
  EXPECT_EQ(s[1].x, 3.0);
  EXPECT_EQ(s[2].x, 0.0);
  EXPECT_EQ(s[2].y, 1.5);

  // Just past the clash distance, a point is taken.
  p.clash_distance = 0.999999;
  EXPECT_EQ(count_skin(mol::skin_points(m, g, p)), 4u);
  // A wide clash distance keeps only the first.
  p.clash_distance = 10;
  EXPECT_EQ(count_skin(mol::skin_points(m, g, p)), 1u);
  // No vertices, no skin.
  EXPECT_EQ(mol::skin_points(m, cvc::geometry(), p).points.size(), m.atoms.size());
}

TEST(MolSkin, NormalsFromFaces) {
  const mol::molecule m = two_atoms();
  mol::skin_params p; // 1.7 out, 1.1 apart
  const cvc::geometry g = octahedron(2.0, 1, 1, 1);
  ASSERT_TRUE(g.const_normals().empty());
  const mol::f2d_points pts = mol::skin_points(m, g, p);
  ASSERT_EQ(count_skin(pts), 6u);
  const double out = 2.0 + 1.7;
  const double want[6][3] = {{1 + out, 1, 1}, {1 - out, 1, 1}, {1, 1 + out, 1},
                             {1, 1 - out, 1}, {1, 1, 1 + out}, {1, 1, 1 - out}};
  for (int i = 0; i < 6; ++i) {
    const mol::f2d_point &q = pts.points[m.atoms.size() + static_cast<std::size_t>(i)];
    EXPECT_NEAR(q.x, want[i][0], 1e-12) << i;
    EXPECT_NEAR(q.y, want[i][1], 1e-12) << i;
    EXPECT_NEAR(q.z, want[i][2], 1e-12) << i;
  }

  // A quad's normal is its two triangles'; a vertex no face uses stays where it is.
  cvc::geometry q;
  const std::vector<std::array<double, 3>> corners = {
      {0, 0, 0}, {3, 0, 0}, {3, 3, 0}, {0, 3, 0}, {9, 9, 9}};
  for (const auto &v : corners)
    q.points().push_back({{v[0], v[1], v[2]}});
  q.quads().push_back({{0, 1, 2, 3}});
  const mol::f2d_points qs = mol::skin_points(m, q, p);
  ASSERT_EQ(count_skin(qs), 5u);
  for (int i = 0; i < 4; ++i)
    EXPECT_NEAR(qs.points[m.atoms.size() + static_cast<std::size_t>(i)].z, 1.7, 1e-12) << i;
  const mol::f2d_point &lone = qs.points.back();
  EXPECT_EQ(lone.x, 9.0);
  EXPECT_EQ(lone.z, 9.0);
}

TEST(MolSkinLegacy, TexMolsSkinGenerator) {
  cvc::app app;
  const mol::molecule m = mol::read_molecule(app, kPqr);
  const cvc::geometry mesh = mesh_for_skin(m);
  struct legacy_case {
    const char *name;
    double probe, band, clash;
  };
  for (const legacy_case &c : {legacy_case{"1pnx_n_mesh", 1.1, 0.6, 1.1},
                               legacy_case{"1pnx_n_mesh_wide", 1.4, 0.0, 2.0}}) {
    SCOPED_TRACE(c.name);
    mol::skin_params p;
    p.probe_radius = c.probe;
    p.band_width = c.band;
    p.clash_distance = c.clash;
    const mol::f2d_points got = mol::skin_points(m, mesh, p);
    expect_atoms_first(m, got);
    // TexMol's points file: I and E lines, coordinates to six decimals (%lf).
    const mol::f2d_points want = mol::read_f2d_points(app, kGoldens + c.name + ".xyz");
    ASSERT_EQ(got.points.size(), want.points.size());
    EXPECT_GT(count_skin(want), 100u);
    for (std::size_t i = 0; i < got.points.size(); ++i) {
      const mol::f2d_point &a = got.points[i], &b = want.points[i];
      ASSERT_EQ(a.interior, b.interior) << i;
      ASSERT_NEAR(a.x, b.x, 1e-6) << i;
      ASSERT_NEAR(a.y, b.y, 1e-6) << i;
      ASSERT_NEAR(a.z, b.z, 1e-6) << i;
    }
  }
}

namespace {

// skin_driver.cpp's grid file: dims, box, boundary cells, skin cells and points.
struct legacy_grid {
  std::vector<int> dims;
  std::vector<float> box;
  std::vector<std::size_t> boundary, skin;
  std::vector<std::array<float, 3>> points;
};

legacy_grid read_legacy_grid(const std::string &path) {
  std::ifstream in(path);
  legacy_grid g;
  std::string word;
  std::size_t n = 0;
  g.dims.resize(3);
  g.box.resize(6);
  in >> word >> g.dims[0] >> g.dims[1] >> g.dims[2];
  in >> word;
  for (float &b : g.box) {
    std::string s;
    in >> s;
    b = std::strtof(s.c_str(), nullptr);
  }
  in >> word >> n;
  g.boundary.resize(n);
  for (std::size_t &c : g.boundary)
    in >> c;
  in >> word >> n;
  for (std::size_t i = 0; i < n && in; ++i) {
    std::size_t c = 0;
    std::string x, y, z;
    in >> c >> x >> y >> z;
    g.skin.push_back(c);
    g.points.push_back({std::strtof(x.c_str(), nullptr), std::strtof(y.c_str(), nullptr),
                        std::strtof(z.c_str(), nullptr)});
  }
  if (!in)
    throw std::runtime_error("can't read " + path);
  return g;
}

} // namespace

TEST(MolPopulateLegacy, TexMolsAtomPopulator) {
  cvc::app app;
  const mol::molecule m = mol::read_molecule(app, kPqr);
  struct legacy_case {
    const char *name;
    std::vector<int> dims;
    double probe;
    int seed;
  };
  for (const legacy_case &c : {legacy_case{"1pnx_n_grid64", {64, 64, 64}, 1.4, 1},
                               legacy_case{"1pnx_n_grid_uneven", {56, 72, 96}, 1.4, 7}}) {
    SCOPED_TRACE(c.name);
    mol::populate_params p;
    p.dims = c.dims;
    p.probe_radius = c.probe;
    p.seed = c.seed;
    const mol::populated_skin got = mol::populate_skin(m, p);
    const legacy_grid want = read_legacy_grid(kGoldens + c.name + ".txt");
    expect_atoms_first(m, got.points);
    EXPECT_EQ(got.dims, want.dims);
    ASSERT_EQ(got.box.size(), 6u);
    for (int i = 0; i < 6; ++i)
      EXPECT_EQ(got.box[static_cast<std::size_t>(i)], static_cast<double>(want.box[i])) << i;
    EXPECT_EQ(got.boundary, want.boundary);
    EXPECT_GT(want.skin.size(), 100u);
    EXPECT_LT(want.skin.size(), want.boundary.size() / 2); // the windows reach the next cells
    ASSERT_EQ(got.skin, want.skin);
    ASSERT_EQ(count_skin(got.points), want.points.size());
    for (std::size_t i = 0; i < want.points.size(); ++i) {
      const mol::f2d_point &q = got.points.points[m.atoms.size() + i];
      EXPECT_EQ(q.x, static_cast<double>(want.points[i][0])) << i;
      EXPECT_EQ(q.y, static_cast<double>(want.points[i][1])) << i;
      EXPECT_EQ(q.z, static_cast<double>(want.points[i][2])) << i;
    }
  }
}

TEST(MolPopulate, Invariants) {
  cvc::app app;
  const mol::molecule m = mol::read_molecule(app, kPqr);
  mol::populate_params p;
  p.dims = {60, 66, 72}; // fine enough that each window reaches the next cells
  const mol::populated_skin s = mol::populate_skin(m, p);
  expect_atoms_first(m, s.points);
  ASSERT_EQ(s.skin.size(), count_skin(s.points));
  ASSERT_FALSE(s.skin.empty());
  const int nx = s.dims[0] - 1, ny = s.dims[1] - 1;
  const float mn[3] = {static_cast<float>(s.box[0]), static_cast<float>(s.box[1]),
                       static_cast<float>(s.box[2])};
  float span[3];
  for (int a = 0; a < 3; ++a)
    span[a] = (static_cast<float>(s.box[3 + a]) - mn[a]) / static_cast<float>(s.dims[a] - 1);
  const int ext[3] = {static_cast<int>(p.probe_radius / span[0]),
                      static_cast<int>(p.probe_radius / span[1]),
                      static_cast<int>(p.probe_radius / span[2])};
  for (int e : ext)
    ASSERT_GE(e, 1);
  const auto xyz = [&](std::size_t c, int out[3]) {
    out[0] = static_cast<int>(c % static_cast<std::size_t>(nx));
    out[1] = static_cast<int>((c / static_cast<std::size_t>(nx)) % static_cast<std::size_t>(ny));
    out[2] = static_cast<int>(c / (static_cast<std::size_t>(nx) * ny));
  };
  EXPECT_TRUE(std::is_sorted(s.boundary.begin(), s.boundary.end()));
  const std::set<std::size_t> boundary(s.boundary.begin(), s.boundary.end());
  ASSERT_EQ(boundary.size(), s.boundary.size());
  const std::set<std::size_t> skin(s.skin.begin(), s.skin.end());
  ASSERT_EQ(skin.size(), s.skin.size());
  // Each skin point is a boundary cell's centre.
  for (std::size_t i = 0; i < s.skin.size(); ++i) {
    ASSERT_TRUE(boundary.count(s.skin[i])) << i;
    int c[3];
    xyz(s.skin[i], c);
    const mol::f2d_point &q = s.points.points[m.atoms.size() + i];
    EXPECT_EQ(q.x, static_cast<float>(mn[0] + (c[0] + 0.5) * span[0])) << i;
    EXPECT_EQ(q.y, static_cast<float>(mn[1] + (c[1] + 0.5) * span[1])) << i;
    EXPECT_EQ(q.z, static_cast<float>(mn[2] + (c[2] + 0.5) * span[2])) << i;
  }
  // No two skin cells lie within each other's window; each boundary cell left out has one in its
  // window.
  const auto within = [&](const int a[3], const int b[3]) {
    for (int k = 0; k < 3; ++k)
      if (std::abs(a[k] - b[k]) > ext[k])
        return false;
    return true;
  };
  std::vector<std::array<int, 3>> taken;
  for (std::size_t c : s.skin) {
    int v[3];
    xyz(c, v);
    taken.push_back({v[0], v[1], v[2]});
  }
  for (std::size_t i = 0; i < taken.size(); ++i)
    for (std::size_t j = i + 1; j < taken.size(); ++j)
      ASSERT_FALSE(within(taken[i].data(), taken[j].data())) << i << " " << j;
  for (std::size_t c : s.boundary) {
    if (skin.count(c))
      continue;
    int v[3];
    xyz(c, v);
    bool covered = false;
    for (const auto &t : taken)
      covered = covered || within(v, t.data());
    ASSERT_TRUE(covered) << c;
  }
  // A seed gives the same skin; another seed another.
  EXPECT_TRUE(same(mol::populate_skin(m, p), s));
  p.seed = 2;
  const mol::populated_skin other = mol::populate_skin(m, p);
  EXPECT_EQ(other.boundary, s.boundary);
  EXPECT_NE(other.skin, s.skin);
}

TEST(MolSkin, BudgetsAndJobs) {
  cvc::app app;
  const mol::molecule m = mol::read_molecule(app, kPqr);
  const cvc::geometry mesh = octahedron(30.0, 20, 10, 0);
  cvc::geometry dense = mesh_for_skin(m);
  dense.normals().clear(); // no normals, and no faces: each vertex stays where it is
  const mol::f2d_points whole = mol::skin_points(m, mesh, {});
  for (std::size_t budget : {1u, 97u, 4096u}) {
    SCOPED_TRACE(budget);
    mol::skin_stepper st(m, mesh, {});
    double last = 0;
    while (!st.step(budget)) {
      EXPECT_GE(st.progress(), last);
      last = st.progress();
      EXPECT_STRNE(st.phase(), "done");
    }
    EXPECT_EQ(st.progress(), 1.0);
    EXPECT_STREQ(st.phase(), "done");
    EXPECT_NE(st.status().find("skin points"), std::string::npos);
    EXPECT_TRUE(same(st.take(), whole));
    EXPECT_THROW(st.take(), std::logic_error);
  }
  auto job = mol::skin_points_job(m, mesh, {});
  while (!job->step(64)) {
  }
  EXPECT_TRUE(same(job->take_result(), whole));
  EXPECT_THROW(mol::skin_points(m, dense, {}), std::invalid_argument); // no normals or faces

  mol::populate_params p;
  p.dims = {24, 24, 24};
  const mol::populated_skin all = mol::populate_skin(m, p);
  for (std::size_t budget : {1u, 97u, 4096u}) {
    SCOPED_TRACE(budget);
    mol::populate_stepper st(m, p);
    double last = 0;
    while (!st.step(budget)) {
      EXPECT_GE(st.progress(), last);
      last = st.progress();
    }
    EXPECT_EQ(st.progress(), 1.0);
    EXPECT_NE(st.status().find("skin points"), std::string::npos);
    EXPECT_TRUE(same(st.take(), all));
  }
  auto pjob = mol::populate_skin_job(m, p);
  while (!pjob->step(500)) {
  }
  EXPECT_TRUE(same(pjob->take_result(), all));
}

TEST(MolSkin, Cancel) {
  cvc::app app;
  const mol::molecule m = mol::read_molecule(app, kPqr);
  mol::skin_stepper s(m, mesh_for_skin(m), {});
  s.step(10);
  s.cancel();
  EXPECT_TRUE(s.step(10));
  EXPECT_STREQ(s.phase(), "cancelled");
  EXPECT_FALSE(s.done());
  EXPECT_THROW(s.take(), std::logic_error);
  mol::populate_stepper p(m, {});
  p.step(10);
  p.cancel();
  EXPECT_TRUE(p.step(10));
  EXPECT_STREQ(p.phase(), "cancelled");
  EXPECT_THROW(p.take(), std::logic_error);
}

TEST(MolSkin, BadParametersMoleculesAndSurfaces) {
  const mol::molecule m = two_atoms();
  const mol::molecule none;
  const cvc::geometry g = octahedron(2.0);
  const auto skin_with = [&](double probe, double band, double clash) {
    mol::skin_params p;
    p.probe_radius = probe;
    p.band_width = band;
    p.clash_distance = clash;
    return mol::skin_points(m, g, p);
  };
  EXPECT_THROW(skin_with(-1, 0.6, 1.1), std::invalid_argument);
  EXPECT_THROW(skin_with(1.1, -0.1, 1.1), std::invalid_argument);
  EXPECT_THROW(skin_with(1.1, 0.6, 0), std::invalid_argument);
  EXPECT_THROW(skin_with(NAN, 0.6, 1.1), std::invalid_argument);
  EXPECT_THROW(skin_with(1.1, 0.6, INFINITY), std::invalid_argument);
  EXPECT_THROW(mol::skin_points(none, g, {}), std::invalid_argument);
  cvc::geometry bad_normals = octahedron(2.0);
  bad_normals.normals().push_back({{1, 0, 0}});
  EXPECT_THROW(mol::skin_points(m, bad_normals, {}), std::invalid_argument);
  cvc::geometry bad_face = octahedron(2.0);
  bad_face.tris().push_back({{0, 1, 6}});
  EXPECT_THROW(mol::skin_points(m, bad_face, {}), std::invalid_argument);
  cvc::geometry not_finite = points_with_normals({{0, 0, 0, NAN, 0, 0}});
  EXPECT_THROW(mol::skin_points(m, not_finite, {}), std::invalid_argument);
  // A failure is rethrown by later steps and take().
  mol::skin_stepper failed(none, g, {});
  EXPECT_THROW(failed.step(0), std::invalid_argument);
  EXPECT_THROW(failed.step(0), std::invalid_argument);
  EXPECT_THROW(failed.take(), std::invalid_argument);

  const auto populate_with = [&](std::vector<int> dims, double probe) {
    mol::populate_params p;
    p.dims = std::move(dims);
    p.probe_radius = probe;
    return mol::populate_skin(m, p);
  };
  EXPECT_THROW(populate_with({16, 16}, 1.4), std::invalid_argument);
  EXPECT_THROW(populate_with({16, 1, 16}, 1.4), std::invalid_argument);
  EXPECT_THROW(populate_with({16, 16, 16}, 0), std::invalid_argument);
  EXPECT_THROW(populate_with({16, 16, 16}, NAN), std::invalid_argument);
  EXPECT_THROW(mol::populate_skin(none, {}), std::invalid_argument);
  // One cell, all of it outside the surface: no skin, as TexMol found none.
  EXPECT_THROW(populate_with({2, 2, 2}, 1.4), std::runtime_error);
  EXPECT_NO_THROW(populate_with({16, 16, 16}, 1.4));
}

TEST(MolSkin, TwoThreadsAtOnce) {
  cvc::app a, b;
  const mol::molecule ma = mol::read_molecule(a, kPqr), mb = mol::read_molecule(b, kPqr);
  mol::populate_params pa, pb;
  pa.dims = {28, 28, 28};
  pb.dims = {30, 26, 28};
  pb.seed = 3;
  const cvc::geometry mesh = mesh_for_skin(ma);
  const mol::populated_skin want_a = mol::populate_skin(ma, pa),
                            want_b = mol::populate_skin(mb, pb);
  const mol::f2d_points want_skin = mol::skin_points(mb, mesh, {});
  mol::populated_skin got_a, got_b;
  mol::f2d_points got_skin;
  std::thread ta([&] { got_a = mol::populate_skin(ma, pa); });
  std::thread tb([&] {
    got_b = mol::populate_skin(mb, pb);
    got_skin = mol::skin_points(mb, mesh, {});
  });
  ta.join();
  tb.join();
  EXPECT_TRUE(same(got_a, want_a));
  EXPECT_TRUE(same(got_b, want_b));
  EXPECT_TRUE(same(got_skin, want_skin));
}
