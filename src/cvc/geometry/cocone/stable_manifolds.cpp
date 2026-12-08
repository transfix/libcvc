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

// The stable manifolds (stable_manifolds.h): smax.cpp and handle.cpp of the legacy PocketTunnel,
// Curation and SuperSecondaryStructures, one copy with their differences as parameters.
//
// What changed on the way in (each port's header lists the rest):
//   - the clusters were a std::map<int, cell_cluster> of linked lists, the second list relabelled
//     on every merge; here a union-find, so no merge walks a whole cluster;
//   - the volumes were summed by a linear search for each cell's cluster among those seen, and
//     sorted by repeatedly picking the largest left: both quadratic. Here a table and a stable
//     merge sort, which orders ties as the legacy did (by the first cell met); the sinks
//     SuperSecondaryStructures sorted by radius the same way.

#include "stable_manifolds.h"

#include <algorithm>
#include <utility>

namespace cvc::cocone {

void cluster_set::reset(std::size_t n) {
  parent.resize(n);
  for (std::size_t i = 0; i < n; ++i)
    parent[i] = int(i);
  size.assign(n, 1);
  in_cluster.assign(n, 0);
  outside.assign(n, 1);
  mouth_cnt.assign(n, 0);
  maxima.assign(n, 0);
  sq_r.assign(n, 0.0);
}

int cluster_set::find(int i) {
  while (parent[std::size_t(i)] != i) {
    parent[std::size_t(i)] = parent[std::size_t(parent[std::size_t(i)])];
    i = parent[std::size_t(i)];
  }
  return i;
}

void cluster_set::unite(int a, int b) {
  a = find(a);
  b = find(b);
  if (a == b)
    return;
  const double owner_sq_r = sq_r[std::size_t(a)];
  if (size[std::size_t(a)] < size[std::size_t(b)])
    std::swap(a, b);
  parent[std::size_t(b)] = a;
  size[std::size_t(a)] += size[std::size_t(b)];
  mouth_cnt[std::size_t(a)] += mouth_cnt[std::size_t(b)];
  maxima[std::size_t(a)] += maxima[std::size_t(b)];
  sq_r[std::size_t(a)] = owner_sq_r;
}

step_task reset_clusters(Triangulation &triang, cluster_set &cl) {
  cl.reset(triang.num_cells());
  for (ACI cit = triang.all_cells_begin(); cit != triang.all_cells_end(); cit++) {
    cit->visited = false;
    cl.sq_r[std::size_t(cit->id)] = cit->cell_radius();
    if (std::size_t(cit->id) % 64 == 63)
      SK_UNIT;
  }
}

step_task grow_maximum(Triangulation &triang, cluster_set &cl, Cell_handle c_max,
                       grow_rules rules) {
  // mark it visited.
  c_max->visited = true;
  cl.in_cluster[std::size_t(c_max->id)] = 1;
  cl.outside[std::size_t(c_max->id)] = c_max->outside;
  cl.maxima[std::size_t(cl.find(c_max->id))] += 1;

  // Now grow the maximum through the other tetrahedra.
  vector<Facet> bdy_stack;
  for (int i = 0; i < 4; i++)
    bdy_stack.push_back(Facet(c_max, i));
  while (!bdy_stack.empty()) {
    SK_UNIT;
    Cell_handle old_c = bdy_stack.back().first;
    int old_id = bdy_stack.back().second;
    bdy_stack.pop_back();

    Cell_handle new_c = old_c->neighbor(old_id);
    int new_id = new_c->index(old_c);

    // If new_c is infinite there is no flow to check.
    if (triang.is_infinite(new_c))
      continue;
    // If the flow hits the surface, continue (SuperSecondaryStructures).
    if (rules.stop_at_surface && old_c->outside != new_c->outside)
      continue;
    // If new_c is already visited, continue.
    if (new_c->visited)
      continue;

    // Collect new_c only if new_c flows into old_c via the facet in between.
    if (is_outflow(Facet(new_c, new_id))) {
      if (rules.skip_outflowing_source && is_outflow(Facet(old_c, old_id)))
        continue;
      new_c->visited = true;
      cl.in_cluster[std::size_t(new_c->id)] = 1;
      cl.outside[std::size_t(new_c->id)] = c_max->outside;

      // put the cells accessible via new_c into bdy_stack.
      for (int i = 1; i < 4; i++) {
        if (new_c->neighbor((new_id + i) % 4)->visited)
          continue;
        bdy_stack.push_back(Facet(new_c, (new_id + i) % 4));
      }
      // put new_c into the current cluster.
      cl.unite(c_max->id, new_c->id);
    }
  }
}

namespace {

bool on_side(bool outside, side s) { return s == side::both || outside == (s == side::outside); }

} // namespace

step_task grow_maxima(Triangulation &triang, cluster_set &cl, side s, bool by_radius,
                      grow_rules rules) {
  if (!by_radius) {
    for (FCI cit = triang.finite_cells_begin(); cit != triang.finite_cells_end(); cit++) {
      SK_UNIT;
      if (!is_maxima(cit) || !on_side(cit->outside, s))
        continue;
      SK_RUN(grow_maximum(triang, cl, cit, rules));
    }
    co_return;
  }
  // The sinks, then sorted by their radii, the largest first.
  vector<Cell_handle> sinks;
  for (FCI cit = triang.finite_cells_begin(); cit != triang.finite_cells_end(); cit++) {
    SK_UNIT;
    if (!is_maxima(cit) || !on_side(cit->outside, s))
      continue;
    sinks.push_back(cit);
  }
  SK_RUN(sliced_sort(sinks, [](const Cell_handle &a, const Cell_handle &b) {
    return a->cell_radius() > b->cell_radius();
  }));
  for (const Cell_handle &c : sinks)
    SK_RUN(grow_maximum(triang, cl, c, rules));
}

step_task club_contiguous_segment(Triangulation &triang, cluster_set &cl) {
  for (FFI fit = triang.finite_facets_begin(); fit != triang.finite_facets_end(); fit++) {
    SK_UNIT;
    Cell_handle c[2] = {(*fit).first, (*fit).first->neighbor((*fit).second)};
    const std::size_t i0 = std::size_t(c[0]->id), i1 = std::size_t(c[1]->id);
    // if the two adjacent cells belong to the same cluster, continue.
    if (cl.find(c[0]->id) == cl.find(c[1]->id))
      continue;
    // if any one of them is not in any cluster, continue.
    if (!cl.in_cluster[i0] || !cl.in_cluster[i1])
      continue;
    // if any of the clusters is inside, continue.
    if (!cl.outside[i0] || !cl.outside[i1])
      continue;
    // merge the two clusters.
    cl.unite(c[0]->id, c[1]->id);
  }
}

step_task club_segment(Triangulation &triang, cluster_set &cl, double merge_ratio, side s) {
  const bool want_outside = s == side::outside;
  for (FFI fit = triang.finite_facets_begin(); fit != triang.finite_facets_end(); fit++) {
    SK_UNIT;
    Cell_handle c[2] = {(*fit).first, (*fit).first->neighbor((*fit).second)};
    // each finite facet has at least one finite cell incident.
    if (triang.is_infinite(c[0]) || triang.is_infinite(c[1]))
      continue;
    const std::size_t i0 = std::size_t(c[0]->id), i1 = std::size_t(c[1]->id);
    // if any one of them is not in any cluster, continue.
    if (!cl.in_cluster[i0] || !cl.in_cluster[i1])
      continue;
    // if either cluster is on the other side, continue.
    if (bool(cl.outside[i0]) != want_outside || bool(cl.outside[i1]) != want_outside)
      continue;
    // if the two adjacent cells belong to the same cluster, continue.
    const int rep0 = cl.find(c[0]->id), rep1 = cl.find(c[1]->id);
    if (rep0 == rep1)
      continue;

    // the facet's squared circumradius, and the squared radii of the two clusters' maxima.
    const double r = circumradius(Facet(c[0], (*fit).second));
    const double sq_fr = r * r;
    const double sq_c1r = cl.sq_r[std::size_t(rep0)], sq_c2r = cl.sq_r[std::size_t(rep1)];
    if (sq_c1r / sq_fr < merge_ratio && sq_c2r / sq_fr < merge_ratio) {
      // the cluster with the bigger radius owns the one with the smaller.
      if (sq_c1r < sq_c2r)
        cl.unite(rep1, rep0);
      else
        cl.unite(rep0, rep1);
    }
  }
}

step_task cluster_volumes(Triangulation &triang, cluster_set &cl, side s, cluster_table &t) {
  std::vector<int> pos(triang.num_cells(), -1); // by root
  for (FCI cit = triang.finite_cells_begin(); cit != triang.finite_cells_end(); cit++) {
    SK_UNIT;
    const std::size_t id = std::size_t(cit->id);
    if (!cl.in_cluster[id])
      continue;
    if (!on_side(cl.outside[id], s))
      continue;
    const double volume = cell_volume(cit);
    const int rep = cl.find(cit->id);
    int &p = pos[std::size_t(rep)];
    if (p < 0) {
      p = int(t.roots.size());
      t.roots.push_back(rep);
      t.volume.push_back(0.0);
      t.cells.push_back(0);
    }
    t.volume[std::size_t(p)] += volume;
    t.cells[std::size_t(p)] += 1;
  }
}

step_task sort_clusters(cluster_table &t) {
  SK_UNIT; // a sort of fewer than 64 clusters yields nowhere else
  t.sorted.resize(t.roots.size());
  for (std::size_t i = 0; i < t.sorted.size(); ++i)
    t.sorted[i] = int(i);
  SK_RUN(sliced_sort(t.sorted, [&t](int a, int b) {
    return t.volume[std::size_t(a)] > t.volume[std::size_t(b)];
  }));
}

step_task detect_handle(Triangulation &triang, cluster_set &cl) {
  for (FFI fit = triang.finite_facets_begin(); fit != triang.finite_facets_end(); fit++) {
    SK_UNIT;
    Cell_handle c[2] = {(*fit).first, (*fit).first->neighbor((*fit).second)};
    int id[2] = {c[0]->index(c[1]), c[1]->index(c[0])};
    c[0]->f_visited[id[0]] = false;
    c[1]->f_visited[id[1]] = false;
  }

  for (FFI fit = triang.finite_facets_begin(); fit != triang.finite_facets_end(); fit++) {
    SK_UNIT;
    Cell_handle c[2] = {(*fit).first, (*fit).first->neighbor((*fit).second)};
    int id[2] = {c[0]->index(c[1]), c[1]->index(c[0])};

    if (c[0]->f_visited[id[0]])
      continue;
    // if any adjacent cell is inside, continue.
    if (!c[0]->outside || !c[1]->outside)
      continue;
    // if both the adjacent cells are in a cluster, or neither is, continue.
    if (cl.in_cluster[std::size_t(c[0]->id)] == cl.in_cluster[std::size_t(c[1]->id)])
      continue;

    // the cluster is the one of the cell which is in a cluster.
    const int cl_id = cl.in_cluster[std::size_t(c[0]->id)] ? cl.find(c[0]->id) : cl.find(c[1]->id);
    vector<Facet> mouth;
    mouth.push_back((*fit));
    c[0]->f_visited[id[0]] = true;
    c[1]->f_visited[id[1]] = true;

    while (!mouth.empty()) {
      Facet f = mouth.back();
      mouth.pop_back();

      // circulate around each edge to collect the facets of the same mouth.
      Cell_handle _c = f.first;
      int _id = f.second;
      for (int i = 1; i < 4; i++) {
        int u = (_id + i) % 4, v = (_id + i + 1) % 4;
        if (i == 3)
          v = (_id + 1) % 4;
        Facet_circulator fcirc = triang.incident_facets(Edge(_c, u, v));
        Facet_circulator begin = fcirc;
        do {
          SK_UNIT;
          Cell_handle cur_c[2] = {(*fcirc).first, (*fcirc).first->neighbor((*fcirc).second)};
          int cur_id[2] = {(*fcirc).second, cur_c[1]->index(cur_c[0])};
          fcirc++;
          // already in a mouth.
          if (cur_c[0]->f_visited[cur_id[0]])
            continue;
          // if any adjacent cell is inside, continue.
          if (!cur_c[0]->outside || !cur_c[1]->outside)
            continue;
          // if both the adjacent cells are in a cluster, or neither is, continue.
          if (cl.in_cluster[std::size_t(cur_c[0]->id)] == cl.in_cluster[std::size_t(cur_c[1]->id)])
            continue;
          const int cur_cl_id = cl.in_cluster[std::size_t(cur_c[0]->id)] ? cl.find(cur_c[0]->id)
                                                                         : cl.find(cur_c[1]->id);
          if (cur_cl_id != cl_id)
            continue;

          // push this facet to the mouth.
          mouth.push_back(Facet(cur_c[0], cur_id[0]));
          cur_c[0]->f_visited[cur_id[0]] = true;
          cur_c[1]->f_visited[cur_id[1]] = true;
        } while (fcirc != begin);
      }
    }
    cl.mouth_cnt[std::size_t(cl.find(cl_id))]++;
  }
}

} // namespace cvc::cocone
