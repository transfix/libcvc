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

// cvc::mol::surface: a molecule's surface, the isosurface of one of its fields, with the area it
// has and the volume it encloses (docs/roadmap/TEXMOL-F2DOCK-ARISRV-ROADMAP.md §2.2, T1 part 2).
//
//   cvc::volume field = cvc::mol::ses(app, m, {});         // the SES field (cvc/mol/ses.h)
//   cvc::mol::molecular_surface s = cvc::mol::surface(field, {});   // isovalue 1.4, the probe's
//   // s.mesh: the triangles; s.area in Å², s.volume in Å³
//
// The field is any volume whose inside is where it is at least the isovalue: an SES field
// (cvc::mol::ses), whose surface is at its probe radius, so surface_params::isovalue defaults to a
// water probe's 1.4 Å; or a blur (cvc::mol::blur), whose surface at isovalue 1 is an atom's own
// sphere. TexMol's molecular surface was the first: SkinRegion2's field contoured at the probe
// radius (MolecularSurface::getMolecularSurface).
//
// THE MESH is mesher_stepper::iso's (LBIE's dual contouring, cvc/utility/algorithm.h), in the
// field's world coordinates, its triangles turned to wind counter-clockwise seen from outside (so
// their normals, and the vertex normals, point out of the molecule). It needs a CVC_ENABLE_MESHER
// build; where there is none (the lean build, the port tests' wasm lanes), surface_params::mesh
// true fails and false measures the surface without one. LBIE resamples a field whose points are
// not 2^n + 1 a side (tens of ms at 65^3), so a field of 65, 129 or 257 points a side meshes
// fastest.
//
// THE AREA AND THE VOLUME are the contour spectrum's at the isovalue
// (cvc/volume/contour_spectrum.h, on every build): the area of the field's piecewise-linear
// isosurface over each cell's five tetrahedra, and the volume where the field is at least the
// isovalue, both in the field's world units. They are the field's, not the mesh's, so they are the
// same with and without one. TexMol's AreaVolume measured the same but swapped two of its
// tetrahedra's corner values, and gave 0 for every area.
//
// surface_stepper does it a slice at a time: phases "checking" (the parameters and the field, one
// unit), "meshing" (mesher_stepper's units: a voxel, an octree cell, ...), "orienting" (a triangle
// a unit, twice over) and "measuring" (contour_spectrum_builder's, about a voxel's scan each). A
// step may run past its budget by the one bounded piece it is on. No statics, no globals.

#ifndef CVC_MOL_SURFACE_H
#define CVC_MOL_SURFACE_H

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
namespace mol {

struct surface_params {
  double isovalue = 1.4; // the field's value on the surface: an SES's probe radius, a blur's 1
  bool mesh = true;      // extract the isosurface (a CVC_ENABLE_MESHER build); false: measure
};

} // namespace mol

#ifndef SWIG
template <> struct param_table<mol::surface_params> : param_fields<mol::surface_params> {
  using P = mol::surface_params;
  static constexpr auto fields = std::tuple{
      field("isovalue", &P::isovalue,
            doc("the field's value on the surface: an SES field's probe radius (1.4 Å for "
                "water), a blur's 1")),
      field("mesh", &P::mesh,
            doc("extract the isosurface's triangles (a build with isosurfacing); off, only its "
                "area and enclosed volume")),
  };
  static void check(const P &p, std::vector<std::string> &problems) {
    if (!std::isfinite(p.isovalue))
      problems.push_back("isovalue: must be a finite number");
  }
};
#endif // SWIG

namespace mol {

// A molecule's surface: its triangles (none with surface_params::mesh false), the isovalue they
// lie at, and the field's isosurface area and enclosed volume there.
struct molecular_surface {
  geometry mesh;
  double isovalue = 0.0;
  double area = 0.0;   // the isosurface's area, in the field's world units squared (Å²)
  double volume = 0.0; // the volume where the field is at least the isovalue (Å³)
};

// Whether this build can mesh a surface (CVC_ENABLE_MESHER).
bool surface_meshing_available();

// A field's surface, a slice at a time. Failures (parameters that aren't valid, a field with an
// axis of fewer than 2 points or that isn't a scalar type, meshing in a build without the mesher)
// are thrown from step() (std::invalid_argument, or std::runtime_error for the missing mesher and
// the mesher's and the spectrum's own errors), rethrown by later steps and take(). cancel() is the
// one thread-safe member; it may move between threads between steps. The field is held by a
// copy-on-write copy, so the caller's may go away.
class surface_stepper {
public:
  explicit surface_stepper(const volume &field, surface_params params = {});
  ~surface_stepper();
  surface_stepper(surface_stepper &&) noexcept;
  surface_stepper &operator=(surface_stepper &&) noexcept;
  bool step(std::size_t budget); // true once done; budget 0 runs to the end
  bool done() const;
  const char *phase() const;
  double progress() const; // in [0, 1], monotone; 1 once done
  std::string status() const;
  void cancel();
  molecular_surface take(); // once done; moved out, call it once

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

// The surface at once: surface_stepper run to the end.
molecular_surface surface(const volume &field, const surface_params &params = {});
std::unique_ptr<result_job<molecular_surface>> surface_job(const volume &field,
                                                           const surface_params &params = {});

} // namespace mol
} // namespace cvc

#endif // CVC_MOL_SURFACE_H
