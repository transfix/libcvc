/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// cvc::mol::pockets: a molecule's pockets by morphological closing of its surface, TexMol's Pocket
// rebuilt on cvc::sdf and cvc::iso (docs/roadmap/TEXMOL-F2DOCK-ARISRV-ROADMAP.md §2.2 and §8's T2,
// docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §6.2).
//
//   cvc::volume f = cvc::mol::ses(app, m, {});                      // cvc/mol/ses.h
//   cvc::mol::molecular_surface s = cvc::mol::surface(f, {});       // cvc/mol/surface.h
//   cvc::mol::pocket_result p = cvc::mol::pockets(app, s.mesh, {}); // the pockets
//   // p.mesh: their surfaces; p.field: what it is an isosurface of; p.volume: how much they hold
//
// A POCKET is what a closing adds: take the surface, grow it by `distance`, shrink it back by the
// same, and every cleft too narrow for a ball of that radius to back out of has been bridged. What
// the closing holds and the molecule does not is a pocket. On signed distance fields, with each
// field negative inside its own surface:
//   1. V1, the distance field of the surface, by cvc::sdf's SDF_V2;
//   2. the shell, V1's isosurface at `distance`: the surface grown by it (the dilation's edge);
//   3. V2, the shell's field, on V1's own grid, its sign taken from V1 (below);
//   4. the closed solid is V2 + distance <= 0 -- the dilation shrunk back -- and the pockets are
//      the part of it outside the molecule, so the field this returns is
//          pocket field = max(V2 + distance, -V1),
//      at most 0 exactly on the pockets: inside the closing, outside the molecule;
//   5. their surfaces, that field's isosurface at `isovalue` (0 is the pockets themselves).
// A closed surface with no cleft has no pockets and gives an empty mesh, which is the check worth
// knowing: the closing of a ball is that ball.
//
// The distance fields are cvc::sdf's SDF_V2 (cvc/utility/algorithm.h), which IS TexMol's
// DistanceTransform: libcvc carries that library (src/cvc/geometry/SDF/SignDistanceFunction_v2),
// so the step that does the arithmetic is one and the same code.
//
// V2'S SIGN comes from V1, not from the shell's triangles: the shell is V1's own level set, so a
// point is inside it exactly where V1 < distance, and |V2| is all the distance transform is asked
// for. TexMol signed V2 from the winding its contourer gave the shell, which is a dependence on the
// contourer that a clipped or self-touching shell breaks -- and the shell its contourer makes is
// wound the other way from the molecular surface, so the legacy's V2 is negative OUTSIDE the shell.
//
// WHAT TEXMOL COMPUTED IS NOT THIS CLOSING, and `texmol_quirks` keeps it. Pocket.cpp:76-86 takes
// min(V1, V2 - distance) and contours it at 1.5, with that V2, which works out as a different test
// of the same idea:
//       V1 >= 1.5   and   V2 >= distance + 1.5
// -- at least 1.5 Å outside the molecule, and at least distance + 1.5 Å inside the dilation's edge.
// Where a cleft is bridged the shell stands clear of the molecule and both hold, so it does find
// pockets; on a surface with no cleft at all the second can never hold, and its field's maximum is
// 0 (the goldens show it: a 25 Å ball gives no triangles at any distance, while two balls with a
// 4 Å gap give a surface in the gap). What it does not give is the closing itself: the 1.5 is a
// hard-coded margin in Å, so the pocket surfaces stand 1.5 Å off the molecule whatever `distance`
// is, and a pocket narrower than that is not reported at all. The default here is the closing, with
// no margin, which is the roadmap's own instruction for this port ("rewritten"); the legacy chain
// is kept whole under `texmol_quirks` -- its min, its raw V2, its 1.5, its whole Ångströms, its
// 256-level copies and its own contourer -- so tools/texmol-goldens can compare the two against
// TexMol's own numbers.
//
// THE WHOLE ÅNGSTRÖMS are the strangest of those. `f1 = minimum(f1, f2);` in Pocket.cpp is an
// integer minimum: `using namespace CVCUtility;` stands above it and the only minimum that header
// declares is `int minimum(int a, int b)` (Utility/utility.h:130), so both values are truncated
// towards zero and TexMol's pocket field holds nothing but whole numbers of Ångströms. Its 1.5 is
// therefore really "the field is 2 or more", and a pocket is reported where the clearance is 2 Å
// rather than 1.5. The field goldens are how this came to light: every voxel of all three cases is
// a whole number, 63 distinct values in one of them.
//
// THE GRID is cubic with `dims` points a side, over the surface's centre, `scale` times the
// surface's largest extent a side (TexMol's DistanceTransform scale factor, its default 2), or
// `box` where one is given. `scale` 2 does not by itself hold a closing: the dilation's edge stands
// `distance` out from the surface, and on a small molecule -- a ball of 3 Å closed at 4 Å -- that
// edge is past the faces of a box only twice its extent, which cuts the closing off and leaves
// whatever the faces make of it. So where no `box` is given, `scale` is a floor and the factor
// grows until the box holds 2.2 * 1.1 * distance past the surface:
//       const float DISTANCE = dist * 1.1;
//       if (max_ext * (factor[i] - 1) < 2.2 * DISTANCE) factor[i] = 1 + 2.2 * DISTANCE / max_ext;
// That is DistanceTransform's own rule, which TexMol's Pocket ran under (it hands the distance to
// the constructor), so it applies under `texmol_quirks` too and the A/B is on the legacy's grid: a
// 50 Å ball closed at 40 Å gets a box of 2.936 * 50 Å, and at 4 Å the floor wins and it gets
// 2 * 50 Å. An explicit `box` is always used as asked. Either way
// `clipped` reports a shell that reached the faces, where the closing is cut off and the result is
// not to be trusted (it is also where SDF_V2's own rule resamples the field), and `box` in the
// result is the grid the fields were really on.
//
// PARAMETERS, AND A DEFAULT THAT IS NOT TEXMOL'S. TexMol's GUI ran 129 points and a 40 Å distance
// ("god knows what this is", MainWindow.cpp:1772), its batch mode 65 points and a distance off the
// command line (molsurf's -pocket). A closing of 40 Å bridges everything but the largest clefts --
// on any ordinary protein it swallows the whole surface -- so `distance` here defaults to 4 Å,
// about two water probes, and `dims` to 65. That is a deliberate difference from TexMol: a
// document, a panel or a CLI run that says nothing gets 4 Å, not 40 Å, and what TexMol showed is
// `distance = 40, dims = {129, 129, 129}` (with `texmol_quirks` for its arithmetic), one parameter
// away and what tools/texmol-goldens compares against.
//
// TEXMOL'S QUANTISATION. The legacy contoured through SimpleVolumeDataIsocontourer, which copies a
// field to bytes first (getNormalizedUnsignedCharData: 256 levels over the field's own range) and
// scales the isovalue with it, so both of its contours ran on an 8-bit copy. That loses about
// `range / 255` of a distance in Å -- a tenth of an Å over a 30 Å range -- and moves the shell,
// hence V2 and the pockets. This port contours the fields themselves; `texmol_quirks` puts the
// quantisation back.
//
// pocket_stepper does it a slice at a time: phases "checking" (the parameters and the surface, one
// unit), "surface distances" and "shell distances" (sdf_stepper's units: a cell a triangle touches,
// a voxel), "shell" and "meshing" (mesher_stepper's: a voxel, an octree cell), "closing" (a grid
// point a unit), "orienting" (a triangle a unit, twice over) and "measuring"
// (contour_spectrum_builder's). A step may run past its budget by the one bounded piece it is on.
// No statics, no globals. It needs a build with both the distance fields and the isosurfacer
// (CVC_ENABLE_SDF and CVC_ENABLE_MESHER): pockets_available() says so, and without them a run
// throws rather than returning an empty surface. That leaves the browser out for now, where the
// mesher is off (the wasm lanes and arigl-web build with CVC_ENABLE_MESHER=OFF).

