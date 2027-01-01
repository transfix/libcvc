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

// mesh_nodes.cpp -- the mesh_lab / fe_lab scene node realizers (see mesh_nodes.h). Each copies the
// forest_trees idiom (seed keys from props, poll them every frame) with node-scoped keys like
// VolRenNode's, and runs the cvc::mesh_ops / cvc::fem kernels on a per-node async_lane.
//
// Threading. The tick runs on the render thread; it marshals every input into a job before the
// submit and applies the job's result after it finishes. A job never touches cvc::state, VTK or
// the runtime object: it captures only its handoff struct and immutable inputs. Capturing the
// runtime would let the last reference drop on the lane thread, and ~async_lane would then join
// itself. Teardown sets each job's cancel flag; an fe_lab job stops at its next step, a queued job
// returns at once, and the lane's destructor waits for the running one.

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cvc/ariadne/bind.h>
#include <cvc/ariadne/sandbox.h> // a sandboxed document's source file, checked as it is read
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/scene_geometry.h> // fit_up_axis (core)
#include <cvc/ariadne/uri.h>
#include <cvc/ariadne/value.h>
#include <cvc/core/app.h>
#include <cvc/core/async_lane.h>
#include <cvc/core/job_keys.h>    // fe_lab's busy / stoppable / status / progress / phase keys
#include <cvc/core/sliced_task.h> // fe_lab's loads, meshing and solves, stepped on the scheduler
#include <cvc/geometry/fem.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/geometry_file_io.h>
#include <cvc/geometry/mesh_ops.h>
#include <cvc/geometry/pocket_tunnel.h>               // mesh_lab's pocket_tunnel request
#include <cvc/geometry/pocket_tunnel_params.h>        // ... its parameters as keys
#include <cvc/geometry/secondary_structures.h>        // mesh_lab's secondary_structures request
#include <cvc/geometry/secondary_structures_params.h> // ... its parameters as keys
#include <cvc/geometry/simplify.h>
#include <cvc/geometry/skeleton.h>                   // mesh_lab's skeleton request
#include <cvc/geometry/skeleton_params.h>            // ... its parameters as keys
#include <cvc/geometry/super_secondary.h>            // mesh_lab's super_secondary request
#include <cvc/geometry/super_secondary_intrinsics.h> // ... its segments in one geometry
#include <cvc/geometry/super_secondary_params.h>     // ... its parameters as keys
#include <cvc/geometry/surface_curation.h>           // mesh_lab's curation request
#include <cvc/geometry/surface_curation_params.h>    // ... its parameters as keys
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/GraphicsNode.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/ariadne/mesh_nodes.h>
#include <cvc/gl/ariadne/node_data.h> // source: { data }: a lab's dataset, followed
#include <cvc/gl/ariadne/scene_realize.h>
#include <cvc/gl/ariadne/tf_binding.h> // the isovalue as an editable transfer-function isocontour
#include <cvc/mol/blur.h>
#include <cvc/mol/molecule.h>
#include <cvc/state/followed_key.h>
#include <cvc/state/state.h>
#include <cvc/tf/model.h>            // field colours: a transfer function's colour ramp
#include <cvc/tf/overlay_tasks.h>    // ... the spectrum / tree an editor asks for, on the scheduler
#include <cvc/tf/overlays.h>         // ... and the range / histogram its editor shows
#include <cvc/utility/algorithm.h>   // cvc::tetrahedralize (CVC_ENABLE_MESHER), element quality
#include <cvc/volume/contour_mesh.h> // ... computed on the field's mesh
#include <cvc/volume/resize_stepper.h> // a volume source resampled a range at a time
#include <cvc/volume/volume.h>
#include <cvc/volume/volume_slice.h> // volume_payload
#include <exception>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cvc {
namespace gl {
namespace ariadne {

namespace {

// A value for a status line: %g, six significant digits.
std::string fmt_value(double v) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%g", v);
  return buf;
}

// The region and bounds a mesh job meshes, read from fe.* as fe_lab reads them for the job
// (fe_mesh_signature and launch_fe_job share this, so the two never disagree).
struct FeBounds {
  bool interval = false;
  double isovalue = 0.0, isovalue2 = 0.0;
};
FeBounds read_fe_bounds(cvc::app &a, const std::string &region, const std::string &isovalue,
                        const std::string &isovalue2) {
  FeBounds b;
  b.interval = cvc::ariadne::read_or<std::string>(a, region, "solid") == "interval";
  b.isovalue = cvc::ariadne::read_or<double>(a, isovalue, 0.0);
  b.isovalue2 = cvc::ariadne::read_or<double>(a, isovalue2, b.isovalue);
  return b;
}
// "solid <isovalue>" or "interval <lo> <hi>" (sorted, as the mesher sorts them), exact (%.17g).
std::string bounds_signature(const FeBounds &b) {
  const auto exact = [](double v) {
    char buf[40];
    std::snprintf(buf, sizeof(buf), "%.17g", v);
    return std::string(buf);
  };
  if (!b.interval)
    return "solid " + exact(b.isovalue);
  return "interval " + exact(std::min(b.isovalue, b.isovalue2)) + " " +
         exact(std::max(b.isovalue, b.isovalue2));
}

} // namespace

std::string fe_mesh_signature(cvc::app &app, const std::string &fe_base) {
  using cvc::ariadne::resolve_bind;
  return bounds_signature(read_fe_bounds(app, resolve_bind(fe_base, "mesh.region"),
                                         resolve_bind(fe_base, "mesh.isovalue"),
                                         resolve_bind(fe_base, "mesh.isovalue2")));
}

// --- the interval mesher (fe_lab's mesh.region: interval) ----------------------------------------
//
// One helper for every interval mesh: cvc::tetrahedralize2's interval overload, which meshes the
// shell lo <= v <= hi as the solid min(v - lo, hi - v) >= 0 (LBIE's TETRA2 mode, since
// transfix/libcvc#808), so both isosurfaces are the boundary. The helper only chooses the two
// bounds it passes, by fe_lab's rule (mesh_nodes.h, docs/TRANSFER_FUNCTIONS.md section 6):
//  1. A bound no sample lies beyond -- at or past an end of the value range: a tf_editor bar at the
//     end of its axis, `interval: [0.5, 2]` on a 0/1 mask -- bounds nothing: it adds no sheet and
//     no crease, and the other bound's isosurface lies where the trilinear field crosses it, as a
//     solid mesh's does. It is passed on moved far enough past the data that the other bound's
//     side of min(v - lo, hi - v) wins at every sample. With neither bound passed every sample is
//     inside: the whole box.
//  2. The interval is inclusive. A bound samples sit exactly on (integer or plateau data at an
//     integer bound, an SDF through a grid point) is passed on half way to the nearest value beyond
//     it -- for integer data the half-integer, as a label mesher draws it: [1, 3] on labels is
//     [0.5, 3.5] -- since LBIE counts a sample on its isovalue as outside.
// LBIE reads the samples and the bounds as floats, so the helper compares them in float: "on a
// bound" means equal to it in float.
namespace {
std::string interval_name(double a, double b) {
  return "the interval [" + fmt_value(std::min(a, b)) + ", " + fmt_value(std::max(a, b)) + "]";
}

// The two bounds tetrahedralize_interval passes to the mesher, by the rules above; it throws,
// saying why, when there is no shell. fe_lab's stepped mesh passes the same two.
std::pair<double, double> interval_mesher_bounds(const cvc::volume &vol, double a, double b) {
  const double lo = std::min(a, b), hi = std::max(a, b);
  const std::string what = interval_name(a, b);
  const float flo = static_cast<float>(lo), fhi = static_cast<float>(hi);
  if (!(fhi > flo)) // equal bounds (in float), or a NaN
    throw std::runtime_error("no tets: " + what + " is empty (the two isovalues are equal)");
  // Which bounds the data passes, whether samples sit exactly on them, the nearest finite value
  // beyond each, and how many samples lie in the interval.
  bool below = false, above = false, on_lo = false, on_hi = false;
  float vmin = std::numeric_limits<float>::infinity(), vmax = -vmin;
  float next_lo = -std::numeric_limits<float>::infinity(), next_hi = -next_lo;
  std::uint64_t inside = 0;
  const std::uint64_t n = vol.XDim() * vol.YDim() * vol.ZDim();
  for (std::uint64_t i = 0; i < n; ++i) {
    const float v = static_cast<float>(vol(i));
    if (std::isnan(v))
      continue;
    const bool finite = std::isfinite(v);
    if (finite) {
      vmin = std::min(vmin, v);
      vmax = std::max(vmax, v);
    }
    if (v < flo) {
      below = true;
      if (finite)
        next_lo = std::max(next_lo, v);
    } else if (v > fhi) {
      above = true;
      if (finite)
        next_hi = std::min(next_hi, v);
    } else {
      ++inside;
      on_lo = on_lo || v == flo;
      on_hi = on_hi || v == fhi;
    }
  }
  if (inside == 0)
    throw std::runtime_error(
        "no tets: " + what + " does not cut the volume" +
        (vmin <= vmax ? " (its values span [" + fmt_value(vmin) + ", " + fmt_value(vmax) + "])"
                      : std::string()));
  // Rule 2: half way to the nearest value beyond (or that value itself when no float lies
  // between: the samples on the bound stay inside, the ones beyond sit on LBIE's isovalue, out).
  const auto halfway = [](float bound, float beyond) {
    const float m = static_cast<float>(0.5 * (double(bound) + double(beyond)));
    return m > std::min(bound, beyond) && m < std::max(bound, beyond) ? m : beyond;
  };
  double L = on_lo && below && std::isfinite(next_lo) ? halfway(flo, next_lo) : flo;
  double H = on_hi && above && std::isfinite(next_hi) ? halfway(fhi, next_hi) : fhi;
  // Rule 1: H - v >= v - L at every sample for H >= 2 vmax - L (and the same below), so the
  // passed bound alone decides the shape.
  if (!below && !above) {
    const double s = std::max(double(vmax) - double(vmin), 1.0);
    L = double(vmin) - s;
    H = double(vmax) + s;
  } else if (!above) {
    H = 2.0 * double(vmax) - L;
  } else if (!below) {
    L = 2.0 * double(vmin) - H;
  }
  return {L, H};
}
} // namespace

cvc::geometry tetrahedralize_interval(const cvc::volume &vol, double a, double b, int improve,
                                      int improve_iterations) {
  const std::pair<double, double> LH = interval_mesher_bounds(vol, a, b);
#ifdef CVC_ENABLE_MESHER
  cvc::geometry tm = cvc::tetrahedralize2(vol, LH.first, LH.second, cvc::DUALLIB,
                                          static_cast<cvc::improvement_method>(improve),
                                          cvc::BSPLINE_CONVOLUTION, improve_iterations);
  if (tm.const_tets().empty())
    throw std::runtime_error("no tets: the mesher found nothing in " + interval_name(a, b) +
                             " (a shell thinner than a voxel?)");
  return tm;
#else
  (void)LH;
  (void)improve;
  (void)improve_iterations;
  throw std::runtime_error("mesher unavailable");
#endif
}

bool is_molecule_path(cvc::app &app, const std::string &path) {
  std::string ext = std::filesystem::path(path).extension().string();
  for (char &c : ext)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  const std::vector<std::string> exts = cvc::mol::molecule_read_extensions(app);
  return !ext.empty() && std::find(exts.begin(), exts.end(), ext) != exts.end();
}

cvc::geometry molecule_mesh(cvc::app &app, const std::string &path,
                            const molecule_surface_spec &spec) {
#ifdef CVC_ENABLE_MESHER
  // SH17d-6c the core's (molecule_blur_surface), which a sandbox process makes too.
  cvc::ariadne::MoleculeSurfaceParams p;
  p.blobbiness = spec.blobbiness;
  p.resolution = spec.resolution;
  p.isovalue = spec.isovalue;
  p.hydrogens = spec.hydrogens;
  cvc::mol::molecule_read_params rp;
  rp.hydrogens = spec.hydrogens;
  return cvc::ariadne::molecule_blur_surface(app, cvc::mol::read_molecule(app, path, rp), p);
#else
  (void)app;
  (void)path;
  (void)spec;
  throw std::runtime_error("this build has no isosurfacing (CVC_ENABLE_MESHER), so it can't make "
                           "a molecule's surface");
#endif
}

#ifdef CVC_ENABLE_LIBIGL
namespace {

namespace ari = cvc::ariadne;

// --- shared helpers ------------------------------------------------------------------------------

std::string seed_num(cvc::app &a, const std::string &base, const char *key, double def) {
  const std::string p = ari::resolve_bind(base, key);
  ari::read_or_seed<double>(a, p, def);
  return p;
}
std::string seed_str(cvc::app &a, const std::string &base, const char *key,
                     const std::string &def) {
  const std::string p = ari::resolve_bind(base, key);
  ari::read_or_seed<std::string>(a, p, def);
  return p;
}
std::string seed_bool(cvc::app &a, const std::string &base, const char *key, bool def) {
  const std::string p = ari::resolve_bind(base, key);
  ari::read_bool_or_seed(a, p, def ? 1 : 0);
  return p;
}
std::string prop_str(const ari::Value &props, const char *key, const char *def) {
  const std::string s = props.str(key);
  return s.empty() ? std::string(def) : s;
}

double ms_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}
std::string fmt_ms(double ms) { return std::to_string(static_cast<long long>(std::lround(ms))); }
std::string fmt_g(double v) {
  char b[32];
  std::snprintf(b, sizeof b, "%.3g", v);
  return b;
}

// A count or index read from state, where any program or prop can write "nan", "inf" or "1e30":
// NaN is the default and the rest is clamped in double BEFORE the conversion (converting an
// out-of-range double to an integer is undefined behaviour, and a saturated count would hang).
int to_int_clamped(double v, int lo, int hi, int def) {
  if (std::isnan(v))
    return def;
  return static_cast<int>(std::clamp(v, static_cast<double>(lo), static_cast<double>(hi)));
}
std::uint64_t to_count_clamped(double v, double lo, double hi, std::uint64_t def) {
  if (std::isnan(v))
    return def;
  return static_cast<std::uint64_t>(std::clamp(v, lo, hi));
}
double clamp01(double v, double def) { return std::isnan(v) ? def : std::clamp(v, 0.0, 1.0); }

std::size_t tri_count(const cvc::geometry &g) {
  return g.const_tris().size() + 2 * g.const_quads().size();
}

// Min/max of the finite values ((NaN, NaN) when there are none).
std::pair<double, double> finite_range(const std::vector<double> &v) {
  double lo = std::numeric_limits<double>::infinity(), hi = -lo;
  for (double x : v)
    if (std::isfinite(x)) {
      lo = std::min(lo, x);
      hi = std::max(hi, x);
    }
  if (lo > hi)
    return {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::quiet_NaN()};
  return {lo, hi};
}

cvc::colormap_kind colormap_or_viridis(const std::string &name) {
  cvc::colormap_kind k = cvc::colormap_kind::VIRIDIS;
  cvc::colormap_from_string(name, k);
  return k;
}

// The node's `material:` block, as the built-in geometry node applies it (apply_node_material),
// but for opacity, which the realizer gives the node it returns and not its children.
void apply_material(GeometryNode &g, const ari::SceneNode &n) {
  if (!n.has_material)
    return;
  g.setUseSingleColor(n.use_single_color);
  g.setColor(n.color[0], n.color[1], n.color[2]);
  if (n.has_pbr) {
    g.setMetallic(n.pbr_metallic);
    g.setRoughness(n.pbr_roughness);
    g.setEmissive(n.pbr_emissive[0], n.pbr_emissive[1], n.pbr_emissive[2]);
    g.setCoat(n.pbr_coat, n.pbr_coat_roughness);
    g.setPBR(true);
    return;
  }
  g.setAmbient(n.ambient);
  g.setDiffuse(n.diffuse);
  if (n.has_specular) {
    g.setSpecular(n.specular);
    g.setSpecularPower(n.specular_power);
  }
}

std::shared_ptr<GeometryNode> make_geometry_node(SceneGraph &sg, GraphicsNode *parent,
                                                 const std::string &id, const cvc::geometry &g) {
  return parent ? parent->createChild<GeometryNode>(id, g)
                : std::dynamic_pointer_cast<GeometryNode>(sg.addGraphics(id, g));
}

// Replace a node's mesh. setGeometry re-derives the render mode from the geometry type, so the
// mode the user picked (e.g. a wireframe) is put back unless `keep_mode` is false.
void swap_geometry(GeometryNode &node, const cvc::geometry &g, bool keep_mode = true) {
  const GeometryRenderMode mode = node.getRenderMode();
  node.setGeometry(g);
  if (keep_mode)
    node.setRenderMode(mode);
}

// Show a scalar field, or go back to the material colour. use_single_color wins over a field in
// GeometryNode, so it is switched off while a field shows and restored after.
void show_field(GeometryNode &node, const std::vector<double> &field, cvc::colormap_kind cm,
                double lo, double hi) {
  node.setUseSingleColor(false);
  node.setScalarField(field, cm, lo, hi);
}
void hide_field(GeometryNode &node, bool single_color) {
  if (node.hasScalarField())
    node.clearScalarField();
  node.setUseSingleColor(single_color);
}

// --- field colours -------------------------------------------------------------------------------
//
// The colours a node's scalar field is drawn with, as a transfer function: the cvc::tf::model at
// "<node>.field_colors" (one string; a tf_editor widget edits it). Its colour ramp and opacity
// curve are baked into the table every GeometryNode showing the field maps through
// (setColorTable), so the field draws translucent where the curve is below 1; its isocontours
// are not used. A named colormap key (fe_lab's view.colormap, mesh_lab's
// color.colormap) seeds it and resets it to that colormap's ramp whenever the key changes, so a
// document or a combo still picks a colormap, and an edit in the editor stands until the next one.
// An explicit domain in the model is the range the field is coloured over. Beside the key the node
// publishes .range (what the colours span under an `auto` domain) and .histogram (the shown values
// over it): the editor's axis and histogram.
//
// The contour spectrum and contour tree an editor asks for (.overlay_request) are computed on the
// shown values' mesh (one value per point, linear over each tetrahedron, or each triangle of a
// surface) over that same range, by an overlay task on the app's state_exec scheduler
// (cvc/tf/overlay_tasks.h: sliced across frames where there are no threads, on the background pool
// where there are), which publishes them beside the key. New values stop the tasks and clear those
// layers, and the editors' standing request starts them again on the new values. Values that are
// not one per mesh point (fe_lab's elements view) have neither, and .overlay_status says why.
struct FieldColors {
  cvc::app *app = nullptr;
  std::string key;           // <node>.field_colors
  std::string colormap_seen; // the colormap key's value as last followed
  std::string model_seen;    // the model string last taken in
  cvc::tf::model model;      // ... parsed (the last one that parsed)
  std::vector<float> table;  // its colour ramp, baked: model.resolution RGB entries
  std::vector<float> alpha;  // its opacity curve at the same entries; empty while all opaque
  std::string published;     // what .range / .histogram were last published from
  // The shown values on their mesh, what the spectrum is computed on over [lo, hi], and the same
  // clamped to [lo, hi], the tree's: null before the first values, or when they cannot be
  // (why_not says why).
  std::shared_ptr<const cvc::contour_mesh> field, clamped;
  std::string why_not;
  double lo = 0.0, hi = 0.0;
  unsigned started = 0;   // the layers started (or reported unavailable) on the current values
  std::vector<int> tasks; // their overlay tasks' pids

  FieldColors() = default;
  FieldColors(const FieldColors &) = delete;
  FieldColors &operator=(const FieldColors &) = delete;
  ~FieldColors() { stop_tasks(); }

