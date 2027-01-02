/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol::surface_function: a number at every point of a molecular surface, and the colours for
// it -- TexMol's Curvatures and its ColorSurfaceByFunction (the roadmap's T6), which were two
// libraries for one job: the surface's own geometry says nothing about the molecule under it, so
// both read the atoms again at each surface point.
//
//   cvc::mol::molecule m = cvc::mol::read_molecule(app, "1grl.pqr");
//   auto surface = std::make_shared<cvc::geometry>(cvc::mol::surface(app, m));
//   cvc::mol::surface_function_params p;
//   p.value = cvc::mol::surface_value::charge_density; // q exp(B(r^2/R^2 - 1)) summed
//   p.colormap = "jet";                                // as TexMol's coloured surfaces read
//   cvc::mol::surface_function_result r = cvc::mol::surface_function(app, m, surface, p);
//   // r.surface carries a colour per vertex; r.values the numbers behind them
//
// THE VALUES (`value`), each from the molecule's Gaussians -- the same blobs cvc::mol::blur splats,
// phi(x) = sum_i w_i exp(B (|x - c_i|^2 / R_i^2 - 1)), B the blobbiness:
//   - charge_density: phi with w_i the atom's charge (TexMol's ColorSurfaceByCharge mode 0). A PQR
//     file's charges, or the residue-atom table's for a PDB file, as cvc::mol::blur_weight gives
//     them.
//   - charge_average: the mean charge of the atoms within `distance` (its mode 1) -- no Gaussian at
//     all, and no weighting by how near the atom is.
//   - mean_curvature (H), gaussian_curvature (K), k1 and k2: the surface's curvature where it is
//     phi's level set, from phi's first and second derivatives at the point (Curvature.cpp):
//       H = (phi_x^2 (phi_yy + phi_zz) + ... - 2 phi_x phi_y phi_xy - ...) / (2 |grad phi|^3)
//       K = (phi_z^2 (phi_xx phi_yy - phi_xy^2) + ... ) / |grad phi|^4
//       k1 = H - sqrt(max(H^2 - K, 0)), k2 = H + sqrt(...)
//     A point no atom reaches, or where grad phi vanishes, has no curvature: its value is 0 and
//     `flat` counts it, as TexMol left those points at 0.
//
// THE CURVATURES' SIGN is the gradient's, and is TexMol's: the normal is grad phi / |grad phi|, and
// phi falls away from an atom (B is negative), so that normal points INTO the molecule. A ball of
// radius R therefore has H = k1 = k2 = -1/R, not +1/R, and K = +1/R^2, a product of two. Outside a
// convex surface H is negative, and it is where a surface turns into a cleft that it rises. The
// port keeps the legacy's sign rather than flipping it, so that a number here is the number TexMol
// printed; `range` or a reversed colormap is how a picture is turned the other way up.
//
// This is not cvc::mesh_ops::compute_curvature, which fits a quadric to the mesh around each vertex
// (igl::principal_curvature) and so measures the triangles. These numbers come from the molecule,
// and a coarse mesh of it gives the same curvature as a fine one. Where the mesh is the Gaussians'
// own level set the two agree to the mesh's resolution; where it is a solvent-excluded or skin
// surface they are different surfaces' curvature and will not agree.
//
// THE COLOURS (`colormap`, empty for none): cvc::colormap_rgb (cvc/geometry/mesh_ops.h) over
// [lo, hi], which is
// `range` when given, the 2nd and 98th percentiles with `robust` (curvature has outliers where the
// surface pinches), and otherwise the values' own min and max -- what TexMol's colorify did, which
// tracked its min and max and rescaled to them. `normals` also writes grad phi / |grad phi| at each
// point into the surface's normals, and `curvatures` writes (k1, k2) into its curvature channel,
// whatever `value` asked for -- they are the level set's own, not the value's, so a charge value
// gets them too, over the neighbourhood that value works on (see THE REACH). A point no atom
// reaches has no level set and no normal, and keeps the normal the surface came with.
//
// THE REACH: for a curvature, an atom is summed at the points its blob reaches,
// R sqrt(1 + ln(cutoff) / B), as cvc::mol::blur does; for either charge value it is `distance`
// instead, which is what TexMol cut its density and its average at. TexMol summed an atom
// wherever its blob was above 1e-20 -- 9 Å for a 2 Å atom at the default blobbiness, against this
// cutoff's 4 Å -- inside a bucket grid 27 Å wide, whose truncation its 1e-20 floor therefore never
// reached. So `cutoff` 1e-20 is TexMol's own arithmetic, atom for atom, and it is what
// tools/texmol-goldens compares against; the default, 1e-3, is blur's, which differs in the third
// digit of H and costs a tenth of the time. A port whose default is not the legacy's says so: this
// one's is not.
//
// surface_function_stepper does it a point at a time (VOLROVER plan §1.9): phases "checking" (the
// parameters, the molecule and the surface), "valuing" (a unit per point; the units are equal, each
// one point's sum over the atoms that reach it) and "colouring" (a unit per point). Everything here
// holds no state of its own: no statics, no globals.

