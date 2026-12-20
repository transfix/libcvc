/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol F2D, TexMol's F2DGenerator (cvc/mol/f2d.h, f2d_io.h; TexMol roadmap T1 part 2):
//   - make_f2d in memory: a receptor keeps its marked atoms and adds the skin; a ligand marks its
//     unmarked atoms exterior; an atom two points mark is two records; serials and chains;
//   - the .f2d as TexMol wrote it (names PDB style, residues TexMol's, XXX), read back; the points
//     file written and read; what fails;
//   - the app's handlers: by extension, an app's own (two apps), errors naming the extensions;
//   - T1: chain N of 1PNX (a PQR file) with points made from it, for the receptor and the ligand:
//     the .f2d is TexMol's byte for byte, and the records' chains are those of the PQR TexMol wrote
//     beside it (tools/texmol-goldens).

#include <boost/shared_ptr.hpp>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/mol/f2d.h>
#include <cvc/mol/f2d_io.h>
#include <cvc/mol/molecule.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>

namespace fs = std::filesystem;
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

struct temp_dir {
  fs::path path;
  temp_dir() {
    path = fs::temp_directory_path() /
           ("cvc_f2d_test_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + "_" +
            ::testing::UnitTest::GetInstance()->current_test_info()->name());
    fs::create_directories(path);
  }
  ~temp_dir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  std::string operator/(const char *name) const { return (path / name).string(); }
};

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

std::string f2d_text(const mol::f2d_molecule &f) {
  std::ostringstream o;
  mol::write_f2d(o, f);
  return o.str();
}

// Three atoms: N and CA of an alanine, a water hydrogen TexMol's table hasn't; the points mark N
// twice, miss CA, and give one skin point.
mol::molecule small_molecule() {
  mol::molecule m;
  m.atoms.push_back(make_atom("N", "ALA", 2, 1, 2, 3, -0.5, 1.8));
  m.atoms.push_back(make_atom("CA", "ALA", 2, 2, 2, 3, 0.1, 1.9));
  m.atoms.push_back(make_atom("HH22", "HOH", 3, 3, 2, 3, 0.4, 1.0)); // not in TexMol's table
  return m;
}
mol::f2d_points small_points() {
  return {{{true, 1.0004, 2, 3}, // marks N
           {true, 1, 2.0002, 3}, // marks N again
           {true, 2.002, 2, 3},  // too far from CA
           {false, 9, 9, 9}}};   // a skin point
}

} // namespace

TEST(MolF2d, ReceptorRecordsInMemory) {
  const mol::f2d_molecule r = mol::make_f2d(small_molecule(), small_points(), {});
  ASSERT_EQ(r.size(), 3u); // N twice, then the skin atom; CA and HH22 left out
  ASSERT_EQ(r.kinds.size(), 3u);
  EXPECT_EQ(r.kinds[0], mol::f2d_kind::interior);
  EXPECT_EQ(r.kinds[1], mol::f2d_kind::interior);
  EXPECT_EQ(r.kinds[2], mol::f2d_kind::skin);
  EXPECT_EQ(r.count(mol::f2d_kind::interior), 2u);
  const mol::atom &n = r.atoms.atoms[0], &skin = r.atoms.atoms[2];
  EXPECT_EQ(n.name, "N");
  EXPECT_EQ(n.residue, "ALA"); // the atom's own; the .f2d writes TexMol's names
  EXPECT_EQ(n.serial, 1);
  EXPECT_EQ(n.chain, "A"); // blank in the molecule: TexMol's numbering
  EXPECT_EQ(r.atoms.atoms[1].serial, 1);
  EXPECT_EQ(skin.serial, 4);
  EXPECT_EQ(skin.name, "O");
  EXPECT_EQ(skin.residue, "HOH");
  EXPECT_EQ(skin.chain, "9");
  EXPECT_EQ(skin.residue_seq, 4);
  EXPECT_TRUE(skin.hetero);
  EXPECT_EQ(skin.radius, 1.1);
  EXPECT_EQ(skin.charge, 0.0);
  EXPECT_EQ(skin.x, 9.0);

  const std::vector<std::string> rl = lines(f2d_text(r));
  ASSERT_EQ(rl.size(), 3u);
  EXPECT_EQ(rl[0], "ATOM       1  N   ALA     2       1.000   2.000   3.000 -0.5000 1.8000 I");
  EXPECT_EQ(rl[1], rl[0]);
  EXPECT_EQ(rl[2], "HETATM     4  O   HOH     4       9.000   9.000   9.000  0.0000 1.1000 E");
}