  void stop_tasks() {
    if (app)
      for (const int pid : tasks)
        cvc::tf::cancel_overlays(*app, pid);
    tasks.clear();
  }
};

constexpr int kFieldColorBins = 128;
constexpr unsigned kMeshLayers = cvc::tf::overlay_contour_spectrum | cvc::tf::overlay_contour_tree;
// The contour tree's node budget: what an editor a few hundred pixels wide can show apart (a
// volume's is 1500; a curvature on a scanned surface has thousands of small extrema).
constexpr int kFieldTreeNodes = 200;

// A named colormap as a transfer function, opaque: its ramp sampled finely, then thinned to the
// few colour nodes that follow it within kColormapTolerance (at most kColormapNodes), so the
// Colours editor shows a handful of bars to grab and move rather than one per sample. Viridis
// takes 9 and jet 6; turbo, the busiest, keeps 12 and stays within 0.05.
constexpr float kColormapTolerance = 0.02f; // per channel, about 5 of 255
constexpr int kColormapNodes = 12;
cvc::tf::model colormap_model(cvc::colormap_kind k) {
  constexpr int kSamples = 256;
  std::vector<double> t(kSamples);
  for (int i = 0; i < kSamples; ++i)
    t[std::size_t(i)] = double(i) / double(kSamples - 1);
  const std::vector<unsigned char> rgb = cvc::colormap_rgb(t, k, 0.0, 1.0);
  std::vector<cvc::tf::color_node> dense;
  if (rgb.size() == 3 * t.size())
    for (std::size_t i = 0; i < t.size(); ++i)
      dense.push_back({t[i], rgb[3 * i] / 255.f, rgb[3 * i + 1] / 255.f, rgb[3 * i + 2] / 255.f});
  cvc::tf::model m;
  m.color = cvc::tf::simplify_ramp(dense, kColormapTolerance, kColormapNodes);
  m.alpha = {{0.0, 1.f}, {1.0, 1.f}};
  m.normalize();
  return m;
}

// Start what the editors ask for that the current values do not have yet: an overlay task per
// missing layer on the values' mesh, over the published range, or, with no mesh to compute them
// on, the reason in .overlay_status. The tree's task takes the values clamped to that range: a
// piecewise-linear field's level sets inside it keep their components (which vertices lie above
// an isovalue is all that decides them), and the extrema past it (a curvature's spikes beyond its
// 2-98% range) do not crowd the tree. The spectrum's takes them as they are: clamping would move
// the level sets inside the elements that straddle the range's ends.
void follow_overlay_requests(cvc::app &a, FieldColors &fc) {
  const unsigned want = cvc::tf::overlay_bits_from_csv(
                            ari::read_or<std::string>(a, fc.key + ".overlay_request", "")) &
                        kMeshLayers;
  const unsigned missing = want & ~fc.started;
  if (!missing || fc.published.empty())
    return; // nothing new asked for, or no values yet
  fc.started |= missing;
  if (!fc.field) {
    ari::write<std::string>(a, fc.key + ".overlay_status", "unavailable: " + fc.why_not);
    return;
  }
  cvc::tf::overlay_task_options opt;
  opt.overlays.has_range = true;
  opt.overlays.range_lo = fc.lo;
  opt.overlays.range_hi = fc.hi;
  opt.overlays.tree_max_nodes = kFieldTreeNodes;
  opt.owner = "field_colors:" + fc.key;
  fc.tasks.erase(std::remove_if(fc.tasks.begin(), fc.tasks.end(),
                                [&](int pid) { return !cvc::tf::overlays_running(a, pid); }),
                 fc.tasks.end());
  for (const unsigned layer :
       {unsigned(cvc::tf::overlay_contour_spectrum), unsigned(cvc::tf::overlay_contour_tree)}) {
    if (!(missing & layer))
      continue;
    const auto &on = layer == cvc::tf::overlay_contour_tree ? fc.clamped : fc.field;
    const int pid = cvc::tf::schedule_overlays(a, fc.key, on, layer, opt);
    if (pid > 0)
      fc.tasks.push_back(pid);
  }
}

// Follow the colormap key (a change resets the model to that colormap's ramp) and the model (a
// change re-bakes the table). True when the table or the model's domain changed; a model that does
// not parse keeps the last good colours. Also starts what the editors' overlay requests ask for.
bool follow_field_colors(cvc::app &a, FieldColors &fc, const std::string &colormap_key) {
  follow_overlay_requests(a, fc);
  const std::string cm = ari::read_or<std::string>(a, colormap_key, "viridis");
  if (cm != fc.colormap_seen) {
    fc.colormap_seen = cm;
    ari::write<std::string>(a, fc.key, cvc::tf::to_string(colormap_model(colormap_or_viridis(cm))));
  }
  const std::string s = ari::read_or<std::string>(a, fc.key, "");
  if (s == fc.model_seen)
    return false;
  fc.model_seen = s;
  cvc::tf::model m;
  if (!cvc::tf::from_string(s, m))
    return false;
  m.normalize();
  const cvc::tf::domain_spec &d0 = fc.model.domain, &d1 = m.domain;
  const bool domain_moved =
      d0.automatic != d1.automatic || (!d1.automatic && (d0.min != d1.min || d0.max != d1.max));
  std::vector<float> table, alpha;
  bool opaque = true;
  for (const cvc::tf::rgba &c : m.bake(m.resolution)) {
    table.insert(table.end(), {c.r, c.g, c.b});
    alpha.push_back(c.a);
    opaque = opaque && c.a >= 1.f;
  }
  if (opaque)
    alpha.clear(); // an opaque field stays out of the translucent pass
  const bool changed = fc.table.empty() || table != fc.table || alpha != fc.alpha || domain_moved;
  fc.model = std::move(m);
  fc.table = std::move(table);
  fc.alpha = std::move(alpha);
  return changed;
}

// Seed <node>.field_colors with the colormap's ramp when it is empty (a value already there -- a
// restored session, a hot reload's predecessor -- stands) and take it in.
void init_field_colors(cvc::app &a, FieldColors &fc, const std::string &key,
                       const std::string &colormap_key) {
  fc.app = &a;
  fc.key = key;
  fc.colormap_seen = ari::read_or<std::string>(a, colormap_key, "viridis");
  if (ari::read_or<std::string>(a, key, "").empty())
    ari::write<std::string>(
        a, key, cvc::tf::to_string(colormap_model(colormap_or_viridis(fc.colormap_seen))));
  follow_field_colors(a, fc, colormap_key);
}

// The range a field whose colours would otherwise span [lo, hi] is coloured over: the model's
// explicit domain, else [lo, hi]. And a signature of that choice, for a view's colour signature.
std::pair<double, double> field_colors_range(const FieldColors &fc, double lo, double hi) {
  if (!fc.model.domain.automatic)
    return {fc.model.domain.min, fc.model.domain.max};
  return {lo, hi};
}
std::string field_colors_sig(const FieldColors &fc) {
  return fc.model.domain.automatic
             ? std::string("auto")
             : cvc::tf::range_to_string(fc.model.domain.min, fc.model.domain.max);
}

// Publish .range = [lo, hi] (the colours' span under an `auto` domain) and .histogram (`values`
// over it, kFieldColorBins bins) beside the key, unless they were last published from the same
// range and `sig` (what names the values). `mesh` is the mesh `values` hold one value per point
// of, which the contour spectrum and tree are computed on; null when there is none, `why_not`
// saying why. New values stop the old ones' tasks and clear their layers.
void publish_field_colors(cvc::app &a, FieldColors &fc, const std::vector<double> &values,
                          double lo, double hi, const std::string &sig,
                          std::shared_ptr<const cvc::geometry> mesh, const char *why_not = "") {
  if (!std::isfinite(lo) || !std::isfinite(hi))
    return;
  if (hi < lo)
    std::swap(lo, hi);
  const std::string p = cvc::tf::range_to_string(lo, hi) + "|" + sig;
  if (p == fc.published)
    return;
  fc.published = p;
  fc.stop_tasks();
  if (fc.started) {
    try {
      cvc::tf::clear_overlays(cvc::state::instance(a)(fc.key), kMeshLayers);
    } catch (const std::exception &) {
    }
  }
  fc.started = 0;
  fc.lo = lo;
  fc.hi = hi;
  fc.field.reset();
  fc.clamped.reset();
  fc.why_not = why_not;
  if (mesh && mesh->const_points().size() == values.size()) {
    auto f = std::make_shared<cvc::contour_mesh>();
    f->mesh = mesh;
    f->values = values;
    fc.field = std::move(f);
    auto c = std::make_shared<cvc::contour_mesh>();
    c->mesh = std::move(mesh);
    c->values.reserve(values.size());
    for (const double v : values)
      c->values.push_back(v < lo ? lo : (v > hi ? hi : v)); // NaN stays NaN
    fc.clamped = std::move(c);
  } else if (fc.why_not.empty()) {
    fc.why_not = "the values are not one per point of a mesh";
  }
  cvc::tf::overlays ov; // its empty status clears an earlier note (publish_overlays writes it)
  ov.has_range = true;
  ov.range_lo = lo;
  ov.range_hi = hi;
  ov.histogram.assign(kFieldColorBins, 0.0);
  const double span = hi - lo;
  for (const double v : values) {
    if (!std::isfinite(v) || v < lo || v > hi)
      continue;
    const int b = span > 0.0 ? std::min(kFieldColorBins - 1,
                                        static_cast<int>((v - lo) / span * kFieldColorBins))
                             : kFieldColorBins / 2;
    ov.histogram[std::size_t(b)] += 1.0;
  }
  try {
    cvc::tf::publish_overlays(cvc::state::instance(a)(fc.key), ov);
  } catch (const std::exception &) {
  }
  follow_overlay_requests(a, fc);
}

// Show or hide a child of a node. The document can bind only the node's own visibility, so a
// hidden parent hides its children too. The key write is a no-op when unchanged, and
// SceneNode::propagateVisible flips the child's flag without touching its key (showing the
// parent again forces the child on), so reconcile the flag itself as well.
void show_child(cvc::app &a, GeometryNode *child, bool want) {
  if (!child)
    return;
  ari::write<int>(a, child->stateName("visible"), want ? 1 : 0);
  if (child->isVisible() != want)
    child->setVisible(want);
}

// The wall time of a node's last run of work: from the first command taken while idle to idle
// again (every chained command and the jobs they start), published as stats.work_ms.
struct WorkTimer {
  bool running = false;
  std::chrono::steady_clock::time_point t0;
  void start() {
    if (!running) {
      running = true;
      t0 = std::chrono::steady_clock::now();
    }
  }
  // At the end of a tick: when the node has gone idle, publish the time and stop.
  void settle(cvc::app &a, bool idle, const std::string &key) {
    if (running && idle) {
      running = false;
      ari::write<double>(a, key, std::round(ms_since(t0)));
    }
  }
};

// Run queued work on the render thread when the lane has no thread (single-threaded wasm).
void pump(cvc::async_lane &lane) {
  if (!lane.threaded())
    lane.run_deferred(1);
}

// --- requests ------------------------------------------------------------------------------------

// A request key holds one command or several separated by spaces ("load smooth"). The tick takes
// the first and leaves the rest in the key, so each runs after the job before it finishes.
std::string first_word(const std::string &s, std::string *rest) {
  const std::size_t b = s.find_first_not_of(" \t");
  if (b == std::string::npos) {
    rest->clear();
    return std::string();
  }
  const std::size_t e = s.find_first_of(" \t", b);
  const std::size_t r = e == std::string::npos ? e : s.find_first_not_of(" \t", e);
  *rest = r == std::string::npos ? std::string() : s.substr(r);
  return s.substr(b, e == std::string::npos ? e : e - b);
}

// The first command waiting in `key`, consumed ("" when none waits).
std::string take_request(cvc::app &a, const std::string &key) {
  const std::string req = ari::read_or<std::string>(a, key, "");
  if (req.empty())
    return req;
  std::string rest;
  const std::string first = first_word(req, &rest);
  ari::write<std::string>(a, key, rest);
  return first;
}

// --- sources -------------------------------------------------------------------------------------

// Where a node's data comes from, as its source.* keys spell it. A relative `file` resolves
// against `base_dir` (the document's directory).
struct SourceSpec {
  std::string type; // fe_lab: sdf | volume; mesh_lab: mesh
  std::string file;
  std::string state;     // no file: the state key of the dataset it works on (LabData)
  int dim = 0;           // sdf: the grid's N; volume: resample to N^3 (0 = as stored)
  std::string algorithm; // sdf: v1 | v2 | igl
  char up = 'z';         // the dataset's up axis, turned to +z
  bool flip = false;     // then turned upside down
  double height = 0.0;   // > 0: stood on z = 0, centred, its largest extent scaled to this
  std::string base_dir;  // where a relative file resolves
  // Who a sandboxed document's node runs as (SceneNode::sandbox, ARIADNE_SHELL.md 4.12); null for a
  // trusted one. Its file, which its source.* keys name and its programs may write, is checked as
  // it is read (check_source_file), and a model read as a stranger's.
  std::shared_ptr<const ari::ScopePrincipal> sandbox;
  // SH17d-6c the node it is for (its id), and the scope whose process parses its file
  // (SceneNode::process; scene_geometry.h's SceneSourceOrigin): "" reads it here.
  std::string node, process;
  // mesh_lab, a molecule file (.pdb, .ent, .pqr): its surface is the isosurface at `isovalue` of
  // its blur map (cvc::mol::blur, TexMol's GOABlur) with this blobbiness and grid spacing, of its
  // heavy atoms unless `hydrogens`. The defaults are TexMol's: near the van der Waals surface.
  double blobbiness = -2.3442;
  double resolution = 1.0;
  double isovalue = 1.0;
  bool hydrogens = false;
  // What a status line calls it: the file, or the dataset's key.
  const std::string &name() const { return file.empty() ? state : file; }
  std::string sig() const {
    return type + "|" + file + "|" + state + "|" + std::to_string(dim) + "|" + algorithm + "|" +
           up + "|" + (flip ? "1" : "0") + "|" + std::to_string(height) + "|" + base_dir + "|" +
           std::to_string(blobbiness) + "|" + std::to_string(resolution) + "|" +
           std::to_string(isovalue) + "|" + (hydrogens ? "1" : "0") + "|" + process;
  }
};

// --- a lab's dataset -----------------------------------------------------------------------------
//
// A lab's source may be data the app holds on the state tree (docs/roadmap/
// DATA_FROM_STATE_TREE.md) in place of a file: source.state names the key that holds them, seeded
// from the document's source: { data: <name> }, { state: <key> } or { node: <id>, key }
// (node_data_source). While source.file is empty the node follows that key: it takes the data once
// they are there and again each time they change, between its own jobs, and keeps the last ones it
// took while the key holds nothing (a dataset loading again, or closed). Until the first arrive the
// node is empty, its status says what it waits for, and a request waits in its key with it.
struct LabData {
  std::string scope;            // the document's scope, which a relative key resolves in
  std::vector<std::string> own; // the keys this node publishes its results at: never its source
  std::shared_ptr<const ari::ScopePrincipal> sandbox; // SceneNode::sandbox: its own scope's only
  cvc::followed_key seen;
  std::string path;     // the absolute path of the data last taken ("" before the first)
  std::string said;     // the last status follow_lab_data wrote, written once
  bool refused = false; // what the key holds now is not data the node takes: it waits for a change
};

// Whether the key at `path` (through links) holds data now.
bool holds_data(cvc::app &a, const std::string &path) {
  cvc::state *s = path.empty() ? nullptr : a.root().findThroughLinks(path);
  return s && !s->data().empty();
}

// A change at the key `state` names, into `d`. Writes at `status_key` why there is none to take
// while the node has nothing yet (`empty`): `what` ("a mesh") not there.
bool lab_data_changed(cvc::app &a, LabData &L, const std::string &state,
                      cvc::followed_key::pointee_fn pointee, const std::string &status_key,
                      const char *what, bool empty, boost::any &d) {
  const auto say = [&](const std::string &s) {
    if (s != L.said)
      ari::write<std::string>(a, status_key, s);
    L.said = s;
  };
  const std::string path = ari::resolve_bind(L.scope, state);
  if (std::find(L.own.begin(), L.own.end(), path) != L.own.end()) {
    L.refused = true;
    say("error: source.state names this node's own result");
    return false;
  }
  // A scene's text is checked as it mounts (sandbox_scene_refusal); the key can change later.
  if (L.sandbox && !L.sandbox->local() && path.rfind(L.scope + cvc::state::SEPARATOR, 0) != 0) {
    L.refused = true;
    say("error: source.state: " + ari::sandbox_root_refusal(L.sandbox->principal, state, "read"));
    return false;
  }
  if (L.seen.changed(a.root(), path, d, pointee) && !d.empty()) {
    L.refused = false;
    L.said.clear();
    return true;
  }
  if (empty && !L.refused && !holds_data(a, path))
    say(std::string("waiting for ") + what + " at " + state);
  return false;
}

ari::SceneSourceOrigin origin_of(const SourceSpec &s) {
  ari::SceneSourceOrigin o;
  o.node = s.node;
  o.process = s.process;
  o.sandbox = s.sandbox;
  return o;
}

char up_axis(const std::string &s) {
  const char c =
      s.empty() ? 'z' : static_cast<char>(std::tolower(static_cast<unsigned char>(s[0])));
  return (c == 'x' || c == 'y') ? c : 'z';
}

// A source path from a node's key: a URI, an absolute path, or a path relative to the document's
// directory. A relative path found only in the working directory (where a document loaded from a
// string, or run from the repository root, finds its data) is read from there. The built-in
// meshes (stanford.bunny) are read by their extension, so they need no file at all.
ari::ResolvedFile resolve_source_path(cvc::app &app, const std::string &uri,
                                      const std::string &base_dir) {
  ari::ResolvedFile rf = ari::resolve_to_file(app, uri, base_dir);
  if (rf.ok && !base_dir.empty()) {
    std::error_code ec;
    if (!std::filesystem::exists(rf.path, ec)) {
      ari::ResolvedFile cwd = ari::resolve_to_file(app, uri, std::string());
      if (cwd.ok && std::filesystem::exists(cwd.path, ec))
        return cwd;
    }
  }
  return rf;
}

// The file a source names, resolved. A sandboxed document's node (SourceSpec::sandbox, ARIADNE_
// SHELL.md 4.12) reads only what the mount's own files may be: a file it may read (its own
// directory, its fetched set), in a format on the list, and a relative one in its own directory
// only, never the working directory's. Its source.* keys are its programs' and widgets' to write,
// so the file is checked as it is read, not only as the mount opened. Not ok, saying why, when it
// may not.
ari::ResolvedFile resolve_spec_file(cvc::app &app, const SourceSpec &s) {
  if (!s.sandbox)
    return resolve_source_path(app, s.file, s.base_dir);
  if (!ari::sandbox_builtin_mesh(s.file)) {
    std::string why = ari::sandbox_uri_refusal(*s.sandbox, s.file, s.base_dir);
    if (why.empty())
      why = ari::sandbox_format_refusal(s.file);
    if (!why.empty()) {
      ari::ResolvedFile refused;
      refused.error = std::move(why);
      return refused;
    }
  }
  return ari::resolve_to_file(app, s.file, s.base_dir);
}

// Whether `path` is a molecule file the app reads (cvc::mol: .pdb, .ent, .pqr, .xyzr).
bool is_molecule_file(cvc::app &app, const std::string &path) {
  return is_molecule_path(app, path);
}

// A molecule's surface params (SourceSpec says which).
ari::MoleculeSurfaceParams surface_params_of(const SourceSpec &s) {
  ari::MoleculeSurfaceParams p;
  p.blobbiness = s.blobbiness;
  p.resolution = s.resolution;
  p.isovalue = s.isovalue;
  p.hydrogens = s.hydrogens;
  return p;
}

// A source's mesh, read with app's geometry handlers (or, for a molecule file, its blur map's
// isosurface) and placed: turned to z-up (and flipped), then fitted when height > 0. SH17d-6c the
// file of a node in a process of its own (SourceSpec::process) is parsed there, the molecule's
// surface made there too (read_scene_source_mesh, _molecule); placed here.
cvc::geometry load_source_mesh(cvc::app &app, const SourceSpec &s) {
  if (s.file.empty())
    throw std::runtime_error("source.file is empty");
  const ari::ResolvedFile f = resolve_spec_file(app, s);
  if (!f.ok)
    throw std::runtime_error(f.error);
  const ari::SceneSourceOrigin o = origin_of(s);
  cvc::geometry g =
      is_molecule_file(app, f.path)
          ? ari::read_scene_source_molecule(app, o, "source", s.file, f, surface_params_of(s))
          : ari::read_scene_source_mesh(app, o, "source", s.file, f);
  g = s.height > 0.0 ? fit_to_ground(g, s.up, s.flip, static_cast<float>(s.height))
                     : turn_up(g, s.up, s.flip);
  if (g.const_normals().size() != g.const_points().size())
    cvc::compute_vertex_normals(g);
  return g;
}

// A dataset's mesh as the node works on it: the very geometry the app holds when it needs nothing
// (already z-up, no fit, a normal per vertex), else one placed as a file's is, which shares the
// arrays that stay the same. Points alone (no faces) are a mesh too: the skeleton and the other
// tools read only the vertices.
std::shared_ptr<const cvc::geometry> place_data_mesh(std::shared_ptr<const cvc::geometry> in,
                                                     const SourceSpec &s) {
  const bool placed = s.up != 'z' || s.flip || s.height > 0.0;
  const bool normals =
      tri_count(*in) == 0 || in->const_normals().size() == in->const_points().size();
  if (!placed && normals)
    return in;
  auto g = std::make_shared<cvc::geometry>(
      !placed          ? *in
      : s.height > 0.0 ? fit_to_ground(*in, s.up, s.flip, static_cast<float>(s.height))
                       : turn_up(*in, s.up, s.flip));
  if (tri_count(*g) > 0 && g->const_normals().size() != g->const_points().size())
    cvc::compute_vertex_normals(*g);
  return g;
}

// Where a volume source's elements are put: its up axis turned to +z (and flipped), then scaled
// by `s` and moved by `t`. A volume has no mesh to fit before it is meshed, so fit: is applied to
// the elements; an SDF source's mesh was fitted already, and it stays the identity.
struct Placement {
  char up = 'z';
  bool flip = false;
  double s = 1.0;
  double t[3] = {0.0, 0.0, 0.0};
  bool identity() const {
    return up == 'z' && !flip && s == 1.0 && t[0] == 0.0 && t[1] == 0.0 && t[2] == 0.0;
  }
  void apply(const double in[3], double out[3]) const {
    turn_up_point(up, flip, in, out);
    for (int k = 0; k < 3; ++k)
      out[k] = s * out[k] + t[k];
  }
  void apply(cvc::geometry &g) const {
    if (identity())
      return;
    for (auto &p : g.points()) {
      const double in[3] = {p[0], p[1], p[2]};
      double o[3];
      apply(in, o);
      p = {{o[0], o[1], o[2]}};
    }
  }
};

// The placement that turns a volume's box to z-up and, when height > 0, fits it like fit:.
Placement fit_box(const cvc::bounding_box &b, char up, bool flip, double height) {
  Placement P;
  P.up = up;
  P.flip = flip;
  double lo[3], hi[3];
  for (int k = 0; k < 3; ++k) {
    lo[k] = std::numeric_limits<double>::infinity();
    hi[k] = -lo[k];
  }
  for (int i = 0; i < 8; ++i) {
    const double c[3] = {(i & 1) ? b.maxx : b.minx, (i & 2) ? b.maxy : b.miny,
                         (i & 4) ? b.maxz : b.minz};
    double w[3];
    turn_up_point(up, flip, c, w);
    for (int k = 0; k < 3; ++k) {
      lo[k] = std::min(lo[k], w[k]);
      hi[k] = std::max(hi[k], w[k]);
    }
  }
  if (height > 0.0) {
    const double ext = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});
    P.s = ext > 0.0 ? height / ext : 1.0;
    P.t[0] = -0.5 * (lo[0] + hi[0]) * P.s;
    P.t[1] = -0.5 * (lo[1] + hi[1]) * P.s;
    P.t[2] = -lo[2] * P.s;
  }
  return P;
}

// The placement that fits points already turned z-up like fit: (none when height <= 0).
Placement fit_points(const cvc::geometry::points_t &P, double height) {
  Placement F;
  if (!(height > 0.0) || P.empty())
    return F;
  double lo[3], hi[3];
  for (int k = 0; k < 3; ++k) {
    lo[k] = std::numeric_limits<double>::infinity();
    hi[k] = -lo[k];
  }
  for (const auto &p : P)
    for (int k = 0; k < 3; ++k) {
      lo[k] = std::min(lo[k], p[k]);
      hi[k] = std::max(hi[k], p[k]);
    }
  const double ext = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});
  F.s = ext > 0.0 ? height / ext : 1.0;
  F.t[0] = -0.5 * (lo[0] + hi[0]) * F.s;
  F.t[1] = -0.5 * (lo[1] + hi[1]) * F.s;
  F.t[2] = -lo[2] * F.s;
  return F;
}

