/*
  Copyright 2008, 2026 The University of Texas at Austin

        Authors: Samrat Goswami <samrat@ices.utexas.edu> (Curation)
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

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

// cvc::surface_curation: a surface with all but its largest pockets and tunnels filled, ported
// from VolumeRover's Curation (Goswami and Bajaj, UT 2008; transfix/volrover src/Curation) per
// docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V2. VolumeRover2's Tools > Surface Curation.
// Its stages, the first three Tight Cocone's (cvc/geometry/tight_cocone.h) and PocketTunnel's
// (cvc/geometry/pocket_tunnel.h):
//   1. the 3D Delaunay triangulation of the surface's points (cvc::tet_complex, exact);
//   2. Tight Cocone: a watertight surface through the points, which splits the cells into inside
//      and outside;
//   3. S_max: from every maximum of the distance function (a cell that contains its own
//      circumcentre), the cells that flow into it; neighbouring clusters outside the surface are
//      merged when the facet between them is wide next to both their maxima (the merge ratio);
//   4. the mouths: a cluster outside the surface meets the cells that flow away to infinity in
//      patches of facets. None makes it a void, one a pocket, more a tunnel;
//   5. curation: the cells of every pocket but the largest `pockets`, and of every tunnel and void
//      but the largest `tunnels`, are moved inside (curate_tr);
//   6. the output: the facets between inside and outside cells, each facing out
//      (write_smax_to_geom).
//
// What changed from the legacy curate():
//   - the result is a new surface and the input is not changed; VolumeRover2's dialog stored the
//     result under the input's name by default, replacing it;
//   - the merge ratio is a double; the dialog passed it on as an int;
//   - the legacy curated at most 100 tunnels and voids and 100 pockets, and left the rest open;
//     here every one beyond the counts kept is filled;
//   - the surface's points are the input points it uses, in input order, and point_index says
//     which; the legacy wrote every point it triangulated, used or not;
//   - the Tight Cocone angles are parameters; the legacy used its constants, which are the
//     defaults;
//   - the legacy also oriented the mesh's triangles and computed its vertex normals, which nothing
//     after read, and kept a bounding box in a global that grew with every call and that nothing
//     read; neither is here;
//   - every feature is listed with its kind, mouths and volume, and whether it was kept, which
//     the legacy only printed;
//   - no CGAL (GPL), no statics, no stderr: degenerate cases are counted as warnings.
//
// Resumable (VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.9): surface_curation_stepper runs every stage as
// a phase, a unit at a time; surface_curation() is the stepper at budget 0, and
// surface_curation_job() its result_job. Needs libcvc built with Shewchuk's predicates
// (CVC_WITH_SHEWCHUK); without them every entry throws surface_curation_error.

#ifndef CVC_GEOMETRY_SURFACE_CURATION_H
#define CVC_GEOMETRY_SURFACE_CURATION_H

#include <array>
#include <cstddef>
#include <cvc/core/result_job.h>
#include <cvc/geometry/geometry.h>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace cvc {

class surface_curation_error : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

// The defaults are the legacy Curation.h's and VolumeRover2's dialog's (9999, 3 and 3), and the
// legacy Tight Cocone constants. Angles are in radians. A param_table
// (cvc/geometry/surface_curation_params.h) gives the state keys, the `cvc curate` flags, the DSL
// dict curation.compute takes and pycvc's keywords.
struct surface_curation_params {
  // Two neighbouring clusters outside the surface merge when, for each, the squared radius of its
  // maximum's ball over the squared circumradius of the facet between them is below this (the
  // legacy curate()'s `mr`, compared with squared radii as given). 9999 merges nearly every pair.
  double merge_ratio = 9999.0;
  // How many of the largest pockets, and of the largest tunnels and voids together, stay open.
  int pockets = 3;
  int tunnels = 3;
  // Tight Cocone.
  double cocone_phi = 3.14159265358979323846 / 8.0;      // half the cocone's opening angle
  double sharp_phi = 2.0 * 3.14159265358979323846 / 3.0; // the angle of sharp edges
  double flat_phi = 3.14159265358979323846 / 3.0;        // the flatness test's angle
  double flatness_ratio = 1.2 * 1.2;                     // the squared thinness factor
};

// A cluster of Delaunay cells outside Tight Cocone's surface: the stable manifolds of one or more
// maxima, merged.
enum class curation_feature_kind {
  void_,  // no mouth: a cavity the outside cannot reach
  pocket, // one mouth
  tunnel, // two or more mouths
};
const char *to_string(curation_feature_kind k);

struct curation_feature {
  curation_feature_kind kind = curation_feature_kind::void_;
  int mouths = 0;         // patches of facets where it meets cells flowing to infinity
  double volume = 0.0;    // its cells' total volume
  std::size_t cells = 0;  // its Delaunay cells
  std::size_t maxima = 0; // the maxima whose stable manifolds were merged into it
  bool kept = false;      // one of the largest `pockets` pockets or `tunnels` tunnels and voids;
                          // a feature not kept was filled
};

struct surface_curation_result {
  // Triangles: the curated surface, each counterclockwise seen from outside (its normal points out
  // of the inside cell). Its points are the input points it uses, in input order; no colours.
  geometry surface;
  // Per surface point: its index in the input points (the first, where the input repeats a point).
  std::vector<std::size_t> point_index;
  // Every cluster outside Tight Cocone's surface, the largest volume first (ties in the order of
  // their first cell).
  std::vector<curation_feature> features;
  int pockets = 0, tunnels = 0, voids = 0; // features of each kind
  int filled = 0;                          // features filled (not kept)
  std::size_t points = 0;                  // the input points
  std::size_t duplicates = 0;              // of them, repeats of an earlier point, merged
  std::size_t cells = 0;                   // the finite Delaunay cells
  std::size_t inside_cells = 0;            // of them, inside Tight Cocone's surface
  std::size_t filled_cells = 0;            // the outside cells curation moved inside
  std::vector<std::string> warnings;
};

// The curated surface through `points`. Throws surface_curation_error for fewer than four distinct
// points, points all in one plane, a coordinate that is not finite, invalid parameters, or a build
// without Shewchuk's predicates.
surface_curation_result surface_curation(const std::vector<std::array<double, 3>> &points,
                                         const surface_curation_params &params = {});
// The same for a surface mesh: only its points are read, as the legacy library used them.
surface_curation_result surface_curation(const geometry &surface,
                                         const surface_curation_params &params = {});

// surface_curation, a slice at a time (§1.9). Phases: the triangulation's ("checking",
// "ordering", "inserting", "compacting", "circumcentres"), then "building", "voronoi", "tight
// cocone", "maxima", "merging", "volumes", "sorting", "mouths", "curation" and "surface". A unit
// is one iteration of the loop running: a point, cell or facet visited, or one step of a walk
// (Tight Cocone's umbrella and boundary walks, a maximum's growth, a mouth's facets around an
// edge), each bounded by the local degree; 16 of the triangulation's own units. A failure is a
// surface_curation_error thrown from step() (and rethrown by later steps and take()). cancel() is
// the one thread-safe member: the step running (or the next) ends the stepper with no result; a
// result_job around it ends "cancelled". Not thread-safe otherwise, but it may move between
// threads between steps. Constructing one only stores its input.
struct surface_curation_stepper_access;
class surface_curation_stepper {
public:
  surface_curation_stepper(std::vector<std::array<double, 3>> points,
                           surface_curation_params params = {});
  surface_curation_stepper(const geometry &surface, surface_curation_params params = {});
  ~surface_curation_stepper();
  surface_curation_stepper(surface_curation_stepper &&) noexcept;
  surface_curation_stepper &operator=(surface_curation_stepper &&) noexcept;

  bool step(std::size_t budget); // true once done; budget 0 runs to the end
  bool done() const;
  const char *phase() const; // as listed above, "done", or "failed"
  double progress() const;   // in [0, 1], monotone; 1 once done
  std::string status() const;
  void cancel();
  surface_curation_result take(); // once done; moved out, so call it once

private:
  friend struct surface_curation_stepper_access; // libcvc's legacy A/B entry (internal)
  struct impl;
  std::unique_ptr<impl> _impl;
};

std::unique_ptr<result_job<surface_curation_result>>
surface_curation_job(std::vector<std::array<double, 3>> points,
                     surface_curation_params params = {});
std::unique_ptr<result_job<surface_curation_result>>
surface_curation_job(const geometry &surface, surface_curation_params params = {});

} // namespace cvc

#endif // CVC_GEOMETRY_SURFACE_CURATION_H
