/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol docking, TexMol's F2DockClient (cvc/mol/dock.h, dock_io.h; TexMol roadmap T4):
//   - dock_params: F2DockClient's defaults, its four complex presets, what the table refuses;
//   - the .inp written and read again (every key, and the keys dock_params does not model kept),
//     and F2Dock's own tests/1ACB.inp read field by field;
//   - the .out: F2Dock's own smoke-test tables (1ACB, 1A2K) read column by column, best pose
//     first, with the statistics its header and footer carry; written and read again; the
//     29-column table and GB-Rerank's four columns more; what a malformed table says;
//   - apply_pose: x' = M x + t, the identity, points, and the RMSD;
//   - the app's handlers: an app's own, by extension, and what no handler says;
//   - the window (cvc://components/mol/dock_results.ari), headless: over a decoded run and over one
//     put in a dataset of the app's own (data-put), its page stays where Next moved it and Show's
//     line stays across frames, and a new table (a reload, another dataset, a new put) is shown
//     from its first row.

#include <array>
#include <boost/shared_ptr.hpp>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/data.h>
#include <cvc/core/app.h>
#include <cvc/core/param_table.h>
#include <cvc/mol/dock.h>
#include <cvc/mol/dock_io.h>
#include <cvc/mol/molecule.h>
#include <cvc/mol/molecule_intrinsics.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace mol = cvc::mol;

namespace {

const std::string kRepo = CVC_REPO_DIR;
const std::string kGoldens = kRepo + "/src/cvc/tests/data/f2dock-goldens/";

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
           ("cvc_dock_test_" + std::to_string(reinterpret_cast<std::uintptr_t>(this)) + "_" +
            ::testing::UnitTest::GetInstance()->current_test_info()->name());
    fs::create_directories(path);
  }
  ~temp_dir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  std::string file(const std::string &name) const { return (path / name).generic_string(); }
};

mol::molecule three_atoms() {
  mol::molecule m;
  for (int i = 0; i < 3; ++i) {
    mol::atom a;
    a.serial = i + 1;
    a.name = "CA";
    a.residue = "ALA";
    a.chain = 'A';
    a.residue_seq = i + 1;
    a.element = "C";
    a.x = i;
    a.y = 2.0 * i;
    a.z = -static_cast<double>(i);
    a.radius = 1.7;
    m.atoms.push_back(a);
  }
  return m;
}

// A table of our own, so a column list the goldens do not carry is tested too: `names` the
// COLNAME lines, `rows` the values a row, worst first as F2Dock writes them.
std::string table(const std::vector<std::string> &names,
                  const std::vector<std::vector<double>> &rows) {
  std::ostringstream out;
  out << "# INPUT PARAMETERS:\n#\n# \t numThreads = 2\n#\n";
  out << "# OUTPUT FORMAT: " << names.size() << "\n";
  for (const std::string &n : names)
    out << "#\t COLNAME " << n << " float \n";
  out << "#\n# number of peaks = " << rows.size() << "\n# START PEAKS\n";
  for (const std::vector<double> &r : rows) {
    for (std::size_t i = 0; i < r.size(); ++i)
      out << (i ? " " : "") << r[i];
    out << " \n";
  }
  out << "# END PEAKS\n";
  return out.str();
}

const std::vector<std::string> k29 = {
    "rank",           "score",    "shape", "ssr",     "ccr",   "scr",    "elec",     "hbond",
    "hydrophobicity", "smplcomp", "vdw",   "clashes", "pgsol", "pgsolh", "deldispe", "mat1",
    "mat2",           "mat3",     "mat4",  "mat5",    "mat6",  "mat7",   "mat8",     "mat9",
    "mat10",          "mat11",    "mat12", "conf",    "rmsd"};

// A 29-column row: rank and score, then the identity transform, conformation and RMSD.
std::vector<double> row29(double rank, double score, double rmsd) {
  std::vector<double> r{rank, score, 1, 2, 3, 4, 5, 6, 7, 8, 9, 0, 11, 12, 13};
  const double m[12] = {1, 0, 0, 10, 0, 1, 0, 20, 0, 0, 1, 30};
  r.insert(r.end(), m, m + 12);
  r.push_back(0);
  r.push_back(rmsd);
  return r;
}

} // namespace

// ---- the parameters ----

// F2DockClient's DockingParams defaults, which are F2Dock's own for a run whose complex type is
// not known (src/F2DockClient/dockingParams.cpp).
TEST(DockParams, DefaultsAreTheLegacyClients) {
  const mol::dock_params p;
  EXPECT_EQ(p.complex, mol::complex_type::unknown);
  EXPECT_FALSE(p.bound);
  EXPECT_EQ(p.rotation_separation, 15);
  EXPECT_EQ(p.rotations, 54000);
  EXPECT_DOUBLE_EQ(p.grid_spacing, 1.2);
  EXPECT_EQ(p.solutions, 20000);
  EXPECT_EQ(p.peaks_per_rotation, 1);
  EXPECT_DOUBLE_EQ(p.skin_skin_weight, 0.7);
  EXPECT_DOUBLE_EQ(p.core_core_weight, 17.0);
  EXPECT_DOUBLE_EQ(p.skin_core_weight, -0.2);
  EXPECT_DOUBLE_EQ(p.elec_weight, 0.86);
  EXPECT_DOUBLE_EQ(p.hbond_weight, 0.0);
  EXPECT_DOUBLE_EQ(p.hydrophobicity_weight, 8.5);
  EXPECT_DOUBLE_EQ(p.simple_charge_weight, 2.0);
  EXPECT_TRUE(p.clash_filter);
  EXPECT_TRUE(p.vdw_filter);
  EXPECT_TRUE(p.pseudo_gsol_filter);
  EXPECT_FALSE(p.dispersion_filter);
  EXPECT_FALSE(p.basic_rerank);
  EXPECT_EQ(p.threads, 4);
  EXPECT_FALSE(p.break_down_scores);
  EXPECT_FALSE(p.rerank);
  EXPECT_EQ(p.rerank_count, 2000);
  EXPECT_TRUE(cvc::params_validate(p).empty());
}