// The twelve edges of a box, as lines.
cvc::geometry box_lines(const cvc::bounding_box &b) {
  cvc::geometry g;
  for (int i = 0; i < 8; ++i)
    g.points().push_back(
        {(i & 1) ? b.maxx : b.minx, (i & 2) ? b.maxy : b.miny, (i & 4) ? b.maxz : b.minz});
  const int e[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3},
                        {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
  for (const auto &l : e)
    g.lines().push_back({static_cast<cvc::index_t>(l[0]), static_cast<cvc::index_t>(l[1])});
  return g;
}

// --- mesh_lab ------------------------------------------------------------------------------------

bool is_curvature_mode(const std::string &m) {
  return m == "mean" || m == "gaussian" || m == "k1" || m == "k2";
}
bool is_color_job_mode(const std::string &m) {
  return is_curvature_mode(m) || m == "geodesic" || m == "modes";
}
bool is_mesh_op(const std::string &op) {
  return op == "smooth" || op == "decimate" || op == "repair" || op == "orient";
}

// The fewest eigenpairs an eigenmode job computes, so stepping through the first few modes of
// one mesh reuses one solve.
constexpr int kMinSurfaceModes = 10;
constexpr int kMinVolumeModes = 4;
constexpr int kMaxModeIndex = 50;

// Everything a job reads, copied out of state on the render thread before the submit.
struct MeshParams {
  cvc::smooth_params smooth;
  std::uint64_t target_faces = 5000;
  cvc::repair_params repair;
  std::string color_mode;
  cvc::index_t source = 0;
  std::shared_ptr<const cvc::geodesic_solver> solver;  // cached for this mesh version, or null
  int mode = 1;                                        // modes: which eigenfunction
  std::shared_ptr<const cvc::fem::eigen_result> eigen; // cached for this mesh version, or null
  SourceSpec src;                                      // load
  std::shared_ptr<const cvc::geometry> data;           // load: src.state's mesh
};

// The lane -> tick handoff. Results are written before `done` is set and read after.
struct MeshJob {
  std::string op; // smooth | decimate | repair | orient | color | load
  std::uint64_t version = 0;
  std::atomic<bool> done{false};
  std::atomic<bool> cancel{false};
  std::shared_ptr<const cvc::geometry> geom; // the new mesh (mesh ops, load)
  std::string source_sig;                    // load: the source it read
  std::vector<double> field;                 // the colour scalar (op == "color")
  double lo = 0, hi = 0;
  std::shared_ptr<const cvc::geodesic_solver> solver;
  std::shared_ptr<const cvc::fem::eigen_result> eigen;
  std::string status;
};

// --- mesh_lab: the skeleton ----------------------------------------------------------------------
//
// `skeleton` (VOLROVER-LIBRARY-PORTS-ROADMAP.md §2) runs cvc::skeletonize_job on the shown mesh's
// vertices as a sliced task on the app's scheduler (cvc/core/sliced_task.h): about slice_ms of
// work a frame where there are no threads, pool chunks where there are, so a frame never waits on
// it. Its parameters are skeleton_params' table (cvc/geometry/skeleton_params.h) under
// <node>.mesh_ops.skeleton, read when it starts: a missing key is seeded from the node's
// `skeleton:` prop, else the default, and a value that does not parse or is out of range is
// reported in skeleton.status, and nothing runs. The run publishes job_keys' busy, stoppable,
// status, progress, phase and stats.work_ms under the same base. Its hooks (on the scheduler
// thread) hand the result to the tick through a SkeletonRun; the tick draws it in the node's two
// children, publishes info.* and warnings, and puts the parts on the data channel at
// <node>.skeleton.{strands, sheets, helix}. A skeleton is a command like smooth: while it runs the
// other requests wait in the key (`stop` ends it and keeps the last skeleton), so the mesh it reads
// stays the one shown. A new mesh (an operation, a load, a reset) clears the skeleton.
struct SkeletonRun {
  std::shared_ptr<cvc::result_job<cvc::skeleton>> job;
  int pid = -1;           // its sliced task
  std::size_t points = 0; // the vertices it reads
  std::string params;     // the parameters it started with (skeleton_signature)
  // Written by the hooks before `done`, read by the tick after it.
  std::atomic<bool> done{false};
  bool ok = false; // a skeleton in `result`; else `status` says why there is none
  cvc::skeleton result;
  std::string status;
};

struct SkeletonKeys {
  std::string base; // <node>.mesh_ops.skeleton: parameters and job keys
  std::string data; // <node>.skeleton: the data channel
  std::string show_strands, show_sheets;
  std::string points, strands, sheets, clusters, lines, triangles, warnings; // info.*, published
};

// --- mesh_lab: PocketTunnel and SecondaryStructures ----------------------------------------------
//
// `pocket_tunnel` (cvc::pocket_tunnel, docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §3, T5b) and
// `secondary_structures` (cvc::find_secondary_structures) are requests like `skeleton`, run the
// same way on the shown mesh: a sliced task on the app's scheduler; parameters (their tables) under
// <node>.mesh_ops.<request>, read when it starts (a missing key seeded from the node's prop of that
// name, else the default; a bad value reported in status and nothing run); job_keys' busy,
// stoppable, status, progress, phase under the same base; the result drawn in the node's children,
// counted under info.*, its warnings in warnings, and its parts on the data channel at
// <node>.<request>.<part>; `stop` ends a run and keeps the last result; a new mesh clears it. One
// request runs at a time, a skeleton included: the others wait in the key.
//   pocket_tunnel: the shown features' boundary facets, coloured as the legacy library coloured
//     them, in the child <id>_pockets (tag `pockets`, view.show); info.{points, tunnels, pockets,
//     voids, shown, triangles}; data <node>.pocket_tunnel.surface.
//   secondary_structures: the helices' cylinders in <id>_helices and the sheets' polygons in
//     <id>_beta_sheets (tag `secondary`, view.helices and view.sheets); info.{points, helices,
//     sheets, helix_candidates, sheet_candidates, helix_lengths, sheet_areas}; data
//     <node>.secondary_structures.{helices, sheets, skeleton}.
//   curation (cvc::surface_curation, VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V2): the curated
//     surface, a new mesh beside the shown one (which stays), in the child <id>_curated (tag
//     `curated`, view.show); info.{points, tunnels, pockets, voids, filled, kept, triangles}; data
//     <node>.curation.surface.
//   super_secondary (cvc::super_secondary_structures, V3): the largest segments of the mesh's
//     inside in one geometry, a colour each, in the child <id>_segments (tag `segments`,
//     view.show); info.{points, segments, shown, segmented_cells, inside_cells}; data
//     <node>.super_secondary.{segments, surface} (the watertight surface).
template <class R> struct ToolRun {
  std::shared_ptr<cvc::result_job<R>> job;
  int pid = -1;           // its sliced task
  std::size_t points = 0; // the vertices of the mesh it reads
  std::string params;     // the parameters it started with (params_signature)
  // Written by the hooks before `done`, read by the tick after it.
  std::atomic<bool> done{false};
  bool ok = false; // a result in `result`; else `status` says why there is none
  R result;
  std::string status;
};

template <class P, class R> struct LabTool {
  using params_type = P;
  using result_type = R;
  std::string request; // the request that starts it, and its keys' name
  std::string base;    // <node>.mesh_ops.<request>: parameters and job keys
  std::string data;    // <node>.<request>: the data channel
  std::unique_ptr<cvc::job_keys> keys;
  P seed;                          // the node's prop of the request's name, over the defaults
  std::shared_ptr<ToolRun<R>> run; // in flight
  bool have = false;               // the children show a result
};

struct PocketTool : LabTool<cvc::pocket_tunnel_params, cvc::pocket_tunnels> {
  std::weak_ptr<GeometryNode> child;
  std::string show;
};

struct SecondaryTool : LabTool<cvc::secondary_params, cvc::secondary_structures> {
  std::weak_ptr<GeometryNode> helices, sheets;
  std::string show_helices, show_sheets;
};

struct CurationTool : LabTool<cvc::surface_curation_params, cvc::surface_curation_result> {
  std::weak_ptr<GeometryNode> child;
  std::string show;
};

struct SuperSecondaryTool : LabTool<cvc::super_secondary_params, cvc::super_secondary_result> {
  std::weak_ptr<GeometryNode> child;
  std::string show;
  cvc::geometry segments; // the shown segments in one geometry (super_secondary_all)
};

struct MeshKeys {
  std::string request, busy, status, nv, nf;
  std::string smooth_method, smooth_iterations, smooth_lambda, smooth_fix_boundary;
  std::string target_faces, weld, remove_degenerate, remove_unreferenced, orient;
  std::string color_mode, colormap, color_min, color_max, geodesic_source, mode_index;
  std::string source_file, source_state, source_up, source_flip, source_height, work_ms;
  std::string source_blobbiness, source_resolution, source_isovalue, source_hydrogens;
};

struct MeshLabRT {
  cvc::app *app = nullptr;
  std::weak_ptr<GeometryNode> node;
  MeshKeys k;
  std::string base_dir;
  std::shared_ptr<const ari::ScopePrincipal>
      sandbox;              // SceneNode::sandbox: its source.file, checked
  std::string id, process;  // SH17d-6c the node's id and SceneNode::process (SourceSpec's)
  bool single_color = true; // the material's use_single_color, restored when no field shows
  std::shared_ptr<const cvc::geometry> source, current; // immutable snapshots
  std::string source_sig;    // the source keys `source` was read from ("" for a primitive)
  LabData follow;            // source.state, followed while source.file is empty
  std::shared_ptr<const cvc::geometry> data; // the dataset's mesh last taken from it, unplaced
  std::string mesh_key;                      // <node>.mesh: the shown mesh on the data channel
  std::uint64_t version = 0; // bumps on every mesh change
  cvc::index_t top_vertex = 0;
  std::string field_sig; // "<version>|<mode>[|<source or index>]" the shown colour was made for
  std::string colormap;  // the colormap last applied
  FieldColors fc;        // <node>.field_colors: the colours the field maps through
  double field_lo = std::numeric_limits<double>::quiet_NaN(); // the shown field's own range
  double field_hi = std::numeric_limits<double>::quiet_NaN();
  std::shared_ptr<const cvc::geodesic_solver> solver;
  std::uint64_t solver_version = 0;
  std::shared_ptr<const cvc::fem::eigen_result> eigen;
  std::uint64_t eigen_version = 0;
  std::shared_ptr<MeshJob> job;
  WorkTimer work;
  // The skeleton: its children (<id>_strands, <id>_sheets), keys, the parameters the node's
  // `skeleton:` prop seeds, the run in flight, and whether the children show one.
  std::weak_ptr<GeometryNode> strands, sheets;
  SkeletonKeys sk;
  std::unique_ptr<cvc::job_keys> sk_keys;
  cvc::skeleton_params sk_seed;
  std::shared_ptr<SkeletonRun> skel;
  bool have_skeleton = false;
  // PocketTunnel, SecondaryStructures and surface curation, run as the skeleton is.
  PocketTool pt;
  SecondaryTool ss;
  CurationTool cu;
  SuperSecondaryTool sg;
  std::unique_ptr<cvc::async_lane> lane; // last: destroyed (drained, joined) before the rest

  ~MeshLabRT() {
    if (job)
      job->cancel = true;
    if (!app)
      return;
    if (skel && skel->pid >= 0)
      cvc::cancel_sliced_job(*app, skel->pid);
    if (pt.run && pt.run->pid >= 0)
      cvc::cancel_sliced_job(*app, pt.run->pid);
    if (ss.run && ss.run->pid >= 0)
      cvc::cancel_sliced_job(*app, ss.run->pid);
  }
};

// Whether a skeleton, pockets or secondary structures run: the mesh they read stays the one shown.
bool tool_running(const MeshLabRT &rt) {
  return rt.skel || rt.pt.run || rt.ss.run || rt.cu.run || rt.sg.run;
}

SourceSpec mesh_source_from_keys(const MeshLabRT &rt) {
  cvc::app &a = *rt.app;
  SourceSpec s;
  s.type = "mesh";
  s.file = ari::read_or<std::string>(a, rt.k.source_file, "");
  if (s.file.empty())
    s.state = ari::read_or<std::string>(a, rt.k.source_state, "");
  s.up = up_axis(ari::read_or<std::string>(a, rt.k.source_up, "z"));
  s.flip = ari::read_bool_or(a, rt.k.source_flip, 0) != 0;
  const double h = ari::read_or<double>(a, rt.k.source_height, 0.0);
  s.height = std::isfinite(h) && h > 0.0 ? h : 0.0;
  s.base_dir = rt.base_dir;
  s.sandbox = rt.sandbox;
  s.node = rt.id;
  s.process = rt.process;
  s.blobbiness = ari::read_or<double>(a, rt.k.source_blobbiness, s.blobbiness);
  s.resolution = ari::read_or<double>(a, rt.k.source_resolution, s.resolution);
  s.isovalue = ari::read_or<double>(a, rt.k.source_isovalue, s.isovalue);
  s.hydrogens = ari::read_bool_or(a, rt.k.source_hydrogens, 0) != 0;
  return s;
}

void run_mesh_job(cvc::app &app, MeshJob &job, const cvc::geometry &in, const MeshParams &p) {
  const auto t0 = std::chrono::steady_clock::now();
  try {
    if (job.cancel) {
      job.status = "cancelled";
    } else if (job.op == "load") {
      std::shared_ptr<const cvc::geometry> g =
          p.data ? place_data_mesh(p.data, p.src)
                 : std::make_shared<const cvc::geometry>(load_source_mesh(app, p.src));
      if (!p.data && tri_count(*g) == 0)
        throw std::runtime_error("'" + p.src.file + "' has no triangles");
      job.status = "loaded " + p.src.name() + ": " + std::to_string(g->const_points().size()) +
                   " vertices, " + std::to_string(tri_count(*g)) + " faces (" +
                   fmt_ms(ms_since(t0)) + " ms)";
      job.source_sig = p.src.sig();
      job.geom = g;
    } else if (tri_count(in) == 0) { // points alone, a dataset's
      throw std::runtime_error("the mesh has no triangles");
    } else if (job.op == "color") {
      if (p.color_mode == "geodesic") {
        std::shared_ptr<const cvc::geodesic_solver> s = p.solver;
        if (!s)
          s = std::make_shared<cvc::geodesic_solver>(in);
        job.solver = s;
        job.field = s->distance({p.source});
        const std::pair<double, double> r = finite_range(job.field);
        job.lo = 0.0;
        job.hi = r.second;
      } else if (p.color_mode == "modes") {
        // Laplace-Beltrami eigenfunctions of the surface; mode 0 is the constant.
        std::shared_ptr<const cvc::fem::eigen_result> e = p.eigen;
        if (!e || static_cast<int>(e->vectors.size()) <= p.mode)
          e = std::make_shared<cvc::fem::eigen_result>(cvc::fem::laplacian_eigenmodes(
              in, std::max(p.mode + 1, kMinSurfaceModes), cvc::fem::domain::SURFACE));
        job.eigen = e;
        if (static_cast<int>(e->vectors.size()) <= p.mode)
          throw std::runtime_error("the eigensolver returned only " +
                                   std::to_string(e->vectors.size()) + " modes");
        job.field = e->vectors[static_cast<std::size_t>(p.mode)];
        const std::pair<double, double> r = finite_range(job.field);
        job.lo = r.first;
        job.hi = r.second;
      } else {
        const cvc::curvature_kind kind = p.color_mode == "gaussian" ? cvc::curvature_kind::GAUSSIAN
                                         : p.color_mode == "k1" ? cvc::curvature_kind::MAX_PRINCIPAL
                                         : p.color_mode == "k2" ? cvc::curvature_kind::MIN_PRINCIPAL
                                                                : cvc::curvature_kind::MEAN;
        job.field = cvc::vertex_curvature(in, kind);
        const std::pair<double, double> r = cvc::robust_range(job.field);
        job.lo = r.first;
        job.hi = r.second;
      }
      job.status = "coloured by " +
                   (p.color_mode == "modes" ? "mode " + std::to_string(p.mode) : p.color_mode) +
                   " (" + fmt_ms(ms_since(t0)) + " ms)";
    } else {
      auto g = std::make_shared<cvc::geometry>();
      if (job.op == "decimate") {
        cvc::simplify_params sp;
        sp.target_tris = p.target_faces;
        cvc::simplify_result sr;
        *g = cvc::simplify(in, sp, &sr);
        job.status = "decimated " + std::to_string(sr.in_tris) + " -> " +
                     std::to_string(sr.out_tris) + " faces";
      } else {
        g->copy(in, true);
        if (job.op == "smooth") {
          cvc::smooth(*g, p.smooth);
          job.status = "smoothed (" + std::to_string(p.smooth.iterations) + " iterations)";
        } else if (job.op == "repair") {
          const cvc::repair_report r = cvc::repair(*g, p.repair);
          job.status = "repaired: " + std::to_string(r.vertices_removed) + " vertices and " +
                       std::to_string(r.faces_removed) + " faces removed, " +
                       std::to_string(r.faces_flipped) + " faces flipped";
        } else {
          job.status = "oriented: " + std::to_string(cvc::orient_outward(*g)) + " faces flipped";
        }
      }
      job.geom = g;
      job.status += " (" + fmt_ms(ms_since(t0)) + " ms)";
    }
  } catch (const std::exception &e) {
    job.geom.reset();
    job.field.clear();
    job.status = std::string("error: ") + e.what();
  } catch (...) {
    job.geom.reset();
    job.field.clear();
    job.status = "error: unknown exception";
  }
  job.done.store(true, std::memory_order_release);
}

// geodesic.source: a vertex index (clamped to #V-1), or -1 for the highest vertex (the crown of a
// head, the tip of an ear).
cvc::index_t geodesic_source(MeshLabRT &rt) {
  const std::size_t nv = rt.current->const_points().size();
  const double s = ari::read_or<double>(*rt.app, rt.k.geodesic_source, 0.0);
  if (nv == 0 || std::isnan(s))
    return 0;
  if (s < 0.0)
    return rt.top_vertex;
  return static_cast<cvc::index_t>(std::min(s, static_cast<double>(nv - 1)));
}

int mode_index(cvc::app &a, const std::string &key) {
  return to_int_clamped(ari::read_or<double>(a, key, 1.0), 1, kMaxModeIndex, 1);
}

void launch_mesh_job(MeshLabRT &rt, const std::string &op) {
  cvc::app &a = *rt.app;
  MeshParams p;
  const std::string method = ari::read_or<std::string>(a, rt.k.smooth_method, "cotan");
  p.smooth.method = method == "uniform"  ? cvc::smooth_params::UNIFORM_LAPLACIAN
                    : method == "taubin" ? cvc::smooth_params::TAUBIN
                                         : cvc::smooth_params::COTAN_IMPLICIT;
  p.smooth.iterations =
      to_int_clamped(ari::read_or<double>(a, rt.k.smooth_iterations, 3.0), 1, 1000, 3);
  p.smooth.lambda = ari::read_or<double>(a, rt.k.smooth_lambda, 1e-3);
  p.smooth.fix_boundary = ari::read_bool_or(a, rt.k.smooth_fix_boundary, 0) != 0;
  p.target_faces =
      to_count_clamped(ari::read_or<double>(a, rt.k.target_faces, 5000.0), 1.0, 1e12, 5000);
  p.repair.weld_epsilon = ari::read_bool_or(a, rt.k.weld, 1) ? 0.0 : -1.0;
  p.repair.remove_degenerate = ari::read_bool_or(a, rt.k.remove_degenerate, 1) != 0;
  p.repair.remove_unreferenced = ari::read_bool_or(a, rt.k.remove_unreferenced, 1) != 0;
  p.repair.orient = ari::read_bool_or(a, rt.k.orient, 1) != 0;
  p.color_mode = ari::read_or<std::string>(a, rt.k.color_mode, "none");
  p.source = geodesic_source(rt);
  if (rt.solver && rt.solver_version == rt.version)
    p.solver = rt.solver;
  p.mode = mode_index(a, rt.k.mode_index);
  if (rt.eigen && rt.eigen_version == rt.version)
    p.eigen = rt.eigen;
  if (op == "load") {
    p.src = mesh_source_from_keys(rt);
    if (!p.src.state.empty())
      p.data = rt.data;
  }

  auto job = std::make_shared<MeshJob>();
  job->op = op;
  job->version = rt.version;
  rt.job = job;
  ari::write<int>(a, rt.k.busy, 1);
  if (op != "color")
    ari::write<std::string>(a, rt.k.status,
                            op == "load" ? "loading " + p.src.name() + "..." : op + "...");
  std::shared_ptr<const cvc::geometry> in = rt.current;
  if (!rt.lane->submit([app = rt.app, job, in, p]() { run_mesh_job(*app, *job, *in, p); })) {
    job->status = "error: the mesh_lab lane is stopped";
    job->done.store(true, std::memory_order_release);
  }
}

// mesh_ops.busy: 1 while a lane job or a skeleton, pockets or secondary structures run (the
// components grey their commands out).
void publish_mesh_busy(MeshLabRT &rt) {
  ari::write<int>(*rt.app, rt.k.busy, rt.job || tool_running(rt) ? 1 : 0);
}

// The parameters as one line ("robust=0 big_ball_ratio=0.0625 ..."): what a run started with, so
// its end can tell whether the keys changed while it ran.
std::string skeleton_signature(const cvc::skeleton_params &p) {
  std::string sig, v;
  for (const std::string &name : cvc::param_names<cvc::skeleton_params>())
    if (cvc::param_get_text(p, name, v))
      sig += name + "=" + v + " ";
  return sig;
}

// The parameters under skeleton's base (a missing key seeded from the props, else the default;
// the keys' properties written), with what is wrong with them.
cvc::param_result<cvc::skeleton_params> read_skeleton_params(MeshLabRT &rt) {
  try {
    return cvc::params_from_state<cvc::skeleton_params>(ari::write_node(*rt.app, rt.sk.base),
                                                        rt.sk_seed);
  } catch (const std::exception &e) {
    cvc::param_result<cvc::skeleton_params> r;
    r.value = rt.sk_seed;
    r.errors.push_back(e.what());
    return r;
  }
}

void publish_skeleton_info(MeshLabRT &rt, const cvc::skeleton *s, std::size_t points) {
  cvc::app &a = *rt.app;
  const auto count = [&](const std::string &key, std::size_t n) {
    if (s)
      ari::write<double>(a, key, static_cast<double>(n));
    else
      ari::write<std::string>(a, key, "-");
  };
  count(rt.sk.points, points);
  count(rt.sk.strands, s ? static_cast<std::size_t>(s->polylines) : 0);
  count(rt.sk.sheets, s ? static_cast<std::size_t>(s->sheet_clusters) : 0);
  count(rt.sk.clusters, s ? static_cast<std::size_t>(s->clusters) : 0);
  count(rt.sk.lines, s ? s->strands.const_lines().size() : 0);
  count(rt.sk.triangles, s ? s->sheets.const_tris().size() : 0);
  std::string w;
  if (s)
    for (const std::string &line : s->warnings)
      w += (w.empty() ? "" : "\n") + line;
  ari::write<std::string>(a, rt.sk.warnings, w);
}

// The data channel: the skeleton's parts as cvc::geometry (copies share their data), or nothing.
void publish_skeleton_data(MeshLabRT &rt, const cvc::skeleton *s) {
  const std::pair<const char *, const cvc::geometry *> parts[] = {
      {"strands", s ? &s->strands : nullptr},
      {"sheets", s ? &s->sheets : nullptr},
      {"helix", s ? &s->helix : nullptr}};
  for (const auto &p : parts) {
    try {
      ari::write_node(*rt.app, rt.sk.data + "." + p.first)
          .data(p.second ? boost::any(*p.second) : boost::any());
    } catch (const std::exception &) {
    }
  }
}

// Show the children while there is a skeleton, each as its view key says.
void follow_skeleton_view(MeshLabRT &rt) {
  cvc::app &a = *rt.app;
  show_child(a, rt.strands.lock().get(),
             rt.have_skeleton && ari::read_bool_or(a, rt.sk.show_strands, 1) != 0);
  show_child(a, rt.sheets.lock().get(),
             rt.have_skeleton && ari::read_bool_or(a, rt.sk.show_sheets, 1) != 0);
}

// The mesh changed under a skeleton: it is not this mesh's any more.
void clear_skeleton(MeshLabRT &rt) {
  if (!rt.have_skeleton)
    return;
  rt.have_skeleton = false;
  for (const std::weak_ptr<GeometryNode> &w : {rt.strands, rt.sheets})
    if (std::shared_ptr<GeometryNode> c = w.lock())
      swap_geometry(*c, cvc::geometry());
  follow_skeleton_view(rt);
  publish_skeleton_info(rt, nullptr, 0);
  publish_skeleton_data(rt, nullptr);
  ari::write<std::string>(*rt.app, rt.sk_keys->path("status"),
                          "cleared: the mesh changed (run it again)");
}

// `skeleton`: start a run on the shown mesh. False when it did not start (skeleton.status says
// why).
bool launch_skeleton(MeshLabRT &rt) {
  cvc::app &a = *rt.app;
  const cvc::param_result<cvc::skeleton_params> p = read_skeleton_params(rt);
  if (!p.ok()) {
    rt.sk_keys->finished("error: " + p.message());
    return false;
  }
  auto run = std::make_shared<SkeletonRun>();
  run->points = rt.current->const_points().size();
  run->params = skeleton_signature(p.value);
  try {
    run->job = cvc::skeletonize_job(*rt.current, p.value); // stores the points; no work yet
  } catch (const std::exception &e) {
    rt.sk_keys->finished(std::string("error: ") + e.what());
    return false;
  }
  rt.skel = run;
  rt.sk_keys->started("skeleton of " + std::to_string(run->points) + " points...");
  publish_mesh_busy(rt);
  cvc::sliced_task_options o;
  o.kind = "mesh_lab";
  o.subject = "skeleton " + rt.sk.base;
  o.owner = "mesh_lab:" + rt.sk.base;
  // The hooks run on the scheduler thread and touch only the run (never the node or state).
  o.on_done = [run](cvc::sliced_job &) {
    cvc::result_job<cvc::skeleton> &j = *run->job;
    if (j.failed()) {
      run->status = "error: " + j.error();
    } else {
      try {
        run->result = j.take_result();
        run->ok = true;
      } catch (const std::exception &e) {
        run->status = std::string("error: ") + e.what();
      }
    }
    run->done.store(true, std::memory_order_release);
  };
  o.on_cancelled = [run](cvc::sliced_job &) {
    run->status = "stopped";
    run->done.store(true, std::memory_order_release);
  };
  std::string why;
  run->pid = cvc::schedule_sliced_job(a, run->job, o, &why);
  if (run->pid < 0) {
    run->status = "error: the job could not start: " + why;
    run->done.store(true, std::memory_order_release);
  } else {
    rt.sk_keys->pid(run->pid);
  }
  return true;
}

// Draw a finished run, or say why there is nothing to draw: the children, info.*, warnings, the
// data channel, and the job keys' last status.
void apply_skeleton(MeshLabRT &rt, SkeletonRun &run) {
  if (!run.ok) {
    rt.sk_keys->finished(run.status.empty() ? std::string("stopped") : run.status);
    return;
  }
  const cvc::skeleton &s = run.result;
  if (std::shared_ptr<GeometryNode> c = rt.strands.lock())
    swap_geometry(*c, s.strands);
  if (std::shared_ptr<GeometryNode> c = rt.sheets.lock())
    swap_geometry(*c, s.sheets);
  rt.have_skeleton = true;
  follow_skeleton_view(rt);
  publish_skeleton_info(rt, &s, run.points);
  publish_skeleton_data(rt, &s);
  std::string status = "done: " + std::to_string(s.polylines) + " strands, " +
                       std::to_string(s.sheet_clusters) + " sheets (" + std::to_string(s.clusters) +
                       " clusters) from " + std::to_string(run.points) + " points";
  if (!s.warnings.empty())
    status +=
        ", " + std::to_string(s.warnings.size()) + " warning" + (s.warnings.size() == 1 ? "" : "s");
  // A parameter changed while it ran applies to the next run (§1.5): say so.
  if (skeleton_signature(read_skeleton_params(rt).value) != run.params)
    status += "; the parameters changed while it ran: run it again to use them";
  rt.sk_keys->finished(status);
}

// The run in flight: a `stop` at the head of the request key ends it, its progress is published,
// and once its hooks have handed the result over it is drawn. True while it runs.
bool follow_skeleton(MeshLabRT &rt) {
  if (!rt.skel)
    return false;
  cvc::app &a = *rt.app;
  SkeletonRun &run = *rt.skel;
  if (!run.done.load(std::memory_order_acquire)) {
    std::string rest;
    if (first_word(ari::read_or<std::string>(a, rt.k.request, ""), &rest) == "stop") {
      ari::write<std::string>(a, rt.k.request, rest); // what follows the stop waits for the end
      run.job->cancel(); // thread-safe: the step running (or the next) ends it, then on_cancelled
      rt.sk_keys->stopping();
    }
    // A task ended with no hook (cancel_sliced_job, kill_owner, the scheduler's teardown).
    if (!cvc::sliced_job_running(a, run.pid) && !run.done.load(std::memory_order_acquire)) {
      run.status = "stopped";
      run.done.store(true, std::memory_order_release);
    }
  }
  if (!run.done.load(std::memory_order_acquire)) {
    rt.sk_keys->progress(*run.job); // its progress and phase are safe to read while a step runs
    return true;
  }
  const std::shared_ptr<SkeletonRun> done = std::move(rt.skel);
  apply_skeleton(rt, *done);
  publish_mesh_busy(rt);
  return false;
}

// --- mesh_lab: PocketTunnel and SecondaryStructures, the run -------------------------------------

// The parameters as one line ("pockets=3 tunnels=3 ..."): what a run started with, so its end can
// tell whether the keys changed while it ran.
template <class P> std::string params_signature(const P &p) {
  std::string sig, v;
  for (const std::string &name : cvc::param_names<P>())
    if (cvc::param_get_text(p, name, v))
      sig += name + "=" + v + " ";
  return sig;
}

// The parameters under the tool's base (a missing key seeded from the prop, else the default; the
// keys' properties written), with what is wrong with them.
template <class Tool>
cvc::param_result<typename Tool::params_type> read_tool_params(MeshLabRT &rt, Tool &t) {
  using P = typename Tool::params_type;
  try {
    return cvc::params_from_state<P>(ari::write_node(*rt.app, t.base), t.seed);
  } catch (const std::exception &e) {
    cvc::param_result<P> r;
    r.value = t.seed;
    r.errors.push_back(e.what());
    return r;
  }
}

// Start the tool's run of the job `make` makes from its parameters, on the shown mesh. False when
// it did not start (its status says why).
template <class Tool>
bool launch_tool(MeshLabRT &rt, Tool &t,
                 const std::function<std::unique_ptr<cvc::result_job<typename Tool::result_type>>(
                     const typename Tool::params_type &)> &make,
                 const std::string &what) {
  using R = typename Tool::result_type;
  cvc::app &a = *rt.app;
  const auto p = read_tool_params(rt, t);
  if (!p.ok()) {
    t.keys->finished("error: " + p.message());
    return false;
  }
  auto run = std::make_shared<ToolRun<R>>();
  run->points = rt.current->const_points().size();
  run->params = params_signature(p.value);
  try {
    run->job = make(p.value); // stores its input; no work yet
  } catch (const std::exception &e) {
    t.keys->finished(std::string("error: ") + e.what());
    return false;
  }
  t.run = run;
  t.keys->started(what + " of " + std::to_string(run->points) + " points...");
  publish_mesh_busy(rt);
  cvc::sliced_task_options o;
  o.kind = "mesh_lab";
  o.subject = t.request + " " + t.base;
  o.owner = "mesh_lab:" + t.base;
  // The hooks run on the scheduler thread and touch only the run (never the node or state).
  o.on_done = [run](cvc::sliced_job &) {
    cvc::result_job<R> &j = *run->job;
    if (j.failed()) {
      run->status = "error: " + j.error();
    } else {
      try {
        run->result = j.take_result();
        run->ok = true;
      } catch (const std::exception &e) {
        run->status = std::string("error: ") + e.what();
      }
    }
    run->done.store(true, std::memory_order_release);
  };
  o.on_cancelled = [run](cvc::sliced_job &) {
    run->status = "stopped";
    run->done.store(true, std::memory_order_release);
  };
  std::string why;
  run->pid = cvc::schedule_sliced_job(a, run->job, o, &why);
  if (run->pid < 0) {
    run->status = "error: the job could not start: " + why;
    run->done.store(true, std::memory_order_release);
  } else {
    t.keys->pid(run->pid);
  }
  return true;
}

// The tool's run in flight: a `stop` at the head of the request key ends it, and its progress is
// published. Once its hooks have handed the result over, the run, taken off the tool; else null.
template <class Tool>
std::shared_ptr<ToolRun<typename Tool::result_type>> follow_tool(MeshLabRT &rt, Tool &t) {
  if (!t.run)
    return nullptr;
  cvc::app &a = *rt.app;
  auto &run = *t.run;
  if (!run.done.load(std::memory_order_acquire)) {
    std::string rest;
    if (first_word(ari::read_or<std::string>(a, rt.k.request, ""), &rest) == "stop") {
      ari::write<std::string>(a, rt.k.request, rest); // what follows the stop waits for the end
      run.job->cancel(); // thread-safe: the step running (or the next) ends it, then on_cancelled
      t.keys->stopping();
    }
    // A task ended with no hook (cancel_sliced_job, kill_owner, the scheduler's teardown).
    if (!cvc::sliced_job_running(a, run.pid) && !run.done.load(std::memory_order_acquire)) {
      run.status = "stopped";
      run.done.store(true, std::memory_order_release);
    }
  }
  if (!run.done.load(std::memory_order_acquire)) {
    t.keys->progress(*run.job); // its progress and phase are safe to read while a step runs
    return nullptr;
  }
  return std::move(t.run);
}

// A count under info.*, or "-" with no result.
void publish_count(cvc::app &a, const std::string &base, const char *key, bool have, double n) {
  const std::string path = ari::resolve_bind(base, key);
  if (have)
    ari::write<double>(a, path, n);
  else
    ari::write<std::string>(a, path, "-");
}

void publish_warnings(cvc::app &a, const std::string &base, const std::vector<std::string> *w) {
  std::string text;
  if (w)
    for (const std::string &line : *w)
      text += (text.empty() ? "" : "\n") + line;
  ari::write<std::string>(a, ari::resolve_bind(base, "warnings"), text);
}

// Parts on the data channel at <data>.<name> (copies share their data), or nothing.
void publish_parts(cvc::app &a, const std::string &data,
                   std::initializer_list<std::pair<const char *, const cvc::geometry *>> parts) {
  for (const auto &p : parts) {
    try {
      ari::write_node(a, data + "." + p.first)
          .data(p.second ? boost::any(*p.second) : boost::any());
    } catch (const std::exception &) {
    }
  }
}

// The status of a finished run: `done`, its warnings counted, and a note when a parameter changed
// while it ran (it applies to the next run, §1.5).
template <class Tool>
std::string finished_status(MeshLabRT &rt, Tool &t, std::string done, std::size_t warnings,
                            const std::string &started_with) {
  if (warnings)
    done += ", " + std::to_string(warnings) + " warning" + (warnings == 1 ? "" : "s");
  if (params_signature(read_tool_params(rt, t).value) != started_with)
    done += "; the parameters changed while it ran: run it again to use them";
  return done;
}

// Reads `prop` (a map of the table's fields) into the tool's seed; a bad one is a realize warning.
template <class Tool>
void seed_tool(Tool &t, const ari::Value &props, const char *prop,
               const std::function<void(const std::string &)> &warn) {
  using P = typename Tool::params_type;
  const ari::Value *sp = props.find(prop);
  if (!sp)
    return;
  std::vector<std::pair<std::string, std::string>> given;
  if (sp->is_map())
    for (const ari::Value::Entry &e : sp->entries)
      given.emplace_back(e.first, e.second.is_scalar() ? e.second.scalar : std::string("?"));
  const cvc::param_result<P> r = cvc::params_from_strings(given, t.seed);
  if (!sp->is_map())
    warn(std::string(prop) + ": wants a map of its parameters; ignored");
  else if (!r.ok())
    warn(std::string(prop) + ": " + r.message() + " (the defaults stand for those)");
  else
    t.seed = r.value;
}

// ... pocket_tunnel ...

void publish_pocket_info(MeshLabRT &rt, const cvc::pocket_tunnels *r, std::size_t points) {
  cvc::app &a = *rt.app;
  const std::string &b = rt.pt.base;
  int shown = 0;
  if (r)
    for (const cvc::pocket_feature &f : r->features)
      shown += f.shown >= 0;
  publish_count(a, b, "info.points", r != nullptr, double(points));
  publish_count(a, b, "info.tunnels", r != nullptr, r ? r->tunnels : 0);
  publish_count(a, b, "info.pockets", r != nullptr, r ? r->pockets : 0);
  publish_count(a, b, "info.voids", r != nullptr, r ? r->voids : 0);
  publish_count(a, b, "info.shown", r != nullptr, shown);
  publish_count(a, b, "info.triangles", r != nullptr,
                r ? double(r->surface.const_tris().size()) : 0.0);
  publish_warnings(a, b, r ? &r->warnings : nullptr);
  publish_parts(a, rt.pt.data, {{"surface", r ? &r->surface : nullptr}});
}

void follow_pocket_view(MeshLabRT &rt) {
  cvc::app &a = *rt.app;
  show_child(a, rt.pt.child.lock().get(), rt.pt.have && ari::read_bool_or(a, rt.pt.show, 1) != 0);
}

// The mesh changed under the features: they are not this mesh's any more.
void clear_pockets(MeshLabRT &rt) {
  if (!rt.pt.have)
    return;
  rt.pt.have = false;
  if (std::shared_ptr<GeometryNode> c = rt.pt.child.lock())
    swap_geometry(*c, cvc::geometry());
  follow_pocket_view(rt);
  publish_pocket_info(rt, nullptr, 0);
  ari::write<std::string>(*rt.app, rt.pt.keys->path("status"),
                          "cleared: the mesh changed (run it again)");
}

bool launch_pockets(MeshLabRT &rt) {
  const std::shared_ptr<const cvc::geometry> mesh = rt.current;
  return launch_tool(
      rt, rt.pt,
      [mesh](const cvc::pocket_tunnel_params &p) { return cvc::pocket_tunnel_job(*mesh, p); },
      "pockets and tunnels");
}

void apply_pockets(MeshLabRT &rt, ToolRun<cvc::pocket_tunnels> &run) {
  if (!run.ok) {
    rt.pt.keys->finished(run.status.empty() ? std::string("stopped") : run.status);
    return;
  }
  const cvc::pocket_tunnels &r = run.result;
  if (std::shared_ptr<GeometryNode> c = rt.pt.child.lock())
    swap_geometry(*c, r.surface);
  rt.pt.have = true;
  follow_pocket_view(rt);
  publish_pocket_info(rt, &r, run.points);
  int shown = 0;
  for (const cvc::pocket_feature &f : r.features)
    shown += f.shown >= 0;
  rt.pt.keys->finished(finished_status(
      rt, rt.pt,
      "done: " + std::to_string(r.tunnels) + " tunnels, " + std::to_string(r.pockets) +
          " pockets, " + std::to_string(r.voids) + " voids (" + std::to_string(shown) +
          " shown) from " + std::to_string(run.points) + " points",
      r.warnings.size(), run.params));
}

void follow_pockets(MeshLabRT &rt) {
  if (const auto done = follow_tool(rt, rt.pt)) {
    apply_pockets(rt, *done);
    publish_mesh_busy(rt);
  }
}

// ... secondary_structures ...

// Numbers as text, a space between: "21.4 18.2 9.75".
std::string number_list(const std::vector<double> &v) {
  std::string out;
  for (double x : v)
    out += (out.empty() ? "" : " ") + fmt_value(x);
  return out;
}

void publish_secondary_info(MeshLabRT &rt, const cvc::secondary_structures *s, std::size_t points) {
  cvc::app &a = *rt.app;
  const std::string &b = rt.ss.base;
  publish_count(a, b, "info.points", s != nullptr, double(points));
  publish_count(a, b, "info.helices", s != nullptr, s ? double(s->helices.size()) : 0.0);
  publish_count(a, b, "info.sheets", s != nullptr, s ? double(s->sheets.size()) : 0.0);
  publish_count(a, b, "info.helix_candidates", s != nullptr, s ? s->helix_candidates : 0);
  publish_count(a, b, "info.sheet_candidates", s != nullptr, s ? s->sheet_candidates : 0);
  std::vector<double> lengths, areas;
  if (s) {
    for (const cvc::secondary_helix &h : s->helices)
      lengths.push_back(h.length);
    for (const cvc::secondary_sheet &sh : s->sheets)
      areas.push_back(sh.area);
  }
  ari::write<std::string>(a, ari::resolve_bind(b, "info.helix_lengths"),
                          s ? number_list(lengths) : std::string("-"));
  ari::write<std::string>(a, ari::resolve_bind(b, "info.sheet_areas"),
                          s ? number_list(areas) : std::string("-"));
  publish_warnings(a, b, s ? &s->warnings : nullptr);
  publish_parts(a, rt.ss.data,
                {{"helices", s ? &s->helix_geometry : nullptr},
                 {"sheets", s ? &s->sheet_geometry : nullptr},
                 {"skeleton", s ? &s->skeleton_geometry : nullptr}});
}

void follow_secondary_view(MeshLabRT &rt) {
  cvc::app &a = *rt.app;
  show_child(a, rt.ss.helices.lock().get(),
             rt.ss.have && ari::read_bool_or(a, rt.ss.show_helices, 1) != 0);
  show_child(a, rt.ss.sheets.lock().get(),
             rt.ss.have && ari::read_bool_or(a, rt.ss.show_sheets, 1) != 0);
}

void clear_secondary(MeshLabRT &rt) {
  if (!rt.ss.have)
    return;
  rt.ss.have = false;
  for (const std::weak_ptr<GeometryNode> &w : {rt.ss.helices, rt.ss.sheets})
    if (std::shared_ptr<GeometryNode> c = w.lock())
      swap_geometry(*c, cvc::geometry());
  follow_secondary_view(rt);
  publish_secondary_info(rt, nullptr, 0);
  ari::write<std::string>(*rt.app, rt.ss.keys->path("status"),
                          "cleared: the mesh changed (run it again)");
}

bool launch_secondary(MeshLabRT &rt) {
  cvc::app *const a = rt.app;
  const std::shared_ptr<const cvc::geometry> mesh = rt.current;
  return launch_tool(
      rt, rt.ss,
      [a, mesh](const cvc::secondary_params &p) {
        return cvc::find_secondary_structures_job(*a, *mesh, p);
      },
      "secondary structures");
}

void apply_secondary(MeshLabRT &rt, ToolRun<cvc::secondary_structures> &run) {
  if (!run.ok) {
    rt.ss.keys->finished(run.status.empty() ? std::string("stopped") : run.status);
    return;
  }
  const cvc::secondary_structures &s = run.result;
  if (std::shared_ptr<GeometryNode> c = rt.ss.helices.lock())
    swap_geometry(*c, s.helix_geometry);
  if (std::shared_ptr<GeometryNode> c = rt.ss.sheets.lock())
    swap_geometry(*c, s.sheet_geometry);
  rt.ss.have = true;
  follow_secondary_view(rt);
  publish_secondary_info(rt, &s, run.points);
  rt.ss.keys->finished(finished_status(rt, rt.ss,
                                       "done: " + std::to_string(s.helices.size()) + " helices, " +
                                           std::to_string(s.sheets.size()) + " sheets from " +
                                           std::to_string(run.points) + " points",
                                       s.warnings.size(), run.params));
}

void follow_secondary(MeshLabRT &rt) {
  if (const auto done = follow_tool(rt, rt.ss)) {
    apply_secondary(rt, *done);
    publish_mesh_busy(rt);
  }
}

// ... curation ...

void publish_curation_info(MeshLabRT &rt, const cvc::surface_curation_result *r,
                           std::size_t points) {
  cvc::app &a = *rt.app;
  const std::string &b = rt.cu.base;
  int kept = 0;
  if (r)
    for (const cvc::curation_feature &f : r->features)
      kept += f.kept;
  publish_count(a, b, "info.points", r != nullptr, double(points));
  publish_count(a, b, "info.tunnels", r != nullptr, r ? r->tunnels : 0);
  publish_count(a, b, "info.pockets", r != nullptr, r ? r->pockets : 0);
  publish_count(a, b, "info.voids", r != nullptr, r ? r->voids : 0);
  publish_count(a, b, "info.filled", r != nullptr, r ? r->filled : 0);
  publish_count(a, b, "info.kept", r != nullptr, kept);
  publish_count(a, b, "info.triangles", r != nullptr,
                r ? double(r->surface.const_tris().size()) : 0.0);
  publish_warnings(a, b, r ? &r->warnings : nullptr);
  publish_parts(a, rt.cu.data, {{"surface", r ? &r->surface : nullptr}});
}

void follow_curation_view(MeshLabRT &rt) {
  cvc::app &a = *rt.app;
  show_child(a, rt.cu.child.lock().get(), rt.cu.have && ari::read_bool_or(a, rt.cu.show, 1) != 0);
}

// The mesh changed under the curated surface: it is not this mesh's any more.
void clear_curation(MeshLabRT &rt) {
  if (!rt.cu.have)
    return;
  rt.cu.have = false;
  if (std::shared_ptr<GeometryNode> c = rt.cu.child.lock())
    swap_geometry(*c, cvc::geometry());
  follow_curation_view(rt);
  publish_curation_info(rt, nullptr, 0);
  ari::write<std::string>(*rt.app, rt.cu.keys->path("status"),
                          "cleared: the mesh changed (run it again)");
}

bool launch_curation(MeshLabRT &rt) {
  const std::shared_ptr<const cvc::geometry> mesh = rt.current;
  return launch_tool(
      rt, rt.cu,
      [mesh](const cvc::surface_curation_params &p) { return cvc::surface_curation_job(*mesh, p); },
      "surface curation");
}

void apply_curation(MeshLabRT &rt, ToolRun<cvc::surface_curation_result> &run) {
  if (!run.ok) {
    rt.cu.keys->finished(run.status.empty() ? std::string("stopped") : run.status);
    return;
  }
  const cvc::surface_curation_result &r = run.result;
  if (std::shared_ptr<GeometryNode> c = rt.cu.child.lock())
    swap_geometry(*c, r.surface);
  rt.cu.have = true;
  follow_curation_view(rt);
  publish_curation_info(rt, &r, run.points);
  rt.cu.keys->finished(finished_status(
      rt, rt.cu,
      "done: " + std::to_string(r.filled) + " of " + std::to_string(r.features.size()) +
          " features filled, " + std::to_string(r.surface.const_tris().size()) +
          " triangles from " + std::to_string(run.points) + " points",
      r.warnings.size(), run.params));
}

void follow_curation(MeshLabRT &rt) {
  if (const auto done = follow_tool(rt, rt.cu)) {
    apply_curation(rt, *done);
    publish_mesh_busy(rt);
  }
}

// ... super_secondary ...

void publish_super_secondary_info(MeshLabRT &rt, const cvc::super_secondary_result *r,
                                  std::size_t points) {
  cvc::app &a = *rt.app;
  const std::string &b = rt.sg.base;
  publish_count(a, b, "info.points", r != nullptr, double(points));
  publish_count(a, b, "info.segments", r != nullptr, r ? double(r->features.size()) : 0.0);
  publish_count(a, b, "info.shown", r != nullptr, r ? double(r->segments.size()) : 0.0);
  publish_count(a, b, "info.segmented_cells", r != nullptr, r ? double(r->segmented_cells) : 0.0);
  publish_count(a, b, "info.inside_cells", r != nullptr, r ? double(r->inside_cells) : 0.0);
  publish_warnings(a, b, r ? &r->warnings : nullptr);
  publish_parts(
      a, rt.sg.data,
      {{"segments", r ? &rt.sg.segments : nullptr}, {"surface", r ? &r->surface : nullptr}});
}

void follow_super_secondary_view(MeshLabRT &rt) {
  cvc::app &a = *rt.app;
  show_child(a, rt.sg.child.lock().get(), rt.sg.have && ari::read_bool_or(a, rt.sg.show, 1) != 0);
}

// The mesh changed under the segments: they are not this mesh's any more.
void clear_super_secondary(MeshLabRT &rt) {
  if (!rt.sg.have)
    return;
  rt.sg.have = false;
  rt.sg.segments = cvc::geometry();
  if (std::shared_ptr<GeometryNode> c = rt.sg.child.lock())
    swap_geometry(*c, cvc::geometry());
  follow_super_secondary_view(rt);
  publish_super_secondary_info(rt, nullptr, 0);
  ari::write<std::string>(*rt.app, rt.sg.keys->path("status"),
                          "cleared: the mesh changed (run it again)");
}

bool launch_super_secondary(MeshLabRT &rt) {
  const std::shared_ptr<const cvc::geometry> mesh = rt.current;
  return launch_tool(
      rt, rt.sg,
      [mesh](const cvc::super_secondary_params &p) { return cvc::super_secondary_job(*mesh, p); },
      "super-secondary structures");
}

void apply_super_secondary(MeshLabRT &rt, ToolRun<cvc::super_secondary_result> &run) {
  if (!run.ok) {
    rt.sg.keys->finished(run.status.empty() ? std::string("stopped") : run.status);
    return;
  }
  const cvc::super_secondary_result &r = run.result;
  rt.sg.segments = cvc::super_secondary_all(r.segments);
  if (std::shared_ptr<GeometryNode> c = rt.sg.child.lock())
    swap_geometry(*c, rt.sg.segments);
  rt.sg.have = true;
  follow_super_secondary_view(rt);
  publish_super_secondary_info(rt, &r, run.points);
  rt.sg.keys->finished(finished_status(rt, rt.sg,
                                       "done: " + std::to_string(r.features.size()) +
                                           " segments (" + std::to_string(r.segments.size()) +
                                           " shown) from " + std::to_string(run.points) + " points",
                                       r.warnings.size(), run.params));
}

void follow_super_secondary(MeshLabRT &rt) {
  if (const auto done = follow_tool(rt, rt.sg)) {
    apply_super_secondary(rt, *done);
    publish_mesh_busy(rt);
  }
}

void publish_mesh_stats(MeshLabRT &rt) {
  ari::write<double>(*rt.app, rt.k.nv, static_cast<double>(rt.current->const_points().size()));
  ari::write<double>(*rt.app, rt.k.nf, static_cast<double>(tri_count(*rt.current)));
}

// Whether the node has a mesh: not before the first from its dataset (source.state) has come.
bool have_mesh(const MeshLabRT &rt) { return !rt.current->const_points().empty(); }

// Make `g` the current mesh (its stats published), without touching the node.
void adopt_mesh(MeshLabRT &rt, std::shared_ptr<const cvc::geometry> g) {
  rt.current = std::move(g);
  ++rt.version;
  const auto &P = rt.current->const_points();
  rt.top_vertex = 0;
  for (std::size_t i = 1; i < P.size(); ++i)
    if (P[i][2] > P[rt.top_vertex][2])
      rt.top_vertex = static_cast<cvc::index_t>(i);
  publish_mesh_stats(rt);
  // The shown mesh itself, for other nodes and programs (source: { node }, state-data-get).
  try {
    ari::write_node(*rt.app, rt.mesh_key)
        .data(have_mesh(rt) ? boost::any(rt.current) : boost::any());
  } catch (const std::exception &) {
  }
}

void set_mesh(MeshLabRT &rt, GeometryNode &node, std::shared_ptr<const cvc::geometry> g) {
  adopt_mesh(rt, std::move(g));
  hide_field(node, rt.single_color); // the colour follower recomputes it for the new mesh
  // A dataset may be quads or an element mesh where the last one was triangles: a filled mode
  // follows the faces, and the points or wireframe the user picked stay.
  const GeometryRenderMode mode = node.getRenderMode();
  const bool filled = mode != GeometryRenderMode::POINTS && mode != GeometryRenderMode::LINES;
  const bool faces = tri_count(*rt.current) > 0 || !rt.current->const_tets().empty() ||
                     !rt.current->const_hexs().empty();
  swap_geometry(node, *rt.current, !(filled && faces));
  clear_skeleton(rt);
  clear_pockets(rt);
  clear_secondary(rt);
  clear_curation(rt);
  clear_super_secondary(rt);
}

void apply_mesh_job(MeshLabRT &rt, GeometryNode &node, MeshJob &j) {
  cvc::app &a = *rt.app;
  if (j.op == "color") {
    if (j.solver) {
      rt.solver = j.solver;
      rt.solver_version = j.version;
    }
    if (j.eigen) {
      rt.eigen = j.eigen;
      rt.eigen_version = j.version;
    }
    if (!j.field.empty()) {
      rt.colormap = ari::read_or<std::string>(a, rt.k.colormap, "viridis");
      rt.field_lo = j.lo;
      rt.field_hi = j.hi;
      const std::pair<double, double> r = field_colors_range(rt.fc, j.lo, j.hi);
      show_field(node, j.field, colormap_or_viridis(rt.colormap), r.first, r.second);
      ari::write<double>(a, rt.k.color_min, r.first);
      ari::write<double>(a, rt.k.color_max, r.second);
      publish_field_colors(a, rt.fc, j.field, j.lo, j.hi, rt.field_sig, rt.current);
    }
  } else if (j.op == "load") {
    if (j.geom) {
      rt.source = j.geom;
      rt.source_sig = j.source_sig;
      set_mesh(rt, node, rt.source);
    } else {
      rt.follow.refused = true; // a dataset that could not be placed: wait for its next change
    }
  } else if (j.geom) {
    set_mesh(rt, node, j.geom);
  }
  ari::write<std::string>(a, rt.k.status, j.status);
  publish_mesh_busy(rt); // the job is off rt.job by now
}

// What the colour shown must have been made for: "<version>|<mode>[|<source or index>]".
std::string mesh_color_signature(MeshLabRT &rt) {
  cvc::app &a = *rt.app;
  const std::string mode = ari::read_or<std::string>(a, rt.k.color_mode, "none");
  std::string sig = std::to_string(rt.version) + "|" + mode;
  if (mode == "geodesic")
    sig += "|" + std::to_string(geodesic_source(rt));
  else if (mode == "modes")
    sig += "|" + std::to_string(mode_index(a, rt.k.mode_index));
  return sig;
}

// Follow color.mode / color.colormap / geodesic.source / modes.index: a changed signature
// recomputes the scalar off-thread; a colormap change alone recolours in place.
void follow_mesh_color(MeshLabRT &rt, GeometryNode &node) {
  cvc::app &a = *rt.app;
  const std::string mode = ari::read_or<std::string>(a, rt.k.color_mode, "none");
  const std::string sig = mesh_color_signature(rt);
  if (sig != rt.field_sig) {
    rt.field_sig = sig;
    if (is_color_job_mode(mode)) {
      launch_mesh_job(rt, "color");
      return;
    }
    if (!mode.empty() && mode != "none")
      ari::write<std::string>(a, rt.k.status, "unknown color.mode '" + mode + "'");
    hide_field(node, rt.single_color);
    rt.field_lo = rt.field_hi = std::numeric_limits<double>::quiet_NaN();
    ari::write<std::string>(a, rt.k.color_min, "-");
    ari::write<std::string>(a, rt.k.color_max, "-");
  }
  // The field's colours: color.colormap resets <node>.field_colors to its ramp, and an edited
  // ramp or domain recolours in place.
  rt.colormap = ari::read_or<std::string>(a, rt.k.colormap, "viridis");
  if (follow_field_colors(a, rt.fc, rt.k.colormap)) {
    node.setColorTable(rt.fc.table, rt.fc.alpha);
    if (node.hasScalarField() && std::isfinite(rt.field_lo)) {
      const std::pair<double, double> r = field_colors_range(rt.fc, rt.field_lo, rt.field_hi);
      node.setScalarRange(r.first, r.second);
      ari::write<double>(a, rt.k.color_min, r.first);
      ari::write<double>(a, rt.k.color_max, r.second);
    }
  }
}

// One command from the request key. True when it started a job (the rest waits for it).
bool run_mesh_request(MeshLabRT &rt, GeometryNode &node, const std::string &req) {
  cvc::app &a = *rt.app;
  if (is_mesh_op(req)) {
    launch_mesh_job(rt, req);
    return true;
  }
  if (req == "load" || req == "reload") {
    // load reads the source.* keys again only when they changed; otherwise it is a reset, so a
    // gallery stepping between items of one mesh never re-reads its file.
    const SourceSpec s = mesh_source_from_keys(rt);
    if (s.name().empty()) {
      ari::write<std::string>(a, rt.k.status, "source.file is empty: nothing to load");
    } else if (!s.state.empty() &&
               (!rt.data || rt.follow.path != ari::resolve_bind(rt.follow.scope, s.state))) {
      // The tick takes the dataset once it is there (follow_mesh_data).
      ari::write<std::string>(a, rt.k.status, "waiting for a mesh at " + s.state);
    } else if (req == "reload" || s.sig() != rt.source_sig) {
      launch_mesh_job(rt, "load");
      return true;
    } else {
      // Back to the source mesh; when it is still the one shown, keep its caches (an
      // eigendecomposition, a geodesic solver) by leaving the mesh version alone.
      if (rt.current != rt.source)
        set_mesh(rt, node, rt.source);
      ari::write<std::string>(a, rt.k.status, "the source mesh (unchanged)");
    }
  } else if (req == "reset") {
    set_mesh(rt, node, rt.source);
    ari::write<std::string>(a, rt.k.status, "reset to the source mesh");
  } else if (req == "curvature") {
    // Colour by curvature now: switch a non-curvature mode to mean, or recompute this one.
    if (is_curvature_mode(ari::read_or<std::string>(a, rt.k.color_mode, "none")))
      rt.field_sig.clear();
    else
      ari::write<std::string>(a, rt.k.color_mode, "mean");
  } else if (req == "skeleton") {
    return launch_skeleton(rt);
  } else if (req == "pocket_tunnel") {
    return launch_pockets(rt);
  } else if (req == "secondary_structures") {
    return launch_secondary(rt);
  } else if (req == "curation") {
    return launch_curation(rt);
  } else if (req == "super_secondary") {
    return launch_super_secondary(rt);
  } else if (req == "stop") {
    ari::write<std::string>(a, rt.k.status, "nothing to stop");
  } else {
    ari::write<std::string>(a, rt.k.status, "unknown request '" + req + "'");
  }
  return false;
}

// The dataset source.state names, while source.file is empty: its mesh, taken once it is there and
// again each time it changes, with no job or tool running (they read the mesh shown). The same mesh
// written again changes nothing. True when it started a load.
bool follow_mesh_data(MeshLabRT &rt) {
  cvc::app &a = *rt.app;
  const std::string state = ari::read_or<std::string>(a, rt.k.source_state, "");
  if (state.empty() || !ari::read_or<std::string>(a, rt.k.source_file, "").empty()) {
    rt.follow.seen.reset(); // a file: an emptied source.file takes the dataset up again
    return false;
  }
  boost::any d;
  if (!lab_data_changed(a, rt.follow, state, geometry_payload_pointee, rt.k.status, "a mesh",
                        !have_mesh(rt), d))
    return false;
  const SourceSpec s = mesh_source_from_keys(rt);
  const std::shared_ptr<const cvc::geometry> g = geometry_payload(d);
  if (!g || g->const_points().empty()) {
    rt.follow.refused = true;
    ari::write<std::string>(a, rt.k.status,
                            "error: " + s.state + (g ? " holds an empty mesh" : " holds no mesh"));
    return false;
  }
  rt.follow.path = ari::resolve_bind(rt.follow.scope, s.state);
  if (g == rt.data && s.sig() == rt.source_sig)
    return false;
  rt.data = g;
  rt.work.start();
  launch_mesh_job(rt, "load");
  return true;
}

// Whether the node waits for its dataset's first mesh (the requests wait with it).
bool awaiting_mesh(const MeshLabRT &rt) {
  return !have_mesh(rt) && ari::read_or<std::string>(*rt.app, rt.k.source_file, "").empty() &&
         !ari::read_or<std::string>(*rt.app, rt.k.source_state, "").empty();
}

void tick_mesh_lab(MeshLabRT &rt) {
  std::shared_ptr<GeometryNode> node = rt.node.lock();
  if (!node)
    return;
  cvc::app &a = *rt.app;
  pump(*rt.lane);
  // The skeleton, pockets and secondary structures first, so a stop and their progress go through
  // while a colour job runs too.
  follow_skeleton(rt);
  follow_skeleton_view(rt);
  follow_pockets(rt);
  follow_pocket_view(rt);
  follow_secondary(rt);
  follow_secondary_view(rt);
  follow_curation(rt);
  follow_curation_view(rt);
  follow_super_secondary(rt);
  follow_super_secondary_view(rt);
  if (rt.job) {
    if (!rt.job->done.load(std::memory_order_acquire))
      return; // one job at a time; a request waits in its key
    std::shared_ptr<MeshJob> j = std::move(rt.job);
    apply_mesh_job(rt, *node, *j);
  }
  if (!tool_running(rt) && follow_mesh_data(rt))
    return;
  if (awaiting_mesh(rt)) {
    std::string rest; // a stop drops what waits
    if (first_word(ari::read_or<std::string>(a, rt.k.request, ""), &rest) == "stop")
      ari::write<std::string>(a, rt.k.request, std::string());
    return;
  }
  // Instant commands run back to back; one that starts a job leaves the rest waiting, and so does
  // a skeleton, pockets or secondary structures running (each reads the mesh shown).
  for (int i = 0; i < 16 && !tool_running(rt); ++i) {
    const std::string req = take_request(a, rt.k.request);
    if (req.empty())
      break;
    rt.work.start();
    if (run_mesh_request(rt, *node, req))
      return;
  }
  follow_mesh_color(rt, *node);
  rt.work.settle(a, !rt.job && !tool_running(rt), rt.k.work_ms);
}

// Whether the node still has work that will change what it draws (RealizedScene::pending_work): a
// request waiting, a job, a skeleton, pockets or secondary structures running, a colour not made
// for the mesh and mode shown yet.
bool mesh_lab_settling(MeshLabRT &rt) {
  if (awaiting_mesh(rt)) // its dataset there, and not taken yet (wait_for_datasets: loading)
    return rt.job || (!rt.follow.refused &&
                      holds_data(*rt.app, ari::resolve_bind(rt.follow.scope,
                                                            ari::read_or<std::string>(
                                                                *rt.app, rt.k.source_state, ""))));
  return rt.job || tool_running(rt) ||
         !ari::read_or<std::string>(*rt.app, rt.k.request, "").empty() ||
         mesh_color_signature(rt) != rt.field_sig;
}

// type: mesh_lab
std::shared_ptr<GraphicsNode> realize_mesh_lab(SceneGraph &sg, const ari::SceneNode &n,
                                               GraphicsNode *parent, RealizedScene &out,
                                               std::vector<std::string> *warnings) {
  const auto warn = [&](const std::string &m) {
    if (warnings)
      warnings->push_back("ari: mesh_lab '" + n.id + "': " + m);
  };
  // A file source is read through the same path a `load` request takes (a relative path resolves
  // against the document's directory); a primitive or heightfield like a geometry node. A dataset
  // (source: { data }, { state } or { node, key }) is followed: its mesh comes on a tick, and the
  // node is empty until then.
  const NodeDataSource data = node_data_source(sg, out, n, "geometry", "mesh");
  const bool from_file =
      !data && n.source_primitive.empty() && !n.has_heightfield && !n.source_file.empty();
  SourceSpec spec;
  spec.type = "mesh";
  spec.file = from_file ? n.source_file : std::string();
  spec.state = data.path;
  spec.up = cvc::ariadne::fit_up_axis(n);
  spec.flip = n.fit_flip;
  spec.height = n.has_fit ? n.fit_height : 0.0;
  spec.base_dir = n.base_dir;
  spec.sandbox = n.sandbox;
  spec.node = n.id;
  spec.process = n.process;
  spec.blobbiness = n.props.num("blobbiness", spec.blobbiness);
  spec.resolution = n.props.num("resolution", spec.resolution);
  spec.isovalue = n.props.num("isovalue", spec.isovalue);
  spec.hydrogens = n.props.flag("hydrogens", spec.hydrogens);
  cvc::geometry geom;
  if (from_file) {
    try {
      geom = load_source_mesh(sg.appContext(), spec);
    } catch (const std::exception &e) {
      warn(e.what());
      return nullptr;
    }
  } else if (!data && !read_node_geometry(sg, n, geom, warnings)) {
    return nullptr;
  }
  if (!data && tri_count(geom) == 0) {
    warn("the source has no triangles");
    return nullptr;
  }
  auto rt = std::make_shared<MeshLabRT>();
  try {
    rt->lane = std::make_unique<cvc::async_lane>("mesh_lab." + n.id);
  } catch (const std::exception &e) {
    warn(std::string("could not start its worker lane: ") + e.what());
    return nullptr;
  }
  std::shared_ptr<GeometryNode> g = make_geometry_node(sg, parent, n.id, geom);
  if (!g)
    return nullptr;
  apply_material(*g, n);
  rt->app = &sg.appContext();
  rt->node = g;
  rt->base_dir = n.base_dir;
  rt->sandbox = n.sandbox;
  rt->id = n.id;
  rt->process = n.process;
  rt->single_color = g->getUseSingleColor();

  cvc::app &a = *rt->app;
  const std::string base = g->stateName("mesh_ops");
  const ari::Value &pr = n.props;
  MeshKeys &k = rt->k;
  k.request = seed_str(a, base, "request", "");
  k.busy = ari::resolve_bind(base, "busy");
  k.status = ari::resolve_bind(base, "status");
  k.nv = ari::resolve_bind(base, "stats.vertices");
  k.nf = ari::resolve_bind(base, "stats.faces");
  k.work_ms = ari::resolve_bind(base, "stats.work_ms");
  k.source_file = seed_str(a, base, "source.file", spec.file);
  k.source_state = seed_str(a, base, "source.state", spec.state);
  rt->follow.scope = out.bind_prefix;
  rt->mesh_key = g->stateName("mesh");
  rt->follow.own = {rt->mesh_key};
  rt->follow.sandbox = n.sandbox;
  k.source_up = seed_str(a, base, "source.up", std::string(1, spec.up));
  k.source_flip = seed_bool(a, base, "source.flip", spec.flip);
  k.source_height = seed_num(a, base, "source.height", spec.height);
  k.source_blobbiness = seed_num(a, base, "source.blobbiness", spec.blobbiness);
  k.source_resolution = seed_num(a, base, "source.resolution", spec.resolution);
  k.source_isovalue = seed_num(a, base, "source.isovalue", spec.isovalue);
  k.source_hydrogens = seed_bool(a, base, "source.hydrogens", spec.hydrogens);
  k.smooth_method = seed_str(a, base, "smooth.method", prop_str(pr, "smooth_method", "cotan"));
  k.smooth_iterations = seed_num(a, base, "smooth.iterations", pr.num("smooth_iterations", 3));
  k.smooth_lambda = seed_num(a, base, "smooth.lambda", pr.num("smooth_lambda", 1e-3));
  k.smooth_fix_boundary = seed_bool(a, base, "smooth.fix_boundary", pr.flag("fix_boundary"));
  k.target_faces = seed_num(a, base, "decimate.target_faces", pr.num("target_faces", 5000));
  k.weld = seed_bool(a, base, "repair.weld", pr.flag("weld", true));
  k.remove_degenerate =
      seed_bool(a, base, "repair.remove_degenerate", pr.flag("remove_degenerate", true));
  k.remove_unreferenced =
      seed_bool(a, base, "repair.remove_unreferenced", pr.flag("remove_unreferenced", true));
  k.orient = seed_bool(a, base, "repair.orient", pr.flag("orient", true));
  k.color_mode = seed_str(a, base, "color.mode", prop_str(pr, "color_mode", "none"));
  k.colormap = seed_str(a, base, "color.colormap", prop_str(pr, "colormap", "viridis"));
  k.color_min = ari::resolve_bind(base, "color.min");
  k.color_max = ari::resolve_bind(base, "color.max");
  k.geodesic_source = seed_num(a, base, "geodesic.source", pr.num("geodesic_source", 0));
  k.mode_index = seed_num(a, base, "modes.index", pr.num("mode", 1));

  // The skeleton: `skeleton: { <field>: <value>, ... }` seeds its parameter keys (the table's
  // names), and its view keys and info.* sit beside them.
  SkeletonKeys &sk = rt->sk;
  sk.base = ari::resolve_bind(base, "skeleton");
  sk.data = g->stateName("skeleton");
  if (const ari::Value *sp = pr.find("skeleton")) {
    std::vector<std::pair<std::string, std::string>> given;
    if (sp->is_map())
      for (const ari::Value::Entry &e : sp->entries)
        given.emplace_back(e.first, e.second.is_scalar() ? e.second.scalar : std::string("?"));
    const cvc::param_result<cvc::skeleton_params> r = cvc::params_from_strings(given, rt->sk_seed);
    if (!sp->is_map())
      warn("skeleton: wants a map of its parameters; ignored");
    else if (!r.ok())
      warn("skeleton: " + r.message() + " (the defaults stand for those)");
    else
      rt->sk_seed = r.value;
  }
  rt->sk_keys = std::make_unique<cvc::job_keys>(cvc::state::instance(a), sk.base);
  sk.show_strands = seed_bool(a, sk.base, "view.strands", true);
  sk.show_sheets = seed_bool(a, sk.base, "view.sheets", true);
  for (std::pair<std::string *, const char *> info :
       {std::pair<std::string *, const char *>{&sk.points, "info.points"},
        {&sk.strands, "info.strands"},
        {&sk.sheets, "info.sheets"},
        {&sk.clusters, "info.clusters"},
        {&sk.lines, "info.lines"},
        {&sk.triangles, "info.triangles"},
        {&sk.warnings, "warnings"}})
    *info.first = ari::resolve_bind(sk.base, info.second);
  // The children: the strands as lines in their own colours (green polylines, blue stars), the
  // sheets as patches in theirs, unlit enough to read their colours inside a see-through surface.
  // Hidden until a skeleton is drawn; they hide with the node.
  std::shared_ptr<GeometryNode> strands =
      g->createChild<GeometryNode>(n.id + "_strands", cvc::geometry());
  if (strands) {
    // setGeometry takes a lines-only geometry for triangles; this mode stays (swap_geometry).
    strands->setRenderMode(GeometryRenderMode::LINES);
    strands->setUseSingleColor(false);
    strands->setLineWidth(2.0);
    strands->setAmbient(1.0);
    strands->setDiffuse(0.0);
    strands->setVisible(false);
  }
  std::shared_ptr<GeometryNode> sheets =
      g->createChild<GeometryNode>(n.id + "_sheets", cvc::geometry());
  if (sheets) {
    sheets->setUseSingleColor(false);
    sheets->setAmbient(0.45);
    sheets->setDiffuse(0.7);
    sheets->setVisible(false);
  }
  rt->strands = strands;
  rt->sheets = sheets;

  // PocketTunnel and SecondaryStructures: `pocket_tunnel: { <field>: <value>, ... }` and
  // `secondary_structures: { ... }` seed their parameter keys (their tables' names), and their view
  // keys and info.* sit beside them. Their children hide until a result is drawn.
  const std::function<void(const std::string &)> warn_fn = warn;
  PocketTool &pt = rt->pt;
  pt.request = "pocket_tunnel";
  pt.base = ari::resolve_bind(base, pt.request);
  pt.data = g->stateName(pt.request);
  seed_tool(pt, pr, "pocket_tunnel", warn_fn);
  pt.keys = std::make_unique<cvc::job_keys>(cvc::state::instance(a), pt.base);
  pt.show = seed_bool(a, pt.base, "view.show", true);
  // The features' facets in the legacy library's colours (a colour per vertex), lit enough to read
  // them inside a see-through surface.
  std::shared_ptr<GeometryNode> pockets =
      g->createChild<GeometryNode>(n.id + "_pockets", cvc::geometry());
  if (pockets) {
    pockets->setUseSingleColor(false);
    pockets->setAmbient(0.35);
    pockets->setDiffuse(0.75);
    pockets->setVisible(false);
  }
  pt.child = pockets;
  SecondaryTool &ss = rt->ss;
  ss.request = "secondary_structures";
  ss.base = ari::resolve_bind(base, ss.request);
  ss.data = g->stateName(ss.request);
  seed_tool(ss, pr, "secondary_structures", warn_fn);
  ss.keys = std::make_unique<cvc::job_keys>(cvc::state::instance(a), ss.base);
  ss.show_helices = seed_bool(a, ss.base, "view.helices", true);
  ss.show_sheets = seed_bool(a, ss.base, "view.sheets", true);
  // The helices' cylinders (magenta) and the sheets' polygons (a colour per sheet), in their own
  // colours.
  std::shared_ptr<GeometryNode> helices =
      g->createChild<GeometryNode>(n.id + "_helices", cvc::geometry());
  std::shared_ptr<GeometryNode> beta =
      g->createChild<GeometryNode>(n.id + "_beta_sheets", cvc::geometry());
  for (const std::shared_ptr<GeometryNode> &c : {helices, beta})
    if (c) {
      c->setUseSingleColor(false);
      c->setAmbient(0.35);
      c->setDiffuse(0.75);
      c->setVisible(false);
    }
  ss.helices = helices;
  ss.sheets = beta;
  // Surface curation: `curation: { ... }` seeds its keys; the curated surface, a new mesh, shows
  // in its own child beside the node's (which stays), lit and opaque.
  CurationTool &cu = rt->cu;
  cu.request = "curation";
  cu.base = ari::resolve_bind(base, cu.request);
  cu.data = g->stateName(cu.request);
  seed_tool(cu, pr, "curation", warn_fn);
  cu.keys = std::make_unique<cvc::job_keys>(cvc::state::instance(a), cu.base);
  cu.show = seed_bool(a, cu.base, "view.show", true);
  std::shared_ptr<GeometryNode> curated =
      g->createChild<GeometryNode>(n.id + "_curated", cvc::geometry());
  if (curated)
    curated->setVisible(false);
  cu.child = curated;
  // Super-secondary structures: `super_secondary: { ... }` seeds its keys; the segments, a colour
  // each, show in their own child.
  SuperSecondaryTool &st = rt->sg;
  st.request = "super_secondary";
  st.base = ari::resolve_bind(base, st.request);
  st.data = g->stateName(st.request);
  seed_tool(st, pr, "super_secondary", warn_fn);
  st.keys = std::make_unique<cvc::job_keys>(cvc::state::instance(a), st.base);
  st.show = seed_bool(a, st.base, "view.show", true);
  std::shared_ptr<GeometryNode> segments =
      g->createChild<GeometryNode>(n.id + "_segments", cvc::geometry());
  if (segments) {
    segments->setUseSingleColor(false);
    segments->setAmbient(0.35);
    segments->setDiffuse(0.75);
    segments->setVisible(false);
  }
  st.child = segments;

  auto snapshot = std::make_shared<cvc::geometry>();
  snapshot->copy(geom, true);
  rt->source = snapshot;
  rt->source_sig = from_file ? spec.sig() : std::string();
  adopt_mesh(*rt, snapshot); // the node already shows it
  ari::write<int>(a, k.busy, 0);
  ari::write<std::string>(a, k.status, "idle");
  ari::write<std::string>(a, k.color_min, "-");
  ari::write<std::string>(a, k.color_max, "-");
  rt->colormap = ari::read_or<std::string>(a, k.colormap, "viridis");
  init_field_colors(a, rt->fc, g->stateName("field_colors"), k.colormap);
  g->setColorTable(rt->fc.table, rt->fc.alpha);
  rt->sk_keys->idle();
  ari::write<std::string>(a, rt->sk_keys->path("status"), "idle");
  publish_skeleton_info(*rt, nullptr, 0);
  // The parameter keys now, with their properties (a component labels and bounds its widgets by
  // them), not at the first run. A value that does not parse is reported then.
  read_skeleton_params(*rt);
  for (cvc::job_keys *keys : {pt.keys.get(), ss.keys.get(), cu.keys.get(), st.keys.get()}) {
    keys->idle();
    ari::write<std::string>(a, keys->path("status"), "idle");
  }
  publish_pocket_info(*rt, nullptr, 0);
  publish_secondary_info(*rt, nullptr, 0);
  publish_curation_info(*rt, nullptr, 0);
  publish_super_secondary_info(*rt, nullptr, 0);
  read_tool_params(*rt, pt);
  read_tool_params(*rt, ss);
  read_tool_params(*rt, cu);
  read_tool_params(*rt, st);
  // Keys written before the scene was realized (an init: program) name another source: read it
  // first; a request waiting (an init:'s "skeleton") runs after it. (A dataset is followed anyway.)
  const SourceSpec now = mesh_source_from_keys(*rt);
  if ((from_file || (data && !now.file.empty())) && now.sig() != rt->source_sig) {
    const std::string waiting = ari::read_or<std::string>(a, k.request, "");
    std::string rest;
    const std::string first = first_word(waiting, &rest);
    if (first != "load" && first != "reload")
      ari::write<std::string>(a, k.request, waiting.empty() ? "load" : "load " + waiting);
  }

  // The view tags of the node's parts (RealizedScene::TaggedNode): the node's own tags hold for
  // the whole subtree as usual (realize_node adds that entry), and on top of them the node's own
  // surface is tagged `surface` and the skeleton children `skeleton`, so a view shows the
  // skeleton alone (show: [skeleton], the node untagged) or the node without its surface
  // (hide: [surface]). The surface's entry goes first: a repeat: copy finds its node there.
  std::vector<std::string> surface_tags = n.tags, skeleton_tags = n.tags;
  surface_tags.push_back("surface");
  skeleton_tags.push_back("skeleton");
  out.nodes.push_back({n.id, surface_tags, g, /*subtree=*/false});
  if (strands)
    out.nodes.push_back({n.id + "_strands", skeleton_tags, strands});
  if (sheets)
    out.nodes.push_back({n.id + "_sheets", skeleton_tags, sheets});
  // ... the pockets' facets `pockets`, the helices and sheets `secondary`.
  std::vector<std::string> pocket_tags = n.tags, secondary_tags = n.tags;
  pocket_tags.push_back("pockets");
  secondary_tags.push_back("secondary");
  if (pockets)
    out.nodes.push_back({n.id + "_pockets", pocket_tags, pockets});
  if (helices)
    out.nodes.push_back({n.id + "_helices", secondary_tags, helices});
  if (beta)
    out.nodes.push_back({n.id + "_beta_sheets", secondary_tags, beta});
  // ... and the curated surface `curated`.
  std::vector<std::string> curated_tags = n.tags;
  curated_tags.push_back("curated");
  if (curated)
    out.nodes.push_back({n.id + "_curated", curated_tags, curated});
  // ... and the segments `segments`.
  std::vector<std::string> segment_tags = n.tags;
  segment_tags.push_back("segments");
  if (segments)
    out.nodes.push_back({n.id + "_segments", segment_tags, segments});

  out.custom_ticks.push_back([rt](vtkRenderer *) { tick_mesh_lab(*rt); });
  const std::weak_ptr<MeshLabRT> wrt = rt;
  out.pending_work.push_back([wrt]() {
    const std::shared_ptr<MeshLabRT> r = wrt.lock();
    return r && mesh_lab_settling(*r);
  });
  wait_for_datasets(out, a, g, {data});
  return g;
}

// --- fe_lab: element cut-away (the elements view)
// -------------------------------------------------

// One element's colour value: size = log2 of its edge scale (the cube root of its volume), so each
// LBIE octree level is one band; quality = a tet's minimum dihedral angle (degrees) or a hex's
// scaled Jacobian (1 = a cube).
double element_value(const cvc::geometry &m, std::size_t e, bool hex, bool quality) {
  const auto &X = m.const_points();
  if (hex) {
    cvc::geometry::point_t v[8];
    for (int k = 0; k < 8; ++k)
      v[k] = X[m.const_hexs()[e][k]];
    return quality ? cvc::hex_scaled_jacobian(v)
                   : std::log2(std::cbrt(std::abs(cvc::hex_volume(v))) + 1e-300);
  }
  const auto &t = m.const_tets()[e];
  const auto &a = X[t[0]], &b = X[t[1]], &c = X[t[2]], &d = X[t[3]];
  if (quality)
    return cvc::tet_min_dihedral_angle(a, b, c, d);
  const double u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]},
               v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]},
               w[3] = {d[0] - a[0], d[1] - a[1], d[2] - a[2]};
  const double vol =
      std::abs(u[0] * (v[1] * w[2] - v[2] * w[1]) - u[1] * (v[0] * w[2] - v[2] * w[0]) +
               u[2] * (v[0] * w[1] - v[1] * w[0])) /
      6.0;
  return std::log2(std::cbrt(vol) + 1e-300);
}

