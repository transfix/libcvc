/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol::blur: a molecule's Gaussian-blob density on a grid, TexMol's blur map (Blurmaps'
// GOABlur, docs/roadmap/TEXMOL-F2DOCK-ARISRV-ROADMAP.md §2.2, T1).
//
//   cvc::mol::molecule m = cvc::mol::read_molecule(app, "1grl.pdb");
//   cvc::mol::blur_params p;
//   p.resolution = 1.5;                       // Å between grid points
//   cvc::volume density = cvc::mol::blur(app, m, p);
//   // its isosurface at 1 lies near the atoms' van der Waals spheres; a blobbiness nearer 0
//   // smooths it toward a low-resolution map, where helices read as rods
//
// Each atom of radius R at c adds w exp(B (|x - c|^2 / R^2 - 1)) to every grid point x within its
// reach, R sqrt(1 + ln(cutoff) / B), where its blob has fallen to `cutoff`. B is the blobbiness,
// negative; at |x - c| = R an atom adds exactly w. The grid's box is the atoms' centres padded by
// `padding` times the largest radius, or `box`; its spacing comes from `resolution` (the grid then
// has extent / resolution + 3 points along each axis) or from `dims`.
//
// What w is, `function` says (TexMol's GroupOfAtoms::FUNCTIONS), each atom's by blur_weight:
//   - electron_density: 1, every atom alike (the default; TexMol's ELECTRON_DENSITY);
//   - atom_hydrophobicity: the atom's, 1 (hydrophobic) or -1, from the residue-atom table
//     (L. Kapcha and P. Rossky's); 0 for an atom the table hasn't, as TexMol gave one;
//   - residue_hydrophobicity: its residue's, a scaled log P (Black and Mould), from the same table;
//   - charge: the atom's charge (a PQR file's, or the table's for a PDB file). TexMol called it
//     ELECTROSTATIC_POTENTIAL, but it is a charge-weighted blob, not a Coulomb potential. Its reach
//     is 1 / (80 cutoff) Å for every atom (12.5 Å at the default cutoff), as TexMol's was.
//
// COLOUR (`color_by`, a view colour scheme: cvc/mol/view.h's atom_colors): each grid point also
// takes the colour of the atom whose blob gives it the most there, of those giving it more than 0
// (TexMol's withColor); a point no blob gives anything stays black. Colours given atom by atom
// (`colors`, one per atom) take the place of `color_by`. blur_stepper::take_colors and
// blur_with_colors give the three channels, each a UChar volume on the density's grid.
//
// It computes what GOABlur computed, in the same arithmetic: float positions, box and spacing,
// double kernels, float sums, atoms in order and each atom's points z, y, x. So with the defaults
// (a centre moved to its nearest grid point first, as GOABlur did) the volume is TexMol's to a
// float rounding: most voxels bit for bit, the rest within 1e-5 where TexMol summed the same atoms
// in its group tree's order (tools/texmol-goldens). snap_centres off keeps each centre where it is.
//
// blur_stepper does it a slice at a time (VOLROVER plan §1.9): phases "checking" (the parameters
// and the box, a unit per atom) and "splatting" (a unit per grid point an atom reaches; an atom
// whose weight is 0 is one unit). Each unit is one exp() or less. Everything here holds no state of
// its own: no statics, no globals.

#ifndef CVC_MOL_BLUR_H
#define CVC_MOL_BLUR_H

#include <cstddef>
#include <cvc/core/param_table.h>
#include <cvc/core/result_job.h>
#include <cvc/mol/molecule.h>
#include <cvc/mol/view.h>
#include <cvc/volume/volume.h>
#include <limits>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace cvc {
class app;

namespace mol {

// What each atom's blob carries: see the top.
enum class blur_function { electron_density, atom_hydrophobicity, residue_hydrophobicity, charge };
#ifndef SWIG
BOOST_DESCRIBE_ENUM(blur_function, electron_density, atom_hydrophobicity, residue_hydrophobicity,
                    charge)
#endif

struct blur_params {
  blur_function function = blur_function::electron_density;
  // B in exp(B (r^2 / R^2 - 1)); negative. TexMol's default, -2.3442, is Grant and Pickup's.
  double blobbiness = -2.3442;
  double resolution = 1.0;  // Å between grid points, unless `dims` gives the grid
  std::vector<int> dims;    // the grid's points along x, y, z, instead of `resolution`
  double padding = 4.0;     // the box: the atoms' centres, padded by this many largest radii
  double cutoff = 1e-3;     // an atom reaches the grid points where it has fallen to this
  bool snap_centres = true; // move each atom's centre to its nearest grid point (GOABlur's way)
  std::vector<double> box;  // the grid's box, min x y z then max x y z, instead of `padding`'s
  std::string color_by;     // a color_scheme (view.h) to colour the grid by; empty for none
};

} // namespace mol

#ifndef SWIG
template <> struct param_table<mol::blur_params> : param_fields<mol::blur_params> {
  using P = mol::blur_params;
  static constexpr double none = std::numeric_limits<double>::quiet_NaN();
  static constexpr auto fields = std::tuple{
      field("function", &P::function,
            doc("what each atom's blob carries: electron_density (1), atom_hydrophobicity, "
                "residue_hydrophobicity (the residue-atom table's), or charge")),
      field("blobbiness", &P::blobbiness, range(none, 0.0),
            doc("B in exp(B (r^2/R^2 - 1)), negative; nearer 0 blurs more")),
      field("resolution", &P::resolution, unit("Å"), range(0.0, none),
            doc("the spacing of the grid's points, unless dims gives the grid")),
      field("dims", &P::dims, range(2, none),
            doc("the grid's points along x, y and z, instead of resolution")),
      field("padding", &P::padding, range(0.0, none),
            doc("the box: the atoms' centres padded by this many of the largest radius")),
      field("cutoff", &P::cutoff, range(0.0, 1.0),
            doc("an atom reaches the grid points where its blob has fallen to this")),
      field("snap_centres", &P::snap_centres,
            doc("move each atom's centre to its nearest grid point first, as TexMol did")),
      field("box", &P::box, unit("Å"),
            doc("the grid's box, min x y z then max x y z, instead of the atoms' padded bounds")),
      field("color_by", &P::color_by,
            doc("colour the grid by the atom giving each point the most: element, chain, "
                "residue, b_factor or structure; empty for no colour")),
  };
  static void check(const P &p, std::vector<std::string> &problems) {
    if (!(p.blobbiness < 0))
      problems.push_back("blobbiness: must be negative");
    if (p.dims.empty() && !(p.resolution > 0))
      problems.push_back("resolution: must be positive");
    if (!p.dims.empty() && p.dims.size() != 3)
      problems.push_back("dims: " + std::to_string(p.dims.size()) + " values, not three (x, y, z)");
    if (!(p.cutoff > 0 && p.cutoff < 1))
      problems.push_back("cutoff: must lie between 0 and 1");
    if (!p.box.empty() && p.box.size() != 6)
      problems.push_back("box: " + std::to_string(p.box.size()) +
                         " values, not six (min x y z, max x y z)");
    if (p.box.size() == 6)
      for (std::size_t a = 0; a < 3; ++a)
        if (!(p.box[a] < p.box[a + 3]))
          problems.push_back(std::string("box: its max ") + "xyz"[a] + " must exceed its min");
    mol::color_scheme scheme{};
    if (!p.color_by.empty() && !param_detail::enum_from_name(std::string_view(p.color_by), scheme))
      problems.push_back("color_by: '" + p.color_by +
                         "' is not element, chain, residue, b_factor or structure");
  }
};
#endif // SWIG

namespace mol {

// The weight w an atom's blob carries under `f` (see the top). The hydrophobicities are the
// residue-atom table's (atom::table_row; 0 for an atom with no row, as TexMol gave one), as floats,
// and a charge is taken as a float, as TexMol held them. The one place blur reads the table.
double blur_weight(const atom &a, blur_function f);

// The colour channels of a coloured density (`color_by`): UChar volumes on the density's grid.
struct blur_colors {
  volume red, green, blue;
};

// A molecule's density, a slice at a time. A failure (parameters that aren't valid, a molecule with
// no atoms, a grid too large to allocate) is a std::invalid_argument or std::bad_alloc thrown from
// step() and rethrown by later steps and take(). cancel() is the one thread-safe member: the step
// running (or the next) ends the stepper with no result. Not thread-safe otherwise, but it may move
// between threads between steps. Constructing one copies the atoms' positions, radii, weights and
// colours. `colors`, when not empty, is each atom's colour (one per atom: else step() throws
// std::invalid_argument), in place of `color_by`.
class blur_stepper {
public:
  blur_stepper(app &ctx, const molecule &m, blur_params params = {}, std::vector<rgb8> colors = {});
  ~blur_stepper();
  blur_stepper(blur_stepper &&) noexcept;
  blur_stepper &operator=(blur_stepper &&) noexcept;

  bool step(std::size_t budget); // true once done; budget 0 runs to the end
  bool done() const;
  const char *phase() const; // "checking", "splatting", "done", "failed" or "cancelled"
  double progress() const;   // in [0, 1], monotone; 1 once done
  std::string status() const;
  void cancel();
  volume take(); // once done: the density (float), its box the grid's; moved out, call it once
  // Once done, with `color_by` or `colors`: the colour channels; moved out, call it once. Throws
  // std::logic_error without either, or before done.
  blur_colors take_colors();

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

// The density at once: blur_stepper run to the end.
volume blur(app &ctx, const molecule &m, const blur_params &params = {});

std::unique_ptr<result_job<volume>> blur_job(app &ctx, const molecule &m,
                                             const blur_params &params = {});

// The density and its colours at once: by `color_by`, or by `colors` (one per atom) when given.
// With neither, std::invalid_argument.
struct colored_density {
  volume density;
  blur_colors colors;
};
colored_density blur_with_colors(app &ctx, const molecule &m, const blur_params &params,
                                 const std::vector<rgb8> &colors = {});

std::unique_ptr<result_job<colored_density>>
blur_with_colors_job(app &ctx, const molecule &m, const blur_params &params,
                     const std::vector<rgb8> &colors = {});

} // namespace mol
} // namespace cvc

#endif // CVC_MOL_BLUR_H