// setDefaultsBasedOnComplexType: each type's weights and peaks, and nothing else touched.
TEST(DockParams, PresetsAreTheLegacyClients) {
  mol::dock_params antibody;
  antibody.solutions = 123; // not a preset field: left alone
  mol::apply_complex_preset(antibody, mol::complex_type::antibody);
  EXPECT_EQ(antibody.solutions, 123);
  EXPECT_EQ(antibody.peaks_per_rotation, 3);
  EXPECT_DOUBLE_EQ(antibody.skin_skin_weight, 0.73);
  EXPECT_DOUBLE_EQ(antibody.skin_core_weight, -0.31);
  EXPECT_DOUBLE_EQ(antibody.core_core_weight, 31.0);
  EXPECT_DOUBLE_EQ(antibody.elec_weight, 0.72);
  EXPECT_DOUBLE_EQ(antibody.hydrophobicity_weight, 8.5);
  EXPECT_DOUBLE_EQ(antibody.simple_charge_weight, 0.1);

  mol::dock_params enzyme;
  mol::apply_complex_preset(enzyme, mol::complex_type::enzyme);
  EXPECT_EQ(enzyme.peaks_per_rotation, 2);
  EXPECT_DOUBLE_EQ(enzyme.skin_skin_weight, 0.78);
  EXPECT_DOUBLE_EQ(enzyme.skin_core_weight, -0.08);
  EXPECT_DOUBLE_EQ(enzyme.core_core_weight, 5.0);
  EXPECT_DOUBLE_EQ(enzyme.elec_weight, 0.15);
  EXPECT_DOUBLE_EQ(enzyme.hydrophobicity_weight, 9.0);
  EXPECT_DOUBLE_EQ(enzyme.simple_charge_weight, 5.5);

  mol::dock_params generic;
  mol::apply_complex_preset(generic, mol::complex_type::generic);
  EXPECT_EQ(generic.peaks_per_rotation, 5);
  EXPECT_DOUBLE_EQ(generic.skin_skin_weight, 0.57);
  EXPECT_DOUBLE_EQ(generic.skin_core_weight, -0.23);
  EXPECT_DOUBLE_EQ(generic.core_core_weight, 5.0);
  EXPECT_DOUBLE_EQ(generic.elec_weight, 0.72);
  EXPECT_DOUBLE_EQ(generic.hydrophobicity_weight, 8.5);
  EXPECT_DOUBLE_EQ(generic.simple_charge_weight, 2.0);

  mol::dock_params unknown;
  unknown.peaks_per_rotation = 9;
  mol::apply_complex_preset(unknown, mol::complex_type::unknown);
  EXPECT_EQ(unknown.peaks_per_rotation, 1);
  EXPECT_DOUBLE_EQ(unknown.skin_skin_weight, 0.7);
  EXPECT_DOUBLE_EQ(unknown.core_core_weight, 17.0);
  EXPECT_DOUBLE_EQ(unknown.elec_weight, 0.86);
}

// The table's own check, which PP1's panel and the CLI's flags share.
TEST(DockParams, TableRefusesWhatTheEngineCannotRun) {
  mol::dock_params p;
  p.grid_spacing = 0;
  std::vector<std::string> problems = cvc::params_validate(p);
  ASSERT_EQ(problems.size(), 1u) << problems.size();
  EXPECT_NE(problems[0].find("grid_spacing"), std::string::npos) << problems[0];

  p = mol::dock_params();
  p.rerank = true;
  p.rerank_count = 0;
  problems = cvc::params_validate(p);
  ASSERT_EQ(problems.size(), 1u);
  EXPECT_NE(problems[0].find("rerank_count"), std::string::npos) << problems[0];
  p.rerank = false; // off: how many it would rerank does not matter
  EXPECT_TRUE(cvc::params_validate(p).empty());

  p = mol::dock_params();
  p.peaks_per_rotation = 99; // out of the table's range
  EXPECT_FALSE(cvc::params_validate(p).empty());

  // Every parameter the struct holds is in the table, so PP1's panel and the CLI see them all.
  EXPECT_EQ(cvc::param_names<mol::dock_params>().size(), 23u);
}

// ---- the parameter file ----

// Written and read again: every parameter, every file name, and the keys dock_params does not
// model, which the reader keeps so a legacy job's file survives a round trip.
TEST(DockInput, WrittenAndReadAgain) {
  mol::dock_input in;
  in.params.complex = mol::complex_type::antibody;
  in.params.bound = true;
  in.params.rotation_separation = 8;
  in.params.rotations = 1234;
  in.params.grid_spacing = 0.875;
  in.params.solutions = 4321;
  in.params.peaks_per_rotation = 3;
  in.params.skin_skin_weight = 0.73;
  in.params.core_core_weight = 31.5;
  in.params.skin_core_weight = -0.31;
  in.params.elec_weight = 0.72;
  in.params.hbond_weight = 1.5;
  in.params.hydrophobicity_weight = 8.25;
  in.params.simple_charge_weight = 0.1;
  in.params.clash_filter = false;
  in.params.vdw_filter = false;
  in.params.pseudo_gsol_filter = false;
  in.params.dispersion_filter = true;
  in.params.basic_rerank = true;
  in.params.threads = 7;
  in.params.break_down_scores = true;
  in.params.rerank = true;
  in.params.rerank_count = 11;
  in.inputs.receptor_f2d = "r.f2d";
  in.inputs.ligand_f2d = "l.f2d";
  in.inputs.receptor_pqr = "r.pqr";
  in.inputs.ligand_pqr = "l.pqr";
  in.inputs.receptor_quad = "r.quad";
  in.inputs.ligand_quad = "l.quad";
  in.inputs.rmsd_atoms = "rmsd.txt";
  in.inputs.grid_file = "fftw-rank.txt";
  in.inputs.output = "run_out.txt";
  in.inputs.extra = {{"numFreq", "64"}, {"blobbiness", "-1.9"}};

  std::ostringstream written;
  mol::write_dock_input(written, in);
  std::istringstream back(written.str());
  const mol::dock_input read = mol::read_dock_input(back, "<test>");

  EXPECT_EQ(read.params.complex, mol::complex_type::antibody);
  EXPECT_TRUE(read.params.bound);
  EXPECT_EQ(read.params.rotation_separation, 8);
  EXPECT_EQ(read.params.rotations, 1234);
  EXPECT_DOUBLE_EQ(read.params.grid_spacing, 0.875);
  EXPECT_EQ(read.params.solutions, 4321);
  EXPECT_EQ(read.params.peaks_per_rotation, 3);
  EXPECT_DOUBLE_EQ(read.params.skin_skin_weight, 0.73);
  EXPECT_DOUBLE_EQ(read.params.core_core_weight, 31.5);
  EXPECT_DOUBLE_EQ(read.params.skin_core_weight, -0.31);
  EXPECT_DOUBLE_EQ(read.params.elec_weight, 0.72);
  EXPECT_DOUBLE_EQ(read.params.hbond_weight, 1.5);
  EXPECT_DOUBLE_EQ(read.params.hydrophobicity_weight, 8.25);
  EXPECT_DOUBLE_EQ(read.params.simple_charge_weight, 0.1);
  EXPECT_FALSE(read.params.clash_filter);
  EXPECT_FALSE(read.params.vdw_filter);
  EXPECT_FALSE(read.params.pseudo_gsol_filter);
  EXPECT_TRUE(read.params.dispersion_filter);
  EXPECT_TRUE(read.params.basic_rerank);
  EXPECT_EQ(read.params.threads, 7);
  EXPECT_TRUE(read.params.break_down_scores);
  EXPECT_TRUE(read.params.rerank);
  EXPECT_EQ(read.params.rerank_count, 11);
  EXPECT_EQ(read.inputs.receptor_f2d, "r.f2d");
  EXPECT_EQ(read.inputs.ligand_f2d, "l.f2d");
  EXPECT_EQ(read.inputs.receptor_pqr, "r.pqr");
  EXPECT_EQ(read.inputs.ligand_pqr, "l.pqr");
  EXPECT_EQ(read.inputs.receptor_quad, "r.quad");
  EXPECT_EQ(read.inputs.ligand_quad, "l.quad");
  EXPECT_EQ(read.inputs.rmsd_atoms, "rmsd.txt");
  EXPECT_EQ(read.inputs.grid_file, "fftw-rank.txt");
  EXPECT_EQ(read.inputs.output, "run_out.txt");
  EXPECT_EQ(read.inputs.rotations_file, ""); // deg08.mtx is what rotation_separation writes
  ASSERT_EQ(read.inputs.extra.size(), 2u);
  EXPECT_EQ(read.inputs.extra[0].first, "numFreq");
  EXPECT_EQ(read.inputs.extra[0].second, "64");
  EXPECT_EQ(read.inputs.extra[1].second, "-1.9");

  // The second writing is the first, byte for byte: nothing drifts.
  std::ostringstream again;
  mol::write_dock_input(again, read);
  EXPECT_EQ(again.str(), written.str());
  // The engine's keys, spelled as its parser reads them.
  EXPECT_NE(written.str().find("\ncomplexType A\n"), std::string::npos) << written.str();
  EXPECT_NE(written.str().find("\nrotFile deg08.mtx\n"), std::string::npos) << written.str();
  EXPECT_NE(written.str().find("\napplyVdWFilter false\n"), std::string::npos) << written.str();
  EXPECT_NE(written.str().find("\nnumRerank 11\n"), std::string::npos) << written.str();
}