TEST(MolF2d, LigandAndBadParameters) {
  mol::f2d_params lig;
  lig.role = mol::f2d_role::ligand;
  mol::molecule m = small_molecule();
  m.atoms[2].chain = "Q";     // a chain the molecule gives is kept
  m.atoms[2].residue_seq = 1; // the numbers fall (2, 2, 1): blank chains after it are B
  m.atoms.push_back(make_atom("C", "ALA", 1, 7, 7, 7, 0.0, 1.7));
  const mol::f2d_molecule l = mol::make_f2d(m, small_points(), lig);
  ASSERT_EQ(l.size(), 5u); // N twice, then CA, HH22 and C exterior; no skin
  EXPECT_EQ(l.count(mol::f2d_kind::skin), 0u);
  EXPECT_EQ(l.kinds[2], mol::f2d_kind::exterior);
  EXPECT_EQ(l.atoms.atoms[2].name, "CA");
  EXPECT_EQ(l.atoms.atoms[0].chain, "A");
  EXPECT_EQ(l.atoms.atoms[3].chain, "Q");
  EXPECT_EQ(l.atoms.atoms[4].chain, "B");
  const std::vector<std::string> ll = lines(f2d_text(l));
  ASSERT_EQ(ll.size(), 5u);
  EXPECT_EQ(ll[3], "ATOM       3 HH22 XXX     1       3.000   2.000   3.000  0.4000 1.0000 E");

  mol::f2d_params bad;
  bad.skin_radius = 0;
  EXPECT_THROW(mol::make_f2d(m, small_points(), bad), std::invalid_argument);
  EXPECT_THROW(mol::make_f2d(mol::molecule{}, small_points(), {}), std::invalid_argument);
  mol::f2d_molecule broken = l;
  broken.kinds.pop_back();
  std::ostringstream o;
  EXPECT_THROW(mol::write_f2d(o, broken), std::invalid_argument);
}

// The .f2d reads back as what was written, but for what it doesn't hold (chains, elements) and
// the residue names TexMol's table hasn't (XXX).
TEST(MolF2d, F2dReadsBack) {
  const mol::f2d_molecule r = mol::make_f2d(small_molecule(), small_points(), {});
  std::istringstream in(f2d_text(r));
  const mol::f2d_molecule back = mol::read_f2d(in, "r.f2d");
  ASSERT_EQ(back.size(), r.size());
  EXPECT_EQ(back.kinds, r.kinds);
  for (std::size_t i = 0; i < r.size(); ++i) {
    const mol::atom &a = r.atoms.atoms[i], &b = back.atoms.atoms[i];
    EXPECT_EQ(b.serial, a.serial) << i;
    EXPECT_EQ(b.name, a.name) << i;
    EXPECT_EQ(b.residue, a.residue) << i;
    EXPECT_EQ(b.residue_seq, a.residue_seq) << i;
    EXPECT_NEAR(b.x, a.x, 5e-4) << i;
    EXPECT_NEAR(b.y, a.y, 5e-4) << i;
    EXPECT_NEAR(b.z, a.z, 5e-4) << i;
    EXPECT_NEAR(b.charge, a.charge, 5e-5) << i;
    EXPECT_NEAR(b.radius, a.radius, 5e-5) << i;
    EXPECT_EQ(b.hetero, a.hetero) << i;
  }
  EXPECT_EQ(f2d_text(back), f2d_text(r)); // and writes the same again

  std::istringstream short_("ATOM       1  N   ALA     2       1.000\n");
  EXPECT_THROW(mol::read_f2d(short_, "s.f2d"), mol::molecule_file_error);
  std::istringstream noflag(
      "ATOM       1  N   ALA     2       1.000   2.000   3.000 -0.5000 1.8000 Q\n");
  EXPECT_THROW(mol::read_f2d(noflag, "q.f2d"), mol::molecule_file_error);
  std::istringstream other("REMARK a note\n\nEND\n");
  EXPECT_EQ(mol::read_f2d(other, "o.f2d").size(), 0u);
}

