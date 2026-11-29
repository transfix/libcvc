/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol F2D, TexMol's F2DGenerator (cvc/mol/f2d.h; TexMol roadmap T1 part 2):
//   - the points file: read, written, read again; what fails;
//   - a receptor keeps its marked atoms and adds the skin; a ligand flags its unmarked atoms E;
//     an atom two points mark is written twice; names PDB style, residues TexMol's (XXX);
//   - T1: chain N of 1PNX (a PQR file) with points made from it, for the receptor and the
//     ligand: the .f2d and the PQR beside it are TexMol's byte for byte (tools/texmol-goldens).

#include <cvc/core/app.h>
#include <cvc/mol/f2d.h>
#include <cvc/mol/molecule.h>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>

namespace mol = cvc::mol;

namespace {

const std::string kRepo = CVC_REPO_DIR;
const std::string kGoldens = kRepo + "/src/cvc/tests/data/texmol-goldens/f2d/";

std::string slurp(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream s;
  s << in.rdbuf();
  std::string out;
  for (char c : s.str())
    if (c != '\r')
      out += c;
  return out;
}

mol::atom make_atom(const char *name, const char *residue, int seq, double x, double y, double z,
                    double q, double r) {
  mol::atom a;
  a.name = name;
  a.residue = residue;
  a.residue_seq = seq;
  a.x = x;
  a.y = y;
  a.z = z;
  a.charge = q;
  a.radius = r;
  return a;
}

std::vector<std::string> lines(const std::string &text) {
  std::vector<std::string> out;
  std::istringstream in(text);
  for (std::string l; std::getline(in, l);)
    out.push_back(l);
  return out;
}

} // namespace

TEST(MolF2d, PointsFile) {
  std::istringstream in("4\nI 1.0 2.0 3.0 0.0\nE 4.5 5.5 6.5 0.0\nX 0 0 0 0\nI -1 -2 -3 9\n");
  const std::vector<mol::f2d_point> p = mol::read_f2d_points(in);
  ASSERT_EQ(p.size(), 3u); // the X is skipped, as F2DGenerator skipped it
  EXPECT_TRUE(p[0].interior);
  EXPECT_FALSE(p[1].interior);
  EXPECT_EQ(p[1].y, 5.5);
  std::ostringstream out;
  mol::write_f2d_points(out, p);
  std::istringstream again(out.str());
  const std::vector<mol::f2d_point> q = mol::read_f2d_points(again);
  ASSERT_EQ(q.size(), 3u);
  EXPECT_EQ(q[2].z, -3.0);
  std::istringstream none("");
  EXPECT_THROW(mol::read_f2d_points(none, "p.xyz"), mol::molecule_file_error);
  std::istringstream short_("3\nI 1 2 3 0\n");
  EXPECT_THROW(mol::read_f2d_points(short_, "p.xyz"), mol::molecule_file_error);
}

TEST(MolF2d, ReceptorAndLigand) {
  mol::molecule m;
  m.atoms.push_back(make_atom("N", "ALA", 2, 1, 2, 3, -0.5, 1.8));
  m.atoms.push_back(make_atom("CA", "ALA", 2, 2, 2, 3, 0.1, 1.9));
  m.atoms.push_back(make_atom("HH22", "HOH", 3, 3, 2, 3, 0.4, 1.0)); // not in TexMol's table
  std::vector<mol::f2d_point> pts = {{true, 1.0004, 2, 3},           // marks N
                                     {true, 1, 2.0002, 3},           // marks N again
                                     {true, 2.002, 2, 3},            // too far from CA
                                     {false, 9, 9, 9}};              // a skin point
  const mol::f2d_files r = mol::make_f2d(m, pts, {});
  const std::vector<std::string> rl = lines(r.f2d);
  ASSERT_EQ(rl.size(), 3u) << r.f2d; // N twice, then the skin atom; CA and HH22 left out
  EXPECT_EQ(rl[0], "ATOM       1  N   ALA     2       1.000   2.000   3.000 -0.5000 1.8000 I");
  EXPECT_EQ(rl[1], rl[0]);
  EXPECT_EQ(rl[2], "HETATM     4  O   HOH     4       9.000   9.000   9.000  0.0000 1.1000 E");
  const std::vector<std::string> rp = lines(r.pqr);
  ASSERT_EQ(rp.size(), 3u);
  EXPECT_EQ(rp[0], "ATOM      1  N   ALA A   2       1.000   2.000   3.000 -0.5000 1.8000");
  EXPECT_EQ(rp[2], "HETATM     4  O   HOH 9   4       9.000   9.000   9.000  0.0000 1.1000 E");

  mol::f2d_params lig;
  lig.role = mol::f2d_role::ligand;
  const std::vector<std::string> ll = lines(mol::make_f2d(m, pts, lig).f2d);
  ASSERT_EQ(ll.size(), 4u); // N twice, then CA and HH22 flagged E; no skin
  EXPECT_EQ(ll[2].back(), 'E');
  EXPECT_NE(ll[2].find("  CA  ALA"), std::string::npos) << ll[2];
  EXPECT_EQ(ll[3], "ATOM       3 HH22 XXX     3       3.000   2.000   3.000  0.4000 1.0000 E");

  mol::f2d_params bad;
  bad.skin_radius = 0;
  EXPECT_THROW(mol::make_f2d(m, pts, bad), std::invalid_argument);
  EXPECT_THROW(mol::make_f2d(mol::molecule{}, pts, {}), std::invalid_argument);
}

// T1: TexMol's own F2DGenerator on 1PNX's chain N (tools/texmol-goldens, f2d_legacy).
TEST(MolF2dLegacy, TexMolsFiles) {
  cvc::app app;
  const mol::molecule m = mol::read_molecule(app, kRepo + "/examples/data/molecules/1pnx_n.pqr");
  std::ifstream xyz(kGoldens + "1pnx_n.xyz");
  ASSERT_TRUE(xyz);
  const std::vector<mol::f2d_point> pts = mol::read_f2d_points(xyz, "1pnx_n.xyz");
  for (const char *role : {"receptor", "ligand"}) {
    mol::f2d_params p;
    p.role = std::string(role) == "receptor" ? mol::f2d_role::receptor : mol::f2d_role::ligand;
    const mol::f2d_files got = mol::make_f2d(m, pts, p);
    EXPECT_EQ(got.f2d, slurp(kGoldens + "1pnx_n_" + role + ".f2d")) << role;
    EXPECT_EQ(got.pqr, slurp(kGoldens + "1pnx_n_" + role + "_f2d.pqr")) << role;
  }
}