// A rotation file of its own stays, and is not turned into a separation.
TEST(DockInput, ARotationFileOfItsOwnStays) {
  std::istringstream in("rotFile my_rotations.mtx\nnumRot 10\n");
  const mol::dock_input read = mol::read_dock_input(in, "<test>");
  EXPECT_EQ(read.inputs.rotations_file, "my_rotations.mtx");
  EXPECT_EQ(read.params.rotation_separation, 15); // untouched
  std::ostringstream written;
  mol::write_dock_input(written, read);
  EXPECT_NE(written.str().find("\nrotFile my_rotations.mtx\n"), std::string::npos) << written.str();
}

// F2Dock's own tests/1ACB.inp (transfix/F2Dock, UT LGPL-2.1), key by key.
TEST(DockInput, F2DocksOwnFileReads) {
  const std::string text = slurp(kGoldens + "1ACB.inp");
  ASSERT_FALSE(text.empty());
  std::istringstream in(text);
  const mol::dock_input read = mol::read_dock_input(in, "1ACB.inp");
  EXPECT_EQ(read.params.complex, mol::complex_type::enzyme);
  EXPECT_EQ(read.params.rotations, 100000);
  EXPECT_EQ(read.params.rotation_separation, 15); // deg15.mtx
  EXPECT_EQ(read.params.solutions, 20000);
  EXPECT_TRUE(read.params.rerank);
  EXPECT_EQ(read.params.rerank_count, 2000);
  EXPECT_TRUE(read.params.break_down_scores);
  EXPECT_EQ(read.params.threads, 4);
  EXPECT_EQ(read.inputs.receptor_f2d, "tests/1ACB_R_U_1.7.f2d");
  EXPECT_EQ(read.inputs.ligand_f2d, "tests/1ACB_L_U.f2d");
  EXPECT_EQ(read.inputs.receptor_pqr, "tests/1ACB_R_U.pqr");
  EXPECT_EQ(read.inputs.ligand_pqr, "tests/1ACB_L_U.pqr");
  EXPECT_EQ(read.inputs.receptor_quad, "tests/1ACB_R_U.quad");
  EXPECT_EQ(read.inputs.ligand_quad, "tests/1ACB_L_U.quad");
  EXPECT_EQ(read.inputs.rmsd_atoms, "tests/1ACB_rmsd_backbone_unbound_10.0.txt");
  EXPECT_EQ(read.inputs.output, "tests/1ACB_out.txt");
  EXPECT_EQ(read.inputs.grid_file, "fftw-rank.txt");
  EXPECT_TRUE(read.inputs.extra.empty()) << read.inputs.extra[0].first;
  // Written again, it is a file F2Dock reads the same way.
  std::ostringstream written;
  mol::write_dock_input(written, read);
  std::istringstream back(written.str());
  const mol::dock_input twice = mol::read_dock_input(back, "<again>");
  EXPECT_EQ(twice.params.complex, read.params.complex);
  EXPECT_EQ(twice.params.rotations, read.params.rotations);
  EXPECT_EQ(twice.inputs.output, read.inputs.output);
}

TEST(DockInput, MalformedLines) {
  {
    std::istringstream in("numRot\n");
    EXPECT_THROW(mol::read_dock_input(in, "<test>"), mol::molecule_file_error);
  }
  {
    std::istringstream in("numRot seven\n");
    EXPECT_THROW(mol::read_dock_input(in, "<test>"), mol::molecule_file_error);
  }
  {
    std::istringstream in("gridSpacing wide\n");
    EXPECT_THROW(mol::read_dock_input(in, "<test>"), mol::molecule_file_error);
  }
  {
    std::istringstream in("rerank maybe\n");
    EXPECT_THROW(mol::read_dock_input(in, "<test>"), mol::molecule_file_error);
  }
  {
    std::istringstream in("complexType Z\n");
    EXPECT_THROW(mol::read_dock_input(in, "<test>"), mol::molecule_file_error);
  }
  // A comment and a blank line are no trouble, and an empty file is the defaults.
  std::istringstream plain("# nothing here\n\n");
  const mol::dock_input read = mol::read_dock_input(plain, "<test>");
  EXPECT_EQ(read.params.rotations, mol::dock_params().rotations);
}

// ---- the pose table ----

