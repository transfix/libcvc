/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol::surface, a molecule's surface from one of its fields (cvc/mol/surface.h; TexMol
// roadmap T1 part 2):
//   - one atom's SES surface is its own sphere: the area and the enclosed volume are the sphere's,
//     the mesh's vertices lie on it and its triangles and normals face out;
//   - a one-atom blur at isovalue 1 is the atom's sphere too;
//   - the area and volume are the field's: the same with and without a mesh, and measured in a
//     build with no mesher (the port tests' wasm lanes), where meshing fails with a message;
//   - 1GRL: the mesh's own area and enclosed volume agree with the field's;
//   - T7: budgets 97, 4096 and 0 give the same surface; progress is monotone; cancel; the job;
//   - bad parameters and fields;
//   - T6: two apps' fields at once on two threads.

#include <array>
#include <cmath>
#include <cvc/core/app.h>
#include <cvc/mol/blur.h>
#include <cvc/mol/molecule.h>
#include <cvc/mol/ses.h>
#include <cvc/mol/surface.h>
#include <gtest/gtest.h>
#include <thread>

namespace mol = cvc::mol;

namespace {

const std::string kRepo = CVC_REPO_DIR;
const std::string k1grl = kRepo + "/examples/data/molecules/1grl.pdb";
constexpr double kPi = 3.14159265358979323846;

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

// The mesh's own area and six times the volume it encloses.
std::array<double, 2> mesh_measures(const cvc::geometry &g) {
  const auto &p = g.const_points();
  double area = 0.0, vol6 = 0.0;
  for (const auto &t : g.const_tris()) {
    const auto &a = p[t[0]], &b = p[t[1]], &c = p[t[2]];
    const double u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const double v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    const double n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2],
                         u[0] * v[1] - u[1] * v[0]};
    area += 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    vol6 += a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) +
            a[2] * (b[0] * c[1] - b[1] * c[0]);
  }
  return {area, vol6 / 6.0};
}

bool same(const mol::molecular_surface &a, const mol::molecular_surface &b) {
  if (a.area != b.area || a.volume != b.volume || a.isovalue != b.isovalue)
    return false;
  if (a.mesh.num_points() != b.mesh.num_points() || a.mesh.num_tris() != b.mesh.num_tris())
    return false;
  for (std::size_t i = 0; i < a.mesh.num_points(); ++i)
    if (a.mesh.const_points()[i] != b.mesh.const_points()[i])
      return false;
  for (std::size_t i = 0; i < a.mesh.num_tris(); ++i)
    if (a.mesh.const_tris()[i] != b.mesh.const_tris()[i])
      return false;
  return true;
}

// One atom of radius 1.8 Å off the origin, its SES field on a 33^3 grid 9 Å a side (0.28 Å
// apart). TexMol's padded box would put the atom's radius three points across, where the field's
// piecewise-linear contour cuts in about 0.05 Å, 6% of the sphere's area.
cvc::volume one_atom_field(cvc::app &app) {
  mol::ses_params sp;
  sp.dims = {33, 33, 33};
  sp.box = {1.0 - 4.5, -2.0 - 4.5, 0.5 - 4.5, 1.0 + 4.5, -2.0 + 4.5, 0.5 + 4.5};
  return mol::ses(app, atoms({{1.0, -2.0, 0.5, 1.8}}), sp);
}

} // namespace

