// Runs the legacy SuperSecondaryStructures (transfix/volrover src/SuperSecondaryStructures, at the
// sha in ../volrover.sha) on a point cloud, as VolumeRover2's dialog called it
// (surfaceReconstruction(geom, Parameters)), and writes what it found:
//
//   supersecondary_legacy <points.pts> <out.txt> [robust=0|1] [bb_ratio=X] [theta_if=X]
//                         [theta_ff=X] [merge_ratio=X] [seg_number=N]
//
// points.pts holds one point a line, "x y z". The parameters are the legacy Parameters' setters
// (angles in radians); the defaults are its own (robust 0, bb_ratio 1/16, merge_ratio 0.09,
// seg_number 30). surfaceReconstruction squares merge_ratio, as the port does. It reads
// flatness_ratio, cocone_phi and flat_phi and then calls tcocone with its constants, so the driver
// takes none of them: the port's A/B runs with the constants (its defaults).
//
// The driver calls surfaceReconstruction() once, in its working directory, where it writes
// seg.surf and seg_NN_seg.off / .rawc as it always did. It keeps its triangulation in a local and
// its clusters in a global, so CMakeLists.txt patches it to call supersecondary_driver_report()
// (defined here) right after compute_smax(); the hook reads them and changes nothing, and records
// what the legacy writers write from the same data. One run a process: the legacy result depends on
// the cells' addresses (CGAL's facet iterator reports a facet from the cell at the lower address,
// and Tight Cocone's peeling starts and walks in that order).
//
// out.txt, coordinates and volumes with 17 digits:
//   F volume cells maxima     every segment (a cluster inside the surface), in the legacy order (by
//                             volume, the largest first)
//   V x y z                   the triangulation's finite vertices, in CGAL's order
//   S a b c                   write_wt's surface: the facets whose cocone flag is set, in facet
//                             order, the corners their first cell's (indices into the V lines)
//   G k a b c                 write_smax's segment k (k < seg_number and 100): the facets between
//                             two clusters one of which is segment k, in facet order, the corners
//                             their first cell's
//   O a b c d                 a finite cell Tight Cocone marked outside (its vertices, ascending)
//   K a b c                   a finite facet Tight Cocone left on the surface (its vertices,
//                             ascending)
// The O and K lines are Tight Cocone's marking, from which the port's own stages (S_max inside the
// surface, the segments) are compared exactly (super_secondary_test). The legacy facets face either
// way, so the port's are compared as sets of corners. Part of tools/volrover-goldens: never built
// into libcvc.

#include <SuperSecondaryStructures/datastruct.h>
#include <SuperSecondaryStructures/hfn_util.h>
#include <SuperSecondaryStructures/supersecondary_structures.h>
#include <SuperSecondaryStructures/util.h>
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
  bool called = false;
  std::vector<std::string> features;            // F lines
  std::vector<std::array<int, 3>> surface;      // S lines
  std::vector<std::array<int, 4>> segment_tris; // G lines: k, a, b, c
  std::vector<std::array<int, 4>> outside;
  std::vector<std::array<int, 3>> cocone;
  std::vector<std::array<double, 3>> points;
  long asymmetric = 0; // facets whose cocone flag differs between its two sides
} g_report;

} // namespace