struct Cutaway {
  cvc::geometry faces, edges;
  std::vector<double> values; // per point of faces
  double lo = 0.0, hi = 0.0;  // their finite range
};

// The elements whose centroid c is on the kept side of the plane x[axis] = at (side * (c - at)
// >= 0; axis < 0 keeps them all), drawn as their exposed faces. Each face gets its own copies of
// its corners so it carries its element's value as a flat colour, wound outward so it lights from
// outside; `edges` outlines every exposed face (no quad diagonals). With `values` false every
// value is 0: the element mesh's outer boundary as a plain surface.
//
// A slice at a time (fe_lab's cut, stepped on the scheduler): three passes over the elements --
// their centres and sides, the count of each kept face, the exposed faces -- each stopping at its
// budget of elements.
class CutawayStepper {
public:
  CutawayStepper(std::shared_ptr<const cvc::geometry> mesh, int axis, double at, double side,
                 bool quality, bool values)
      : _m(std::move(mesh)), _axis(axis), _at(at), _side(side), _quality(quality), _values(values) {
    _hex = !_m->const_hexs().empty();
    _n = _hex ? _m->const_hexs().size() : _m->const_tets().size();
    _nc = _hex ? 8 : 4;
    _nf = _hex ? 6 : 4;
    _fv = _hex ? 4 : 3;
  }

