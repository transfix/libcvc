/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol::ses: a molecule's solvent-excluded surface as a distance field, TexMol's SkinRegion2
// with SphericalPatch (Blurmaps, SphericalPatchIntersections; docs/roadmap/
// TEXMOL-F2DOCK-ARISRV-ROADMAP.md §2.2, T1 part 2).
//
//   cvc::mol::ses_params p;                    // a 1.4 Å probe on a 64^3 grid
//   cvc::volume field = cvc::mol::ses(app, m, p);
//   // its isosurface at p.probe_radius is the solvent-excluded (molecular) surface
//
// Each grid point holds:
//   - -probe_radius outside the solvent-accessible surface (SAS: each atom's sphere grown by the
//     probe);
//   - 10 probe_radius inside an atom's own sphere;
//   - between, its distance to the SAS, at most 10 probe_radius.
// A probe rolled over the atoms comes no nearer the SAS than its own radius, so the SES is where
// that distance is probe_radius. The distance is looked for in the SAS's boundary cells within a
// probe radius (and a cell) of the point: in a cell one sphere crosses, to that sphere's patch in
// the cell, exactly; in a cell more cross, to the nearest centre of the cell's subcells
// (2^(depth-1) a side) the SAS crosses, as TexMol did.
//
// The radii are the atoms' (`molecule_read_params::radii` chose them) plus enlarged_radius. The
// grid's box is TexMol's: the atoms' centres padded by 4 (r + floor(2 probe_radius + 1)), r the
// largest radius, or `box`; `dims` gives its points.
//
// TexMol's SphericalPatch slipped four ways: it tested a cell's two y faces twice and never its z
// faces; it took a point as a sphere's centre when their x alone agreed; it dropped an edge's
// second crossing with the sphere when the first lay outside the cell; and over the centre of a
// face's circle it divided by zero, and the NaN point passed as inside the face. texmol_quirks
// keeps all four (tools/texmol-goldens' A/B is bit for bit with it); by default none, so a point's
// distance is never larger than TexMol's but where its x was a centre's (1GRL at 48^3: 151 points
// nearer the SAS, none further).
//
// COLOUR (`color_by`, a view colour scheme, or one colour an atom): a point between the surfaces
// takes the colour of the first atom crossing the boundary cell its distance came from; the rest
// stay black (TexMol's withColor).
//
// ses_stepper does it a slice at a time: phases "checking" (the parameters and the box, an atom a
// unit), "classifying" (each atom's spheres on the grid), "boundary" (the cells the SAS and the
// atoms' own spheres cross, a cell a unit), "spheres" (which atoms cross each boundary cell),
// "subdividing" (each boundary cell's subcells) and "distances" (a grid point a unit). A step may
// run past its budget by the one atom, cell or point it is on. No statics, no globals.

#ifndef CVC_MOL_SES_H
#define CVC_MOL_SES_H

#include <cstddef>
#include <cvc/core/param_table.h>
#include <cvc/core/result_job.h>
#include <cvc/mol/blur.h>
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

struct ses_params {
  double probe_radius = 1.4;            // Å, a water molecule's
  std::vector<int> dims = {64, 64, 64}; // the grid's points along x, y and z
  int depth = 3;                        // a boundary cell's subcells: 2^(depth-1) a side
  double enlarged_radius = 0.0;         // added to every atom's radius (TexMol's)
  std::vector<double> box;              // the grid's box, min x y z then max x y z
  std::string color_by;                 // a color_scheme (view.h); empty for no colour
  bool texmol_quirks = false;           // SphericalPatch's four slips, as TexMol had them
};

} // namespace mol

