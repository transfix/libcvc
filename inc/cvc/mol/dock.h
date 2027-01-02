/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol docking inputs and results: a docking run's parameters, and the poses F2Dock found
// (docs/roadmap/TEXMOL-F2DOCK-ARISRV-ROADMAP.md §3.1, §3.2 and §8's T4; TexMol's F2DockClient,
// whose Qt-free parameter structs and `.out` parser come over here). The engine itself is F1's
// `libf2dock` and F4's `cvc::dock`: nothing here runs a docking.
//
//   cvc::mol::dock_params p;                 // a run's parameters, with a param_table
//   p.complex = cvc::mol::complex_type::enzyme;
//   cvc::mol::dock_inputs in;                // the files a legacy run names
//   in.receptor_f2d = "1ACB_R_U_1.7.f2d";
//   in.ligand_f2d = "1ACB_L_U.f2d";
//   in.output = "1ACB_out.txt";
//   cvc::mol::write_dock_input(app, p, in, "1ACB.inp");          // F2Dock's .inp
//   cvc::mol::dock_results r = cvc::mol::read_dock_results(app, "1ACB_out.txt"); // its poses
//   const cvc::mol::molecule posed = cvc::mol::apply_pose(ligand, r.poses[0]);   // the pose
//
// A pose's transform takes the ligand's own coordinates into the receptor's frame, as F2Dock's
// output writer wrote it and as GB-Rerank applied it: x' = M x + t, with M the 3x3 of the first
// three columns of each row and t the fourth (mat1..mat12 in the table, row by row).
//
// Everything here is in memory and holds no state of its own: no statics, no globals. Files are
// libcvc's (cvc/mol/dock_io.h), through each app's handlers and the data system's codecs.

#ifndef CVC_MOL_DOCK_H
#define CVC_MOL_DOCK_H

#include <array>
#include <cstdint>
#include <cvc/core/param_table.h>
#include <cvc/mol/molecule.h>
#include <limits>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace cvc {
namespace mol {

// What the two molecules are to each other, F2Dock's complexType (A, E, G, U): the preset its
// weights come from. `unknown` lets F2Dock detect it (its auto-detect is broken until F0 fixes it:
// §3.1), `generic` is neither.
enum class complex_type { antibody, enzyme, generic, unknown };
#ifndef SWIG
BOOST_DESCRIBE_ENUM(complex_type, antibody, enzyme, generic, unknown)
#endif

// A docking run's parameters: F2DockClient's DockingParams, which is the subset of F2Dock's ~140
// keys its six dialogs set, plus the thread count and the score breakdown its writer always wrote.
// The defaults are DockingParams' own (its complexType `unknown` preset).
struct dock_params {
  complex_type complex = complex_type::unknown;
  bool bound = false;           // the molecules come from the bound complex (a redocking run)
  int rotation_separation = 15; // degrees: the rotation file degNN.mtx
  int rotations = 54000;        // how many of its rotations are used (numRot)
  double grid_spacing = 1.2;    // Å
  int solutions = 20000;        // the poses kept (numSolutions)
  int peaks_per_rotation = 1;
  double skin_skin_weight = 0.7;
  double core_core_weight = 17.0;
  double skin_core_weight = -0.2;
  double elec_weight = 0.86;
  double hbond_weight = 0.0;
  double hydrophobicity_weight = 8.5;
  double simple_charge_weight = 2.0;
  bool clash_filter = true;
  bool vdw_filter = true;
  bool pseudo_gsol_filter = true;
  bool dispersion_filter = false;
  bool basic_rerank = false;
  int threads = 4;
  bool break_down_scores = false; // true: the 32-column table, false: 29 columns
  bool rerank = false;            // GB-Rerank the top `rerank_count` poses
  int rerank_count = 2000;
};

// The weights and peak count F2Dock's presets use for a complex type (F2DockClient's
// setDefaultsBasedOnComplexType): `p`'s preset fields set, the rest left alone.
void apply_complex_preset(dock_params &p, complex_type c);

// The files a legacy F2Dock run names: its molecules, its rotation set and where it writes. They
// are paths in the run's own file system (the engine's, or the service's worker directory), not
// libcvc's data, so they are no part of dock_params' table.
struct dock_inputs {
  std::string receptor_f2d;   // staticMolecule: F2Dock's atoms-and-skin input
  std::string ligand_f2d;     // movingMolecule
  std::string receptor_pqr;   // staticMoleculePQR: the charges and radii the filters read
  std::string ligand_pqr;     // movingMoleculePQR
  std::string receptor_quad;  // staticMoleculeQUAD: the surface quadrature points
  std::string ligand_quad;    // movingMoleculeQUAD
  std::string rmsd_atoms;     // rmsdAtoms: the reference a redocking run measures against
  std::string rotations_file; // rotFile; empty: deg<rotation_separation>.mtx
  std::string grid_file = "fftw-rank.txt"; // effGridFile: the efficient grid sizes
  std::string output;                      // outFile: where the pose table goes
  // Any other key the engine takes (numFreq, blobbiness, dockMode, ...), written after the keys
  // above, in this order: F2Dock reads about 140, of which dock_params holds the ones its client's
  // dialogs set. The reader puts the keys it does not model here, so a file read and written again
  // keeps them.
  std::vector<std::pair<std::string, std::string>> extra;
};

// A whole `.inp`, as one value: what the run is and what it reads. The data system, the DSL and
// the bindings hold one value a node, so this is what a `.inp` decodes to and what writes one.
struct dock_input {
  dock_params params;
  dock_inputs inputs;
};

// One pose of F2Dock's table: its rank, its score and the score's parts, the transform that puts
// the ligand in place, which conformation it came from and its RMSD against the reference. A
// column the file does not carry is NaN (-1 for an int), since the 29-column table leaves the
// imaginary parts out and only a GB-Rerank table has the reranked columns.
struct dock_pose {
  int rank = 0; // 1 is the best; F2Dock writes the table worst first
  double score = std::numeric_limits<double>::quiet_NaN();
  double shape = std::numeric_limits<double>::quiet_NaN(); // the shape complementarity score
  double ssr = std::numeric_limits<double>::quiet_NaN();   // skin-skin, real
  double ccr = std::numeric_limits<double>::quiet_NaN();   // core-core, real
  double scr = std::numeric_limits<double>::quiet_NaN();   // skin-core, real
  double ssi = std::numeric_limits<double>::quiet_NaN();   // skin-skin, imaginary (32 columns)
  double cci = std::numeric_limits<double>::quiet_NaN();   // core-core, imaginary
  double sci = std::numeric_limits<double>::quiet_NaN();   // skin-core, imaginary
  double elec = std::numeric_limits<double>::quiet_NaN();
  double hbond = std::numeric_limits<double>::quiet_NaN();
  double hydrophobicity = std::numeric_limits<double>::quiet_NaN();
  double simple_complementarity = std::numeric_limits<double>::quiet_NaN(); // smplcomp
  double vdw = std::numeric_limits<double>::quiet_NaN();
  int clashes = -1;
  double pgsol = std::numeric_limits<double>::quiet_NaN();
  double pgsolh = std::numeric_limits<double>::quiet_NaN();
  double del_disp_e = std::numeric_limits<double>::quiet_NaN(); // deldispe
  // The transform, mat1 .. mat12: row major, each row three of the rotation and a translation.
  std::array<double, 12> transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
  int conformation = 0;
  double rmsd = std::numeric_limits<double>::quiet_NaN();
  // GB-Rerank's columns, where the file has them (new_rank, new_score, delgpol, areaprop).
  int new_rank = -1;
  double new_score = std::numeric_limits<double>::quiet_NaN();
  double del_gpol = std::numeric_limits<double>::quiet_NaN();
  double area_proportion = std::numeric_limits<double>::quiet_NaN();