// F2Dock's own smoke-test table for 1ACB (transfix/F2Dock tests/integration/expected): its 54
// poses best first, the best pose's every column, and the statistics its header and footer carry.
TEST(DockResults, F2DocksOwn1ACBTableReads) {
  const std::string text = slurp(kGoldens + "1ACB_smoke_out.txt");
  ASSERT_FALSE(text.empty());
  std::istringstream in(text);
  const mol::dock_results r = mol::read_dock_results(in, "1ACB_smoke_out.txt");
  ASSERT_EQ(r.poses.size(), 54u);
  EXPECT_FALSE(r.reranked);
  // The file writes them worst first; these are best first.
  EXPECT_EQ(r.poses.front().rank, 1);
  EXPECT_EQ(r.poses.back().rank, 54);
  for (std::size_t i = 0; i < r.poses.size(); ++i)
    EXPECT_EQ(r.poses[i].rank, static_cast<int>(i + 1)) << i;

  const mol::dock_pose &best = r.poses.front();
  EXPECT_DOUBLE_EQ(best.score, 85.06497);
  EXPECT_DOUBLE_EQ(best.shape, 52.10927);
  EXPECT_DOUBLE_EQ(best.ssr, 81.33192);
  EXPECT_DOUBLE_EQ(best.ccr, -1.04547);
  EXPECT_DOUBLE_EQ(best.scr, -0.0);
  EXPECT_DOUBLE_EQ(best.ssi, 0.0);
  EXPECT_DOUBLE_EQ(best.cci, 0.0);
  EXPECT_DOUBLE_EQ(best.sci, 76.27873);
  EXPECT_DOUBLE_EQ(best.elec, -126.06849);
  EXPECT_DOUBLE_EQ(best.hbond, 0.0);
  EXPECT_DOUBLE_EQ(best.hydrophobicity, 22.8393);
  EXPECT_DOUBLE_EQ(best.simple_complementarity, -4.39694);
  EXPECT_DOUBLE_EQ(best.vdw, -0.00001);
  EXPECT_EQ(best.clashes, 0);
  EXPECT_DOUBLE_EQ(best.pgsol, 2.02897);
  EXPECT_DOUBLE_EQ(best.pgsolh, 1466.93168);
  EXPECT_DOUBLE_EQ(best.del_disp_e, 0.0);
  const std::array<double, 12> expect = {-0.456, -0.336, 0.825, 29.007, -0.738, -0.376,
                                         -0.561, 2.828,  0.499, -0.864, -0.076, 23.364};
  for (std::size_t i = 0; i < 12; ++i)
    EXPECT_DOUBLE_EQ(best.transform[i], expect[i]) << i;
  EXPECT_DOUBLE_EQ(best.rotation(0, 0), -0.456);
  EXPECT_DOUBLE_EQ(best.rotation(2, 2), -0.076);
  EXPECT_DOUBLE_EQ(best.translation()[0], 29.007);
  EXPECT_DOUBLE_EQ(best.translation()[1], 2.828);
  EXPECT_DOUBLE_EQ(best.translation()[2], 23.364);
  EXPECT_EQ(best.conformation, 0);
  EXPECT_DOUBLE_EQ(best.rmsd, 46.0);
  EXPECT_EQ(best.new_rank, -1); // not a reranked table
  EXPECT_TRUE(std::isnan(best.new_score));

  const mol::dock_statistics &s = r.statistics;
  EXPECT_EQ(s.columns, 32);
  EXPECT_EQ(s.peaks, 54);
  EXPECT_EQ(s.rotations, 54);
  EXPECT_DOUBLE_EQ(s.rotation_share, 100.0);
  EXPECT_DOUBLE_EQ(s.grid_spacing, 1.129099);
  EXPECT_DOUBLE_EQ(s.score_scale, 88584238.0864);
  EXPECT_DOUBLE_EQ(s.compute_seconds, 65.106215);
  EXPECT_DOUBLE_EQ(s.total_seconds, 65.154753);
  EXPECT_TRUE(std::isnan(s.rerank_seconds));
  ASSERT_EQ(s.centers.size(), 1u);
  EXPECT_DOUBLE_EQ(s.centers[0][0], 17.224501);
  EXPECT_DOUBLE_EQ(s.centers[0][1], 23.548);
  EXPECT_DOUBLE_EQ(s.centers[0][2], 10.346);
  EXPECT_DOUBLE_EQ(s.best_rmsd, 16.1);
  EXPECT_EQ(s.best_rank, 18);
  EXPECT_DOUBLE_EQ(s.best_score, 65.43913);
  EXPECT_EQ(s.good_peaks, 0);
  EXPECT_DOUBLE_EQ(s.good_rmsd_cutoff, 5.0);
  EXPECT_EQ(s.highest_good_rank, 56);
  for (int h : s.hits_in_range)
    EXPECT_EQ(h, 0);
  // The parameters its header echoed, by F2Dock's own keys, case ignored.
  EXPECT_EQ(s.parameter("numThreads"), "1");
  EXPECT_EQ(s.parameter("numfreq"), "98");
  EXPECT_EQ(s.parameter("GRIDSPACING"), "1.140739");
  EXPECT_EQ(s.parameter("breakDownScores"), "1");
  EXPECT_EQ(s.parameter("notAKey"), "");
  EXPECT_GT(s.parameters.size(), 80u) << s.parameters.size();

  EXPECT_EQ(r.pose_of_rank(18)->rank, 18);
  EXPECT_DOUBLE_EQ(r.pose_of_rank(18)->rmsd, 16.1); // the footer's best peak
  EXPECT_EQ(r.pose_of_rank(0), nullptr);
  EXPECT_EQ(r.pose_of_rank(55), nullptr);
  EXPECT_EQ(r.size(), 54u);
}

// The same for 1A2K, whose run found twice as many peaks.
TEST(DockResults, F2DocksOwn1A2KTableReads) {
  std::istringstream in(slurp(kGoldens + "1A2K_smoke_out.txt"));
  const mol::dock_results r = mol::read_dock_results(in, "1A2K_smoke_out.txt");
  ASSERT_EQ(r.poses.size(), 108u);
  EXPECT_EQ(r.statistics.peaks, 108);
  EXPECT_EQ(r.statistics.columns, 32);
  EXPECT_EQ(r.poses.front().rank, 1);
  EXPECT_DOUBLE_EQ(r.statistics.grid_spacing, 1.110468);
  EXPECT_EQ(r.statistics.best_rank, 19);
  EXPECT_DOUBLE_EQ(r.statistics.best_rmsd, 14.2);
  EXPECT_EQ(r.statistics.highest_good_rank, 110);
  ASSERT_EQ(r.statistics.centers.size(), 1u);
  EXPECT_DOUBLE_EQ(r.statistics.centers[0][0], 60.459);
}