  // True once the cut is made. A unit is an element of a pass.
  bool step(std::size_t budget) {
    while (budget > 0 && _pass < 3) {
      const std::size_t end = budget >= _n - _e ? _n : _e + budget;
      for (std::size_t e = _e; e < end; ++e) {
        if (_pass == 0)
          centre(e);
        else if (_pass == 1)
          count(e);
        else
          emit(e);
      }
      budget -= end - _e;
      _e = end;
      if (_e < _n)
        return false;
      if (_pass == 0)
        _count.reserve(_n * std::size_t(_nf));
      ++_pass;
      _e = 0;
      if (_pass == 3)
        finish();
    }
    return _pass == 3;
  }
  double progress() const {
    return std::min(1.0, (_pass + double(_e) / std::max<double>(1.0, double(_n))) / 3.0);
  }
  const char *phase() const {
    static const char *const names[] = {"centres", "faces", "emitting", "done"};
    return names[std::min(_pass, 3)];
  }
  Cutaway take() { return std::move(_cw); }

private:
  using key_t = std::array<cvc::index_t, 4>;
  struct key_hash {
    std::size_t operator()(const key_t &k) const {
      std::size_t h = 0;
      for (cvc::index_t v : k)
        h = h * 1000003u ^ std::hash<cvc::index_t>{}(v);
      return h;
    }
  };

  cvc::index_t corner(std::size_t e, int k) const {
    return _hex ? _m->const_hexs()[e][std::size_t(k)] : _m->const_tets()[e][std::size_t(k)];
  }
  cvc::index_t face_corner(std::size_t e, int f, int i) const {
    static const int kTetFaces[4][4] = {{1, 2, 3, 0}, {0, 3, 2, 0}, {0, 1, 3, 0}, {0, 2, 1, 0}};
    static const int kHexFaces[6][4] = {{0, 1, 2, 3}, {4, 5, 6, 7}, {0, 1, 5, 4},
                                        {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7}};
    return corner(e, _hex ? kHexFaces[f][i] : kTetFaces[f][i]);
  }
  key_t key(std::size_t e, int f) const {
    key_t k;
    k.fill(std::numeric_limits<cvc::index_t>::max());
    for (int i = 0; i < _fv; ++i)
      k[std::size_t(i)] = face_corner(e, f, i);
    std::sort(k.begin(), k.begin() + _fv);
    return k;
  }

  void centre(std::size_t e) {
    if (e == 0) {
      _centre.resize(_n);
      _keep.resize(_n);
    }
    const auto &X = _m->const_points();
    cvc::point_t c{{0, 0, 0}};
    for (int k = 0; k < _nc; ++k)
      for (int j = 0; j < 3; ++j)
        c[j] += X[corner(e, k)][j] / _nc;
    _centre[e] = c;
    _keep[e] = _axis < 0 || _side * (c[std::size_t(_axis)] - _at) >= 0;
  }

  // A face is exposed when exactly one kept element has it.
  void count(std::size_t e) {
    if (_keep[e])
      for (int f = 0; f < _nf; ++f)
        ++_count[key(e, f)];
  }

  void emit(std::size_t e) {
    if (!_keep[e])
      return;
    const auto &X = _m->const_points();
    auto &P = _cw.faces.points();
    const double value = _values ? element_value(*_m, e, _hex, _quality) : 0.0;
    for (int f = 0; f < _nf; ++f) {
      if (_count[key(e, f)] != 1)
        continue;
      cvc::point_t p[4];
      for (int i = 0; i < _fv; ++i)
        p[i] = X[face_corner(e, f, i)];
      // Wind it outward (away from its element's centre). The normal of the winding p0 p1 p2
      // (p3): (p1 - p0) x (p2 - p0), or for a quad its diagonals' (p2 - p0) x (p3 - p1).
      double u[3], w[3];
      for (int j = 0; j < 3; ++j) {
        u[j] = _fv == 4 ? p[2][j] - p[0][j] : p[1][j] - p[0][j];
        w[j] = _fv == 4 ? p[3][j] - p[1][j] : p[2][j] - p[0][j];
      }
      const double nrm[3] = {u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2],
                             u[0] * w[1] - u[1] * w[0]};
      double outward = 0;
      for (int j = 0; j < 3; ++j)
        outward += nrm[j] * (p[0][j] - _centre[e][j]);
      if (outward < 0)
        std::reverse(p, p + _fv);
      const auto base = static_cast<cvc::index_t>(P.size());
      for (int i = 0; i < _fv; ++i) {
        P.push_back(p[i]);
        _cw.values.push_back(value);
        _cw.edges.lines().push_back({{base + static_cast<cvc::index_t>(i),
                                      base + static_cast<cvc::index_t>((i + 1) % _fv)}});
      }
      _cw.faces.tris().push_back({{base, base + 1, base + 2}});
      if (_fv == 4)
        _cw.faces.tris().push_back({{base, base + 2, base + 3}});
    }
  }

  void finish() {
    _cw.edges.points() = _cw.faces.points();
    const std::pair<double, double> r = finite_range(_cw.values);
    _cw.lo = r.first;
    _cw.hi = r.second;
    _centre = std::vector<cvc::point_t>();
    _keep = std::vector<char>();
    _count = std::unordered_map<key_t, int, key_hash>();
  }

  std::shared_ptr<const cvc::geometry> _m;
  int _axis;
  double _at, _side;
  bool _quality, _values, _hex = false;
  std::size_t _n = 0;
  int _nc = 4, _nf = 4, _fv = 3, _pass = 0;
  std::size_t _e = 0;
  std::vector<cvc::point_t> _centre;
  std::vector<char> _keep;
  std::unordered_map<key_t, int, key_hash> _count;
  Cutaway _cw;
};

// --- fe_lab: the field on the input surface ------------------------------------------------------

// A field on the element mesh's boundary sampled at the vertices of the smooth surface it
// approximates (an SDF source's own mesh): each vertex's closest boundary triangle and its
// barycentric weights, built once per mesh so a heat solve's every snapshot maps cheaply.
struct Transfer {
  std::vector<std::array<cvc::index_t, 3>> corner;
  std::vector<std::array<double, 3>> weight;
};

// The entries [first, first + cp.face.size()) of a transfer sized for the whole surface, from
// those vertices' closest points on the boundary (a mesh_locator's, a range at a time).
void fill_transfer(Transfer &t, const cvc::geometry &boundary, const cvc::closest_point_result &cp,
                   std::size_t first) {
  const auto &P = boundary.const_points();
  for (std::size_t j = 0; j < cp.face.size(); ++j) {
    const std::size_t i = first + j;
    std::array<cvc::index_t, 3> &c = t.corner[i];
    std::array<double, 3> &w = t.weight[i];
    c = {{0, 0, 0}};
    w = {{0.0, 0.0, 0.0}};
    if (cp.face[j] < 0)
      continue;
    const auto &tri = boundary.const_tris()[static_cast<std::size_t>(cp.face[j])];
    c = {{tri[0], tri[1], tri[2]}};
    double e0[3], e1[3], e2[3];
    for (int k = 0; k < 3; ++k) {
      e0[k] = P[tri[1]][k] - P[tri[0]][k];
      e1[k] = P[tri[2]][k] - P[tri[0]][k];
      e2[k] = cp.points[j][k] - P[tri[0]][k];
    }
    const auto dot = [](const double *a, const double *b) {
      return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    const double d00 = dot(e0, e0), d01 = dot(e0, e1), d11 = dot(e1, e1), d20 = dot(e2, e0),
                 d21 = dot(e2, e1), den = d00 * d11 - d01 * d01;
    if (!(den > 0)) { // a degenerate triangle: take its first corner
      w = {{1.0, 0.0, 0.0}};
      continue;
    }
    const double b1 = (d11 * d20 - d01 * d21) / den, b2 = (d00 * d21 - d01 * d20) / den;
    w = {{1.0 - b1 - b2, b1, b2}};
  }
}

std::vector<double> apply_transfer(const Transfer &t, const std::vector<double> &f) {
  std::vector<double> out(t.corner.size());
  for (std::size_t i = 0; i < out.size(); ++i) {
    const auto &c = t.corner[i];
    const auto &w = t.weight[i];
    out[i] = w[0] * f[c[0]] + w[1] * f[c[1]] + w[2] * f[c[2]];
  }
  return out;
}

// --- fe_lab --------------------------------------------------------------------------------------

struct FeParams {
  double isovalue = 0.0, isovalue2 = 0.0;
  bool inside_below = true; // mesh {v < isovalue} (an SDF, negative inside) vs {v > isovalue}
  bool interval = false;    // mesh the shell between isovalue and isovalue2 instead
  bool hex = false;         // hexahedra (the elements view only) instead of tetrahedra
  int improve = 0;
  int improve_iterations = 1;
  Placement place;                            // a volume source's fit:, applied to the elements
  std::string mesh_sig;                       // what the mesh is made from (FeLabRT::mesh_sig)
  std::shared_ptr<const cvc::geometry> input; // an SDF source's own (fitted) mesh, or null
  std::string problem = "poisson";
  double f = 1.0;
  cvc::fem::heat_params heat;
  int mode = 1;                                        // modes: which eigenmode (>= 1)
  std::shared_ptr<const cvc::fem::eigen_result> eigen; // cached for this mesh, or null
  SourceSpec source;                                   // load
  std::shared_ptr<const cvc::volume> data;             // load: source.state's volume
};

// A loaded source: the volume, where its elements go, and the box shown until the first mesh.
struct FeLoaded {
  std::shared_ptr<const cvc::volume> volume;
  std::shared_ptr<const cvc::geometry> input; // an SDF source's own (fitted) mesh, or null
  Placement place;
  cvc::geometry placeholder;
  std::string sig, status;
  bool dataset = false; // the volume came from source.state, not a file
};

struct FeJob {
  std::string op;      // load | mesh | solve
  std::string running; // the status shown while it runs ("meshing...", "heat...")
  std::atomic<bool> done{false};
  std::atomic<bool> cancel{false}; // `stop`: the task sees it at its next step
  std::atomic<int> progress{0}; // percent
  std::atomic<const char *> phase{nullptr}; // what its task is doing (a static string), or null
  std::shared_ptr<const FeLoaded> loaded;
  std::shared_ptr<const cvc::geometry> tetmesh, surface;
  bool hex = false;
  double quality_min = 0.0, quality_mean = 0.0;
  std::string mesh_sig;
  std::shared_ptr<const Transfer> transfer;    // boundary -> `smooth`
  std::shared_ptr<const cvc::geometry> smooth; // the surface the elements approximate, or null
  std::vector<double> field;
  std::shared_ptr<const cvc::fem::eigen_result> eigen;
  std::string status;
  // Heat solves publish intermediate fields here (lane writes, tick takes).
  std::mutex snap_mtx;
  std::vector<double> snapshot;
  bool fresh = false;
};

struct SliceJob {
  std::atomic<bool> done{false};
  bool colored = false;
  std::shared_ptr<const cvc::geometry> slice;
};

struct CutJob {
  std::atomic<bool> done{false};
  std::uint64_t mesh_version = 0;
  std::shared_ptr<const Cutaway> cut;
};

struct FeKeys {
  std::string request, status, tets, hexes, nv, quality_min, quality_mean, field_min, field_max,
      work_ms, last_mesh, mesh_rev;
  std::string source_type, source_file, source_state, source_dim, source_algorithm, source_up,
      source_flip, source_height, auto_mesh, auto_solve;
  std::string region, isovalue, isovalue2, inside, improve, improve_iterations, elements;
  std::string problem, poisson_f, heat_kappa, heat_dt, heat_steps, mode_index;
  std::string colormap, show_surface, show_slice, slice_axis, slice_offset, surface_opacity;
  std::string view_mode, color_by, cut_side, ghost, fixed_range, range_min, range_max, boundary;
};

struct FeLabRT {
  cvc::app *app = nullptr;
  std::weak_ptr<GeometryNode> node, slice_node, edges_node, ghost_node;
  FeKeys k;
  std::string base_dir;
  std::shared_ptr<const ari::ScopePrincipal>
      sandbox;             // SceneNode::sandbox: its source.file, checked
  std::string id, process; // SH17d-6c the node's id and SceneNode::process (SourceSpec's)
  bool single_color = true;
  cvc::volume volume;
  // `volume`'s shared owner, a new one per load: the transfer-function binding follows it.
  std::shared_ptr<const cvc::volume> shared_volume;
  bool have_volume = false;  // false until a source has loaded
  bool load_pending = false; // the realize-time SDF, computed by the first tick's load
  Placement place;
  cvc::geometry placeholder; // the volume's bounds as lines, shown until the first mesh
  std::shared_ptr<const cvc::geometry> input; // an SDF source's own (fitted) mesh, or null
  std::string source_sig;                     // the source keys `volume` was loaded from
  std::uint64_t source_version = 0;
  LabData follow;                          // source.state, followed while source.file is empty
  std::shared_ptr<const cvc::volume> data; // the dataset's volume last taken from it
  // A dataset's isovalues while the document gives none and no one has set them: the first volume
  // sets them (apply_fe_loaded). Known here, not by an empty key: a slider on it seeds it with 0.
  bool iso_open = false, iso2_open = false;
  double iso2_set = 0.0;                   // the second bound this node last set itself
  std::string elements_key, boundary_key;  // <node>.elements, .boundary: the data channel
  std::uint64_t mesh_rev = 0;              // the meshes made (fe.mesh_rev)
  std::shared_ptr<const cvc::geometry> tetmesh, surface;
  bool hex = false;
  std::shared_ptr<const Transfer> transfer;    // the boundary's field onto `smooth`, or null
  std::shared_ptr<const cvc::geometry> smooth; // the surface the elements approximate, or null
  std::vector<double> input_field;             // the field there, for field_version input_version
  std::uint64_t input_version = 0;
  std::string mesh_sig, mesh_summary;
  double lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0}; // mesh bounds
  std::vector<double> field;
  double field_lo = 0, field_hi = 0;
  std::shared_ptr<const cvc::fem::eigen_result> eigen; // for the current mesh
  std::uint64_t mesh_version = 0, field_version = 0;
  std::string main_sig, color_sig, slice_sig, slice_cm, slice_rsig, cut_sig, ghost_sig;
  FieldColors
      fc; // <node>.field_colors: the colours the field, the cut and the elements map through
  std::shared_ptr<const Cutaway> cut;
  std::uint64_t cut_mesh_version = 0, cut_serial = 0;
  double opacity = -1.0, ghost_opacity = -1.0;
  std::shared_ptr<FeJob> job;
  // fe.busy, fe.stoppable, fe.status, fe.progress and fe.phase (cvc/core/job_keys.h); stats.work_ms
  // stays the node's own WorkTimer, which spans a chain of commands.
  std::unique_ptr<cvc::job_keys> keys;
  int task = -1;                      // the job's sliced task (cvc/core/sliced_task.h)
  int cut_task = -1, slice_task = -1; // the view jobs'
  std::shared_ptr<SliceJob> slice_job;
  std::shared_ptr<CutJob> cut_job;
  WorkTimer work;

  explicit FeLabRT(cvc::app &a) : app(&a), volume(a) {}
  ~FeLabRT() {
    if (job)
      job->cancel = true;
    for (const int pid : {task, cut_task, slice_task})
      if (pid >= 0)
        cvc::cancel_sliced_job(*app, pid);
  }
};

