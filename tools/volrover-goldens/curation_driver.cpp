// Runs the legacy Curation (transfix/volrover src/Curation, at the sha in ../volrover.sha) on a
// point cloud, as VolumeRover2's dialog called it (Curation::curate(geom, mr, pockets, tunnels)),
// and writes what it found:
//
//   curation_legacy <points.pts> <out.txt> [mr=X] [keep_pockets_count=N] [keep_tunnels_count=N]
//
// points.pts holds one point a line, "x y z"; the input goes in as points alone (curate() uses only
// the points: the mesh's triangles feed an alignment and normals nothing after reads, and its
// reader's edge lookups sit in assert()s a release build compiles out). mr, keep_pockets_count and
// keep_tunnels_count default to Curation.h's 9999, 3 and 3. curate() takes mr as a float.
//
// The driver calls curate() once. It keeps its triangulation and clusters in locals, so
// CMakeLists.txt patches main.cpp to call curation_driver_report() (defined here) right after
// detect_handle(), and curation_driver_curated() right after curate_tr(); the hooks read them and
// change nothing. One run a process: the legacy result depends on the cells' addresses (CGAL's
// facet iterator reports a facet from the cell at the lower address, and Tight Cocone's peeling
// starts and walks in that order), so a second triangulation in the same process, placed elsewhere
// in the heap, can be marked differently.
//
// out.txt, coordinates and volumes with 17 digits:
//   F kind mouths volume cells maxima kept   every cluster outside the surface, in the legacy
//                                            order (by volume, the largest first); kind is V (no
//                                            mouth), P (one) or T (more); kept is 1 when
//                                            curate_tr left it open, 0 when it filled it
//   G points triangles                       the returned geometry's sizes
//   V x y z                                  its points (the triangulation's finite vertices, in
//                                            CGAL's order)
//   T a b c                                  its triangles, in its order (indices into the V lines)
//   O a b c d                                a finite cell Tight Cocone marked outside (its
//                                            vertices, ascending), before curation
//   K a b c                                  a finite facet Tight Cocone left on the surface (its
//                                            cocone flag; its vertices, ascending)
// The O and K lines are Tight Cocone's marking, from which the port's own stages (S_max with the
// merge ratio, the mouths, curation, the surface) are compared exactly (surface_curation_test).
// Part of tools/volrover-goldens: never built into libcvc.

#include <Curation/Curation.h>
#include <Curation/datastruct.h>
#include <Curation/hfn_util.h>
#include <Curation/util.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {

struct report {
  bool called = false, curated = false;
  std::vector<int> sorted; // the clusters' representatives, by volume
  std::vector<char> kind;
  std::vector<int> mouths;
  std::vector<double> volume;
  std::vector<long> cells, maxima;
  std::vector<int> kept;
  std::vector<char> was_outside; // by cell id, Tight Cocone's marking
  std::vector<std::array<int, 4>> outside;
  std::vector<std::array<int, 3>> cocone;
  long asymmetric = 0; // facets whose cocone flag differs between its two sides
} g_report;

} // namespace

namespace Curation {

// Called by the patched curate() after detect_handle(), before curate_tr(): the clusters and Tight
// Cocone's marking.
void curation_driver_report(Triangulation &triang, map<int, cell_cluster> &cluster_set,
                            const vector<int> &sorted) {
  report &r = g_report;
  r.called = true;
  r.sorted = sorted;

  // The clusters: volume and cells summed as calc_cluster_volume_and_store_with_cluster_rep does
  // (finite cells in order), and the maxima merged into each.
  std::map<int, int> rank;
  for (std::size_t k = 0; k < sorted.size(); ++k)
    rank[sorted[k]] = int(k);
  r.volume.assign(sorted.size(), 0.0);
  r.cells.assign(sorted.size(), 0);
  r.maxima.assign(sorted.size(), 0);
  for (FCI cit = triang.finite_cells_begin(); cit != triang.finite_cells_end(); cit++) {
    const cell_cluster &c = cluster_set[cit->id];
    if (!c.in_cluster || !c.outside)
      continue;
    std::map<int, int>::const_iterator k = rank.find(c.find());
    if (k == rank.end()) {
      std::cerr << "an outside cell in no sorted cluster\n";
      std::exit(1);
    }
    r.volume[k->second] += cell_volume(cit);
    r.cells[k->second] += 1;
    if (is_maxima(cit))
      r.maxima[k->second] += 1;
  }
  for (std::size_t k = 0; k < sorted.size(); ++k) {
    const int m = cluster_set[sorted[k]].mouth_cnt;
    r.mouths.push_back(m);
    r.kind.push_back(m == 0 ? 'V' : m == 1 ? 'P' : 'T');
  }

  // Tight Cocone's marking.
  int max_id = 0;
  for (ACI cit = triang.all_cells_begin(); cit != triang.all_cells_end(); cit++)
    max_id = std::max(max_id, cit->id);
  r.was_outside.assign(std::size_t(max_id) + 1, 0);
  for (FCI cit = triang.finite_cells_begin(); cit != triang.finite_cells_end(); cit++) {
    if (!cit->outside)
      continue;
    r.was_outside[std::size_t(cit->id)] = 1;
    std::array<int, 4> v = {
        {cit->vertex(0)->id, cit->vertex(1)->id, cit->vertex(2)->id, cit->vertex(3)->id}};
    std::sort(v.begin(), v.end());
    r.outside.push_back(v);
  }
  for (FFI fit = triang.finite_facets_begin(); fit != triang.finite_facets_end(); fit++) {
    Cell_handle c = (*fit).first;
    const int i = (*fit).second;
    Cell_handle n = c->neighbor(i);
    const bool a = c->cocone_flag(i), b = n->cocone_flag(n->index(c));
    if (a != b)
      ++r.asymmetric;
    if (!a && !b)
      continue;
    std::array<int, 3> v = {
        {c->vertex((i + 1) % 4)->id, c->vertex((i + 2) % 4)->id, c->vertex((i + 3) % 4)->id}};
    std::sort(v.begin(), v.end());
    r.cocone.push_back(v);
  }
  std::sort(r.outside.begin(), r.outside.end());
  std::sort(r.cocone.begin(), r.cocone.end());
}

// Called by the patched curate() after curate_tr(): a cluster was filled when its maximum's cells
// that Tight Cocone marked outside were moved inside.
void curation_driver_curated(Triangulation &triang, map<int, cell_cluster> &cluster_set,
                             const vector<int> &sorted) {
  report &r = g_report;
  r.curated = true;
  std::map<int, int> rank;
  for (std::size_t k = 0; k < sorted.size(); ++k)
    rank[sorted[k]] = int(k);
  r.kept.assign(sorted.size(), 1);
  for (FCI cit = triang.finite_cells_begin(); cit != triang.finite_cells_end(); cit++) {
    if (!r.was_outside[std::size_t(cit->id)] || cit->outside)
      continue;
    std::map<int, int>::const_iterator k = rank.find(cluster_set[cit->id].find());
    if (k == rank.end()) {
      std::cerr << "a cell moved inside in no sorted cluster\n";
      std::exit(1);
    }
    r.kept[k->second] = 0;
  }
}

} // namespace Curation