TEST(MolSurface, OneAtomsSesSurfaceIsItsSphere) {
  cvc::app app;
  const cvc::volume field = one_atom_field(app);
  mol::surface_params p;
  p.mesh = mol::surface_meshing_available();
  const mol::molecular_surface s = mol::surface(field, p);
  const double r = 1.8;
  EXPECT_EQ(s.isovalue, 1.4);
  EXPECT_NEAR(s.area, 4 * kPi * r * r, 0.025 * 4 * kPi * r * r);
  EXPECT_NEAR(s.volume, 4.0 / 3.0 * kPi * r * r * r, 0.025 * 4.0 / 3.0 * kPi * r * r * r);
  if (!p.mesh)
    GTEST_SKIP() << "no mesher in this build: the area and volume are checked, not the mesh";
  ASSERT_GT(s.mesh.num_tris(), 100u);
  const auto &b = field.boundingBox();
  const double voxel = (b.maxx - b.minx) / (field.XDim() - 1);
  const double c[3] = {1.0, -2.0, 0.5};
  for (const auto &q : s.mesh.const_points()) {
    const double d = std::sqrt((q[0] - c[0]) * (q[0] - c[0]) + (q[1] - c[1]) * (q[1] - c[1]) +
                               (q[2] - c[2]) * (q[2] - c[2]));
    EXPECT_NEAR(d, r, voxel) << q[0] << " " << q[1] << " " << q[2];
  }
  // Every triangle faces out of the sphere, and so does every vertex normal.
  const auto &pts = s.mesh.const_points();
  std::size_t inward = 0;
  for (const auto &t : s.mesh.const_tris()) {
    const auto &a = pts[t[0]], &bb = pts[t[1]], &cc = pts[t[2]];
    const double u[3] = {bb[0] - a[0], bb[1] - a[1], bb[2] - a[2]};
    const double v[3] = {cc[0] - a[0], cc[1] - a[1], cc[2] - a[2]};
    const double n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2],
                         u[0] * v[1] - u[1] * v[0]};
    const double out[3] = {a[0] - c[0], a[1] - c[1], a[2] - c[2]};
    if (n[0] * out[0] + n[1] * out[1] + n[2] * out[2] <= 0)
      ++inward;
  }
  EXPECT_EQ(inward, 0u);
  if (s.mesh.const_normals().size() == pts.size()) {
    std::size_t in_normals = 0;
    for (std::size_t i = 0; i < pts.size(); ++i) {
      const auto &n = s.mesh.const_normals()[i];
      const double out[3] = {pts[i][0] - c[0], pts[i][1] - c[1], pts[i][2] - c[2]};
      if (n[0] * out[0] + n[1] * out[1] + n[2] * out[2] <= 0)
        ++in_normals;
    }
    EXPECT_EQ(in_normals, 0u);
  }
  const std::array<double, 2> own = mesh_measures(s.mesh);
  EXPECT_NEAR(own[0], s.area, 0.03 * s.area);
  EXPECT_NEAR(own[1], s.volume, 0.03 * s.volume);
}

TEST(MolSurface, AOneAtomBlurAtIsovalue1IsItsSphere) {
  cvc::app app;
  mol::blur_params bp;
  bp.dims = {65, 65, 65};
  bp.snap_centres = false;
  const double r = 1.7;
  const cvc::volume field = mol::blur(app, atoms({{0.0, 0.0, 0.0, r}}), bp);
  mol::surface_params p;
  p.isovalue = 1.0;
  p.mesh = false;
  const mol::molecular_surface s = mol::surface(field, p);
  EXPECT_NEAR(s.area, 4 * kPi * r * r, 0.03 * 4 * kPi * r * r);
  EXPECT_NEAR(s.volume, 4.0 / 3.0 * kPi * r * r * r, 0.03 * 4.0 / 3.0 * kPi * r * r * r);
  EXPECT_EQ(s.mesh.num_tris(), 0u);
}

TEST(MolSurface, TheMeasuresAreTheFieldsWithOrWithoutAMesh) {
  cvc::app app;
  const cvc::volume field = one_atom_field(app);
  mol::surface_params p;
  p.mesh = false;
  const mol::molecular_surface bare = mol::surface(field, p);
  EXPECT_EQ(bare.mesh.num_tris(), 0u);
  EXPECT_GT(bare.area, 0.0);
  p.mesh = true;
  if (!mol::surface_meshing_available()) {
    // The lean build and the port tests' wasm lanes: meshing fails, and says how to measure only.
    try {
      mol::surface(field, p);
      ADD_FAILURE() << "meshed without a mesher";
    } catch (const std::runtime_error &e) {
      EXPECT_NE(std::string(e.what()).find("CVC_ENABLE_MESHER"), std::string::npos) << e.what();
      EXPECT_NE(std::string(e.what()).find("mesh false"), std::string::npos) << e.what();
    }
    return;
  }
  const mol::molecular_surface meshed = mol::surface(field, p);
  EXPECT_GT(meshed.mesh.num_tris(), 0u);
  EXPECT_EQ(meshed.area, bare.area);
  EXPECT_EQ(meshed.volume, bare.volume);
}

