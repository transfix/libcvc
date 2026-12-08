/*
  Copyright 2002-2008, 2026 The University of Texas at Austin

        Authors: Samrat Goswami <samrat@ices.utexas.edu> (PocketTunnel, Curation and
                 SuperSecondaryStructures' smax.cpp and handle.cpp)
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

// The stable manifolds of the distance function's maxima on a Tight Cocone triangulation, shared
// by the ports that cluster Delaunay cells by them (VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4):
// PocketTunnel (cvc::pocket_tunnel), surface curation (cvc::curate_surface, V2) and super-secondary
// structures (cvc::super_secondary_structures, V3). Each legacy library carried its own copy of
// smax.cpp; they differ only in which maxima they grow, two tests in grow_maximum, and how
// neighbouring clusters merge, which are parameters here:
//
//   library                  maxima grown         grow_rules            clusters merged
//   PocketTunnel             all, in cell order   skip outflowing src   touching, outside
//   Curation                 all, in cell order   skip outflowing src   by merge ratio, outside
//   SuperSecondaryStructures inside, by radius    stop at the surface   by merge ratio, inside
//
// A maximum is a finite cell that contains its own circumcentre (no facet lets the flow out). Its
// stable manifold is the cells whose flow, across the facets the circumcentres' flow crosses, ends
// in it. The legacy cell_cluster map of linked lists, relabelled on every merge, is a union-find
// over cell ids here (by size, with path halving); a cluster's representative is never output.
//
// Every function is a coroutine (stepping.h): a unit is one iteration of the loop running, a cell
// or facet visited or one step of a walk, each bounded by the local degree.

#ifndef CVC_GEOMETRY_COCONE_STABLE_MANIFOLDS_H
#define CVC_GEOMETRY_COCONE_STABLE_MANIFOLDS_H

#include "cocone.h"

#include <cstddef>
#include <vector>

namespace cvc::cocone {

// The legacy cell_cluster map, by cell id: a union-find over the cells, and each cell's fields.
struct cluster_set {
  std::vector<int> parent, size;
  std::vector<char> in_cluster; // the cell flows into a grown maximum (it is in a cluster)
  // The cell's cluster's side of the surface: the side of the maximum it was grown from, and
  // true for a cell in no cluster (cell_cluster's default).
  std::vector<char> outside;
  std::vector<int> mouth_cnt, maxima; // by root
  // By root: the squared circumradius of the maximum the cluster was grown from, or of the larger
  // of two merged clusters' (club_segment's sq_r); a cell's own until it joins a cluster.
  std::vector<double> sq_r;

  void reset(std::size_t n);
  int find(int i);
  // Merges b's cluster into a's (add_cell_to_cluster, merge_cluster): the union keeps a's sq_r,
  // and sums the mouths and maxima.
  void unite(int a, int b);
};

// Which side of Tight Cocone's surface a stage looks at.
enum class side { outside, inside, both };

// The two tests in which the legacy grow_maximum()s differ.
struct grow_rules {
  // SuperSecondaryStructures: the walk does not cross from a cell to one on the other side of the
  // surface (cells' `outside`).
  bool stop_at_surface = false;
  // PocketTunnel and Curation: a cell that flows into the cell it was reached from is not taken
  // when that cell also flows out across the same facet.
  bool skip_outflowing_source = true;
};

// compute_smax's first loop: every cell (finite or not) its own cluster, with its own squared
// radius, and unvisited. A unit per 64 cells.
step_task reset_clusters(Triangulation &triang, cluster_set &cl);

// grow_maximum: the stable manifold of the maximum c_max, as one cluster; its cells take c_max's
// side. A unit is a facet taken from the walk's stack.
step_task grow_maximum(Triangulation &triang, cluster_set &cl, Cell_handle c_max, grow_rules rules);

// compute_smax's second loop: every finite maximum on side `s` grown, in cell order, or, with
// by_radius, the largest circumradius first (ties in cell order), as SuperSecondaryStructures
// sorts its sinks. A unit is a cell, a sort step, or one of grow_maximum's.
step_task grow_maxima(Triangulation &triang, cluster_set &cl, side s, bool by_radius,
                      grow_rules rules);

// club_contiguous_segment (PocketTunnel): merge the clusters outside the surface that share a
// facet. A unit is a finite facet.
step_task club_contiguous_segment(Triangulation &triang, cluster_set &cl);

// club_segment (Curation with s = outside, SuperSecondaryStructures with s = inside): merge two
// clusters on side s that share a facet when both their maxima's squared radii, over the facet's
// squared circumradius, are below `merge_ratio`; the larger maximum's cluster owns the union.
// Facets in facet order, so a cluster merged early is compared by its larger radius later. A unit
// is a finite facet.
step_task club_segment(Triangulation &triang, cluster_set &cl, double merge_ratio, side s);

// The clusters on one side, with their volumes: calc_cluster_volume_and_store_with_cluster_rep
// and sort_cluster_wrt_volume.
struct cluster_table {
  std::vector<int> roots;         // in the order of their first finite cell
  std::vector<double> volume;     // by position in roots: the cells' total volume
  std::vector<std::size_t> cells; // by position in roots
  std::vector<int> sorted;        // positions in roots, the largest volume first
};

// Each cluster on side s (outside or inside), its volume and cells, the clusters in the order of
// their first finite cell. A unit is a finite cell.
step_task cluster_volumes(Triangulation &triang, cluster_set &cl, side s, cluster_table &t);

// t.sorted: the clusters by volume, the largest first, ties in the order of their first cell (the
// legacy selection sort's order). A unit per 64 elements moved, and one more.
step_task sort_clusters(cluster_table &t);

// detect_handle (handle.cpp): a facet belongs to a mouth if both its cells are outside and one of
// them is in a cluster while the other is not (it flows away to infinity). A mouth is a patch of
// such facets of one cluster, connected across edges; each adds one to its cluster's mouth count.
// A unit is a finite facet, or a facet met around an edge while a mouth grows.
step_task detect_handle(Triangulation &triang, cluster_set &cl);

} // namespace cvc::cocone

#endif // CVC_GEOMETRY_COCONE_STABLE_MANIFOLDS_H