cvc::sdf_algorithm sdf_algorithm_named(const std::string &name) {
  if (name == "v1")
    return cvc::SDF_V1;
  if (name == "igl" && cvc::mesh_ops_available())
    return cvc::SDF_IGL;
  return cvc::SDF_V2;
}

// A volume source's file, read (load_fe_source resamples it to dim^3 after, when dim > 0). Throws
// on failure.
cvc::volume read_fe_volume(cvc::app &app, const SourceSpec &s) {
  if (s.file.empty())
    throw std::runtime_error("source.file is empty");
  const ari::ResolvedFile f = resolve_spec_file(app, s);
  if (!f.ok)
    throw std::runtime_error(f.error);
  // SH17d-6c a node in a process of its own has its volume parsed there.
  return ari::read_scene_source_volume(app, origin_of(s), "source", s.file, f);
}

// A volume source, loaded: its volume, where its elements go (fitted as they are made), and the
// box shown until the first mesh.
std::shared_ptr<FeLoaded> loaded_fe_volume(const SourceSpec &s,
                                           std::shared_ptr<const cvc::volume> v) {
  auto L = std::make_shared<FeLoaded>();
  L->place = fit_box(v->boundingBox(), s.up, s.flip, s.height);
  L->status = "loaded: " + s.name() + " (" + std::to_string(v->XDim()) + "x" +
              std::to_string(v->YDim()) + "x" + std::to_string(v->ZDim()) + ")";
  L->volume = std::move(v);
  L->placeholder = box_lines(L->volume->boundingBox());
  L->place.apply(L->placeholder);
  L->sig = s.sig();
  return L;
}

// Read a source into a volume: the SDF of a mesh (fitted first), or a volume file (resampled when
// dim > 0, fitted as its elements are made). Throws on failure.
std::shared_ptr<FeLoaded> load_fe_source(cvc::app &app, const SourceSpec &s) {
  if (s.type == "volume") {
    auto v = std::make_shared<cvc::volume>(read_fe_volume(app, s));
    if (s.dim > 0)
      v->resize(cvc::dimension(s.dim, s.dim, s.dim));
    return loaded_fe_volume(s, v);
  }
  auto L = std::make_shared<FeLoaded>();
  if (s.type == "sdf") {
    // The SDF is taken in the mesh's own units (turned z-up), and fit: moves the elements after
    // meshing, as it does a volume's: LBIE's octree refines by an error in the volume's value
    // units, so scaling the SDF to the fit height would refine a small model everywhere. So the
    // isovalues are in the mesh's own units too.
    SourceSpec turned = s;
    turned.height = 0.0;
    const cvc::geometry raw = load_source_mesh(app, turned);
    const int d = s.dim > 0 ? s.dim : 64;
    L->volume = std::make_shared<cvc::volume>(
        sdf_volume_of_mesh(app, raw, d, sdf_algorithm_named(s.algorithm)));
    L->place = fit_points(raw.const_points(), s.height);
    auto shown = std::make_shared<cvc::geometry>();
    shown->copy(raw, true);
    L->place.apply(*shown);
    L->input = shown;
    L->status = "loaded: the " + std::to_string(d) + "^3 SDF of " + s.file;
  } else {
    throw std::runtime_error("unknown source.type '" + s.type + "' (sdf | volume)");
  }
  L->placeholder = box_lines(L->volume->boundingBox());
  L->place.apply(L->placeholder);
  L->sig = s.sig();
  return L;
}

// An SDF source's mesh, placed, and the box its field will span -- everything but the field, so
// the scene can frame it before the SDF is computed.
std::shared_ptr<FeLoaded> frame_sdf_source(cvc::app &app, const SourceSpec &s) {
#ifndef CVC_ENABLE_SDF
  throw std::runtime_error("source: { sdf } needs a CVC_ENABLE_SDF build");
#endif
  auto L = std::make_shared<FeLoaded>();
  SourceSpec turned = s;
  turned.height = 0.0;
  const cvc::geometry raw = load_source_mesh(app, turned);
  L->place = fit_points(raw.const_points(), s.height);
  auto shown = std::make_shared<cvc::geometry>();
  shown->copy(raw, true);
  L->place.apply(*shown);
  L->input = shown;
  const cvc::bounding_box e = raw.extents(); // sdf_volume_of_mesh's grid: padded 10%, cubic
  const double half = 0.55 * std::max({e.maxx - e.minx, e.maxy - e.miny, e.maxz - e.minz});
  const double cx = 0.5 * (e.minx + e.maxx), cy = 0.5 * (e.miny + e.maxy),
               cz = 0.5 * (e.minz + e.maxz);
  L->placeholder = box_lines(
      cvc::bounding_box(cx - half, cy - half, cz - half, cx + half, cy + half, cz + half));
  L->place.apply(L->placeholder);
  L->sig = s.sig();
  return L;
}

#ifdef CVC_ENABLE_MESHER
// -v as a Float volume on the same grid: LBIE meshes the side ABOVE its isovalue.
cvc::volume negated(const cvc::volume &v) {
  const std::uint64_t n = v.XDim() * v.YDim() * v.ZDim();
  std::vector<float> buf(n);
  for (std::uint64_t i = 0; i < n; ++i)
    buf[i] = static_cast<float>(-v(i));
  return cvc::volume(v.ctx(), reinterpret_cast<const unsigned char *>(buf.data()),
                     v.voxel_dimensions(), cvc::Float, v.boundingBox());
}
#endif

// --- fe_lab's jobs on the app's scheduler --------------------------------------------------------
//
// A load, mesh or solve runs as a sliced task (cvc/core/sliced_task.h): a few milliseconds a frame
// on the scheduler thread where there are no threads (single-threaded wasm), in chunks on the app's
// background pool where there are, so the page never stalls on a job. Each stage steps: the SDF of
// an SDF source (cvc::sdf_stepper), the meshing (cvc::mesher_stepper, then the boundary, quality
// and smooth surface a step or a range at a time), the solves (cvc::fem::stepped_solve). The task
// writes only the FeJob it was given -- its results, progress and phase -- which the node takes in
// once `done` is set, as it took a lane job's. The node's `stop` sets job.cancel, which the task
// sees at its next step: a heat solve under way finishes that step and its field so far is the
// result; any other job (a load, a mesh, another solve) ends with nothing, and the node keeps what
// it had, so a gallery stepping on never waits for the item it left.
class FeTask : public cvc::sliced_job {
public:
  FeTask(std::shared_ptr<FeJob> job, cvc::app *app, cvc::volume vol,
         std::shared_ptr<const cvc::geometry> tm, std::shared_ptr<const cvc::geometry> surface,
         FeParams p)
      : _job(std::move(job)), _app(app), _vol(std::move(vol)), _tm(std::move(tm)),
        _surface(std::move(surface)), _p(std::move(p)) {}

  bool step(std::size_t budget) override {
    if (done())
      return true;
    if (!_started) {
      _started = true;
      _t0 = std::chrono::steady_clock::now();
    }
    if (_job->cancel && !(_st == stage::solve && _p.problem == "heat")) {
      fail((_job->op == "solve" ? _p.problem : _job->op) + ": stopped");
      return done();
    }
    try {
      run(budget == 0 ? std::numeric_limits<std::size_t>::max() : budget);
    } catch (const std::exception &e) {
      fail(std::string("error: ") + e.what());
    } catch (...) {
      fail("error: unknown exception");
    }
    return done();
  }
  bool done() const override { return _finished || _cancelled.load(); }
  void cancel() override { _cancelled = true; }
  bool cancelled() const override { return _cancelled.load(); }
  const char *phase() const override { return _phase; }
  double progress() const override { return _progress; }
  std::string status() const override { return _job->running; }

private:
  enum class stage { start, sdf, load_volume, mesh, solve_boundary, solve, finish };

  void set(const char *phase, double progress) {
    _phase = phase;
    _progress = std::max(_progress, std::min(progress, 0.999));
    _job->phase.store(phase, std::memory_order_relaxed);
    _job->progress = static_cast<int>(100.0 * _progress);
  }

  void run(std::size_t budget) {
    switch (_st) {
    case stage::start:
      begin();
      return;
    case stage::sdf: {
      const bool ready = _sdf->step(budget);
      set(_sdf->phase(), 0.05 + 0.9 * _sdf->progress());
      if (ready)
        finish_sdf();
      return;
    }
    case stage::load_volume:
      load_volume_step(budget);
      return;
    case stage::mesh:
      mesh_step(budget);
      return;
    case stage::solve_boundary:
      solve_boundary_step(budget);
      return;
    case stage::solve:
      solve_step(budget);
      return;
    case stage::finish:
      return;
    }
  }

  void begin() {
    if (_job->op == "load") {
      if (_p.source.type == "sdf") {
#ifdef CVC_ENABLE_SDF
        set("reading", 0.0);
        // load_fe_source's SDF source, its SDF stepped: the mesh in its own units (turned z-up),
        // on sdf_volume_of_mesh's grid (the extents padded 10%, cubic).
        SourceSpec turned = _p.source;
        turned.height = 0.0;
        auto raw = std::make_shared<cvc::geometry>(load_source_mesh(*_app, turned));
        _raw = raw;
        _dim = _p.source.dim > 0 ? _p.source.dim : 64;
        const cvc::bounding_box e = raw->extents();
        const double half = 0.55 * std::max({e.maxx - e.minx, e.maxy - e.miny, e.maxz - e.minz});
        const double cx = 0.5 * (e.minx + e.maxx), cy = 0.5 * (e.miny + e.maxy),
                     cz = 0.5 * (e.minz + e.maxz);
        _sdf = std::make_unique<cvc::sdf_stepper>(
            *_app, raw, cvc::dimension(_dim, _dim, _dim),
            cvc::bounding_box(cx - half, cy - half, cz - half, cx + half, cy + half, cz + half),
            sdf_algorithm_named(_p.source.algorithm));
        set("sdf", 0.05);
        _st = stage::sdf;
#else
        throw std::runtime_error("source: { sdf } needs a CVC_ENABLE_SDF build");
#endif
      } else {
        set("reading", 0.0);
        _st = stage::load_volume;
      }
      return;
    }
    if (_job->op == "mesh") {
      begin_mesh();
      return;
    }
    begin_solve();
  }

  // The mesh: LBIE's elements of {v > isovalue} (cvc::mesher_stepper), placed; their boundary
  // (outward for a tet mesh), quality, and the smooth surface the field shows on with the transfer
  // onto it. Each is a step, a range of a step's budget, or stepped itself.
  void begin_mesh() {
#ifdef CVC_ENABLE_MESHER
    if (_p.hex && _p.interval)
      throw std::runtime_error("interval meshing makes tetrahedra (mesh.elements: tet)");
    // LBIE meshes {v > isovalue}. For the inside of an SDF (negative inside) mesh -v above
    // -isovalue, so mesh.isovalue stays in the volume's own units either way. An interval is
    // meshed in the volume's own units whatever mesh.inside says.
    set("preparing", 0.0);
    if (_p.inside_below && !_p.interval)
      _vol = negated(_vol);
    _iso = _p.inside_below ? -_p.isovalue : _p.isovalue;
    const auto improve = static_cast<cvc::improvement_method>(_p.improve);
    if (_p.interval) {
      // The shell between the two isovalues: tetrahedralize_interval's bounds (it throws, saying
      // why, when there is none).
      const std::pair<double, double> b = interval_mesher_bounds(_vol, _p.isovalue, _p.isovalue2);
      _mesher = std::make_unique<cvc::mesher_stepper>(
          cvc::mesher_stepper::tetrahedralize2(_vol, b.first, b.second, cvc::DUALLIB, improve,
                                               cvc::BSPLINE_CONVOLUTION, _p.improve_iterations));
      _where = " in [" + fmt_value(std::min(_p.isovalue, _p.isovalue2)) + ", " +
               fmt_value(std::max(_p.isovalue, _p.isovalue2)) + "]";
    } else if (_p.hex) {
      _mesher = std::make_unique<cvc::mesher_stepper>(cvc::mesher_stepper::hexahedralize(
          _vol, _iso, cvc::DUALLIB, improve, cvc::BSPLINE_CONVOLUTION, _p.improve_iterations));
    } else {
      _mesher = std::make_unique<cvc::mesher_stepper>(cvc::mesher_stepper::tetrahedralize(
          _vol, _iso, cvc::DUALLIB, improve, cvc::BSPLINE_CONVOLUTION, _p.improve_iterations));
    }
    _st = stage::mesh;
#else
    _job->status = "mesher unavailable";
    finish();
#endif
  }

#ifdef CVC_ENABLE_MESHER
  enum class after{hex_boundary, orient, boundary, quality, isosurface, locate, transfer, normals};

  void mesh_step(std::size_t budget) {
    if (_mesher) {
      const bool meshed = _mesher->step(budget);
      set(_mesher->phase(), 0.8 * _mesher->progress());
      if (!meshed)
        return;
      _mesh = std::make_shared<cvc::geometry>(_mesher->take());
      _mesher.reset();
      _elements = _p.hex ? _mesh->const_hexs().size() : _mesh->const_tets().size();
      if (_elements == 0)
        throw std::runtime_error(_p.interval
                                     ? "no tets: the mesher found nothing in " +
                                           interval_name(_p.isovalue, _p.isovalue2) +
                                           " (a shell thinner than a voxel?)"
                                     : (_p.hex ? "no hexes: the isovalue does not cut the volume"
                                               : "no tets: the isovalue does not cut the volume"));
      _p.place.apply(*_mesh);
      if (_p.hex)
        _cut = std::make_unique<CutawayStepper>(_mesh, -1, 0.0, 1.0, false, false);
      _after = _p.hex ? after::hex_boundary : after::orient;
      return;
    }
    switch (_after) {
    case after::hex_boundary: { // its outer faces: a cut-away that keeps every element
      const bool cut = _cut->step(budget);
      set("boundary", 0.8 + 0.06 * _cut->progress());
      if (!cut)
        return;
      _surf = std::make_shared<cvc::geometry>(_cut->take().faces);
      _cut.reset();
      _after = after::quality;
      return;
    }
    case after::orient:
      set("orienting", 0.8);
      cvc::orient_tets(*_mesh);
      _after = after::boundary;
      return;
    case after::boundary: // tet_boundary_surface, stepped; the surface taken a step after
      if (!_boundary)
        _boundary = std::make_unique<cvc::tet_boundary_stepper>(_mesh);
      if (!_boundary->done()) {
        _boundary->step(budget);
        set(_boundary->phase(), 0.81 + 0.05 * _boundary->progress()); // its stages' costs differ
        return;
      }
      set("boundary", 0.86);
      _surf = std::make_shared<cvc::geometry>(_boundary->surface());
      _boundary.reset();
      _after = after::quality;
      return;
    case after::quality:
      set("quality", 0.86);
      _quality = _p.hex ? cvc::compute_hex_quality_stats(_mesh->const_hexs(), _mesh->const_points(),
                                                         cvc::HEX_SCALED_JACOBIAN)
                        : cvc::compute_tet_quality_stats(_mesh->const_tets(), _mesh->const_points(),
                                                         cvc::TET_MIN_ANGLE);
      // The field shows more smoothly on the surface the elements approximate than on their own
      // boundary: an SDF source's mesh, or a volume's isosurface. Not for an interval mesh, whose
      // inner boundary is on neither, nor hexahedra.
      if (_p.hex || _p.interval) {
        _after = after::normals;
      } else if (_p.input) {
        _smooth = _p.input;
        _after = after::locate;
      } else {
        _isosurface = std::make_unique<cvc::mesher_stepper>(
            cvc::mesher_stepper::iso(_vol, _iso, cvc::DUALLIB));
        _after = after::isosurface;
        set("isosurface", 0.86);
      }
      return;
    case after::isosurface:
      mesh_isosurface(budget);
      return;
    case after::locate: {
      set("locating", 0.92);
      _locator.build(*_surf);
      auto t = std::make_shared<Transfer>();
      t->corner.resize(_smooth->const_points().size());
      t->weight.resize(_smooth->const_points().size());
      _transfer = t;
      _next = 0;
      _after = after::transfer;
      return;
    }
    case after::transfer: {
      // The smooth surface's vertices a range at a time: each one's closest boundary triangle.
      const auto &Q = _smooth->const_points();
      const std::size_t count = std::min(std::max<std::size_t>(1, budget), Q.size() - _next);
      const cvc::geometry::points_t range(Q.begin() + std::ptrdiff_t(_next),
                                          Q.begin() + std::ptrdiff_t(_next + count));
      fill_transfer(*_transfer, *_surf, _locator.closest_points(range), _next);
      _next += count;
      set("transferring", 0.92 + 0.06 * double(_next) / std::max<double>(1.0, double(Q.size())));
      if (_next < Q.size())
        return;
      _job->transfer = _transfer;
      _job->smooth = _smooth;
      _after = after::normals;
      return;
    }
    case after::normals:
      // The normals come from the faces' windings: LBIE's gradient normals point the wrong way on
      // -v, and an interval's boundary has two sheets, each wound outward from the shell (the
      // inner sheet's normals face the cavity), where g = min(v - lo, hi - v) has a crease.
      set("normals", 0.98);
      cvc::compute_vertex_normals(*_surf);
      _job->status =
          "meshed: " + std::to_string(_elements) + (_p.hex ? " hexes" : " tets") + _where;
      _job->tetmesh = _mesh;
      _job->surface = _surf;
      _job->hex = _p.hex;
      _job->quality_min = _quality.min;
      _job->quality_mean = _quality.mean;
      _job->mesh_sig = _p.mesh_sig;
      _mesh.reset();
      _surf.reset();
      finish();
      return;
    }
  }

  // A volume source's isosurface, for the field to show on.
  void mesh_isosurface(std::size_t budget) {
    if (_isosurface->step(budget)) {
      auto g = std::make_shared<cvc::geometry>(_isosurface->take());
      _isosurface.reset();
      _p.place.apply(*g);
      g->normals().clear();
      cvc::compute_vertex_normals(*g);
      if (tri_count(*g) > 0) {
        _smooth = g;
        _after = after::locate;
      } else {
        _after = after::normals;
      }
    }
    set("isosurface", 0.86 + 0.06 * (_isosurface ? _isosurface->progress() : 1.0));
  }
#else
  void mesh_step(std::size_t) {}
#endif

  // load_fe_source's volume file, read in one step, or a dataset's volume as the app holds it; then
  // resampled to source.dim^3 when asked (cvc::resize_stepper, resize()'s voxels a range at a
  // time).
  void load_volume_step(std::size_t budget) {
    if (!_resize) {
      const int d = _p.source.dim;
      if (_p.data && d <= 0) {
        finish_volume(_p.data);
        return;
      }
      cvc::volume v = _p.data ? *_p.data : read_fe_volume(*_app, _p.source);
      if (d <= 0) {
        finish_volume(std::make_shared<const cvc::volume>(v));
        return;
      }
      _resize = std::make_unique<cvc::resize_stepper>(v, cvc::dimension(d, d, d));
      set("resampling", 0.3);
      return;
    }
    const bool ready = _resize->step(budget);
    set("resampling", 0.3 + 0.7 * _resize->progress());
    if (!ready)
      return;
    auto v = std::make_shared<const cvc::volume>(_resize->take());
    _resize.reset();
    finish_volume(std::move(v));
  }

  void finish_volume(std::shared_ptr<const cvc::volume> v) {
    const std::shared_ptr<FeLoaded> L = loaded_fe_volume(_p.source, std::move(v));
    L->dataset = _p.data != nullptr;
    _job->loaded = L;
    _job->status = L->status;
    finish();
  }

  void finish_sdf() {
    auto L = std::make_shared<FeLoaded>();
    L->volume = std::make_shared<cvc::volume>(_sdf->take());
    _sdf.reset();
    L->place = fit_points(_raw->const_points(), _p.source.height);
    auto shown = std::make_shared<cvc::geometry>();
    shown->copy(*_raw, true);
    L->place.apply(*shown);
    L->input = shown;
    L->status = "loaded: the " + std::to_string(_dim) + "^3 SDF of " + _p.source.file;
    L->placeholder = box_lines(L->volume->boundingBox());
    L->place.apply(L->placeholder);
    L->sig = _p.source.sig();
    _raw.reset();
    _job->status = L->status;
    _job->loaded = L;
    finish();
  }

  // A solve's set-up (boundary conditions, the cached modes) in one step; the solve then steps.
  void begin_solve() {
    set("preparing", 0.0);
    const cvc::fem::domain vol = cvc::fem::domain::VOLUME;
    if (_p.problem == "modes") {
      std::shared_ptr<const cvc::fem::eigen_result> e = _p.eigen;
      if (e && static_cast<int>(e->vectors.size()) > _p.mode) {
        finish_modes(e);
        return;
      }
      _solver = cvc::fem::stepped_solve::modes(_tm, std::max(_p.mode + 1, kMinVolumeModes), vol);
      _st = stage::solve;
      return;
    }
    if (_p.problem != "heat" && _p.problem != "poisson")
      throw std::runtime_error("unknown problem '" + _p.problem + "' (poisson | heat | modes)");
    // fem::boundary_vertices on the VOLUME domain, stepped (tet_boundary_stepper::vertices()).
    if (_tm->num_points() == 0)
      throw std::runtime_error("fem: the mesh has no points");
    if (_tm->const_tets().empty())
      throw std::runtime_error("fem: the mesh has no tets");
    _boundary = std::make_unique<cvc::tet_boundary_stepper>(_tm);
    set("boundary", 0.0);
    _st = stage::solve_boundary;
  }

  void solve_boundary_step(std::size_t budget) {
    if (!_boundary->done()) {
      _boundary->step(budget);
      set(_boundary->phase(), 0.03 * _boundary->progress()); // its stages' costs differ
      return;
    }
    set("boundary", 0.03);
    const std::vector<cvc::index_t> bnd = _boundary->vertices();
    _boundary.reset();
    const cvc::fem::domain vol = cvc::fem::domain::VOLUME;
    const cvc::geometry::points_t &P = _tm->const_points();
    if (_p.problem == "heat") {
      // A hot floor: boundary vertices in the lowest 5% of the height held at 1, the rest of the
      // boundary insulated, the body starting at 0.
      double zlo = std::numeric_limits<double>::infinity(), zhi = -zlo;
      for (cvc::index_t v : bnd) {
        zlo = std::min(zlo, P[v][2]);
        zhi = std::max(zhi, P[v][2]);
      }
      cvc::fem::dirichlet bc;
      for (cvc::index_t v : bnd)
        if (P[v][2] <= zlo + 0.05 * (zhi - zlo))
          bc.vertices.push_back(v);
      bc.values.push_back(1.0);
      if (bc.vertices.empty())
        throw std::runtime_error("no boundary vertices to heat");
      _steps = std::max(1, _p.heat.steps);
      _every = std::max(1, _steps / 20);
      _solver = cvc::fem::stepped_solve::heat(_tm, std::vector<double>(P.size(), 0.0), _p.heat,
                                              std::move(bc), vol);
    } else if (_p.problem == "poisson") {
      cvc::fem::dirichlet bc;
      bc.vertices = bnd;
      bc.values.push_back(0.0);
      _solver = cvc::fem::stepped_solve::poisson(_tm, {_p.f}, std::move(bc), vol);
    }
    _st = stage::solve;
  }

  void solve_step(std::size_t budget) {
    if (_p.problem == "heat" && _job->cancel)
      _solver->stop(); // the field after the step in progress is the result
    const bool solved = _solver->step(budget);
    set(_solver->phase(), _solver->progress());
    if (_p.problem == "heat") {
      // An intermediate field every 5% of the steps, for the node to show while it runs.
      const int s = _solver->steps_done();
      if (s != _shown && s % _every == 0 && s < _steps) {
        _shown = s;
        std::lock_guard<std::mutex> lock(_job->snap_mtx);
        _job->snapshot = _solver->field();
        _job->fresh = true;
      }
    }
    if (!solved)
      return;
    if (_p.problem == "modes") {
      finish_modes(std::make_shared<cvc::fem::eigen_result>(_solver->take_modes()));
      return;
    }
    _job->field = _solver->field();
    if (_p.problem == "heat") {
      const int last = _solver->steps_done();
      _job->status = last < _steps ? "heat: stopped at step " + std::to_string(last)
                                   : "heat: " + std::to_string(_steps) + " steps";
    } else {
      _job->status = "poisson: solved";
    }
    _solver.reset();
    finish();
  }

  void finish_modes(std::shared_ptr<const cvc::fem::eigen_result> e) {
    _solver.reset();
    _job->eigen = e;
    if (static_cast<int>(e->vectors.size()) <= _p.mode)
      throw std::runtime_error("the eigensolver returned only " +
                               std::to_string(e->vectors.size()) + " modes");
    _job->field = e->vectors[static_cast<std::size_t>(_p.mode)];
    _job->status = "modes: mode " + std::to_string(_p.mode) + ", eigenvalue " +
                   fmt_g(e->values[static_cast<std::size_t>(_p.mode)]);
    finish();
  }