int main(int argc, char **argv) {
  if (argc < 3) {
    std::cerr << "usage: curation_legacy <points.pts> <out.txt> [mr=X] [keep_pockets_count=N] "
                 "[keep_tunnels_count=N]\n";
    return 2;
  }
  float mr = float(Curation::DEFAULT_MERGE_RATIO);
  int pockets = Curation::DEFAULT_KEEP_POCKETS_COUNT,
      tunnels = Curation::DEFAULT_KEEP_TUNNELS_COUNT;
  for (int i = 3; i < argc; ++i) {
    const std::string a = argv[i];
    const std::size_t eq = a.find('=');
    const std::string k = eq == std::string::npos ? a : a.substr(0, eq);
    const char *v = eq == std::string::npos ? "0" : a.c_str() + eq + 1;
    if (k == "mr")
      mr = float(std::atof(v));
    else if (k == "keep_pockets_count")
      pockets = std::atoi(v);
    else if (k == "keep_tunnels_count")
      tunnels = std::atoi(v);
    else {
      std::cerr << "unknown parameter: " << a << "\n";
      return 2;
    }
  }
  CVCGEOM_NAMESPACE::cvcgeom_t in;
  {
    std::ifstream f(argv[1]);
    double x, y, z;
    while (f >> x >> y >> z)
      in.points().push_back({{x, y, z}});
  }

  const CVCGEOM_NAMESPACE::cvcgeom_t out = Curation::curate(in, mr, pockets, tunnels);
  const report &r = g_report;
  if (!r.called || !r.curated) {
    std::cerr << "curate did not call the driver's hooks (is it patched?)\n";
    return 1;
  }
  if (r.asymmetric)
    std::cerr << r.asymmetric << " facets have a cocone flag on one side only\n";

  std::FILE *o = std::fopen(argv[2], "wb");
  if (!o) {
    std::cerr << "cannot write " << argv[2] << "\n";
    return 1;
  }
  for (std::size_t k = 0; k < r.sorted.size(); ++k)
    std::fprintf(o, "F %c %d %.17g %ld %ld %d\n", r.kind[k], r.mouths[k], r.volume[k], r.cells[k],
                 r.maxima[k], r.kept[k]);
  std::fprintf(o, "G %zu %zu\n", out.points().size(), out.triangles().size());
  for (const CVCGEOM_NAMESPACE::cvcgeom_t::point_t &p : out.points())
    std::fprintf(o, "V %.17g %.17g %.17g\n", p[0], p[1], p[2]);
  for (const CVCGEOM_NAMESPACE::cvcgeom_t::triangle_t &t : out.triangles())
    std::fprintf(o, "T %d %d %d\n", int(t[0]), int(t[1]), int(t[2]));
  for (const std::array<int, 4> &v : r.outside)
    std::fprintf(o, "O %d %d %d %d\n", v[0], v[1], v[2], v[3]);
  for (const std::array<int, 3> &v : r.cocone)
    std::fprintf(o, "K %d %d %d\n", v[0], v[1], v[2]);
  std::fclose(o);
  return 0;
}