#ifndef SWIG
template <> struct param_table<mol::ses_params> : param_fields<mol::ses_params> {
  using P = mol::ses_params;
  static constexpr double none = std::numeric_limits<double>::quiet_NaN();
  static constexpr auto fields = std::tuple{
      field("probe_radius", &P::probe_radius, unit("Å"), range(0.0, none),
            doc("the probe's radius: the SES is where it can't reach")),
      field("dims", &P::dims, range(2, none), doc("the grid's points along x, y and z")),
      field("depth", &P::depth, range(1, 8), doc("a boundary cell's subcells: 2^(depth-1) a side")),
      field("enlarged_radius", &P::enlarged_radius, unit("Å"), range(0.0, none),
            doc("added to every atom's radius")),
      field("box", &P::box, unit("Å"),
            doc("the grid's box, min x y z then max x y z, instead of TexMol's padded bounds")),
      field("color_by", &P::color_by,
            doc("colour the field by the atom its distance came from: element, chain, residue, "
                "b_factor or structure; empty for no colour")),
      field("texmol_quirks", &P::texmol_quirks,
            doc("test a cell's y faces twice and its z faces never, as TexMol's SphericalPatch "
                "did")),
  };
  static void check(const P &p, std::vector<std::string> &problems) {
    if (!(p.probe_radius > 0))
      problems.push_back("probe_radius: must be positive");
    if (p.dims.size() != 3)
      problems.push_back("dims: " + std::to_string(p.dims.size()) + " values, not three (x, y, z)");
    for (int d : p.dims)
      if (d < 2) {
        problems.push_back("dims: each must be at least 2");
        break;
      }
    if (p.depth < 1 || p.depth > 8)
      problems.push_back("depth: must lie between 1 and 8");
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

// What a grid point is, by where it lies (TexMol's region codes).
enum class ses_region : unsigned char {
  exterior = 0,      // outside the SAS
  sas_surface = 50,  // on a cell the SAS crosses (and nearer it than the probe radius)
  sas_volume = 100,  // inside the SAS, not yet placed
  ses_volume = 175,  // inside the SES: further than the probe radius from the SAS
  vdw_surface = 200, // on a cell an atom's own sphere crosses
  vdw_volume = 250,  // inside an atom's own sphere
};

// A molecule's SES distance field, a slice at a time. Failures (parameters that aren't valid, a
// molecule with no atoms, colours that don't match the atoms) are std::invalid_argument from
// step(), rethrown by later steps and take(). cancel() is the one thread-safe member. It may move
// between threads between steps. Constructing one copies the atoms' positions, radii and colours.
class ses_stepper {
public:
  ses_stepper(app &ctx, const molecule &m, ses_params params = {}, std::vector<rgb8> colors = {});
  ~ses_stepper();
  ses_stepper(ses_stepper &&) noexcept;
  ses_stepper &operator=(ses_stepper &&) noexcept;

  bool step(std::size_t budget); // true once done; budget 0 runs to the end
  bool done() const;
  // "checking", "classifying", "boundary", "spheres", "subdividing", "distances", "done",
  // "failed" or "cancelled"
  const char *phase() const;
  double progress() const; // in [0, 1], monotone; 1 once done
  std::string status() const;
  void cancel();
  volume take(); // once done: the field (float), its box the grid's; moved out, call it once
  // Once done, with colour: the colour channels (UChar volumes); moved out, call it once.
  blur_colors take_colors();
  // Once done (before take): each grid point's region (a ses_region, UChar). Call it once.
  volume take_regions();

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

// The field at once: ses_stepper run to the end.
volume ses(app &ctx, const molecule &m, const ses_params &params = {});

std::unique_ptr<result_job<volume>> ses_job(app &ctx, const molecule &m,
                                            const ses_params &params = {});

// The SES distance from a point to the part of a sphere inside a box (TexMol's
// SphericalPatch::getClosestDist): the distance to the sphere where the point's nearest point on
// it lies in the box, else to the nearest point of the sphere's circles on the box's faces or of
// its crossings with the box's edges; -1 when the sphere meets the box nowhere so. `quirks` as
// ses_params::texmol_quirks. Exposed for tests.
double sphere_patch_distance(double r, const double c[3], const double point[3],
                             const double bmin[3], const double bmax[3], bool quirks = false);

} // namespace mol
} // namespace cvc

#endif // CVC_MOL_SES_H