namespace SuperSecondaryStructures {

// Called by the patched surfaceReconstruction() after compute_smax(), before write_smax().
void supersecondary_driver_report(Triangulation &triang, map<int, cell_cluster> &cluster_set,
                                  const vector<int> &sorted, int output_seg_count) {
  report &r = g_report;
  r.called = true;
  for (FVI vit = triang.finite_vertices_begin(); vit != triang.finite_vertices_end(); vit++)
    r.points.push_back({vit->point().x(), vit->point().y(), vit->point().z()});

  // The segments: volume and cells summed as calc_cluster_volume_and_store_with_cluster_rep does
  // (finite cells in order, the clusters inside), and the maxima merged into each.
  std::map<int, int> rank;
  for (std::size_t k = 0; k < sorted.size(); ++k)
    rank[sorted[k]] = int(k);
  std::vector<double> volume(sorted.size(), 0.0);
  std::vector<long> cells(sorted.size(), 0), maxima(sorted.size(), 0);
  for (FCI cit = triang.finite_cells_begin(); cit != triang.finite_cells_end(); cit++) {
    const cell_cluster &c = cluster_set[cit->id];
    if (!c.in_cluster || c.outside)
      continue;
    std::map<int, int>::const_iterator k = rank.find(c.find());
    if (k == rank.end()) {
      std::cerr << "an inside cell in no sorted cluster\n";
      std::exit(1);
    }
    volume[k->second] += cell_volume(cit);
    cells[k->second] += 1;
    if (is_maxima(cit))
      maxima[k->second] += 1;
  }
  for (std::size_t k = 0; k < sorted.size(); ++k) {
    char buf[160];
    std::snprintf(buf, sizeof buf, "F %.17g %ld %ld", volume[k], cells[k], maxima[k]);
    r.features.push_back(buf);
  }

  // write_wt's facets.
  for (FFI fit = triang.finite_facets_begin(); fit != triang.finite_facets_end(); ++fit) {
    Cell_handle ch = (*fit).first;
    const int id = (*fit).second;
    if (!ch->cocone_flag(id))
      continue;
    r.surface.push_back(
        {ch->vertex((id + 1) % 4)->id, ch->vertex((id + 2) % 4)->id, ch->vertex((id + 3) % 4)->id});
  }

  // write_smax's facets, its loops as they are.
  for (int i = 0; i < output_seg_count && i < int(sorted.size()) && i < 100; i++) {
    const int cl_id = sorted[i];
    for (FFI fit = triang.finite_facets_begin(); fit != triang.finite_facets_end(); fit++) {
      Cell_handle c[2] = {(*fit).first, (*fit).first->neighbor((*fit).second)};
      if (cluster_set[c[0]->id].find() == cluster_set[c[1]->id].find())
        continue;
      if (cluster_set[c[0]->id].find() != cl_id && cluster_set[c[1]->id].find() != cl_id)
        continue;
      r.segment_tris.push_back({i, (*fit).first->vertex(((*fit).second + 1) % 4)->id,
                                (*fit).first->vertex(((*fit).second + 2) % 4)->id,
                                (*fit).first->vertex(((*fit).second + 3) % 4)->id});
    }
  }

  // Tight Cocone's marking.
  for (FCI cit = triang.finite_cells_begin(); cit != triang.finite_cells_end(); cit++) {
    if (!cit->outside)
      continue;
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

} // namespace SuperSecondaryStructures

int main(int argc, char **argv) {
  if (argc < 3) {
    std::cerr << "usage: supersecondary_legacy <points.pts> <out.txt> [robust=0|1] [bb_ratio=X] "
                 "[theta_if=X] [theta_ff=X] [merge_ratio=X] [seg_number=N]\n";
    return 2;
  }
  SuperSecondaryStructures::Parameters p;
  for (int i = 3; i < argc; ++i) {
    const std::string a = argv[i];
    const std::size_t eq = a.find('=');
    const std::string k = eq == std::string::npos ? a : a.substr(0, eq);
    const char *v = eq == std::string::npos ? "0" : a.c_str() + eq + 1;
    if (k == "robust")
      p.b_robust(std::atoi(v) != 0);
    else if (k == "bb_ratio")
      p.bb_ratio(std::atof(v));
    else if (k == "theta_if")
      p.theta_if(std::atof(v));
    else if (k == "theta_ff")
      p.theta_ff(std::atof(v));
    else if (k == "merge_ratio")
      p.merge_ratio(std::atof(v));
    else if (k == "seg_number")
      p.seg_number(std::atoi(v));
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

  SuperSecondaryStructures::surfaceReconstruction(in, p);
  const report &r = g_report;
  if (!r.called) {
    std::cerr << "surfaceReconstruction did not call the driver's hook (is it patched?)\n";
    return 1;
  }
  if (r.asymmetric)
    std::cerr << r.asymmetric << " facets have a cocone flag on one side only\n";

  std::FILE *o = std::fopen(argv[2], "wb");
  if (!o) {
    std::cerr << "cannot write " << argv[2] << "\n";
    return 1;
  }
  for (const std::string &f : r.features)
    std::fprintf(o, "%s\n", f.c_str());
  for (const std::array<double, 3> &q : r.points)
    std::fprintf(o, "V %.17g %.17g %.17g\n", q[0], q[1], q[2]);
  for (const std::array<int, 3> &t : r.surface)
    std::fprintf(o, "S %d %d %d\n", t[0], t[1], t[2]);
  for (const std::array<int, 4> &t : r.segment_tris)
    std::fprintf(o, "G %d %d %d %d\n", t[0], t[1], t[2], t[3]);
  for (const std::array<int, 4> &v : r.outside)
    std::fprintf(o, "O %d %d %d %d\n", v[0], v[1], v[2], v[3]);
  for (const std::array<int, 3> &v : r.cocone)
    std::fprintf(o, "K %d %d %d\n", v[0], v[1], v[2]);
  std::fclose(o);
  return 0;
}