  // The transform's rotation (row `r`, column `c`) and translation.
  double rotation(int r, int c) const { return transform[static_cast<std::size_t>(4 * r + c)]; }
  std::array<double, 3> translation() const { return {transform[3], transform[7], transform[11]}; }
};

// What a run's statistics say, as its header and footer wrote them. A number the file does not
// carry is NaN (-1 for a count).
struct dock_statistics {
  int columns = 0;    // OUTPUT FORMAT: 32 or 29 (plus 4 in a reranked table)
  int peaks = -1;     // "number of peaks"
  int rotations = -1; // "number of rotation matrices processed"
  double rotation_share = std::numeric_limits<double>::quiet_NaN(); // of them, per cent
  double grid_spacing = std::numeric_limits<double>::quiet_NaN();   // Å
  double score_scale = std::numeric_limits<double>::quiet_NaN();    // the scale-down factor
  double compute_seconds = std::numeric_limits<double>::quiet_NaN();
  double total_seconds = std::numeric_limits<double>::quiet_NaN();
  double rerank_seconds = std::numeric_limits<double>::quiet_NaN();
  // The second molecule's centre, which the engine translated it by (one per conformation).
  std::vector<std::array<double, 3>> centers;
  // What the footer says about the best peak: the lowest RMSD found, at what rank and score.
  double best_rmsd = std::numeric_limits<double>::quiet_NaN();
  int best_rank = -1;
  double best_score = std::numeric_limits<double>::quiet_NaN();
  int good_peaks = -1; // peaks under the good-RMSD cutoff
  double good_rmsd_cutoff = std::numeric_limits<double>::quiet_NaN(); // "good peaks under N A"
  int highest_good_rank = -1;
  // "Hits in Range": how many good peaks are in the first 1, 10, 100, 1000, 10000 and 100000.
  std::array<int, 6> hits_in_range = {-1, -1, -1, -1, -1, -1};
  // The parameters the header echoed, key by key, in the file's order: for a run whose .inp is
  // gone. The keys are F2Dock's own (numThreads, numFreq, ...), the values its text.
  std::vector<std::pair<std::string, std::string>> parameters;