  // End with no result (an error, or a stop): the node keeps what it had.
  void fail(const std::string &why) {
    _sdf.reset();
    _resize.reset();
    _boundary.reset();
    _solver.reset();
#ifdef CVC_ENABLE_MESHER
    _mesher.reset();
    _isosurface.reset();
    _cut.reset();
    _mesh.reset();
    _surf.reset();
#endif
    _job->loaded.reset();
    _job->tetmesh.reset();
    _job->field.clear();
    _job->status = why;
    _failed = true;
    finish();
  }

  void finish() {
    if (!_failed && !_job->cancel)
      _job->status += " (" + fmt_ms(ms_since(_t0)) + " ms)";
    _st = stage::finish;
    _phase = "done";
    _progress = 1.0;
    _job->phase.store(nullptr, std::memory_order_relaxed);
    _job->progress = 100;
    _finished = true;
    _job->done.store(true, std::memory_order_release);
  }

  std::shared_ptr<FeJob> _job;
  cvc::app *_app;
  cvc::volume _vol;
  std::shared_ptr<const cvc::geometry> _tm, _surface;
  FeParams _p;
  stage _st = stage::start;
  bool _started = false, _finished = false, _failed = false;
  std::atomic<bool> _cancelled{false};
  const char *_phase = "starting";
  double _progress = 0.0;
  std::chrono::steady_clock::time_point _t0;
  // load
  std::shared_ptr<const cvc::geometry> _raw;
  int _dim = 64;
  std::unique_ptr<cvc::resize_stepper> _resize;
#ifdef CVC_ENABLE_SDF
  std::unique_ptr<cvc::sdf_stepper> _sdf;
#else
  struct no_sdf {
    bool step(std::size_t) { return true; }
    double progress() const { return 1.0; }
    const char *phase() const { return "done"; }
    cvc::volume take() { throw std::runtime_error("no SDF"); }
  };
  std::unique_ptr<no_sdf> _sdf;
#endif
#ifdef CVC_ENABLE_MESHER
  // mesh
  std::unique_ptr<cvc::mesher_stepper> _mesher;     // the elements
  std::unique_ptr<cvc::mesher_stepper> _isosurface; // a volume source's, for the field to show on
  double _iso = 0.0;                                // the isovalue LBIE meshes above
  std::string _where;
  after _after = after::orient;
  std::shared_ptr<cvc::geometry> _mesh, _surf;
  std::size_t _elements = 0, _next = 0;
  std::unique_ptr<CutawayStepper> _cut;
  cvc::quality_stats _quality{};
  std::shared_ptr<const cvc::geometry> _smooth;
  cvc::mesh_locator _locator;
  std::shared_ptr<Transfer> _transfer;
#endif
  // the mesh's boundary (a mesh's surface, a solve's boundary vertices)
  std::unique_ptr<cvc::tet_boundary_stepper> _boundary;
  // solve
  std::unique_ptr<cvc::fem::stepped_solve> _solver;
  int _steps = 0, _every = 1, _shown = 0;
};

SourceSpec fe_source_from_keys(const FeLabRT &rt) {
  cvc::app &a = *rt.app;
  SourceSpec s;
  s.type = ari::read_or<std::string>(a, rt.k.source_type, "sdf");
  s.file = ari::read_or<std::string>(a, rt.k.source_file, "");
  if (s.file.empty())
    s.state = ari::read_or<std::string>(a, rt.k.source_state, "");
  if (!s.state.empty())
    s.type = "volume";
  s.dim = to_int_clamped(ari::read_or<double>(a, rt.k.source_dim, 0.0), 0, 1024, 0);
  s.algorithm = ari::read_or<std::string>(a, rt.k.source_algorithm, "v2");
  s.up = up_axis(ari::read_or<std::string>(a, rt.k.source_up, "z"));
  s.flip = ari::read_bool_or(a, rt.k.source_flip, 0) != 0;
  const double h = ari::read_or<double>(a, rt.k.source_height, 0.0);
  s.height = std::isfinite(h) && h > 0.0 ? h : 0.0;
  s.base_dir = rt.base_dir;
  s.sandbox = rt.sandbox;
  s.node = rt.id;
  s.process = rt.process;
  return s;
}

bool hex_elements(cvc::app &a, const FeKeys &k) {
  return ari::read_or<std::string>(a, k.elements, "tet") == "hex";
}

// What a mesh is made from: the loaded source and every mesh.* key. A `load` whose mesh would
// come out the same keeps it.
std::string fe_mesh_sig(const FeLabRT &rt) {
  cvc::app &a = *rt.app;
  const auto num = [&](const std::string &key, double def) {
    return std::to_string(ari::read_or<double>(a, key, def));
  };
  return std::to_string(rt.source_version) + "|" + num(rt.k.isovalue, 0.0) + "|" +
         ari::read_or<std::string>(a, rt.k.inside, "below") + "|" +
         ari::read_or<std::string>(a, rt.k.region, "solid") + "|" + num(rt.k.isovalue2, 0.0) + "|" +
         (hex_elements(a, rt.k) ? "hex" : "tet") + "|" + num(rt.k.improve, 0.0) + "|" +
         num(rt.k.improve_iterations, 1.0);
}

void launch_fe_job(FeLabRT &rt, const std::string &op) {
  cvc::app &a = *rt.app;
  FeParams p;
  const FeBounds b = read_fe_bounds(a, rt.k.region, rt.k.isovalue, rt.k.isovalue2);
  p.isovalue = b.isovalue;
  p.inside_below = ari::read_or<std::string>(a, rt.k.inside, "below") != "above";
  p.interval = b.interval;
  p.isovalue2 = b.isovalue2;
  p.hex = hex_elements(a, rt.k);
  p.improve = to_int_clamped(ari::read_or<double>(a, rt.k.improve, 0), 0, 5, 0);
  p.improve_iterations =
      to_int_clamped(ari::read_or<double>(a, rt.k.improve_iterations, 1), 0, 100, 1);
  p.place = rt.place;
  p.mesh_sig = fe_mesh_sig(rt);
  p.input = rt.input;
  p.problem = ari::read_or<std::string>(a, rt.k.problem, "poisson");
  p.f = ari::read_or<double>(a, rt.k.poisson_f, 1.0);
  // heat.kappa is relative to the domain: the diffusivity used is kappa * extent^2, so the same
  // settings spread heat across the whole body whatever the model's scale.
  const double ext = std::max({rt.hi[0] - rt.lo[0], rt.hi[1] - rt.lo[1], rt.hi[2] - rt.lo[2]});
  p.heat.kappa = ari::read_or<double>(a, rt.k.heat_kappa, 1.0) * ext * ext;
  p.heat.dt = ari::read_or<double>(a, rt.k.heat_dt, 0.01);
  p.heat.steps = to_int_clamped(ari::read_or<double>(a, rt.k.heat_steps, 100), 1, 1000000, 100);
  p.mode = mode_index(a, rt.k.mode_index);
  p.eigen = rt.eigen;
  if (op == "load") {
    p.source = fe_source_from_keys(rt);
    if (!p.source.state.empty())
      p.data = rt.data;
  }

  auto job = std::make_shared<FeJob>();
  job->op = op;
  job->running = op == "load"   ? "loading " + p.source.name() + "..."
                 : op == "mesh" ? "meshing..."
                                : p.problem + "...";
  rt.job = job;
  rt.keys->started(job->running); // stoppable: every job steps, so every job stops (FeTask)
  if (op == "mesh") // whoever asked: the transfer-function binding's debounced remesh compares it
    ari::write<std::string>(a, rt.k.last_mesh, bounds_signature(b));
  cvc::sliced_task_options o;
  o.kind = "fe_lab";
  o.subject = op + " " + rt.k.request.substr(0, rt.k.request.rfind('.'));
  o.owner = "fe_lab:" + rt.k.request;
  std::string why;
  rt.task = cvc::schedule_sliced_job(
      a, std::make_shared<FeTask>(job, rt.app, rt.volume, rt.tetmesh, rt.surface, p), o, &why);
  if (rt.task < 0) {
    job->status = "error: the job could not start: " + why;
    job->done.store(true, std::memory_order_release);
  }
}

void set_field(FeLabRT &rt, std::vector<double> field) {
  rt.field = std::move(field);
  const std::pair<double, double> r = finite_range(rt.field);
  rt.field_lo = r.first;
  rt.field_hi = r.second;
  ++rt.field_version;
  ari::write<double>(*rt.app, rt.k.field_min, rt.field_lo);
  ari::write<double>(*rt.app, rt.k.field_max, rt.field_hi);
}

void clear_field(FeLabRT &rt) {
  rt.field.clear();
  ++rt.field_version;
  ari::write<std::string>(*rt.app, rt.k.field_min, "-");
  ari::write<std::string>(*rt.app, rt.k.field_max, "-");
}

void publish_fe_stats(FeLabRT &rt, double quality_min, double quality_mean) {
  cvc::app &a = *rt.app;
  const std::size_t n = !rt.tetmesh ? 0
                        : rt.hex    ? rt.tetmesh->const_hexs().size()
                                    : rt.tetmesh->const_tets().size();
  ari::write<double>(a, rt.k.tets, rt.hex ? 0.0 : static_cast<double>(n));
  ari::write<double>(a, rt.k.hexes, rt.hex ? static_cast<double>(n) : 0.0);
  ari::write<double>(a, rt.k.nv,
                     rt.tetmesh ? static_cast<double>(rt.tetmesh->const_points().size()) : 0.0);
  if (rt.tetmesh) {
    ari::write<double>(a, rt.k.quality_min, quality_min);
    ari::write<double>(a, rt.k.quality_mean, quality_mean);
  } else {
    ari::write<std::string>(a, rt.k.quality_min, "-");
    ari::write<std::string>(a, rt.k.quality_mean, "-");
  }
}

// The element mesh and its boundary surface on the data channel, for other nodes and programs
// (source: { node }, state-data-get), or nothing.
void publish_fe_mesh(FeLabRT &rt) {
  const std::pair<const std::string *, std::shared_ptr<const cvc::geometry>> parts[] = {
      {&rt.elements_key, rt.tetmesh}, {&rt.boundary_key, rt.surface}};
  for (const auto &p : parts) {
    try {
      ari::write_node(*rt.app, *p.first).data(p.second ? boost::any(p.second) : boost::any());
    } catch (const std::exception &) {
    }
  }
}

// Drop the mesh and everything made from it (a new source, or a failed load of one).
void clear_fe_mesh(FeLabRT &rt) {
  rt.tetmesh.reset();
  rt.surface.reset();
  rt.transfer.reset();
  rt.smooth.reset();
  rt.hex = false;
  rt.mesh_sig.clear();
  rt.mesh_summary.clear();
  rt.eigen.reset();
  rt.cut.reset();
  ++rt.mesh_version;
  clear_field(rt);
  publish_fe_stats(rt, 0.0, 0.0);
  publish_fe_mesh(rt);
}

// The source volume's value range: [0, 1] before one has loaded, at least 1 wide.
void fe_value_range(FeLabRT &rt, double &lo, double &hi) {
  lo = 0.0;
  hi = 1.0;
  if (rt.have_volume) {
    try {
      lo = rt.volume.min();
      hi = rt.volume.max();
    } catch (...) {
    }
  }
  if (!(hi > lo))
    hi = lo + 1.0;
}

// The default second bound: a tenth of the value range from the isovalue on the side a solid mesh
// fills (below it for inside below -- an SDF's inner skin -- above it for a density), but no more
// than half way to that end of the range; the other side when the isovalue sits at (or past) that
// end.
double default_isovalue2(FeLabRT &rt) {
  cvc::app &a = *rt.app;
  double vlo = 0.0, vhi = 1.0;
  fe_value_range(rt, vlo, vhi);
  const double iso = ari::read_or<double>(a, rt.k.isovalue, 0.0);
  const bool below = ari::read_or<std::string>(a, rt.k.inside, "below") != "above";
  const double d = 0.1 * (vhi - vlo);
  const auto step = [&](bool down) {
    const double room = down ? iso - vlo : vhi - iso;
    return room > 0.0 ? std::min(d, 0.5 * room) : 0.0;
  };
  bool down = below;
  double s = step(down);
  if (!(s > 0.0)) {
    down = !down;
    s = step(down);
  }
  if (!(s > 0.0))
    s = d;
  return down ? iso - s : iso + s;
}

void apply_fe_loaded(FeLabRT &rt, const FeLoaded &L) {
  rt.volume = *L.volume;
  rt.shared_volume = L.volume;
  rt.have_volume = true;
  rt.input = L.input;
  rt.place = L.place;
  rt.placeholder = L.placeholder;
  rt.source_sig = L.sig;
  ++rt.source_version;
  clear_fe_mesh(rt);
  // A dataset's values have whatever range they have: an isovalue nobody set (a document that
  // gives none), or a solid mesh's that this volume never reaches, goes to the middle of it, and
  // a second bound nobody set to its default with it.
  if (L.dataset) {
    cvc::app &a = *rt.app;
    double lo = 0.0, hi = 1.0;
    fe_value_range(rt, lo, hi);
    const double v = ari::read_or<double>(a, rt.k.isovalue, 0.0);
    const double v2 = ari::read_or<double>(a, rt.k.isovalue2, 0.0);
    const bool solid = ari::read_or<std::string>(a, rt.k.region, "solid") != "interval";
    const bool empty = ari::read_or<std::string>(a, rt.k.isovalue, "").empty();
    rt.iso2_open = rt.iso2_open && // else someone set it
                   (v2 == 0.0 || std::fabs(v2 - rt.iso2_set) <= 1e-9 * std::fabs(rt.iso2_set));
    if (empty || (rt.iso_open && v == 0.0) || (solid && !(v >= lo && v <= hi)))
      ari::write<double>(a, rt.k.isovalue, 0.5 * (lo + hi));
    if (rt.iso2_open) {
      rt.iso2_set = default_isovalue2(rt);
      ari::write<double>(a, rt.k.isovalue2, rt.iso2_set);
    }
    rt.iso_open = false;
  }
  // An SDF computed after realize: mesh.isovalue2's default needed its range (realize_fe_lab).
  if (ari::read_or<std::string>(*rt.app, rt.k.isovalue2, "").empty())
    ari::write<double>(*rt.app, rt.k.isovalue2, default_isovalue2(rt));
}

void apply_fe_mesh(FeLabRT &rt, const FeJob &j) {
  rt.tetmesh = j.tetmesh;
  rt.surface = j.surface;
  rt.transfer = j.transfer;
  rt.smooth = j.smooth;
  rt.hex = j.hex;
  rt.mesh_sig = j.mesh_sig;
  for (int d = 0; d < 3; ++d) {
    rt.lo[d] = std::numeric_limits<double>::infinity();
    rt.hi[d] = -rt.lo[d];
  }
  for (const cvc::geometry::point_t &p : rt.surface->const_points())
    for (int d = 0; d < 3; ++d) {
      rt.lo[d] = std::min(rt.lo[d], p[d]);
      rt.hi[d] = std::max(rt.hi[d], p[d]);
    }
  ++rt.mesh_version;
  rt.eigen.reset();
  rt.cut.reset();
  clear_field(rt);
  const std::size_t n = rt.hex ? rt.tetmesh->const_hexs().size() : rt.tetmesh->const_tets().size();
  rt.mesh_summary = std::to_string(n) + (rt.hex ? " hexes" : " tets");
  publish_fe_stats(rt, j.quality_min, j.quality_mean);
  publish_fe_mesh(rt);
  ari::write<double>(*rt.app, rt.k.mesh_rev, static_cast<double>(++rt.mesh_rev)); // last: all is in
}

// After a load (or a load that found its source unchanged), unless a request already waits:
// re-mesh when auto.mesh is on and the mesh is stale, else solve when auto.solve is on.
void after_fe_load(FeLabRT &rt) {
  cvc::app &a = *rt.app;
  if (!ari::read_or<std::string>(a, rt.k.request, "").empty())
    return;
  const bool auto_mesh = ari::read_bool_or(a, rt.k.auto_mesh, 0) != 0;
  const bool auto_solve = ari::read_bool_or(a, rt.k.auto_solve, 0) != 0;
  if (auto_mesh && (!rt.tetmesh || fe_mesh_sig(rt) != rt.mesh_sig))
    ari::write<std::string>(a, rt.k.request, "mesh");
  else if (auto_solve && rt.tetmesh && !rt.hex)
    ari::write<std::string>(a, rt.k.request, "solve");
}

void apply_fe_job(FeLabRT &rt, FeJob &j) {
  cvc::app &a = *rt.app;
  if (j.op == "load" && j.loaded) {
    apply_fe_loaded(rt, *j.loaded);
  } else if (j.op == "mesh" && j.tetmesh) {
    apply_fe_mesh(rt, j);
  } else if (j.op == "solve") {
    if (j.eigen)
      rt.eigen = j.eigen; // the mesh cannot change under a solve: one job runs at a time
    if (!j.field.empty())
      set_field(rt, std::move(j.field));
  }
  rt.keys->finished(j.status);
  if (j.op == "load" && j.loaded) {
    after_fe_load(rt);
  } else if (j.op == "mesh" && j.tetmesh && !rt.hex &&
             ari::read_bool_or(a, rt.k.auto_solve, 0) != 0 &&
             ari::read_or<std::string>(a, rt.k.request, "").empty()) {
    // auto.solve queues a solve only when nothing is waiting: a request written while the mesh
    // job ran (a re-mesh after an isovalue edit, a solve) runs next instead -- a click is never
    // lost. A `stop` never waits (the tick consumes it at once), and a waiting mesh auto-solves in
    // turn.
    ari::write<std::string>(a, rt.k.request, "solve");
  }
}

// The elements view's cut-away (a CutawayStepper) or the field view's cut (tet_slicer over ranges
// of tetrahedra, the field carried onto it), as a sliced task like the node's jobs: a few
// milliseconds a frame where there are no threads. It writes only its job, which the node takes in
// once `done` is set.
class ViewTask : public cvc::sliced_job {
public:
  ViewTask(std::shared_ptr<CutJob> job, std::shared_ptr<const cvc::geometry> tm, int axis,
           double at, double side, bool quality)
      : _cut(std::move(job)),
        _stepper(std::make_unique<CutawayStepper>(std::move(tm), axis, at, side, quality, true)) {}
  ViewTask(std::shared_ptr<SliceJob> job, std::shared_ptr<const cvc::geometry> tm,
           std::vector<double> field, const cvc::geometry::vector_t &normal, double offset)
      : _slice(std::move(job)), _tm(std::move(tm)), _field(std::move(field)), _normal(normal),
        _offset(offset) {}

  bool step(std::size_t budget) override {
    if (done())
      return true;
    try {
      if (_cut)
        cut_step(budget);
      else
        slice_step(budget);
    } catch (...) {
      if (_cut)
        _cut->cut.reset();
      else
        _slice->slice.reset();
      finish();
    }
    return done();
  }
  bool done() const override { return _finished || _cancelled.load(); }
  void cancel() override { _cancelled = true; }
  bool cancelled() const override { return _cancelled.load(); }
  const char *phase() const override {
    return _stepper ? _stepper->phase() : (_slicer ? "slicing" : "preparing");
  }
  double progress() const override {
    if (_finished)
      return 1.0;
    if (_stepper)
      return _stepper->progress();
    return _slicer ? double(_next) / std::max<double>(1.0, double(_slicer->size())) : 0.0;
  }
  std::string status() const override { return _cut ? "cutting away" : "slicing"; }

private:
  static constexpr std::size_t kTetsPerUnit = 4; // a tetrahedron cut costs a few elements' work

  void cut_step(std::size_t budget) {
    if (!_stepper->step(budget))
      return;
    auto c = std::make_shared<Cutaway>(_stepper->take());
    _stepper.reset();
    cvc::compute_vertex_normals(c->faces); // every face has its own corners: flat shading
    _cut->cut = c;
    finish();
  }

  void slice_step(std::size_t budget) {
    if (!_slicer) {
      cvc::geometry t(*_tm);
      t.functions() = _field; // interpolated onto the cut (an empty field clears it)
      _slicer = std::make_unique<cvc::tet_slicer>(t, _normal, _offset);
      _tm.reset();
      _field = std::vector<double>();
      _out = std::make_shared<cvc::geometry>();
      _out->set_geometry_type(cvc::geometry::SURFACE_TRI);
      return;
    }
    const std::size_t n = _slicer->size();
    const std::size_t count = std::max<std::size_t>(1, budget / kTetsPerUnit);
    const cvc::geometry piece = _slicer->piece(_next, std::min(count, n - _next));
    _next += std::min(count, n - _next);
    const auto base = static_cast<cvc::index_t>(_out->const_points().size());
    auto &P = _out->points();
    P.insert(P.end(), piece.const_points().begin(), piece.const_points().end());
    auto &F = _out->functions();
    F.insert(F.end(), piece.const_functions().begin(), piece.const_functions().end());
    for (const auto &t : piece.const_tris())
      _out->tris().push_back({{t[0] + base, t[1] + base, t[2] + base}});
    if (_next < n)
      return;
    if (_out->const_functions().size() != _out->const_points().size())
      _out->functions().clear();
    cvc::compute_vertex_normals(*_out);
    _slicer.reset();
    _slice->slice = _out;
    finish();
  }

  void finish() {
    _finished = true;
    if (_cut)
      _cut->done.store(true, std::memory_order_release);
    else
      _slice->done.store(true, std::memory_order_release);
  }

  std::shared_ptr<CutJob> _cut;
  std::shared_ptr<SliceJob> _slice;
  std::unique_ptr<CutawayStepper> _stepper;
  std::shared_ptr<const cvc::geometry> _tm;
  std::vector<double> _field;
  cvc::geometry::vector_t _normal{{0.0, 0.0, 0.0}};
  double _offset = 0.0;
  std::unique_ptr<cvc::tet_slicer> _slicer;
  std::shared_ptr<cvc::geometry> _out;
  std::size_t _next = 0;
  bool _finished = false;
  std::atomic<bool> _cancelled{false};
};

// Start a view job's task; when it cannot start, the job is done with nothing in it.
int schedule_view_task(FeLabRT &rt, std::shared_ptr<ViewTask> task, const char *what,
                       const std::function<void()> &give_up) {
  cvc::sliced_task_options o;
  o.kind = "fe_lab";
  o.subject = std::string(what) + " " + rt.k.request.substr(0, rt.k.request.rfind('.'));
  o.owner = "fe_lab:" + rt.k.request;
  const int pid = cvc::schedule_sliced_job(*rt.app, std::move(task), o);
  if (pid < 0)
    give_up();
  return pid;
}