// Written in F2Dock's shape and read again: the same poses, columns and statistics.
TEST(DockResults, WrittenAndReadAgain) {
  std::istringstream in(slurp(kGoldens + "1ACB_smoke_out.txt"));
  const mol::dock_results first = mol::read_dock_results(in, "1ACB_smoke_out.txt");
  std::ostringstream written;
  mol::write_dock_results(written, first);
  // As F2Dock writes it: the worst pose first, the columns named, the peaks fenced.
  EXPECT_NE(written.str().find("# OUTPUT FORMAT: 32\n"), std::string::npos);
  EXPECT_NE(written.str().find("#\t COLNAME rank int rank of this docking result"),
            std::string::npos);
  EXPECT_NE(written.str().find("# START PEAKS\n"), std::string::npos);
  EXPECT_NE(written.str().find("# END PEAKS\n"), std::string::npos);

  std::istringstream back(written.str());
  const mol::dock_results again = mol::read_dock_results(back, "<again>");
  ASSERT_EQ(again.poses.size(), first.poses.size());
  for (std::size_t i = 0; i < first.poses.size(); ++i) {
    const mol::dock_pose &a = first.poses[i], &b = again.poses[i];
    EXPECT_EQ(a.rank, b.rank) << i;
    EXPECT_NEAR(a.score, b.score, 1e-5) << i;
    EXPECT_NEAR(a.shape, b.shape, 1e-5) << i;
    EXPECT_NEAR(a.ssr, b.ssr, 1e-5) << i;
    EXPECT_NEAR(a.sci, b.sci, 1e-5) << i;
    EXPECT_NEAR(a.elec, b.elec, 1e-5) << i;
    EXPECT_NEAR(a.hydrophobicity, b.hydrophobicity, 1e-5) << i;
    EXPECT_NEAR(a.pgsolh, b.pgsolh, 1e-5) << i;
    EXPECT_EQ(a.clashes, b.clashes) << i;
    for (std::size_t k = 0; k < 12; ++k)
      EXPECT_NEAR(a.transform[k], b.transform[k], 1e-3) << i << " " << k;
    EXPECT_EQ(a.conformation, b.conformation) << i;
    EXPECT_NEAR(a.rmsd, b.rmsd, 1e-2) << i;
  }
  EXPECT_EQ(again.statistics.columns, 32);
  EXPECT_EQ(again.statistics.peaks, first.statistics.peaks);
  EXPECT_EQ(again.statistics.rotations, first.statistics.rotations);
  EXPECT_NEAR(again.statistics.grid_spacing, first.statistics.grid_spacing, 1e-6);
  EXPECT_NEAR(again.statistics.compute_seconds, first.statistics.compute_seconds, 1e-6);
  EXPECT_NEAR(again.statistics.total_seconds, first.statistics.total_seconds, 1e-6);
  EXPECT_EQ(again.statistics.best_rank, first.statistics.best_rank);
  EXPECT_NEAR(again.statistics.best_rmsd, first.statistics.best_rmsd, 1e-6);
  EXPECT_EQ(again.statistics.good_peaks, first.statistics.good_peaks);
  EXPECT_EQ(again.statistics.highest_good_rank, first.statistics.highest_good_rank);
  EXPECT_EQ(again.statistics.hits_in_range, first.statistics.hits_in_range);
  ASSERT_EQ(again.statistics.centers.size(), 1u);
  EXPECT_NEAR(again.statistics.centers[0][2], first.statistics.centers[0][2], 1e-6);
  // The parameters it echoed are echoed again, in the file's order.
  ASSERT_EQ(again.statistics.parameters.size(), first.statistics.parameters.size());
  EXPECT_EQ(again.statistics.parameters.front(), first.statistics.parameters.front());
  EXPECT_EQ(again.statistics.parameter("numfreq"), "98");
}

// The 29-column table a run without breakDownScores writes: the imaginary parts are not there.
TEST(DockResults, The29ColumnTableLeavesTheImaginaryPartsOut) {
  const std::string text = table(k29, {row29(2, 10.5, 8.25), row29(1, 20.5, 1.5)});
  std::istringstream in(text);
  const mol::dock_results r = mol::read_dock_results(in, "<29>");
  ASSERT_EQ(r.poses.size(), 2u);
  EXPECT_EQ(r.poses[0].rank, 1);
  EXPECT_DOUBLE_EQ(r.poses[0].score, 20.5);
  EXPECT_DOUBLE_EQ(r.poses[0].rmsd, 1.5);
  EXPECT_TRUE(std::isnan(r.poses[0].ssi));
  EXPECT_TRUE(std::isnan(r.poses[0].cci));
  EXPECT_TRUE(std::isnan(r.poses[0].sci));
  EXPECT_DOUBLE_EQ(r.poses[0].shape, 1.0);
  EXPECT_DOUBLE_EQ(r.poses[0].ssr, 2.0);
  EXPECT_EQ(r.poses[0].clashes, 0);
  EXPECT_DOUBLE_EQ(r.poses[0].pgsolh, 12.0);
  EXPECT_DOUBLE_EQ(r.poses[0].transform[3], 10.0);
  EXPECT_EQ(r.statistics.columns, 29);
  EXPECT_FALSE(r.reranked);
  // Written again it stays 29 columns: the writer follows what the poses carry.
  std::ostringstream written;
  mol::write_dock_results(written, r);
  EXPECT_NE(written.str().find("# OUTPUT FORMAT: 29\n"), std::string::npos) << written.str();
  EXPECT_EQ(written.str().find("COLNAME ssi"), std::string::npos) << written.str();
  std::istringstream back(written.str());
  EXPECT_TRUE(std::isnan(mol::read_dock_results(back, "<again>").poses[0].ssi));
}

// GB-Rerank's table: its four columns first, and the poses in its own order.
TEST(DockResults, GBRerankColumnsRead) {
  std::vector<std::string> names = {"new_rank", "new_score", "delgpol", "areaprop"};
  names.insert(names.end(), k29.begin(), k29.end());
  // The reranking turns the order about: rank 1 is now second.
  std::vector<double> worst = {2, -5.5, -11.5, 0.25};
  std::vector<double> best = {1, -9.5, -21.5, 0.75};
  std::vector<double> a = row29(1, 20.5, 1.5), b = row29(2, 10.5, 8.25);
  worst.insert(worst.end(), a.begin(), a.end());
  best.insert(best.end(), b.begin(), b.end());
  std::istringstream in(table(names, {worst, best}));
  const mol::dock_results r = mol::read_dock_results(in, "<rerank>");
  ASSERT_EQ(r.poses.size(), 2u);
  EXPECT_TRUE(r.reranked);
  EXPECT_EQ(r.statistics.columns, 33);
  // Best first is the reranked order: new_rank 1, which was F2Dock's rank 2.
  EXPECT_EQ(r.poses[0].new_rank, 1);
  EXPECT_EQ(r.poses[0].rank, 2);
  EXPECT_DOUBLE_EQ(r.poses[0].new_score, -9.5);
  EXPECT_DOUBLE_EQ(r.poses[0].del_gpol, -21.5);
  EXPECT_DOUBLE_EQ(r.poses[0].area_proportion, 0.75);
  EXPECT_EQ(r.poses[1].new_rank, 2);
  EXPECT_EQ(r.poses[1].rank, 1);
  // Written again, the four columns are first and the table is reranked.
  std::ostringstream written;
  mol::write_dock_results(written, r);
  EXPECT_NE(written.str().find("COLNAME new_rank int"), std::string::npos) << written.str();
  std::istringstream back(written.str());
  const mol::dock_results again = mol::read_dock_results(back, "<again>");
  EXPECT_TRUE(again.reranked);
  EXPECT_EQ(again.poses[0].new_rank, 1);
  EXPECT_EQ(again.poses[0].rank, 2);
  EXPECT_DOUBLE_EQ(again.poses[0].del_gpol, -21.5);
}