#ifndef CVC_MOL_POCKETS_H
#define CVC_MOL_POCKETS_H

#include <cmath>
#include <cstddef>
#include <cvc/core/param_table.h>
#include <cvc/core/result_job.h>
#include <cvc/geometry/geometry.h>
#include <cvc/volume/volume.h>
#include <limits>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace cvc {
class app;
namespace mol {

struct pocket_params {
  std::vector<int> dims = {65, 65, 65}; // the grid's points along x, y and z
  double distance = 4.0;                // Å: the closing's radius, the shell's level in V1
                                        // (TexMol's own was 40: see the note above)
  double isovalue = 0.0;                // the pocket field's value on their surfaces
  double scale = 2.0;                   // the grid's side over the surface's largest extent: a
                                        // floor, grown to hold the closing unless texmol_quirks
  std::vector<double> box;              // min x, y, z then max x, y, z; empty: from `scale`
  bool mesh = true;                     // extract the pockets' triangles; false: measure only
  bool texmol_quirks = false; // TexMol's chain: min(V1, V2 - distance) in whole Å at 1.5,
                              // contoured through 256-level copies of the fields
};

} // namespace mol

#ifndef SWIG
template <> struct param_table<mol::pocket_params> : param_fields<mol::pocket_params> {
  using P = mol::pocket_params;
  static constexpr double none = std::numeric_limits<double>::quiet_NaN();
  static constexpr auto fields = std::tuple{
      field("dims", &P::dims, range(2, none),
            doc("the grid's points along x, y and z (TexMol ran 65 and 129)")),
      field("distance", &P::distance, unit("Å"), range(0.0, none),
            doc("the closing's radius: every cleft too narrow for a ball of it to back out of "
                "becomes a pocket; TexMol's own default was 40 Å, which closes over a whole "
                "protein, so this port's is 4")),
      field("isovalue", &P::isovalue,
            doc("the pocket field's value on the surfaces drawn: 0 is the pockets themselves, "
                "more grows them")),
      field("scale", &P::scale, range(1.0, none),
            doc("the grid's side as a multiple of the surface's largest extent, about its "
                "centre: a floor, grown until the box holds the closing (2.2 * 1.1 * distance "
                "past the surface, which is TexMol's own rule); ignored where box is given")),
      field("box", &P::box,
            doc("the grid's box: min x, y, z then max x, y, z; empty, it comes from scale")),
      field("mesh", &P::mesh,
            doc("extract the pocket surfaces' triangles; off, only their area and the volume they "
                "hold (the shell is contoured either way, so both builds need the isosurfacer)")),
      field("texmol_quirks", &P::texmol_quirks,
            doc("TexMol's own chain, which is not this closing: min(V1, V2 - distance) in whole "
                "Ångströms (its minimum took ints), contoured at 1.5 through a 256-level copy of "
                "each field and its own contourer -- 2 Å of clearance from the molecule, since the "
                "whole numbers leave nothing between 1.5 and 2, and distance + 1.5 Å of depth")),
  };
  static void check(const P &p, std::vector<std::string> &problems) {
    if (p.dims.size() != 3)
      problems.push_back("dims: " + std::to_string(p.dims.size()) +
                         " values, not three (x, y and z)");
    for (int d : p.dims)
      if (d < 2) {
        problems.push_back("dims: each must be at least 2");
        break;
      }
    if (!(p.distance > 0) || !std::isfinite(p.distance))
      problems.push_back("distance: must be a positive number");
    if (!std::isfinite(p.isovalue))
      problems.push_back("isovalue: must be a finite number");
    if (!(p.scale >= 1.0) || !std::isfinite(p.scale))
      problems.push_back("scale: must be at least 1 (the surface's own extent)");
    if (!p.box.empty()) {
      if (p.box.size() != 6)
        problems.push_back("box: " + std::to_string(p.box.size()) +
                           " values, not six (min x, y, z then max x, y, z)");
      else
        for (int i = 0; i < 3; ++i)
          if (!(p.box[i] < p.box[i + 3]) || !std::isfinite(p.box[i]) ||
              !std::isfinite(p.box[i + 3])) {
            problems.push_back("box: each minimum must be a number below its maximum");
            break;
          }
    }
  }
};
#endif // SWIG

