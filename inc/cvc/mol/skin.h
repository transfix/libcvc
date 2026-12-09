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

// cvc::mol skin points: the points that mark a receptor's skin in F2Dock's input, the points
// cvc::mol::make_f2d takes (cvc/mol/f2d.h), made in memory (docs/roadmap/
// TEXMOL-F2DOCK-ARISRV-ROADMAP.md §2.2, §3.2, T1 part 2). Two ways, TexMol's two:
//
//   cvc::mol::molecular_surface s = cvc::mol::surface(cvc::mol::ses(app, m, {}), {});
//   cvc::mol::f2d_points pts = cvc::mol::skin_points(m, s.mesh, {});   // SkinGenerator
//   cvc::mol::f2d_points grid = cvc::mol::populate_skin(m, {}).points; // AtomPopulator
//   cvc::mol::f2d_molecule f = cvc::mol::make_f2d(m, pts, {});         // the receptor's records
//
// Both give the molecule's atoms first, in its order, as I points at the positions TexMol held
// (floats), then the skin, as E points. TexMol took its group tree's first model, in the tree's
// order: a molecule of one model put in cvc::mol::flatten_atoms' order gives TexMol's points in
// TexMol's order.
//
// FROM A SURFACE (skin_points, TexMol's SkinGenerator, molsurf's -populateSASUsingMesh): each of
// the surface's vertices, in order, moved along its normal by probe_radius + band_width, is a skin
// point unless one already taken lies within clash_distance of it (the squared distance, at most
// the squared clash distance, as DPG's range query took it). The normals are the mesh's own
// (cvc::mol::surface's point out of the molecule), taken as they are, as TexMol took a file's; a
// mesh without them gets each vertex's triangles' area-weighted mean, made a unit vector (a vertex
// no triangle uses stays where it is). The defaults are what F2Dock's server ran: a 1.1 Å probe, a
// 0.6 Å floating band, skin points at least 1.1 Å apart. TexMol read the surface from a file, and
// its point grid lost points below -1000 Å; here there is no file and no such limit.
//
// FROM A GRID (populate_skin, TexMol's AtomPopulator): a grid of `dims` points over TexMol's box
// (the atoms' centres padded by 4 (r + floor(2 probe_radius + 1)), r the largest radius). A grid
// point is inside where an atom's sphere grown by probe_radius holds it (strictly), and a cell is
// on the boundary when some of its corners are inside and some are not. The boundary cells,
// shuffled, each become a skin point at the cell's centre unless one already taken lies within
// floor(probe_radius / spacing) cells of it along each axis. TexMol shuffled with rand() (cell c
// swapped with cell floor(u n), u = rand() / RAND_MAX, for c = 0 .. n-1); here u comes from
// std::mt19937 seeded with `seed` (its top 31 bits over 2^31 - 1), so a seed gives the same points
// everywhere, and TexMol's code given that generator for rand() gives them too
// (tools/texmol-goldens). TexMol counted the spheres over a grid point in a byte, which wraps at
// 256 (a probe of several Å inside a protein); here a point is inside however many hold it.
//
// The arithmetic is TexMol's, type for type: float positions, box and spacing, double distances.
//
// skin_stepper does it a slice at a time: phases "atoms" (an atom a unit), "normals" (a triangle,
// then a vertex, a unit; a mesh with normals skips it) and "placing" (a vertex a unit).
// populate_stepper: "checking" (the parameters and the box, an atom a unit), "interior" (an atom a
// unit), "cells" (a cell a unit), "shuffling" and "placing" (a boundary cell a unit each). No
// statics, no globals.

#ifndef CVC_MOL_SKIN_H
#define CVC_MOL_SKIN_H

#include <cmath>
#include <cstddef>
#include <cvc/core/param_table.h>
#include <cvc/core/result_job.h>
#include <cvc/geometry/geometry.h>
#include <cvc/mol/f2d.h>
#include <cvc/mol/molecule.h>
#include <limits>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace cvc {
namespace mol {

struct skin_params {
  double probe_radius = 1.1;   // Å: how far past the surface a skin point sits ...
  double band_width = 0.6;     // Å: ... and how much further (F2Dock's floating band)
  double clash_distance = 1.1; // Å: the least distance between two skin points
};

struct populate_params {
  double probe_radius = 1.4;            // Å, added to each atom's radius
  std::vector<int> dims = {64, 64, 64}; // the grid's points along x, y and z
  int seed = 1;                         // the shuffle's (TexMol's was rand()'s)
};

} // namespace mol