// Keep the node, its cut and their colours in step with the view keys and the latest field.
//   view.mode field:    the field on the boundary surface (translucent while a slice shows) and
//                       on the <id>_slice cut;
//   view.mode elements: the elements on one side of the cut plane (all of them with the slice
//                       off), each flat-coloured by view.color_by and outlined by <id>_edges, with
//                       the outer surface as a ghost (<id>_ghost) at view.ghost opacity.
void follow_fe_view(FeLabRT &rt, GeometryNode &node, GeometryNode *slice, GeometryNode *edges,
                    GeometryNode *ghost) {
  cvc::app &a = *rt.app;
  const bool show_surface = ari::read_bool_or(a, rt.k.show_surface, 1) != 0;
  const bool show_slice = ari::read_bool_or(a, rt.k.show_slice, 1) != 0;
  const bool elements = ari::read_or<std::string>(a, rt.k.view_mode, "field") == "elements";
  const std::string cm_name = ari::read_or<std::string>(a, rt.k.colormap, "viridis");
  const cvc::colormap_kind cm = colormap_or_viridis(cm_name);
  const bool fixed = ari::read_bool_or(a, rt.k.fixed_range, 0) != 0;
  const double rmin = ari::read_or<double>(a, rt.k.range_min, 0.0);
  const double rmax = ari::read_or<double>(a, rt.k.range_max, 1.0);
  // The field's colours (view.colormap resets them to its ramp): a changed ramp recolours every
  // node showing the field in place. The colour range: <node>.field_colors' explicit domain, else
  // view.fixed_range's, else the values' own (auto_range, what the editor's axis spans).
  if (follow_field_colors(a, rt.fc, rt.k.colormap)) {
    node.setColorTable(rt.fc.table, rt.fc.alpha);
    if (slice)
      slice->setColorTable(rt.fc.table, rt.fc.alpha);
  }
  const std::string rsig = (fixed ? fmt_g(rmin) + "," + fmt_g(rmax) : std::string("auto")) + "|" +
                           field_colors_sig(rt.fc);
  const auto auto_range = [&](double lo, double hi) {
    return fixed ? std::make_pair(rmin, rmax) : std::make_pair(lo, hi);
  };
  const auto range = [&](double lo, double hi) {
    const std::pair<double, double> r = auto_range(lo, hi);
    return field_colors_range(rt.fc, r.first, r.second);
  };

  // A finished cut-away (of this mesh) replaces the shown one.
  if (rt.cut_job && rt.cut_job->done.load(std::memory_order_acquire)) {
    std::shared_ptr<CutJob> cj = std::move(rt.cut_job);
    if (cj->cut && cj->mesh_version == rt.mesh_version) {
      rt.cut = cj->cut;
      rt.cut_mesh_version = cj->mesh_version;
      ++rt.cut_serial;
      if (edges) {
        swap_geometry(*edges, rt.cut->edges, false);
        edges->setRenderMode(GeometryRenderMode::LINES);
      }
    }
  }
  const bool cut_ready = elements && rt.surface && rt.cut && rt.cut_mesh_version == rt.mesh_version;
  // The boundary is drawn as the smooth surface the elements approximate (view.boundary input:
  // an SDF source's mesh, or the volume's isosurface), the field carried onto it; else as the
  // element mesh's own boundary.
  const bool on_input = rt.surface && rt.transfer && rt.smooth &&
                        ari::read_or<std::string>(a, rt.k.boundary, "input") != "mesh";

  // What the node itself shows: the volume's bounds before the first mesh, the cut-away elements,
  // or the boundary surface.
  const std::string msig = !rt.surface ? "p|" + std::to_string(rt.source_version)
                           : cut_ready ? "e|" + std::to_string(rt.cut_serial)
                                       : "s|" + std::to_string(rt.mesh_version) +
                                             (show_surface ? "|1" : "|0") + (on_input ? "i" : "m");
  if (msig != rt.main_sig) {
    rt.main_sig = msig;
    rt.color_sig.clear();
    hide_field(node, rt.single_color);
    if (!rt.surface) {
      swap_geometry(node, rt.placeholder, false);
      node.setRenderMode(GeometryRenderMode::LINES);
    } else if (cut_ready) {
      swap_geometry(node, rt.cut->faces, false);
    } else if (!show_surface) {
      swap_geometry(node, cvc::geometry(), false);
    } else {
      swap_geometry(node, on_input ? *rt.smooth : *rt.surface, false);
    }
  }
  if (cut_ready) {
    const std::string csig = msig + "|" + cm_name + "|" + rsig;
    if (csig != rt.color_sig) {
      rt.color_sig = csig;
      const std::pair<double, double> r = range(rt.cut->lo, rt.cut->hi);
      show_field(node, rt.cut->values, cm, r.first, r.second);
      const std::pair<double, double> ar = auto_range(rt.cut->lo, rt.cut->hi);
      publish_field_colors(a, rt.fc, rt.cut->values, ar.first, ar.second,
                           "e|" + std::to_string(rt.cut_serial), nullptr,
                           "the elements view colours each element with one value (the field "
                           "view has them)");
    }
  } else if (rt.surface && show_surface) {
    const std::string csig =
        msig + "|" + std::to_string(rt.field_version) + "|" + cm_name + "|" + rsig;
    if (csig != rt.color_sig) {
      rt.color_sig = csig;
      const bool have = rt.tetmesh && rt.field.size() == rt.tetmesh->const_points().size() &&
                        rt.field.size() == rt.surface->const_points().size();
      if (have) {
        const std::pair<double, double> r = range(rt.field_lo, rt.field_hi);
        if (on_input) {
          if (rt.input_version != rt.field_version || rt.input_field.empty()) {
            rt.input_field = apply_transfer(*rt.transfer, rt.field);
            rt.input_version = rt.field_version;
          }
          show_field(node, rt.input_field, cm, r.first, r.second);
        } else {
          show_field(node, rt.field, cm, r.first, r.second);
        }
        // The editor's histogram: the whole solution (the cut shows its inside too).
        const std::pair<double, double> ar = auto_range(rt.field_lo, rt.field_hi);
        publish_field_colors(a, rt.fc, rt.field, ar.first, ar.second,
                             "f|" + std::to_string(rt.field_version), rt.tetmesh);
      } else {
        hide_field(node, rt.single_color);
      }
    }
  }
  // A visible cut needs to be seen through the surface; the elements are opaque.
  double opacity = 1.0;
  if (!elements && show_slice && rt.surface && !rt.hex)
    opacity = clamp01(ari::read_or<double>(a, rt.k.surface_opacity, 0.35), 0.35);
  if (opacity != rt.opacity) {
    rt.opacity = opacity;
    node.setOpacity(opacity);
  }

  const bool shown = node.isVisibleInHierarchy();
  show_child(a, edges, shown && cut_ready);
  if (ghost) {
    const double g =
        elements && rt.surface ? clamp01(ari::read_or<double>(a, rt.k.ghost, 0.0), 0.0) : 0.0;
    if (g > 0.0) {
      const std::string gsig = std::to_string(rt.mesh_version);
      if (gsig != rt.ghost_sig) {
        rt.ghost_sig = gsig;
        swap_geometry(*ghost, *rt.surface, false);
      }
      if (g != rt.ghost_opacity) {
        rt.ghost_opacity = g;
        ghost->setOpacity(g);
      }
    }
    show_child(a, ghost, shown && g > 0.0);
  }

  const int axis = to_int_clamped(ari::read_or<double>(a, rt.k.slice_axis, 0), 0, 2, 0);
  const double s = std::max(-1.0, std::min(1.0, ari::read_or<double>(a, rt.k.slice_offset, 0.0)));
  const double at = 0.5 * (rt.lo[axis] + rt.hi[axis]) + s * 0.5 * (rt.hi[axis] - rt.lo[axis]);

  // The elements view's cut-away.
  if (elements && rt.tetmesh && !rt.cut_job) {
    const double side = ari::read_or<double>(a, rt.k.cut_side, 1.0) < 0.0 ? -1.0 : 1.0;
    const bool quality = ari::read_or<std::string>(a, rt.k.color_by, "size") == "quality";
    const std::string sig = std::to_string(rt.mesh_version) + "|" +
                            (show_slice ? std::to_string(axis) : std::string("-")) + "|" +
                            std::to_string(s) + "|" + std::to_string(side) + "|" +
                            (quality ? "q" : "s");
    if (sig != rt.cut_sig) {
      rt.cut_sig = sig;
      auto cj = std::make_shared<CutJob>();
      cj->mesh_version = rt.mesh_version;
      rt.cut_job = cj;
      const int cut_axis = show_slice ? axis : -1;
      rt.cut_task = schedule_view_task(
          rt, std::make_shared<ViewTask>(cj, rt.tetmesh, cut_axis, at, side, quality), "cut",
          [cj] { cj->done.store(true, std::memory_order_release); });
    }
  }

  // The field view's cut.
  if (!slice)
    return;
  show_child(a, slice, shown && !elements && show_slice && rt.surface && !rt.hex);
  if (rt.slice_job && rt.slice_job->done.load(std::memory_order_acquire)) {
    std::shared_ptr<SliceJob> sj = std::move(rt.slice_job);
    hide_field(*slice, rt.single_color);
    swap_geometry(*slice, sj->slice ? *sj->slice : cvc::geometry(), false);
    rt.slice_rsig.clear();
    if (sj->slice && sj->colored &&
        sj->slice->const_functions().size() == sj->slice->const_points().size()) {
      const std::pair<double, double> r = range(rt.field_lo, rt.field_hi);
      show_field(*slice, sj->slice->const_functions(), cm, r.first, r.second);
      rt.slice_cm = cm_name;
      rt.slice_rsig = rsig;
    }
  }
  if (slice->hasScalarField()) {
    if (cm_name != rt.slice_cm) {
      rt.slice_cm = cm_name;
      slice->setColorMap(cm);
    }
    if (rsig != rt.slice_rsig) {
      rt.slice_rsig = rsig;
      const std::pair<double, double> r = range(rt.field_lo, rt.field_hi);
      slice->setScalarRange(r.first, r.second);
    }
  }
  if (elements || !rt.tetmesh || rt.hex || !show_slice || rt.slice_job)
    return;
  const std::string sig = std::to_string(rt.mesh_version) + "|" + std::to_string(rt.field_version) +
                          "|" + std::to_string(axis) + "|" + std::to_string(s);
  if (sig == rt.slice_sig)
    return;
  rt.slice_sig = sig;
  cvc::geometry::vector_t normal = {{0.0, 0.0, 0.0}};
  normal[axis] = 1.0;
  auto sj = std::make_shared<SliceJob>();
  sj->colored = rt.field.size() == rt.tetmesh->const_points().size();
  rt.slice_job = sj;
  rt.slice_task = schedule_view_task(
      rt,
      std::make_shared<ViewTask>(sj, rt.tetmesh, sj->colored ? rt.field : std::vector<double>(),
                                 normal, at),
      "slice", [sj] { sj->done.store(true, std::memory_order_release); });
}

// One command from the request key, with no job running. Starts at most one job.
void run_fe_request(FeLabRT &rt, const std::string &req) {
  cvc::app &a = *rt.app;
  if (req == "load" || req == "reload") {
    // load reads the source.* keys again only when they changed, so stepping between problems
    // on one dataset keeps its volume (and, with auto.mesh, its mesh).
    const SourceSpec s = fe_source_from_keys(rt);
    if (!s.state.empty() &&
        (!rt.data || rt.follow.path != ari::resolve_bind(rt.follow.scope, s.state))) {
      // The tick takes the dataset once it is there (follow_fe_data).
      ari::write<std::string>(a, rt.k.status, "waiting for a volume at " + s.state);
    } else if (req == "reload" || s.sig() != rt.source_sig) {
      launch_fe_job(rt, "load");
    } else {
      ari::write<std::string>(
          a, rt.k.status, rt.tetmesh ? "ready: " + rt.mesh_summary : std::string("volume ready"));
      after_fe_load(rt);
    }
  } else if (req == "mesh") {
#ifdef CVC_ENABLE_MESHER
    if (rt.have_volume)
      launch_fe_job(rt, "mesh");
    else
      ari::write<std::string>(a, rt.k.status, "no volume to mesh: load a source first");
#else
    ari::write<std::string>(a, rt.k.status, "mesher unavailable");
#endif
  } else if (req == "solve") {
    if (!rt.tetmesh)
      ari::write<std::string>(a, rt.k.status, "tet-mesh the volume first");
    else if (rt.hex)
      ari::write<std::string>(a, rt.k.status,
                              "a solve needs tetrahedra: this mesh is hexahedra (set "
                              "mesh.elements to tet and mesh again)");
    else
      launch_fe_job(rt, "solve");
  } else if (req == "stop") {
    ari::write<std::string>(a, rt.k.status, "nothing to stop");
  } else {
    ari::write<std::string>(a, rt.k.status, "unknown request '" + req + "'");
  }
}

// The dataset source.state names, while source.file is empty: its volume, taken once it is there
// and again each time it changes, with no job running. The same volume written again changes
// nothing. True when it started a load.
bool follow_fe_data(FeLabRT &rt) {
  cvc::app &a = *rt.app;
  const std::string state = ari::read_or<std::string>(a, rt.k.source_state, "");
  if (state.empty() || !ari::read_or<std::string>(a, rt.k.source_file, "").empty()) {
    rt.follow.seen.reset(); // a file: an emptied source.file takes the dataset up again
    return false;
  }
  boost::any d;
  if (!lab_data_changed(a, rt.follow, state, cvc::volume_payload_pointee, rt.k.status, "a volume",
                        !rt.have_volume, d))
    return false;
  std::shared_ptr<cvc::slice_source> planes;
  std::shared_ptr<const cvc::volume> v;
  if (!cvc::volume_payload(d, planes, v) || !v) {
    rt.follow.refused = true;
    ari::write<std::string>(a, rt.k.status,
                            "error: " + state +
                                (planes ? " is a file read plane by plane: the mesher needs the "
                                          "whole volume in memory"
                                        : " holds no volume"));
    return false;
  }
  rt.follow.path = ari::resolve_bind(rt.follow.scope, state);
  if (v == rt.data && fe_source_from_keys(rt).sig() == rt.source_sig)
    return false;
  rt.data = std::move(v);
  rt.work.start();
  launch_fe_job(rt, "load");
  return true;
}

// Whether the node waits for its dataset's first volume (the requests wait with it).
bool awaiting_volume(const FeLabRT &rt) {
  return !rt.have_volume && ari::read_or<std::string>(*rt.app, rt.k.source_file, "").empty() &&
         !ari::read_or<std::string>(*rt.app, rt.k.source_state, "").empty();
}

void tick_fe_lab(FeLabRT &rt) {
  std::shared_ptr<GeometryNode> node = rt.node.lock();
  if (!node)
    return;
  std::shared_ptr<GeometryNode> slice = rt.slice_node.lock();
  std::shared_ptr<GeometryNode> edges = rt.edges_node.lock();
  std::shared_ptr<GeometryNode> ghost = rt.ghost_node.lock();
  cvc::app &a = *rt.app;

  if (rt.job) {
    FeJob &j = *rt.job;
    std::string rest;
    if (first_word(ari::read_or<std::string>(a, rt.k.request, ""), &rest) == "stop") {
      ari::write<std::string>(a, rt.k.request, rest); // what follows the stop waits for the job
      j.cancel = true; // the task sees it at its next step (FeTask::step)
      rt.keys->stopping();
    }
    {
      std::vector<double> snap;
      {
        std::lock_guard<std::mutex> lock(j.snap_mtx);
        if (j.fresh) {
          snap.swap(j.snapshot);
          j.fresh = false;
        }
      }
      if (!snap.empty())
        set_field(rt, std::move(snap));
    }
    rt.keys->progress(j.progress.load(), j.phase.load(std::memory_order_relaxed));
    if (j.done.load(std::memory_order_acquire)) {
      std::shared_ptr<FeJob> done = std::move(rt.job);
      rt.task = -1;
      apply_fe_job(rt, *done); // the keys' finished() clears the phase
    }
  } else if (rt.load_pending) {
    // The realize-time SDF: computed now, before any request (which waits for it).
    rt.load_pending = false;
    rt.work.start();
    launch_fe_job(rt, "load");
  } else if (follow_fe_data(rt)) {
    // its dataset changed: loading it
  } else if (awaiting_volume(rt)) {
    std::string rest; // a stop drops what waits
    if (first_word(ari::read_or<std::string>(a, rt.k.request, ""), &rest) == "stop")
      ari::write<std::string>(a, rt.k.request, std::string());
  } else {
    // Instant commands run back to back; one that starts a job leaves the rest waiting.
    for (int i = 0; i < 16 && !rt.job; ++i) {
      const std::string req = take_request(a, rt.k.request);
      if (req.empty())
        break;
      rt.work.start();
      run_fe_request(rt, req);
    }
  }
  follow_fe_view(rt, *node, slice.get(), edges.get(), ghost.get());
  rt.work.settle(a, !rt.job && ari::read_or<std::string>(a, rt.k.request, "").empty(),
                 rt.k.work_ms);
}

// The source the node's own source: / fit: declare, before any key exists.
SourceSpec fe_source_from_node(const ari::SceneNode &n) {
  SourceSpec s;
  const bool sdf = !n.source_sdf_mesh.empty();
  s.type = sdf ? "sdf" : "volume";
  s.file = sdf ? n.source_sdf_mesh : n.source_file;
  s.dim = sdf ? n.sdf_dim : to_int_clamped(n.props.num("resample", 0.0), 0, 1024, 0);
  s.algorithm = n.sdf_algorithm.empty() ? std::string("v2") : n.sdf_algorithm;
  s.up = cvc::ariadne::fit_up_axis(n);
  s.flip = n.fit_flip;
  s.height = n.has_fit ? n.fit_height : 0.0;
  s.base_dir = n.base_dir;
  s.sandbox = n.sandbox;
  s.node = n.id;
  s.process = n.process;
  return s;
}

// type: fe_lab
std::shared_ptr<GraphicsNode> realize_fe_lab(SceneGraph &sg, const ari::SceneNode &n,
                                             GraphicsNode *parent, RealizedScene &out,
                                             std::vector<std::string> *warnings) {
  const auto warn = [&](const std::string &m) {
    if (warnings)
      warnings->push_back("ari: fe_lab '" + n.id + "': " + m);
  };
  // A dataset (source: { data }, { state } or { node, key }) is followed: its volume comes on a
  // tick, and the node is empty until then.
  const NodeDataSource data = node_data_source(sg, out, n, "volume", "volume");
  if (!data && n.source_file.empty() && n.source_sdf_mesh.empty()) {
    warn("has no source (a volume file, { sdf: { mesh, dim } } or { data: <name> })");
    return nullptr;
  }
  auto rt = std::make_shared<FeLabRT>(sg.appContext());
  // The node's own source: is read now, on this thread, so the scene frames it: a volume file
  // whole, and for an SDF only its mesh -- the field itself, the slow part, is computed by the
  // first tick's load on the lane, so the document shows at once. A `load` request reads the
  // source.* keys again on the lane.
  SourceSpec spec = fe_source_from_node(n);
  if (data) {
    spec.type = "volume";
    spec.file.clear();
    spec.state = data.path;
  }
  try {
    const std::shared_ptr<FeLoaded> loaded = data                 ? std::make_shared<FeLoaded>()
                                             : spec.type == "sdf" ? frame_sdf_source(*rt->app, spec)
                                                                  : load_fe_source(*rt->app, spec);
    if (loaded->volume) {
      rt->volume = *loaded->volume;
      rt->shared_volume = loaded->volume;
      rt->have_volume = true;
      rt->source_sig = loaded->sig;
    } else {
      rt->load_pending = !data;
    }
    rt->input = loaded->input;
    rt->place = loaded->place;
    rt->placeholder = loaded->placeholder;
    rt->source_version = 1;
  } catch (const std::exception &e) {
    warn(e.what());
    return nullptr;
  }
  rt->base_dir = n.base_dir;
  rt->sandbox = n.sandbox;
  rt->id = n.id;
  rt->process = n.process;
  std::shared_ptr<GeometryNode> g = make_geometry_node(sg, parent, n.id, rt->placeholder);
  if (!g)
    return nullptr;
  g->setRenderMode(GeometryRenderMode::LINES);
  apply_material(*g, n);
  std::shared_ptr<GeometryNode> s = g->createChild<GeometryNode>(n.id + "_slice", cvc::geometry());
  if (s)
    apply_material(*s, n);
  // The elements view's outlines (drawn over their faces) and the ghost of the outer surface.
  std::shared_ptr<GeometryNode> e = g->createChild<GeometryNode>(n.id + "_edges", cvc::geometry());
  if (e) {
    e->setRenderMode(GeometryRenderMode::LINES);
    e->setUseSingleColor(true);
    e->setColor(0.04, 0.04, 0.05);
    e->setLineWidth(1.0);
    e->setDepthOffset(4.0);
    e->setVisible(false);
  }
  std::shared_ptr<GeometryNode> gh = g->createChild<GeometryNode>(n.id + "_ghost", cvc::geometry());
  if (gh) {
    gh->setUseSingleColor(true);
    gh->setColor(0.8, 0.82, 0.86);
    gh->setVisible(false);
  }
  rt->node = g;
  rt->slice_node = s;
  rt->edges_node = e;
  rt->ghost_node = gh;
  rt->single_color = g->getUseSingleColor();
  rt->main_sig = "p|" + std::to_string(rt->source_version); // the placeholder is already up

  cvc::app &a = *rt->app;
  const std::string base = g->stateName("fe");
  const ari::Value &pr = n.props;
  FeKeys &k = rt->k;
  k.request = seed_str(a, base, "request", pr.flag("auto_mesh") ? "mesh" : "");
  k.status = ari::resolve_bind(base, "status");
  rt->keys = std::make_unique<cvc::job_keys>(cvc::state::instance(a), base, cvc::pin_vector{},
                                             /*time_jobs=*/false);
  k.tets = ari::resolve_bind(base, "stats.tets");
  k.hexes = ari::resolve_bind(base, "stats.hexes");
  k.nv = ari::resolve_bind(base, "stats.vertices");
  k.quality_min = ari::resolve_bind(base, "stats.quality_min");
  k.quality_mean = ari::resolve_bind(base, "stats.quality_mean");
  k.field_min = ari::resolve_bind(base, "field.min");
  k.field_max = ari::resolve_bind(base, "field.max");
  k.work_ms = ari::resolve_bind(base, "stats.work_ms");
  k.last_mesh = ari::resolve_bind(base, "last_mesh");
  k.mesh_rev = ari::resolve_bind(base, "mesh_rev");
  k.source_type = seed_str(a, base, "source.type", spec.type);
  k.source_file = seed_str(a, base, "source.file", spec.file);
  k.source_state = seed_str(a, base, "source.state", spec.state);
  rt->follow.scope = out.bind_prefix;
  rt->elements_key = g->stateName("elements");
  rt->boundary_key = g->stateName("boundary");
  rt->follow.own = {rt->elements_key, rt->boundary_key};
  rt->follow.sandbox = n.sandbox;
  k.source_dim = seed_num(a, base, "source.dim", spec.dim);
  k.source_algorithm = seed_str(a, base, "source.algorithm", spec.algorithm);
  k.source_up = seed_str(a, base, "source.up", std::string(1, spec.up));
  k.source_flip = seed_bool(a, base, "source.flip", spec.flip);
  k.source_height = seed_num(a, base, "source.height", spec.height);
  k.auto_mesh = seed_bool(a, base, "auto.mesh", pr.flag("auto_mesh"));
  k.auto_solve = seed_bool(a, base, "auto.solve", pr.flag("auto_solve"));
  // `interval: [a, b]` is shorthand for region interval + both bounds (`interval: true`, region
  // interval alone); explicit region / isovalue / isovalue2 props win over it.
  bool ivl_region = false, ivl_bounds = false;
  double ivl[2] = {0.0, 0.0};
  if (const ari::Value *iv = pr.find("interval")) {
    bool ok = false;
    if (iv->is_seq() && iv->items.size() == 2) {
      ivl[0] = iv->items[0].as_double(std::nan(""));
      ivl[1] = iv->items[1].as_double(std::nan(""));
      ok = ivl_region = ivl_bounds = std::isfinite(ivl[0]) && std::isfinite(ivl[1]);
    } else if (iv->is_scalar()) {
      for (const char *f : {"true", "yes", "on", "1", "false", "no", "off", "0"})
        ok = ok || iv->scalar == f;
      ivl_region = ok && iv->as_bool();
    }
    if (!ok)
      warn("interval: wants [lo, hi] (two numbers) or a flag; ignored");
  }
  k.region =
      seed_str(a, base, "mesh.region", prop_str(pr, "region", ivl_region ? "interval" : "solid"));
  // (A dataset's with none given is the middle of its range, set as it comes: apply_fe_loaded.)
  if (data && !pr.find("isovalue") && !ivl_bounds) {
    k.isovalue = ari::resolve_bind(base, "mesh.isovalue");
    rt->iso_open = ari::read_or<std::string>(a, k.isovalue, "").empty();
  } else
    k.isovalue = seed_num(a, base, "mesh.isovalue", pr.num("isovalue", ivl_bounds ? ivl[0] : 0.0));
  k.inside = seed_str(a, base, "mesh.inside",
                      prop_str(pr, "inside", n.source_sdf_mesh.empty() ? "above" : "below"));
  // The second bound: the prop, the b of `interval: [a, b]`, or default_isovalue2 -- which needs
  // the volume's range, so for an SDF still to be computed its load sets it (apply_fe_loaded)
  // unless someone has by then.
  if (pr.find("isovalue2") || ivl_bounds || rt->have_volume)
    k.isovalue2 = seed_num(a, base, "mesh.isovalue2",
                           pr.num("isovalue2", ivl_bounds ? ivl[1] : default_isovalue2(*rt)));
  else {
    k.isovalue2 = ari::resolve_bind(base, "mesh.isovalue2");
    rt->iso2_open = data && ari::read_or<std::string>(a, k.isovalue2, "").empty();
  }
  k.improve = seed_num(a, base, "mesh.improve", pr.num("improve", 0));
  k.improve_iterations =
      seed_num(a, base, "mesh.improve_iterations", pr.num("improve_iterations", 1));
  k.elements = seed_str(a, base, "mesh.elements", prop_str(pr, "elements", "tet"));
  k.problem = seed_str(a, base, "problem", prop_str(pr, "problem", "poisson"));
  k.poisson_f = seed_num(a, base, "poisson.f", pr.num("poisson_f", 1.0));
  k.heat_kappa = seed_num(a, base, "heat.kappa", pr.num("heat_kappa", 1.0));
  k.heat_dt = seed_num(a, base, "heat.dt", pr.num("heat_dt", 0.01));
  k.heat_steps = seed_num(a, base, "heat.steps", pr.num("heat_steps", 100));
  k.mode_index = seed_num(a, base, "modes.index", pr.num("mode", 1));
  k.colormap = seed_str(a, base, "view.colormap", prop_str(pr, "colormap", "viridis"));
  k.show_surface = seed_bool(a, base, "view.show_surface", pr.flag("show_surface", true));
  k.show_slice = seed_bool(a, base, "view.show_slice", pr.flag("show_slice", true));
  k.slice_axis = seed_num(a, base, "view.slice_axis", pr.num("slice_axis", 0));
  k.slice_offset = seed_num(a, base, "view.slice_offset", pr.num("slice_offset", 0.0));
  k.surface_opacity = seed_num(a, base, "view.surface_opacity", pr.num("surface_opacity", 0.35));
  k.view_mode = seed_str(a, base, "view.mode", prop_str(pr, "view", "field"));
  k.boundary = seed_str(a, base, "view.boundary", prop_str(pr, "boundary", "input"));
  k.color_by = seed_str(a, base, "view.color_by", prop_str(pr, "color_by", "size"));
  k.cut_side = seed_num(a, base, "view.cut_side", pr.num("cut_side", 1.0));
  k.ghost = seed_num(a, base, "view.ghost", pr.num("ghost", 0.0));
  k.fixed_range = seed_bool(a, base, "view.fixed_range", pr.flag("fixed_range"));
  k.range_min = seed_num(a, base, "view.range_min", pr.num("range_min", 0.0));
  k.range_max = seed_num(a, base, "view.range_max", pr.num("range_max", 1.0));
  rt->keys->idle();
  publish_fe_stats(*rt, 0.0, 0.0);
  ari::write<std::string>(a, k.status,
                          data               ? "waiting for a volume at " + spec.state
                          : rt->load_pending ? "loading " + spec.file + "..."
                                             : std::string("volume ready"));
  ari::write<double>(a, k.mesh_rev, 0.0);
  // The count starts again: fe-controls-step's mark of the last mesh it took does too.
  if (const std::string stored = ari::resolve_bind(base, "stored");
      !ari::read_or<std::string>(a, stored, "").empty())
    ari::write<std::string>(a, stored, std::string());
  ari::write<std::string>(a, k.field_min, "-");
  ari::write<std::string>(a, k.field_max, "-");
  ari::write<std::string>(a, k.last_mesh, std::string());
  init_field_colors(a, rt->fc, g->stateName("field_colors"), k.colormap);
  g->setColorTable(rt->fc.table, rt->fc.alpha);
  if (s)
    s->setColorTable(rt->fc.table, rt->fc.alpha);
  // Keys written before the scene was realized (an init: program) name another source: load it
  // first. A seeded request (auto_mesh) runs after it. (A pending load reads the keys anyway.)
  // A dataset is followed anyway, unless they name a file.
  const SourceSpec now = fe_source_from_keys(*rt);
  if (!rt->load_pending && (!data || !now.file.empty()) && now.sig() != rt->source_sig) {
    const std::string waiting = ari::read_or<std::string>(a, k.request, "");
    ari::write<std::string>(a, k.request, waiting.empty() ? "load" : "load " + waiting);
  }

  out.custom_ticks.push_back([rt](vtkRenderer *) { tick_fe_lab(*rt); });

  // <node>.transfer_function: the isovalue as isocontour "iso1" over the source volume's range --
  // and, for an interval, isovalue2 as "iso2" -- so a tf_editor moves them (and, debounced,
  // re-meshes). Colour and opacity stay transparent: fe_lab colours its field by a named colormap,
  // not by a transfer function. Attached after fe_lab's own tick, so a remesh request it writes is
  // taken on the next frame. The binding follows the volume each load brings (an SDF computed
  // after this, a `load` of another source): the bars move to where the keys' values sit on its
  // range.
  {
    double vlo = 0.0, vhi = 1.0;
    fe_value_range(*rt, vlo, vhi);
    tf_binding_options o;
    o.seed = cvc::tf::model::default_model();
    o.seed.alpha = {{0.0, 0.0f}, {1.0, 0.0f}};
    // A bound past the volume's range (legal: `interval: [0.5, 2]` is "0.5 and up" on a 0/1 mask)
    // is a bar pinned at that end of the axis, which the binding takes as standing for it: the key
    // keeps its true value (tf_binding.h).
    const auto bar = [&](const char *id, const std::string &key) {
      cvc::tf::isocontour iso;
      iso.id = id;
      iso.at =
          std::clamp(cvc::tf::to_normalized(ari::read_or<double>(a, key, 0.0), vlo, vhi), 0.0, 1.0);
      return iso;
    };
    o.seed.isocontours = {bar("iso1", k.isovalue)};
    if (ari::read_or<std::string>(a, k.region, "solid") == "interval")
      o.seed.isocontours.push_back(bar("iso2", k.isovalue2));
    o.seed.normalize();
    o.seed_is_applied = true; // fe.mesh.isovalue (and isovalue2) already hold them
    o.fe_isocontour = "iso1";
    o.fe_isocontour2 = "iso2";
    o.auto_remesh = pr.flag("auto_remesh", o.auto_remesh);
    o.remesh_debounce = pr.num("remesh_debounce", o.remesh_debounce);
    const std::weak_ptr<FeLabRT> wrt = rt;
    o.volume_source = [wrt]() -> std::shared_ptr<const cvc::volume> {
      const std::shared_ptr<FeLabRT> r = wrt.lock();
      return r ? r->shared_volume : nullptr;
    };
    attach_transfer_function(out, g, tf_target::fe_lab, rt->volume, std::move(o), warnings);
  }
  wait_for_datasets(out, a, g, {data});
  return g;
}

} // namespace
#endif // CVC_ENABLE_LIBIGL

void register_mesh_node_types(cvc::app &app) {
#ifdef CVC_ENABLE_LIBIGL
  NodeTypeOptions reads_data;
  reads_data.reads_data = true; // source: { data } is the mesh or volume the lab works on
  register_scene_node_type(app, "mesh_lab", realize_mesh_lab, reads_data);
  register_scene_node_type(app, "fe_lab", realize_fe_lab, reads_data);
#else
  (void)app;
#endif
}

} // namespace ariadne
} // namespace gl
} // namespace cvc