namespace mol {

// A molecule's pockets: their surfaces (none with pocket_params::mesh false), the field they are an
// isosurface of, the shell the closing went through, and what they measure.
struct pocket_result {
  geometry mesh; // the pockets' surfaces, facing out of them
  // cvc::volume, written out: `volume` alone would name this struct's own double member when the
  // class scope is complete, which the standard does not allow ([basic.scope.class]).
  cvc::volume field; // max(V2 + distance, -V1): at most 0 on the pockets
  geometry shell;    // the dilation's edge, V1's isosurface at `distance` (the middle step)
  double isovalue = 0.0;
  double area = 0.0;       // the field's isosurface area at the isovalue, in Å²
  double volume = 0.0;     // the volume the pockets hold (the field at most the isovalue), in Å³
  std::vector<double> box; // the grid the fields are on: min x, y, z then max x, y, z
  bool clipped = false;    // the shell reached the grid's faces: the closing was cut off there
};

// Whether this build can find pockets (CVC_ENABLE_SDF and CVC_ENABLE_MESHER).
bool pockets_available();

// The pockets of a molecular surface, a slice at a time. Failures (parameters that aren't valid, a
// surface with no triangles, a `distance` no point of the grid reaches, a build without the
// distance fields or the isosurfacer) are thrown from step() as std::invalid_argument or
// std::runtime_error, rethrown by later steps and take(). cancel() is the one thread-safe member:
// the next step ends the stepper, while the step running finishes (the fields, the isosurfacer and
// the spectrum each have their own budget, but the closing and the orienting take theirs whole), so
// an at-once call, which is one step of budget 0, cannot be stopped.
// The surface is shared, so the caller's may go away.
class pocket_stepper {
public:
  pocket_stepper(app &ctx, std::shared_ptr<const geometry> surface, pocket_params params = {});
  ~pocket_stepper();
  pocket_stepper(pocket_stepper &&) noexcept;
  pocket_stepper &operator=(pocket_stepper &&) noexcept;
  bool step(std::size_t budget); // true once done; budget 0 runs to the end
  bool done() const;
  const char *phase() const;
  double progress() const; // in [0, 1], rising; 1 once done, 0 once cancelled or failed
  std::string status() const;
  void cancel();
  pocket_result take(); // once done; moved out, call it once

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

// At once: the stepper run to the end.
pocket_result pockets(app &ctx, const geometry &surface, const pocket_params &params = {});
std::unique_ptr<result_job<pocket_result>>
pockets_job(app &ctx, std::shared_ptr<const geometry> surface, const pocket_params &params = {});

} // namespace mol
} // namespace cvc

#endif // CVC_MOL_POCKETS_H