#ifndef SWIG
template <> struct param_table<mol::skin_params> : param_fields<mol::skin_params> {
  using P = mol::skin_params;
  static constexpr double none = std::numeric_limits<double>::quiet_NaN();
  static constexpr auto fields = std::tuple{
      field("probe_radius", &P::probe_radius, unit("Å"), range(0.0, none),
            doc("how far past the surface a skin point sits, before the band")),
      field("band_width", &P::band_width, unit("Å"), range(0.0, none),
            doc("the floating band: how much further out the skin points sit")),
      field("clash_distance", &P::clash_distance, unit("Å"), range(0.0, none),
            doc("the least distance between two skin points")),
  };
  static void check(const P &p, std::vector<std::string> &problems) {
    if (!(p.probe_radius >= 0) || !std::isfinite(p.probe_radius))
      problems.push_back("probe_radius: must be a number, not negative");
    if (!(p.band_width >= 0) || !std::isfinite(p.band_width))
      problems.push_back("band_width: must be a number, not negative");
    if (!(p.clash_distance > 0) || !std::isfinite(p.clash_distance))
      problems.push_back("clash_distance: must be a positive number");
  }
};

template <> struct param_table<mol::populate_params> : param_fields<mol::populate_params> {
  using P = mol::populate_params;
  static constexpr double none = std::numeric_limits<double>::quiet_NaN();
  static constexpr auto fields = std::tuple{
      field("probe_radius", &P::probe_radius, unit("Å"), range(0.0, none),
            doc("added to each atom's radius: the cells this surface crosses get the skin")),
      field("dims", &P::dims, doc("the grid's points along x, y and z")),
      field("seed", &P::seed, doc("the shuffle's seed: a seed gives the same points everywhere")),
  };
  static void check(const P &p, std::vector<std::string> &problems) {
    if (!(p.probe_radius > 0) || !std::isfinite(p.probe_radius))
      problems.push_back("probe_radius: must be a positive number");
    if (p.dims.size() != 3)
      problems.push_back("dims: " + std::to_string(p.dims.size()) +
                         " values, not three (x, y and z)");
    for (int d : p.dims)
      if (d < 2) {
        problems.push_back("dims: each must be at least 2");
        break;
      }
  }
};
#endif // SWIG

namespace mol {

// populate_skin's result: the points, and the grid it found them on.
struct populated_skin {
  f2d_points points;
  std::vector<int> dims;             // the grid's points along x, y and z
  std::vector<double> box;           // min x, y, z, then max x, y, z (floats, as TexMol held them)
  std::vector<std::size_t> boundary; // the boundary cells, ascending (cell x + y (nx-1) + ...)
  std::vector<std::size_t> skin;     // the cells that got a skin point, in the order they got it
};

// The skin from a surface, a slice at a time. Failures (parameters that aren't valid, a molecule
// with no atoms, normals that aren't one a vertex, a surface with vertices but neither normals nor
// faces, a face naming a vertex it hasn't, a vertex or normal that isn't finite) are thrown from
// step() as std::invalid_argument, rethrown by later steps and take(). cancel() is the one
// thread-safe member. The molecule and the surface are copied in.
class skin_stepper {
public:
  skin_stepper(const molecule &m, const geometry &surface, skin_params params = {});
  ~skin_stepper();
  skin_stepper(skin_stepper &&) noexcept;
  skin_stepper &operator=(skin_stepper &&) noexcept;
  bool step(std::size_t budget); // true once done; budget 0 runs to the end
  bool done() const;
  const char *phase() const;
  double progress() const; // in [0, 1], monotone; 1 once done
  std::string status() const;
  void cancel();
  f2d_points take(); // once done; moved out, call it once

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

// The skin from a grid, a slice at a time. Failures (parameters that aren't valid, a molecule with
// no atoms, a grid of more than 2^31 cells) are thrown as for skin_stepper.
class populate_stepper {
public:
  explicit populate_stepper(const molecule &m, populate_params params = {});
  ~populate_stepper();
  populate_stepper(populate_stepper &&) noexcept;
  populate_stepper &operator=(populate_stepper &&) noexcept;
  bool step(std::size_t budget);
  bool done() const;
  const char *phase() const;
  double progress() const;
  std::string status() const;
  void cancel();
  populated_skin take();

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

// At once: the steppers run to the end.
f2d_points skin_points(const molecule &m, const geometry &surface, const skin_params &params = {});
std::unique_ptr<result_job<f2d_points>> skin_points_job(const molecule &m, const geometry &surface,
                                                        const skin_params &params = {});
populated_skin populate_skin(const molecule &m, const populate_params &params = {});
std::unique_ptr<result_job<populated_skin>> populate_skin_job(const molecule &m,
                                                              const populate_params &params = {});

} // namespace mol
} // namespace cvc

#endif // CVC_MOL_SKIN_H
