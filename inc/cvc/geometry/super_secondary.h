/*
  Copyright 2002-2008, 2026 The University of Texas at Austin

        Authors: Samrat Goswami <samrat@ices.utexas.edu> (SuperSecondaryStructures)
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

// cvc::super_secondary_structures: a shape's inside split into segments, the stable manifolds of
// the distance function's maxima inside its surface, merged where they meet wide, the largest
// first. Ported from VolumeRover's SuperSecondaryStructures (Goswami and Bajaj, UT 2002-2008;
// transfix/volrover src/SuperSecondaryStructures) per docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md
// §2.4, V3. VolumeRover2's Tools > SuperSecondary Structures. On a protein's surface the segments
// are its super-secondary structures: helices, sheets and the motifs they make.
//
// Licence: two of the library's files carry UT's LGPL-2.1 header (rcocone.cpp and
// supersecondary_structures.h) and 22 carry none. Joe ruled on 2026-11-28 that those are LGPL-2.1
// like the rest of the UT CVC code in the repository ("Yes, all of them", to the roadmap's §9
// item 3, after his 2026-11-21 ruling on SecondaryStructures).
//
// Its stages, the first three Tight Cocone's (cvc/geometry/tight_cocone.h):
//   1. optionally, Robust Cocone: keep the points that lie on a smooth surface (a noisy sample);
//   2. the 3D Delaunay triangulation of the points (cvc::tet_complex, exact);
//   3. Tight Cocone: a watertight surface through the points, which splits the cells into inside
//      and outside;
//   4. S_max: from every maximum of the distance function inside the surface (a cell that contains
//      its own circumcentre), the largest first, the inside cells that flow into it, up to the
//      surface; two neighbouring segments merge when the facet between them is wide next to both
//      their maxima (the merge ratio);
//   5. the output: the watertight surface, and each of the largest `segments` segments as its
//      boundary facets.
//
// What changed from the legacy surfaceReconstruction():
//   - the segments and the surface come back as geometries; the legacy wrote <prefix>.surf and
//     <prefix>_NN_seg.off and .rawc files to the current directory, and returned nothing;
//   - the Tight Cocone parameters are used: the legacy read flatness_ratio, cocone_phi and flat_phi
//     and then called tcocone with its constants, which are the defaults here;
//   - a segment's facets face out of it, by an exact orientation test; the legacy wrote them in
//     their first cell's order, facing either way;
//   - a segment's colour is the same from run to run; the legacy seeded rand() with the segment's
//     cell id, so it changed with the platform's rand();
//   - at most 100 segments were written; here any number;
//   - Robust Cocone runs after the cells' Voronoi vertices are computed, as TightCocone runs it;
//     the legacy ran it before (supersecondary_structures.cpp:273, the vertices at 315), so it
//     measured its big balls from unset points and kept other points;
//   - Robust Cocone keeping fewer than four points is an error; the legacy carried on with the
//     triangulation of every point when it kept none;
//   - no CGAL (GPL), no statics, no stderr: degenerate cases are counted as warnings.
//
// Resumable (VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.9): super_secondary_stepper runs every stage as
// a phase, a unit at a time; super_secondary_structures() is the stepper at budget 0, and
// super_secondary_job() its result_job. Needs libcvc built with Shewchuk's predicates
// (CVC_WITH_SHEWCHUK); without them every entry throws super_secondary_error.

#ifndef CVC_GEOMETRY_SUPER_SECONDARY_H
#define CVC_GEOMETRY_SUPER_SECONDARY_H

#include <array>
#include <cstddef>
#include <cvc/core/result_job.h>
#include <cvc/geometry/geometry.h>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace cvc {

class super_secondary_error : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

// The Robust Cocone and Tight Cocone fields have tight_cocone_params' names and defaults (the
// legacy Parameters' and constants). The segmentation fields' defaults, a merge ratio of 1.2 and
// 10 segments, are VolumeRover2's SuperSecondary Structures dialog's
// (src/VolumeRover2/SuperSecondaryStructuresDialog.cpp:55-56), by Joe's decision of 2026-12-07:
// the legacy Parameters' merge ratio of 0.3 * 0.3, squared again, merged no segments, so the
// library's own defaults are not used. Angles are in radians. A param_table
// (cvc/geometry/super_secondary_params.h) gives the state keys, the `cvc supersecondary` flags,
// the DSL dict super-secondary.compute takes and pycvc's keywords.
struct super_secondary_params {
  // Robust Cocone, the pre-filter for noisy samples.
  bool robust = false;
  double big_ball_ratio = 1.0 / 16.0; // a ball is big above this times its corners' (nnd)^2
  double theta_if = 5.0 * 3.14159265358979323846 / 180.0;  // deep with the infinite ball
  double theta_ff = 10.0 * 3.14159265358979323846 / 180.0; // deep between finite balls
  // Tight Cocone.
  double cocone_phi = 3.14159265358979323846 / 8.0;      // half the cocone's opening angle
  double sharp_phi = 2.0 * 3.14159265358979323846 / 3.0; // the angle of sharp edges
  double flat_phi = 3.14159265358979323846 / 3.0;        // the flatness test's angle
  double flatness_ratio = 1.2 * 1.2;                     // the squared thinness factor
  // Two neighbouring segments merge when, for each, the radius of its maximum's ball over the
  // circumradius of the facet between them is below this (the legacy Parameters' merge_ratio,
  // squared before the squared radii are compared, as surfaceReconstruction squared it).
  double merge_ratio = 1.2;
  // How many of the largest segments come back as geometries (the legacy seg_number). Every
  // segment is listed either way.
  int segments = 10;
};

// A segment: the inside cells that flow into one or more merged maxima.
struct super_secondary_segment {
  double volume = 0.0;                      // its cells' total volume
  std::size_t cells = 0;                    // its Delaunay cells
  std::size_t maxima = 0;                   // the maxima whose stable manifolds were merged into it
  int shown = -1;                           // its index in super_secondary_result::segments, or -1
  geometry::color_t color{{1.0, 1.0, 1.0}}; // its geometry's colour
};

struct super_secondary_result {
  // The watertight surface Tight Cocone made (the legacy <prefix>.surf): triangles, each
  // counterclockwise seen from outside, over the input points the surface uses, in input order.
  geometry surface;
  // Per surface point: its index in the input points (the first, where the input repeats one).
  std::vector<std::size_t> point_index;
  // The largest `segments` segments, the largest first: each its boundary facets (to the surface,
  // to the other segments and to the inside cells no maximum took), facing out of it, over the
  // input points it uses in input order, every point in its colour (the legacy _NN_seg files).
  std::vector<geometry> segments;
  // Per shown segment, per point: its index in the input points.
  std::vector<std::vector<std::size_t>> segment_point_index;
  // Every segment, the largest volume first (ties in the order of their first cell).
  std::vector<super_secondary_segment> features;
  std::size_t points = 0;          // the input points
  std::size_t duplicates = 0;      // of them, repeats of an earlier point, merged
  std::size_t robust_dropped = 0;  // of the distinct ones, those Robust Cocone left out
  std::size_t cells = 0;           // the finite Delaunay cells of the points left
  std::size_t inside_cells = 0;    // of them, those inside the surface
  std::size_t segmented_cells = 0; // of those, the cells in a segment
  std::vector<std::string> warnings;
};

// The super-secondary structures of the shape through `points`. Throws super_secondary_error for
// fewer than four distinct points, points all in one plane, a coordinate that is not finite,
// invalid parameters, Robust Cocone keeping fewer than four points, or a build without Shewchuk's
// predicates.
super_secondary_result super_secondary_structures(const std::vector<std::array<double, 3>> &points,
                                                  const super_secondary_params &params = {});
// The same for a geometry's vertices (only the points are read, as the legacy library read them).
super_secondary_result super_secondary_structures(const geometry &points_or_mesh,
                                                  const super_secondary_params &params = {});

// super_secondary_structures, a slice at a time (§1.9). Phases: "checking", the triangulation's
// ("ordering", "inserting", "compacting", "circumcentres"; twice with `robust`, around "voronoi"
// and "robust cocone"), then "building", "voronoi", "tight cocone", "maxima", "merging",
// "volumes", "sorting", "surface" and "segments". A unit is one iteration of the loop running: a
// point, cell or facet visited, or one step of a walk (Tight Cocone's umbrella and boundary walks,
// a maximum's growth), each bounded by the local degree; 16 of the triangulation's own units. A
// failure is a super_secondary_error thrown from step() (and rethrown by later steps and take()).
// cancel() is the one thread-safe member: the step running (or the next) ends the stepper with no
// result; a result_job around it ends "cancelled". Not thread-safe otherwise, but it may move
// between threads between steps. Constructing one only stores its input.
struct super_secondary_stepper_access;
class super_secondary_stepper {
public:
  super_secondary_stepper(std::vector<std::array<double, 3>> points,
                          super_secondary_params params = {});
  super_secondary_stepper(const geometry &points_or_mesh, super_secondary_params params = {});
  ~super_secondary_stepper();
  super_secondary_stepper(super_secondary_stepper &&) noexcept;
  super_secondary_stepper &operator=(super_secondary_stepper &&) noexcept;

  bool step(std::size_t budget); // true once done; budget 0 runs to the end
  bool done() const;
  const char *phase() const; // as listed above, "done", or "failed"
  double progress() const;   // in [0, 1], monotone; 1 once done
  std::string status() const;
  void cancel();
  super_secondary_result take(); // once done; moved out, so call it once

private:
  friend struct super_secondary_stepper_access; // libcvc's legacy A/B entry (internal)
  struct impl;
  std::unique_ptr<impl> _impl;
};

std::unique_ptr<result_job<super_secondary_result>>
super_secondary_job(std::vector<std::array<double, 3>> points, super_secondary_params params = {});
std::unique_ptr<result_job<super_secondary_result>>
super_secondary_job(const geometry &points_or_mesh, super_secondary_params params = {});

} // namespace cvc

#endif // CVC_GEOMETRY_SUPER_SECONDARY_H