#ifndef CVC_MOL_SURFACE_FUNCTION_H
#define CVC_MOL_SURFACE_FUNCTION_H

#include <cstddef>
#include <cvc/core/param_table.h>
#include <cvc/core/result_job.h>
#include <cvc/geometry/geometry.h>
#include <cvc/mol/molecule.h>
#include <limits>
#include <memory>
#include <string>
#include <tuple>
#include <vector>

namespace cvc {
class app;

namespace mol {

// What the number at each surface point is: see the top.
enum class surface_value {
  charge_density,
  charge_average,
  mean_curvature,
  gaussian_curvature,
  k1,
  k2
};
#ifndef SWIG
BOOST_DESCRIBE_ENUM(surface_value, charge_density, charge_average, mean_curvature,
                    gaussian_curvature, k1, k2)
#endif

struct surface_function_params {
  surface_value value = surface_value::charge_density;
  // B in exp(B (r^2 / R^2 - 1)); negative, and blur's own default (Grant and Pickup's).
  double blobbiness = -2.3442;
  double cutoff = 1e-3;      // an atom reaches the points where its blob has fallen to this
  double distance = 12.5;    // charge_average's reach, in Å (TexMol's distanceCutoff)
  std::string colormap;      // viridis, magma, plasma, inferno, turbo, jet, parula, gray; "" none
  std::vector<double> range; // [lo, hi] for the colours, instead of the values' own bounds
  bool robust = false;       // colour from the 2nd to the 98th percentile, not the bounds
  bool normals = false;      // also write grad phi / |grad phi| into the surface's normals
  bool curvatures = false;   // also write (k1, k2) into the surface's curvature channel
};

} // namespace mol

#ifndef SWIG
template <>
struct param_table<mol::surface_function_params> : param_fields<mol::surface_function_params> {
  using P = mol::surface_function_params;
  static constexpr double none = std::numeric_limits<double>::quiet_NaN();
  static constexpr auto fields = std::tuple{
      field("value", &P::value,
            doc("the number at each point: charge_density, charge_average, mean_curvature, "
                "gaussian_curvature, k1 or k2")),
      field("blobbiness", &P::blobbiness, range(none, 0.0),
            doc("B in exp(B (r^2/R^2 - 1)), negative; nearer 0 blurs more (blur's own)")),
      field("cutoff", &P::cutoff, range(0.0, 1.0),
            doc("a curvature sums an atom out to where its blob has fallen to this; TexMol's was "
                "1e-20, which reaches much further for no change a float can hold")),
      field("distance", &P::distance, unit("Å"), range(0.0, none),
            doc("how far either charge value looks for atoms (TexMol's distanceCutoff, which cut "
                "its density as well as its average); the curvatures use cutoff instead")),
      field("colormap", &P::colormap,
            doc("colour the surface by the values: viridis, magma, plasma, inferno, turbo, jet, "
                "parula or gray; empty for no colours")),
      field("range", &P::range,
            doc("the colours' low and high value, instead of the values' own bounds")),
      field("robust", &P::robust,
            doc("colour from the 2nd to the 98th percentile, so outliers do not take the map")),
      field("normals", &P::normals,
            doc("also write the molecule's own normals (grad phi, normalised) onto the surface")),
      field("curvatures", &P::curvatures,
            doc("also write (k1, k2) into the surface's curvature channel")),
  };
  static void check(const P &p, std::vector<std::string> &problems) {
    if (!(p.blobbiness < 0))
      problems.push_back("blobbiness: must be negative");
    if (!(p.cutoff > 0 && p.cutoff < 1))
      problems.push_back("cutoff: must lie between 0 and 1");
    if (!(p.distance > 0))
      problems.push_back("distance: must be positive");
    if (!p.range.empty() && p.range.size() != 2)
      problems.push_back("range: " + std::to_string(p.range.size()) +
                         " values, not two (low, high)");
    if (p.range.size() == 2 && !(p.range[0] < p.range[1]))
      problems.push_back("range: its high must exceed its low");
  }
};
#endif // SWIG

namespace mol {

// Whether this build can colour a surface: it needs nothing beyond cvc::mol itself, so always true.
// It is here for the shape every mol port has, and so a caller can ask before running.
bool surface_function_available();

struct surface_function_result {
  // The surface given, with the values on its scalar channel (geometry::functions()) and, where
  // the parameters asked, the colours, the normals and the curvatures.
  geometry surface;
  std::vector<double> values; // the number at each of its points, in its own order
  double min = 0, max = 0;    // the values' bounds (not the colours' range)
  double low = 0, high = 0;   // the value the colours' low and high end stand for
  std::size_t flat = 0;       // points no atom reached, or where grad phi vanished
};

// A surface's numbers, a point at a time. A failure (parameters that aren't valid, a molecule with
// no atoms, a surface with no points, an unknown colormap) is a std::invalid_argument thrown from
// step() and rethrown by later steps and take(). cancel() is the one thread-safe member: the next
// step ends the stepper with no result, and a step already running finishes its own points first
// (a step with budget 0 is the whole run, so an at-once call cannot be stopped). Not thread-safe
// otherwise, but it may move between threads between steps. Constructing one copies the atoms'
// positions, radii and weights, and keeps the surface alive through the shared pointer it is given.
class surface_function_stepper {
public:
  surface_function_stepper(app &ctx, const molecule &m, std::shared_ptr<const geometry> surface,
                           surface_function_params params = {});
  ~surface_function_stepper();
  surface_function_stepper(surface_function_stepper &&) noexcept;
  surface_function_stepper &operator=(surface_function_stepper &&) noexcept;

  bool step(std::size_t budget); // true once done; budget 0 runs to the end
  bool done() const;
  const char *phase() const; // "checking", "valuing", "colouring", "done", "failed" or "cancelled"
  double progress() const;   // in [0, 1], rising; 1 once done, 0 once cancelled or failed
  std::string status() const;
  void cancel();
  surface_function_result take(); // once done; moved out, call it once

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

// The numbers at once: surface_function_stepper run to the end.
surface_function_result surface_function(app &ctx, const molecule &m,
                                         std::shared_ptr<const geometry> surface,
                                         const surface_function_params &params = {});

std::unique_ptr<result_job<surface_function_result>>
surface_function_job(app &ctx, const molecule &m, std::shared_ptr<const geometry> surface,
                     const surface_function_params &params = {});

} // namespace mol
} // namespace cvc

#endif // CVC_MOL_SURFACE_FUNCTION_H