TEST(DockResults, MalformedTables) {
  const auto fails = [](const std::string &text, const char *says) {
    std::istringstream in(text);
    try {
      mol::read_dock_results(in, "<bad>");
      ADD_FAILURE() << "read: " << text;
    } catch (const mol::molecule_file_error &e) {
      EXPECT_NE(std::string(e.what()).find(says), std::string::npos) << e.what();
    }
  };
  fails("# INPUT PARAMETERS:\n# \t numThreads = 1\n", "no pose table");
  fails("# OUTPUT FORMAT: 2\n# START PEAKS\n# END PEAKS\n", "columns");
  fails("# OUTPUT FORMAT: 2\n#\t COLNAME score float \n#\t COLNAME rmsd float \n"
        "# START PEAKS\n1 2 \n# END PEAKS\n",
        "no rank column");
  // A row of the wrong width names both counts.
  fails("# OUTPUT FORMAT: 2\n#\t COLNAME rank int \n#\t COLNAME score float \n"
        "# START PEAKS\n1 2 3 \n# END PEAKS\n",
        "columns are named");
  fails("# OUTPUT FORMAT: 2\n#\t COLNAME rank int \n#\t COLNAME score float \n"
        "# START PEAKS\n1 high \n# END PEAKS\n",
        "score");
  fails("# OUTPUT FORMAT: 1\n#\t COLNAME\n# START PEAKS\n1 \n# END PEAKS\n", "COLNAME");
  // A table with no rows is a run that found nothing, not an error.
  std::istringstream empty("# OUTPUT FORMAT: 1\n#\t COLNAME rank int \n"
                           "# START PEAKS\n# END PEAKS\n# number of peaks = 0\n");
  const mol::dock_results none = mol::read_dock_results(empty, "<empty>");
  EXPECT_TRUE(none.poses.empty());
  EXPECT_EQ(none.statistics.peaks, 0);
}

// ---- the pose applied ----

TEST(DockPose, AppliedToAMolecule) {
  const mol::molecule m = three_atoms();
  mol::dock_pose identity;
  const mol::molecule same = mol::apply_pose(m, identity);
  ASSERT_EQ(same.atoms.size(), m.atoms.size());
  for (std::size_t i = 0; i < m.atoms.size(); ++i) {
    EXPECT_DOUBLE_EQ(same.atoms[i].x, m.atoms[i].x) << i;
    EXPECT_DOUBLE_EQ(same.atoms[i].y, m.atoms[i].y) << i;
    EXPECT_DOUBLE_EQ(same.atoms[i].z, m.atoms[i].z) << i;
    EXPECT_EQ(same.atoms[i].name, m.atoms[i].name) << i; // everything else is as it was
    EXPECT_DOUBLE_EQ(same.atoms[i].radius, m.atoms[i].radius) << i;
  }
  // A quarter turn about z, then a translation: x' = M x + t, as GB-Rerank applied it.
  mol::dock_pose quarter;
  quarter.transform = {0, -1, 0, 5, 1, 0, 0, 6, 0, 0, 1, 7};
  const mol::molecule turned = mol::apply_pose(m, quarter);
  for (std::size_t i = 0; i < m.atoms.size(); ++i) {
    const mol::atom &a = m.atoms[i];
    EXPECT_DOUBLE_EQ(turned.atoms[i].x, -a.y + 5) << i;
    EXPECT_DOUBLE_EQ(turned.atoms[i].y, a.x + 6) << i;
    EXPECT_DOUBLE_EQ(turned.atoms[i].z, a.z + 7) << i;
  }
  // The pose of a real run's best peak, applied: the atoms move, the molecule is not touched.
  std::istringstream in(slurp(kGoldens + "1ACB_smoke_out.txt"));
  const mol::dock_results r = mol::read_dock_results(in, "1ACB_smoke_out.txt");
  const mol::molecule posed = mol::apply_pose(m, r.poses.front());
  EXPECT_DOUBLE_EQ(m.atoms[0].x, 0.0);
  EXPECT_DOUBLE_EQ(posed.atoms[0].x, 29.007); // the translation, the first atom being the origin
  EXPECT_DOUBLE_EQ(posed.atoms[0].y, 2.828);
  EXPECT_DOUBLE_EQ(posed.atoms[0].z, 23.364);
}

TEST(DockPose, AppliedToPoints) {
  std::vector<double> xyz = {1, 2, 3, -1, -2, -3};
  mol::dock_pose pose;
  pose.transform = {2, 0, 0, 1, 0, 2, 0, 2, 0, 0, 2, 3};
  mol::apply_pose_to_points(xyz, pose);
  const std::vector<double> expect = {3, 6, 9, -1, -2, -3};
  ASSERT_EQ(xyz.size(), expect.size());
  for (std::size_t i = 0; i < xyz.size(); ++i)
    EXPECT_DOUBLE_EQ(xyz[i], expect[i]) << i;
  std::vector<double> ragged = {1, 2, 3, 4};
  EXPECT_THROW(mol::apply_pose_to_points(ragged, pose), std::invalid_argument);
  std::vector<double> none;
  EXPECT_NO_THROW(mol::apply_pose_to_points(none, pose));
}

TEST(DockPose, Rmsd) {
  const mol::molecule m = three_atoms();
  EXPECT_DOUBLE_EQ(mol::pose_rmsd(m, m), 0.0);
  mol::dock_pose shift;
  shift.transform = {1, 0, 0, 3, 0, 1, 0, 0, 0, 0, 1, 4}; // every atom 5 away
  EXPECT_DOUBLE_EQ(mol::pose_rmsd(m, mol::apply_pose(m, shift)), 5.0);
  mol::molecule fewer = m;
  fewer.atoms.pop_back();
  EXPECT_THROW(mol::pose_rmsd(m, fewer), std::invalid_argument);
  EXPECT_DOUBLE_EQ(mol::pose_rmsd(mol::molecule(), mol::molecule()), 0.0);
}

// ---- the app's handlers ----

namespace {

// A format of one app's own, to show the handlers are per app.
struct counting_results_io : mol::dock_results_file_io {
  const std::string &id() const override { return _id; }
  const std::vector<std::string> &extensions() const override { return _ext; }
  bool can_read() const override { return true; }
  mol::dock_results read(cvc::app &, const std::string &) const override {
    mol::dock_results r;
    r.poses.resize(3);
    return r;
  }
  std::string _id = "counting : v1";
  std::vector<std::string> _ext{".counted"};
};

} // namespace