  // The value of the echoed parameter `key` (case ignored), or "" when the header has none.
  std::string parameter(const std::string &key) const;
};

// A docking run's results: its poses, best first (the file writes them worst first), and what its
// statistics said. Held by value.
struct dock_results {
  std::vector<dock_pose> poses;
  dock_statistics statistics;
  bool reranked = false; // the table carries GB-Rerank's four columns

  std::size_t size() const { return poses.size(); }
  // The pose whose `rank` (F2Dock's, not new_rank) is `rank`, or null when there is none.
  const dock_pose *pose_of_rank(int rank) const;
};

} // namespace mol

#ifndef SWIG
template <> struct param_table<mol::dock_params> : param_fields<mol::dock_params> {
  using P = mol::dock_params;
  static constexpr double none = std::numeric_limits<double>::quiet_NaN();
  static constexpr auto fields = std::tuple{
      field("complex", &P::complex,
            doc("what the molecules are to each other: antibody (A), enzyme (E), generic (G) or "
                "unknown (U), whose preset weights apply_complex_preset gives")),
      field("bound", &P::bound,
            doc("the molecules come from the bound complex, so a redocking run")),
      field("rotation_separation", &P::rotation_separation, unit("°"), range(1, 180),
            doc("the rotation set's separation: the file deg<NN>.mtx (4, 6, 8, 10, 12, 15 or 20 "
                "ship with F2Dock)")),
      field("rotations", &P::rotations, range(1, none),
            doc("how many of the rotation set's rotations are scanned")),
      field("grid_spacing", &P::grid_spacing, unit("Å"), range(0.0, none),
            doc("the Gaussian grid's spacing")),
      field("solutions", &P::solutions, range(1, none), doc("how many poses the run keeps")),
      field("peaks_per_rotation", &P::peaks_per_rotation, range(1, 10),
            doc("the peaks kept from each rotation's correlation")),
      field("skin_skin_weight", &P::skin_skin_weight,
            doc("the skin-skin term's weight in the score")),
      field("core_core_weight", &P::core_core_weight, doc("the core-core term's weight")),
      field("skin_core_weight", &P::skin_core_weight,
            doc("the skin-core term's weight (a penalty: negative)")),
      field("elec_weight", &P::elec_weight, doc("the electrostatics term's weight")),
      field("hbond_weight", &P::hbond_weight, doc("the hydrogen-bonding term's weight")),
      field("hydrophobicity_weight", &P::hydrophobicity_weight,
            doc("the hydrophobicity term's weight")),
      field("simple_charge_weight", &P::simple_charge_weight,
            doc("the simple charge complementarity term's weight")),
      field("clash_filter", &P::clash_filter, doc("drop poses whose atoms clash")),
      field("vdw_filter", &P::vdw_filter, doc("score poses by a Lennard-Jones potential")),
      field("pseudo_gsol_filter", &P::pseudo_gsol_filter,
            doc("score poses by the pseudo-Gsol desolvation term")),
      field("dispersion_filter", &P::dispersion_filter,
            doc("score poses by the dispersion energy term")),
      field("basic_rerank", &P::basic_rerank,
            doc("rerank the poses inside F2Dock, before GB-Rerank")),
      field("threads", &P::threads, range(1, none), doc("worker threads the run asks for")),
      field("break_down_scores", &P::break_down_scores,
            doc("write the score's parts: the 32-column table, not the 29-column one")),
      field("rerank", &P::rerank, doc("GB-Rerank the top poses after the run")),
      field("rerank_count", &P::rerank_count, range(0, none),
            doc("how many of the top poses GB-Rerank takes")),
  };
  static void check(const P &p, std::vector<std::string> &problems) {
    if (!(p.grid_spacing > 0))
      problems.push_back("grid_spacing: must be positive");
    if (p.rerank && p.rerank_count <= 0)
      problems.push_back("rerank_count: must be positive when rerank is on");
  }
};
#endif // SWIG

namespace mol {

// The ligand under a pose: `m` with every atom's position taken through the pose's transform
// (x' = M x + t), everything else as it was. That is the pose as F2Dock meant it, and as
// GB-Rerank applied it to the moving molecule.
molecule apply_pose(const molecule &m, const dock_pose &pose);

// The positions `xyz` (x, y, z, x, y, z, ...) under the pose, in place. Throws
// std::invalid_argument when the list is not a whole number of points.
void apply_pose_to_points(std::vector<double> &xyz, const dock_pose &pose);

// The root-mean-square distance between `m`'s atoms and `other`'s, atom by atom, as a redocking
// run measures a pose (F2Dock rounds its own down to a tenth; this does not). Throws
// std::invalid_argument when they do not hold the same number of atoms.
double pose_rmsd(const molecule &m, const molecule &other);

} // namespace mol
} // namespace cvc

#endif // CVC_MOL_DOCK_H