TEST(MolF2d, PointsFile) {
  std::istringstream in("4\nI 1.0 2.0 3.0 0.0\nE 4.5 5.5 6.5 0.0\nX 0 0 0 0\nI -1 -2 -3 9\n");
  const mol::f2d_points p = mol::read_f2d_points(in);
  ASSERT_EQ(p.points.size(), 3u); // the X is skipped, as F2DGenerator skipped it
  EXPECT_TRUE(p.points[0].interior);
  EXPECT_FALSE(p.points[1].interior);
  EXPECT_EQ(p.points[1].y, 5.5);
  std::ostringstream out;
  mol::write_f2d_points(out, p);
  EXPECT_EQ(out.str(), "3\nI 1.000 2.000 3.000 0.0\nE 4.500 5.500 6.500 0.0\n"
                       "I -1.000 -2.000 -3.000 0.0\n");
  std::istringstream none("");
  EXPECT_THROW(mol::read_f2d_points(none, "p.xyz"), mol::molecule_file_error);
  std::istringstream short_("3\nI 1 2 3 0\n");
  EXPECT_THROW(mol::read_f2d_points(short_, "p.xyz"), mol::molecule_file_error);
}

// The app's handlers: .f2d and .xyz by extension, written and read back through the app; an
// extension no handler serves names the ones it has; a handler one app adds is that app's.
TEST(MolF2d, AppHandlers) {
  cvc::app app, other;
  temp_dir t;
  const mol::f2d_molecule r = mol::make_f2d(small_molecule(), small_points(), {});
  mol::write_f2d(app, r, t / "r.f2d");
  EXPECT_EQ(slurp(t / "r.f2d"), f2d_text(r));
  EXPECT_EQ(mol::read_f2d(app, t / "r.f2d").kinds, r.kinds);
  mol::write_f2d_points(app, small_points(), t / "p.xyz");
  EXPECT_EQ(mol::read_f2d_points(app, t / "p.xyz").points.size(), 4u);
  try {
    mol::write_f2d(app, r, t / "r.pdb");
    ADD_FAILURE() << "an F2D written as .pdb";
  } catch (const mol::molecule_file_error &e) {
    EXPECT_NE(std::string(e.what()).find(".f2d"), std::string::npos) << e.what();
  }
  EXPECT_THROW(mol::read_f2d_points(app, t / "missing.xyz"), mol::molecule_file_error);

  struct points_txt : mol::f2d_points_file_io {
    std::string i = "points_txt", ext = ".txt";
    std::vector<std::string> exts{ext};
    const std::string &id() const override { return i; }
    const std::vector<std::string> &extensions() const override { return exts; }
    bool can_read() const override { return true; }
    mol::f2d_points read(cvc::app &, const std::string &) const override {
      return {{{false, 1, 2, 3}}};
    }
  };
  mol::f2d_points_handlers(app).insert(boost::shared_ptr<mol::f2d_points_file_io>(new points_txt));
  EXPECT_EQ(mol::read_f2d_points(app, t / "any.txt").points.size(), 1u);
  EXPECT_THROW(mol::read_f2d_points(other, t / "any.txt"), mol::molecule_file_error);
}

// T1: TexMol's own F2DGenerator on 1PNX's chain N (tools/texmol-goldens, f2d_legacy).
TEST(MolF2dLegacy, TexMolsFiles) {
  cvc::app app;
  const mol::molecule m = mol::read_molecule(app, kRepo + "/examples/data/molecules/1pnx_n.pqr");
  const mol::f2d_points pts = mol::read_f2d_points(app, kGoldens + "1pnx_n.xyz");
  for (const char *role : {"receptor", "ligand"}) {
    SCOPED_TRACE(role);
    mol::f2d_params p;
    p.role = std::string(role) == "receptor" ? mol::f2d_role::receptor : mol::f2d_role::ligand;
    const mol::f2d_molecule got = mol::make_f2d(m, pts, p);
    EXPECT_EQ(f2d_text(got), slurp(kGoldens + "1pnx_n_" + role + ".f2d"));
    // The PQR TexMol wrote beside it: a record a line, its chain in column 22 (an atom's) or 23
    // (a skin atom's, after the seven-column HETATM).
    const std::vector<std::string> pqr = lines(slurp(kGoldens + "1pnx_n_" + role + "_f2d.pqr"));
    ASSERT_EQ(pqr.size(), got.size());
    for (std::size_t i = 0; i < pqr.size(); ++i) {
      const bool skin = pqr[i].rfind("HETATM", 0) == 0;
      ASSERT_GT(pqr[i].size(), 22u) << i;
      EXPECT_EQ(got.atoms.atoms[i].chain, std::string(1, pqr[i][skin ? 22 : 21]))
          << i << ": " << pqr[i];
      EXPECT_EQ(got.kinds[i] == mol::f2d_kind::skin, skin) << i;
    }
  }
}
