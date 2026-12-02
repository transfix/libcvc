/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol F2D: F2Dock's input from a molecule and a set of points, TexMol's F2DGenerator
// (Blurmaps; docs/roadmap/TEXMOL-F2DOCK-ARISRV-ROADMAP.md §2.2 and §3.2, T1 part 2).
//
//   cvc::mol::molecule m = ...;      // charges and radii: a PQR's, a data: entry's
//   cvc::mol::f2d_points pts = ...;  // interior atoms' centres and skin points
//   cvc::mol::f2d_molecule f = cvc::mol::make_f2d(m, pts, {});  // the receptor's
//   // f.atoms: the records, a molecule; f.kinds: each one interior, exterior or skin
//
// The points say which atoms are interior (I: an atom's centre) and where the skin lies (E: a point
// off the surface). An atom is interior when an I point lies within 0.001 Å of it along each axis
// (its coordinates as TexMol held them, in floats); it is a record once for each such point. Then,
// for a receptor, each E point is a skin atom (a water's oxygen, HETATM, in chain 9, residue one
// past the last atom's, radius skin_radius, charge 0) and the atoms no I point marked are left
// out; for a ligand the E points are ignored and the unmarked atoms follow, exterior.
//
// A record is the atom it came from, but for its serial and chain. Its serial is its atom's number
// counting from 1 (the same for each of an atom's records; a skin atom's follows the last atom's),
// and a chain the molecule left blank is TexMol's: A, then the next letter each time the residue
// numbers fall, as TexMol's PQR reader numbered them.
//
// Everything here is in memory. Files are libcvc's (cvc/mol/f2d_io.h): F2Dock's .f2d, TexMol's
// points file (.xyz), through each app's handlers and the data system's codecs; the records as a
// PQR or PDB are a molecule's (write_molecule).

#ifndef CVC_MOL_F2D_H
#define CVC_MOL_F2D_H

#include <cvc/core/param_table.h>
#include <cvc/mol/molecule.h>
#include <limits>
#include <string>
#include <tuple>
#include <vector>

namespace cvc {
namespace mol {

// A point F2DGenerator reads: an interior atom's centre (I) or a skin point (E).
struct f2d_point {
  bool interior = true;
  double x = 0.0, y = 0.0, z = 0.0;
};

// The points, in order (TexMol's SkinGenerator made them, and wrote them as its .xyz).
struct f2d_points {
  std::vector<f2d_point> points;
};

enum class f2d_role { receptor, ligand };
#ifndef SWIG
BOOST_DESCRIBE_ENUM(f2d_role, receptor, ligand)
#endif

struct f2d_params {
  f2d_role role = f2d_role::receptor;
  double skin_radius = 1.1; // Å, a skin atom's radius (molsurf's default)
};

// A record's kind: F2Dock's flag (I or E), and whether the record is a receptor's skin atom.
enum class f2d_kind { interior, exterior, skin };

// F2Dock's input: the records, as a molecule, and each one's kind (atoms.atoms.size() of them).
struct f2d_molecule {
  molecule atoms;
  std::vector<f2d_kind> kinds;

  std::size_t size() const { return atoms.atoms.size(); }
  // How many records are of kind `k`.
  std::size_t count(f2d_kind k) const;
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

// The F2D records for `m` with `points`. Throws std::invalid_argument for parameters that aren't
// valid or a molecule with no atoms.
f2d_molecule make_f2d(const molecule &m, const f2d_points &points, const f2d_params &params = {});

} // namespace mol
} // namespace cvc

#endif // CVC_MOL_F2D_H