TEST(MolSurface, OneGrlsMeshAgreesWithItsField) {
  if (!mol::surface_meshing_available())
    GTEST_SKIP() << "no mesher in this build";
  cvc::app app;
  const mol::molecule m = mol::read_molecule(app, k1grl);
  mol::ses_params sp;
  sp.dims = {65, 65, 65};
  const cvc::volume field = mol::ses(app, m, sp);
  const mol::molecular_surface s = mol::surface(field, {});
  ASSERT_GT(s.mesh.num_tris(), 1000u);
  const std::array<double, 2> own = mesh_measures(s.mesh);
  // GroEL's apical-to-equatorial subunit: tens of thousands of Å² and Å³.
  EXPECT_GT(s.area, 1.0e4);
  EXPECT_GT(s.volume, 3.0e4);
  EXPECT_NEAR(own[0], s.area, 0.08 * s.area);
  EXPECT_NEAR(own[1], s.volume, 0.05 * s.volume);
}

TEST(MolSurface, BudgetsGiveTheSameSurface) {
  cvc::app app;
  const cvc::volume field = one_atom_field(app);
  mol::surface_params p;
  p.mesh = mol::surface_meshing_available();
  const mol::molecular_surface whole = mol::surface(field, p);
  for (std::size_t budget : {std::size_t(97), std::size_t(4096)}) {
    SCOPED_TRACE(budget);
    mol::surface_stepper s(field, p);
    double last = 0.0;
    int steps = 0;
    while (!s.step(budget)) {
      EXPECT_GE(s.progress(), last);
      last = s.progress();
      EXPECT_LE(last, 1.0);
      ++steps;
    }
    EXPECT_GT(steps, 1);
    EXPECT_EQ(s.progress(), 1.0);
    EXPECT_STREQ(s.phase(), "done");
    EXPECT_NE(s.status().find("area"), std::string::npos) << s.status();
    EXPECT_TRUE(same(s.take(), whole));
  }
  // The job gives the same surface.
  auto job = mol::surface_job(field, p);
  while (!job->step(512)) {
  }
  EXPECT_TRUE(same(job->take_result(), whole));
}

TEST(MolSurface, Cancel) {
  cvc::app app;
  const cvc::volume field = one_atom_field(app);
  mol::surface_params p;
  p.mesh = mol::surface_meshing_available();
  mol::surface_stepper s(field, p);
  EXPECT_FALSE(s.step(50));
  s.cancel();
  EXPECT_TRUE(s.step(50));
  EXPECT_FALSE(s.done());
  EXPECT_STREQ(s.phase(), "cancelled");
  EXPECT_THROW(s.take(), std::logic_error);
}

TEST(MolSurface, BadParametersAndFields) {
  cvc::app app;
  const cvc::volume field = one_atom_field(app);
  mol::surface_params p;
  p.mesh = false;
  p.isovalue = std::nan("");
  EXPECT_THROW(mol::surface(field, p), std::invalid_argument);
  p.isovalue = 1.4;
  const cvc::volume flat(app, cvc::dimension(8, 8, 1), cvc::Float);
  EXPECT_THROW(mol::surface(flat, p), std::invalid_argument);
  // A failed stepper rethrows on every later step.
  mol::surface_stepper s(flat, p);
  EXPECT_THROW(s.step(0), std::invalid_argument);
  EXPECT_THROW(s.step(0), std::invalid_argument);
  EXPECT_THROW(s.take(), std::invalid_argument);
  // An isovalue the field never reaches: no surface, nothing enclosed.
  p.isovalue = 100.0;
  const mol::molecular_surface none = mol::surface(field, p);
  EXPECT_EQ(none.area, 0.0);
  EXPECT_EQ(none.volume, 0.0);
}

TEST(MolSurface, TwoAppsAtOnce) {
  cvc::app a, b;
  const cvc::volume fa = one_atom_field(a), fb = one_atom_field(b);
  mol::surface_params p;
  p.mesh = mol::surface_meshing_available();
  mol::molecular_surface sa, sb;
  std::thread ta([&] { sa = mol::surface(fa, p); });
  std::thread tb([&] { sb = mol::surface(fb, p); });
  ta.join();
  tb.join();
  EXPECT_TRUE(same(sa, sb));
  EXPECT_GT(sa.area, 0.0);
}