TEST(DockIo, HandlersAreTheAppsOwn) {
  cvc::app one, two;
  temp_dir t;
  const std::string out = t.file("r_out.out"), counted = t.file("r.counted");
  std::ofstream(fs::path(out), std::ios::binary) << slurp(kGoldens + "1ACB_smoke_out.txt");
  std::ofstream(fs::path(counted), std::ios::binary) << "whatever\n";

  // Both apps read the built-in .out.
  EXPECT_EQ(mol::read_dock_results(one, out).poses.size(), 54u);
  EXPECT_EQ(mol::read_dock_results(two, out).poses.size(), 54u);
  // Only the app the handler was added to reads .counted.
  EXPECT_TRUE(mol::dock_results_handlers(one).insert(
      boost::shared_ptr<mol::dock_results_file_io>(new counting_results_io)));
  EXPECT_EQ(mol::read_dock_results(one, counted).poses.size(), 3u);
  try {
    mol::read_dock_results(two, counted);
    ADD_FAILURE() << "the other app read .counted";
  } catch (const mol::molecule_file_error &e) {
    const std::string what = e.what();
    EXPECT_NE(what.find("no reader"), std::string::npos) << what;
    EXPECT_NE(what.find(".out"), std::string::npos) << what; // it names what it does read
  }
  // Registering the same id again changes nothing.
  EXPECT_FALSE(mol::dock_results_handlers(one).insert(
      boost::shared_ptr<mol::dock_results_file_io>(new counting_results_io)));

  // The parameter file's handlers, the same way.
  const std::string inp = t.file("job.inp");
  mol::dock_input in;
  in.params.complex = mol::complex_type::enzyme;
  in.inputs.receptor_f2d = "r.f2d";
  mol::write_dock_input(one, in, inp);
  const mol::dock_input read = mol::read_dock_input(two, inp);
  EXPECT_EQ(read.params.complex, mol::complex_type::enzyme);
  EXPECT_EQ(read.inputs.receptor_f2d, "r.f2d");
  try {
    mol::read_dock_input(one, t.file("job.unknown"));
    ADD_FAILURE() << "a .unknown parameter file was read";
  } catch (const mol::molecule_file_error &e) {
    EXPECT_NE(std::string(e.what()).find("no reader"), std::string::npos) << e.what();
  }
}

TEST(DockIo, FilesWrittenAndRead) {
  cvc::app app;
  temp_dir t;
  std::istringstream golden(slurp(kGoldens + "1ACB_smoke_out.txt"));
  const mol::dock_results r = mol::read_dock_results(golden, "1ACB_smoke_out.txt");
  const std::string out = t.file("poses.out");
  mol::write_dock_results(app, r, out);
  EXPECT_EQ(mol::read_dock_results(app, out).poses.size(), 54u);
  // F2Dock's runs name the table <name>_out.txt, which the handlers read too.
  const std::string txt = t.file("run_out.txt");
  mol::write_dock_results(app, r, txt);
  EXPECT_EQ(mol::read_dock_results(app, txt).poses.front().rank, 1);
  // A file that isn't there says so.
  try {
    mol::read_dock_results(app, t.file("missing.out"));
    ADD_FAILURE() << "a missing file was read";
  } catch (const mol::molecule_file_error &e) {
    EXPECT_NE(std::string(e.what()).find("missing.out"), std::string::npos) << e.what();
  }
}

// ---- the window (cvc://components/mol/dock_results.ari) ----

namespace {

using steady = std::chrono::steady_clock;

fs::path ariadne_dir() { return fs::path(kRepo) / "src" / "cvc" / "ariadne"; }

// A backend that draws nothing and clicks the button named `click` once.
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

// One app running the window headless under ui.dk, its keys at ui.dk.dk, a page 20 rows: two
// runs' tables decoded from F2Dock's own files as a document's data: entries do (1ACB, 54 poses,
// as `run`; 1A2K, 108, as `other`), the ligand a dataset the app makes (three atoms), and the
// window over DATA, putting the posed ligand in RESULT.
struct DockWindow {
  temp_dir dir;
  cvc::app app;
  ClickBackend be;
  std::unique_ptr<cvc::ariadne::AppRuntime> art;
  std::vector<std::string> problems;

