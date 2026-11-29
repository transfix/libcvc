/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol F2D: F2Dock's input file from a molecule and a set of points, TexMol's F2DGenerator
// (Blurmaps; docs/roadmap/TEXMOL-F2DOCK-ARISRV-ROADMAP.md §2.2 and §3.2, T1 part 2).
//
//   cvc::mol::molecule m = cvc::mol::read_molecule(app, "receptor.pqr");  // charges and radii
//   std::vector<cvc::mol::f2d_point> pts = cvc::mol::read_f2d_points(in);  // TexMol's .xyz
//   cvc::mol::f2d_files out = cvc::mol::make_f2d(m, pts, {});             // the receptor's
//   // out.f2d is F2Dock's input; out.pqr the PQR F2DGenerator wrote beside it
//
// The points say which atoms are interior (I: an atom's centre) and where the skin lies (E: a point
// off the surface). An atom is interior when an I point lies within 0.001 Å of it along each axis;
// it is written once for each such point, flagged I. Then, for a receptor, each E point is written
// as a skin atom (HETATM, oxygen of water, residue one past the last atom's, radius skin_radius,
// charge 0) and the atoms no I point marked are left out; for a ligand the E points are ignored and
// the unmarked atoms follow, flagged E.
//
// The lines are TexMol's: PDB-like, but the record name takes seven columns, so each field sits a
// column right of PDB's; serial numbers count the atoms from 1 (mod 100000); the chain column is
// blank; then x, y, z (%8.3f), the charge (% 6.4f), the radius (%7.4f) and the flag. Names are
// written PDB style (" CA ", "HH22"); a residue name TexMol's residue table lacks is written XXX,
// as TexMol did. The PQR beside it has the chains, as TexMol's PQR reader numbered them (A, then
// the next letter each time the residue numbers fall, when the file had none), and skin atoms in
// chain 9 with the seven-column record, as TexMol wrote them.
//
// Nothing here reads or writes a file: read_f2d_points takes a stream, make_f2d returns the text.

#ifndef CVC_MOL_F2D_H
#define CVC_MOL_F2D_H

#include <cvc/core/param_table.h>
#include <cvc/mol/molecule.h>
#include <iosfwd>
#include <limits>
#include <string>
#include <tuple>
#include <vector>

namespace cvc {
namespace mol {

// A point of TexMol's F2D points file: an interior atom's centre (I) or a skin point (E).
struct f2d_point {
  bool interior = true;
  double x = 0.0, y = 0.0, z = 0.0;
};

enum class f2d_role { receptor, ligand };
#ifndef SWIG
BOOST_DESCRIBE_ENUM(f2d_role, receptor, ligand)
#endif

struct f2d_params {
  f2d_role role = f2d_role::receptor;
  double skin_radius = 1.1; // Å, a skin atom's radius (molsurf's default)
};

} // namespace mol

#ifndef SWIG
template <> struct param_table<mol::f2d_params> : param_fields<mol::f2d_params> {
  using P = mol::f2d_params;
  static constexpr double none = std::numeric_limits<double>::quiet_NaN();
  static constexpr auto fields = std::tuple{
      field("role", &P::role,
            doc("receptor (the skin's points become skin atoms) or ligand (the atoms off the "
                "points are flagged E)")),
      field("skin_radius", &P::skin_radius, unit("Å"), range(0.0, none),
            doc("a skin atom's radius")),
  };
  static void check(const P &p, std::vector<std::string> &problems) {
    if (!(p.skin_radius > 0))
      problems.push_back("skin_radius: must be positive");
  }
};
#endif // SWIG

namespace mol {

// TexMol's points file: a count, then a point a line: I or E, x, y and z, and a charge, which is
// not read. A token other than I or E is skipped, as F2DGenerator skipped it. Throws
// molecule_file_error (naming `name`) when the count or a point can't be read.
std::vector<f2d_point> read_f2d_points(std::istream &in, const std::string &name = "points");

// The same format: the count, then "I x y z 0.0" or "E x y z 0.0" a line (%.3f).
void write_f2d_points(std::ostream &out, const std::vector<f2d_point> &points);

struct f2d_files {
  std::string f2d; // F2Dock's input
  std::string pqr; // the PQR F2DGenerator wrote beside it (<points file>_f2d.pqr)
};

// The F2D (and its PQR) for `m` with `points`. Throws std::invalid_argument for parameters that
// aren't valid or a molecule with no atoms.
f2d_files make_f2d(const molecule &m, const std::vector<f2d_point> &points,
                   const f2d_params &params = {});

} // namespace mol
} // namespace cvc

#endif // CVC_MOL_F2D_H