  DockWindow(const std::string &data, const std::string &result) {
    for (const char *f : {"1ACB_smoke_out.txt", "1A2K_smoke_out.txt"})
      fs::copy_file(kGoldens + f, dir.path / f, fs::copy_options::overwrite_existing);
    std::ofstream(dir.path / "window.ari", std::ios::binary)
        << "meta: { name: dock results window test, min_libcvc: 4.0.0 }\n"
           "import:\n"
           "  - cvc://components/mol/dock_results.ari\n"
           "data:\n"
           "  run: { uri: 1ACB_smoke_out.txt, as: dock_results }\n"
           "  other: { uri: 1A2K_smoke_out.txt, as: dock_results }\n"
           "  ligand: { generate: dock_test_ligand }\n"
           "init: (data-new \"pose\")\n"
           "on_tick: (dock-results-step \"dk\" \""
        << data
        << "\")\n"
           "windows:\n"
           "  - include: dock_results\n"
           "    args: { job: dk, data: "
        << data << ", ligand: ligand, result: " << result << " }\n";
    cvc::install_molecule_intrinsics(app);
    cvc::ariadne::register_data_generator(app, "dock_test_ligand", [](cvc::ariadne::DataDecode &d) {
      auto m = std::make_shared<const mol::molecule>(three_atoms());
      d.out("molecule").value(std::to_string(m->atoms.size()));
      d.out("molecule").data(boost::any(m));
      return std::vector<cvc::archive::file>();
    });
    art = std::make_unique<cvc::ariadne::AppRuntime>(app, "ui.dk");
    art->set_backend(be);
    art->add_component_path(ariadne_dir().string());
    set("page", "20");
    for (const std::string &w : art->load(dir.file("window.ari")))
      problems.push_back("load: " + w);
  }
  ~DockWindow() {
    art.reset();
    cvc::ariadne::clear_action_intrinsics(app);
  }
  // The window's key K, and a dataset's key through the document's link (data.<name>.<key>).
  std::string at(const std::string &k) { return app.root()("ui.dk.dk." + k).value(); }
  void set(const std::string &k, const std::string &v) { app.root()("ui.dk.dk." + k).value(v); }
  std::string dataset(const std::string &k) {
    cvc::state *s = app.root().findThroughLinks("ui.dk.data." + k);
    return s ? s->value() : std::string();
  }
  void frame() {
    art->runtime().render();
    art->drain();
  }
  void frames(int n) {
    for (int i = 0; i < n; ++i)
      frame();
  }
  // Frames until done() or SECONDS pass; whether it was.
  template <class F> bool until(F done, double seconds = 60.0) {
    const auto t0 = steady::now();
    while (std::chrono::duration<double>(steady::now() - t0).count() < seconds) {
      frame();
      if (done())
        return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }
  // PROGRAM run as one of the document's: "" when it ended well, else how it failed.
  std::string run(const std::string &program) {
    std::string how = "running";
    art->run_program(program, [&](const std::string &h) { how = h; });
    if (!until([&] { return how != "running"; }))
      return "it did not finish";
    return how;
  }
  // Next, and the frames after it: the page it moved to stays.
  void next(const std::string &start) {
    be.click = "Next >";
    ASSERT_TRUE(until([&] { return at("start") == start; })) << "start " << at("start");
    frames(10);
    EXPECT_EQ(at("start"), start) << "the frames after Next keep its page";
  }
  void check_problems() {
    for (const std::string &w : art->take_warnings())
      problems.push_back("runtime: " + w);
    for (const std::string &p : problems)
      ADD_FAILURE() << p;
  }
};

bool skip_window(std::string *why) {
  if (!cvc::ariadne::AppRuntime::have_yaml())
    *why = "libcvc built without yaml-cpp";
  else if (!fs::is_regular_file(ariadne_dir() / "components" / "mol" / "dock_results.ari"))
    *why = "component sources not found";
  return !why->empty();
}

// The datasets ready; with PUT, the dataset `cur` made and the run's table put in it, as an app
// that follows its current run does (data-new, then data-put).
void ready(DockWindow &w, bool put) {
  const auto all_ready = [&] {
    return w.dataset("run.status") == "ready" && w.dataset("other.status") == "ready" &&
           w.dataset("ligand.status") == "ready" && w.dataset("pose.status") == "ready";
  };
  ASSERT_TRUE(w.until(all_ready)) << "run: " << w.dataset("run.status") << " "
                                  << w.dataset("run.error");
  if (put) {
    ASSERT_EQ(w.run("(begin (data-new \"cur\")"
                    "  (data-put \"cur\" \"poses\" (state-data-get \"data.run.poses\")))"),
              "");
    EXPECT_EQ(w.dataset("cur.poses"), "poses") << "data-put's value is the item's name";
  }
}

// The first page; Next, and the frames after it; then Show of rank 23, and the frames after it:
// the page stays where Next moved it, and Show's line stays.
void pages_and_shows(DockWindow &w, const std::string &result) {
  ASSERT_TRUE(w.until([&] { return w.at("count") == "54"; }))
      << w.at("status") << " / " << w.at("error");
  w.frames(5);
  EXPECT_EQ(w.at("error"), "");
  EXPECT_EQ(w.at("start"), "0");
  EXPECT_EQ(w.at("poses"), "20");
  EXPECT_EQ(w.at("poses.0.rank"), "1");
  EXPECT_EQ(w.at("status").rfind("54 poses", 0), 0u) << w.at("status");
  const std::string table = w.at("source");
  EXPECT_FALSE(table.empty());

  w.next("20");
  EXPECT_EQ(w.at("poses.0.rank"), "21");
  EXPECT_EQ(w.at("source"), table);

  w.set("selected", "23");
  w.be.click = "Show";
  ASSERT_TRUE(w.until([&] { return w.at("shown.n") == "1"; })) << w.at("status");
  w.frames(10);
  EXPECT_EQ(w.at("shown.rank"), "23");
  EXPECT_EQ(w.at("status").rfind("pose 23: 3 atoms of the ligand, RMSD ", 0), 0u)
      << "Show's line stays: " << w.at("status");
  EXPECT_EQ(w.at("start"), "20");
  EXPECT_EQ(w.at("poses.0.rank"), "21");
  cvc::state *posed = w.app.root().findThroughLinks("ui.dk.data." + result + ".molecule");
  ASSERT_NE(posed, nullptr);
  EXPECT_FALSE(posed->data().empty());
}

} // namespace

// A decoded run (data.run.poses reads "54"): paged and shown across frames; the file read again
// is a new table at a new rev, and another run's file named is another dataset, each shown from
// its first row.
TEST(DockResultsWindow, PagesADecodedRunAcrossFrames) {
  std::string why;
  if (skip_window(&why))
    GTEST_SKIP() << why;
  DockWindow w("run", "pose");
  ready(w, false);
  EXPECT_EQ(w.dataset("run.poses"), "54");
  pages_and_shows(w, "pose");

  const std::string before = w.at("source");
  EXPECT_EQ(w.run("(data-reload \"run\")"), "");
  ASSERT_TRUE(w.until([&] { return w.at("start") == "0"; })) << w.at("source");
  EXPECT_NE(w.at("source"), before);
  EXPECT_EQ(w.at("count"), "54");

  w.next("20");
  EXPECT_EQ(w.run("(data-load \"run\" \"1A2K_smoke_out.txt\" \"dock_results\")"), "");
  ASSERT_TRUE(w.until([&] { return w.at("count") == "108"; })) << w.at("status");
  EXPECT_EQ(w.at("start"), "0");
  EXPECT_EQ(w.at("poses.0.rank"), "1");
  w.check_problems();
}

// A run put in a dataset of the app's own (data.cur.poses reads "poses"), as FoldHub follows its
// current run: paged and shown across frames, where 4.0.19 filled the page again every frame. A
// new dataset with the same table at the same rev, and a new table put in the same dataset, are
// each shown from the first row.
TEST(DockResultsWindow, PagesARunPutInADatasetAcrossFrames) {
  std::string why;
  if (skip_window(&why))
    GTEST_SKIP() << why;
  DockWindow w("cur", "pose");
  ready(w, true);
  pages_and_shows(w, "pose");

  const std::string before = w.at("source"), rev = w.dataset("cur.rev");
  EXPECT_EQ(w.run("(begin (data-new \"cur\")"
                  "  (data-put \"cur\" \"poses\" (state-data-get \"data.run.poses\")))"),
            "");
  EXPECT_EQ(w.dataset("cur.rev"), rev) << "another dataset, at the same rev";
  ASSERT_TRUE(w.until([&] { return w.at("start") == "0"; })) << w.at("source");
  EXPECT_NE(w.at("source"), before);
  EXPECT_EQ(w.at("count"), "54");

  w.next("20");
  EXPECT_EQ(w.run("(data-put \"cur\" \"poses\" (state-data-get \"data.other.poses\"))"), "");
  ASSERT_TRUE(w.until([&] { return w.at("count") == "108"; })) << w.at("status");
  EXPECT_EQ(w.at("start"), "0");
  EXPECT_EQ(w.at("poses.0.rank"), "1");
  w.check_problems();
}

// Show into the run's own dataset raises its rev, but its table is the same: the page stays.
TEST(DockResultsWindow, ShowIntoTheRunsOwnDatasetKeepsThePage) {
  std::string why;
  if (skip_window(&why))
    GTEST_SKIP() << why;
  DockWindow w("cur", "cur");
  ready(w, true);
  const std::string rev = w.dataset("cur.rev");
  pages_and_shows(w, "cur");
  EXPECT_NE(w.dataset("cur.rev"), rev) << "the posed ligand went into the run's dataset";
  w.check_problems();
}
