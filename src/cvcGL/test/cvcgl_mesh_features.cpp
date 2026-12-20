/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// mesh_lab's `pocket_tunnel`, `secondary_structures` and `curation` requests (mesh_nodes.h;
// docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §3, T5b, and §2.4, V2), run headless as
// cvcgl_mesh_skeleton runs the skeleton: the node's ticks called directly and the app's scheduler
// pumped after them. The meshes are Tight Cocone's surfaces through two committed inputs of
// tools/volrover-goldens: a ball with a chamber and two necks cut out (a tunnel) and three capsules
// of a helix's radius beside a slab of a sheet's thickness. Checked:
//   - realize: both requests' parameter keys under <node>.mesh_ops.<request>, seeded from the
//     node's prop of that name (else the defaults), with their properties; view.* on, info.* "-",
//     status idle; the children <id>_pockets, <id>_helices and <id>_beta_sheets hidden and tagged
//     `pockets` and `secondary`;
//   - a pocket_tunnel run: busy and the pending_work probe hold while it runs and its progress
//   never
//     falls; then the child holds exactly cvc::pocket_tunnel's facets of the mesh, shown; info.*
//     and status count them; the data channel holds them at <node>.pocket_tunnel.surface; its view
//     key hides it;
//   - a secondary_structures run: the children hold exactly cvc::find_secondary_structures' helix
//     and sheet geometries; info.* (the helices' lengths too); the data channel's three parts;
//     the view keys;
//   - a curation run: the child <id>_curated (tag `curated`) holds exactly cvc::surface_curation's
//     curated surface of the mesh, beside the mesh, which is unchanged; info.* and status; the
//     data channel at <node>.curation.surface; its view key;
//   - a super_secondary run: the child <id>_segments (tag `segments`) holds exactly
//     cvc::super_secondary_structures' segments in one geometry; info.*, status and the data
//     channel's two parts;
//   - one request at a time: "pocket_tunnel secondary_structures" runs the second after the first;
//   - a stop before the first step ends it "stopped" and keeps the last result;
//   - a value that does not parse is reported in status and nothing runs; a bad prop is a realize
//     warning;
//   - a new mesh (smooth) clears them;
//   - two apps in one process, each with its own node ticked in turn: each finds its own mesh's
//     features, the same as cvc::pocket_tunnel alone (T6).
// Without Shewchuk's predicates the requests report the cores' error, and the rest is skipped.
// Without CVC_ENABLE_LIBIGL there is no mesh_lab: the test skips (rc 0). Plain main, non-zero on
// failure (NDEBUG is defined in Release, so no assert()).

#include "../../cvc/tests/temp_path.h"

#include <algorithm>
#include <array>
#include <boost/any.hpp>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/value.h>
#include <cvc/core/app.h>
#include <cvc/core/async_lane.h> // cvc::pump_exec_frame
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/geometry_file_io.h>
#include <cvc/geometry/pocket_tunnel.h>
#include <cvc/geometry/secondary_structures.h>
#include <cvc/geometry/super_secondary.h>
#include <cvc/geometry/super_secondary_intrinsics.h>
#include <cvc/geometry/surface_curation.h>
#include <cvc/geometry/tet_complex.h> // tet_complex_available
#include <cvc/geometry/tight_cocone.h>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/ariadne/extensions.h>
#include <cvc/gl/ariadne/scene_realize.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef CVC_REPO_DIR
#define CVC_REPO_DIR "."
#endif

using cvc::ariadne::Scene;
using cvc::ariadne::SceneNode;
using cvc::ariadne::Value;
using cvc::gl::GeometryNode;
using cvc::gl::SceneGraph;
using cvc::gl::ariadne::RealizedScene;

static int fails = 0;
static void chk(bool ok, const std::string &what) {
  std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok)
    ++fails;
}

namespace {

namespace fs = std::filesystem;

// A committed input's points (tools/volrover-goldens/inputs/<rel>); empty when not there.
std::vector<std::array<double, 3>> read_pts(const std::string &rel) {
  std::ifstream in(std::string(CVC_REPO_DIR) + "/tools/volrover-goldens/inputs/" + rel);
  std::vector<std::array<double, 3>> p;
  double x, y, z;
  while (in >> x >> y >> z)
    p.push_back({x, y, z});
  return p;
}

std::string val(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}
void put(cvc::app &app, const std::string &path, const std::string &v) {
  cvc::state::instance(app)(path).value(v);
}
double num(cvc::app &app, const std::string &path) {
  try {
    return cvc::state::instance(app)(path).value<double>();
  } catch (...) {
    return std::nan("");
  }
}
bool starts(const std::string &s, const std::string &prefix) {
  return s.compare(0, prefix.size(), prefix) == 0;
}

Value scalar(const std::string &s) {
  Value v;
  v.kind = Value::Kind::Scalar;
  v.scalar = s;
  return v;
}
// Props: each key a map of the given pairs.
Value props_with(
    const std::vector<std::pair<std::string, std::vector<std::pair<std::string, std::string>>>>
        &maps) {
  Value props;
  props.kind = Value::Kind::Map;
  for (const auto &m : maps) {
    Value v;
    v.kind = Value::Kind::Map;
    for (const auto &p : m.second)
      v.entries.emplace_back(p.first, scalar(p.second));
    props.entries.emplace_back(m.first, v);
  }
  return props;
}

bool same(const cvc::geometry &a, const cvc::geometry &b) {
  return a.const_points() == b.const_points() && a.const_lines() == b.const_lines() &&
         a.const_tris() == b.const_tris() && a.const_colors() == b.const_colors();
}
bool same(const GeometryNode *n, const cvc::geometry &b) {
  return n && n->getGeometry() && same(*n->getGeometry(), b);
}

Scene one_lab(const fs::path &dir, const std::string &file, Value props) {
  Scene scene;
  SceneNode m;
  m.id = "mesh";
  m.type = "mesh_lab";
  m.source_file = file;
  m.base_dir = dir.string();
  m.props = std::move(props);
  scene.nodes.push_back(m);
  return scene;
}

// One mesh_lab node reading `file` (relative to `dir`) on its own scene graph in `app`, ticked
// headless.
struct Lab {
  cvc::app &app;
  SceneGraph sg;
  std::vector<std::string> warnings;
  RealizedScene r;
  std::shared_ptr<GeometryNode> mesh, pockets, helices, sheets, curated, segments;
  std::string ops, pt, ss, cu; // <node>.mesh_ops, .pocket_tunnel, .secondary_structures, .curation

  Lab(cvc::app &a, const std::string &prefix, const fs::path &dir, const std::string &file,
      Value props = {})
      : app(a), sg(a, prefix), r(cvc::gl::ariadne::realize_scene(
                                   sg, one_lab(dir, file, std::move(props)), prefix, &warnings)) {
    for (const std::string &w : warnings)
      std::printf("     warning: %s\n", w.c_str());
    mesh = std::dynamic_pointer_cast<GeometryNode>(sg.getGraphics("mesh"));
    if (!mesh)
      return;
    pockets = std::dynamic_pointer_cast<GeometryNode>(mesh->findChildByName("mesh_pockets"));
    helices = std::dynamic_pointer_cast<GeometryNode>(mesh->findChildByName("mesh_helices"));
    sheets = std::dynamic_pointer_cast<GeometryNode>(mesh->findChildByName("mesh_beta_sheets"));
    curated = std::dynamic_pointer_cast<GeometryNode>(mesh->findChildByName("mesh_curated"));
    segments = std::dynamic_pointer_cast<GeometryNode>(mesh->findChildByName("mesh_segments"));
    ops = mesh->stateName("mesh_ops");
    pt = ops + ".pocket_tunnel";
    ss = ops + ".secondary_structures";
    cu = ops + ".curation";
  }
  std::string get(const std::string &key) const { return val(app, key); }
  void set(const std::string &key, const std::string &v) { put(app, key, v); }
  void ticks() {
    for (const auto &t : r.custom_ticks)
      t(nullptr);
  }
  void tick() {
    ticks();
    cvc::pump_exec_frame(app.exec_scheduler()); // the runs are sliced tasks on it
  }
  bool settling() const {
    for (const auto &p : r.pending_work)
      if (p && p())
        return true;
    return false;
  }
  // Tick until the node has nothing left to do; bounded at about two minutes.
  bool settle() {
    for (int i = 0; i < 12000; ++i) {
      tick();
      if (!settling())
        return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
  }
  // The geometry on the data channel at <node>.<request>.<part> (null when none).
  std::shared_ptr<const cvc::geometry> part(const std::string &request,
                                            const std::string &name) const {
    const boost::any a = cvc::state::instance(app)(mesh->stateName(request) + "." + name).data();
    if (const cvc::geometry *g = boost::any_cast<cvc::geometry>(&a))
      return std::make_shared<const cvc::geometry>(*g);
    return nullptr;
  }
};

const RealizedScene::TaggedNode *entry(const RealizedScene &r, const std::string &id) {
  for (const RealizedScene::TaggedNode &t : r.nodes)
    if (t.id == id)
      return &t;
  return nullptr;
}

int shown_count(const cvc::pocket_tunnels &r) {
  int n = 0;
  for (const cvc::pocket_feature &f : r.features)
    n += f.shown >= 0;
  return n;
}

} // namespace

int main() {
  cvc::app app;
  cvc::gl::ariadne::register_cvcgl_extensions(app);
  if (!cvc::gl::ariadne::has_scene_node_type(app, "mesh_lab")) {
    std::printf("SKIP: no mesh_lab node type (libcvc built without CVC_ENABLE_LIBIGL)\n");
    return 0;
  }
  const std::vector<std::array<double, 3>> tunnel_pts = read_pts("pockettunnel/tunnel.pts"),
                                           hs_pts = read_pts("secondary/helices_and_sheet.pts");
  if (tunnel_pts.empty() || hs_pts.empty()) {
    std::printf("SKIP: tools/volrover-goldens/inputs not found under %s\n", CVC_REPO_DIR);
    return 0;
  }
  const bool exact = cvc::tet_complex_available();
  std::error_code ec;
  const cvc_test::TempPath dir("cvcgl_mesh_features");
  fs::create_directories(dir, ec);
  if (exact) {
    // The meshes: Tight Cocone's surfaces through the points (mesh_lab draws triangles).
    cvc::write_geometry(app, cvc::tight_cocone(tunnel_pts).surface, (dir / "tunnel.off").string());
    cvc::write_geometry(app, cvc::tight_cocone(hs_pts).surface, (dir / "hs.off").string());
  } else {
    // Without the predicates there is no Tight Cocone: any closed mesh shows the error.
    cvc::geometry box;
    for (int i = 0; i < 8; ++i)
      box.points().push_back(
          cvc::geometry::point_t{{double(i & 1), double((i >> 1) & 1), double(i >> 2)}});
    for (const auto &t : std::vector<std::array<int, 3>>{{0, 2, 1},
                                                         {1, 2, 3},
                                                         {4, 5, 6},
                                                         {5, 7, 6},
                                                         {0, 1, 4},
                                                         {1, 5, 4},
                                                         {2, 6, 3},
                                                         {3, 6, 7},
                                                         {0, 4, 2},
                                                         {2, 4, 6},
                                                         {1, 3, 5},
                                                         {3, 7, 5}})
      box.tris().push_back({cvc::index_t(t[0]), cvc::index_t(t[1]), cvc::index_t(t[2])});
    cvc::write_geometry(app, box, (dir / "tunnel.off").string());
    cvc::write_geometry(app, box, (dir / "hs.off").string());
  }
  // What the nodes read, so the references are of the same points (the writer rounds).
  const cvc::geometry tunnel = cvc::read_geometry(app, (dir / "tunnel.off").string());
  const cvc::geometry hs = cvc::read_geometry(app, (dir / "hs.off").string());

  // ── realize ──────────────────────────────────────────────────────────────────────────────────
  std::printf("== realize: keys, children, tags ==\n");
  Lab lab(app, "mf", dir, "tunnel.off",
          props_with({{"pocket_tunnel", {{"pockets", "2"}, {"tunnels", "1"}}},
                      {"secondary_structures", {{"helix_count", "5"}}},
                      {"curation", {{"pockets", "0"}, {"tunnels", "0"}}}}));
  chk(lab.mesh && lab.pockets && lab.helices && lab.sheets && lab.curated,
      "mesh_lab realized its node and its pockets, helices, beta-sheets and curated children");
  if (!lab.mesh || !lab.pockets || !lab.helices || !lab.sheets || !lab.curated)
    return 1;
  chk(lab.warnings.empty(), "no realize warnings");
  const std::string &ops = lab.ops, &pt = lab.pt, &ss = lab.ss, &cu = lab.cu;
  chk(lab.get(pt + ".pockets") == "2" && lab.get(pt + ".tunnels") == "1" &&
          lab.get(ss + ".helix_count") == "5",
      "pocket_tunnel: and secondary_structures: seed their keys");
  chk(lab.get(ss + ".sheet_count") == "2" && num(app, ss + ".helix_max_width") == 3.0,
      "a field the prop leaves out is seeded with its default");
  chk(lab.get(cu + ".pockets") == "0" && lab.get(cu + ".tunnels") == "0" &&
          num(app, cu + ".merge_ratio") == 9999.0 && lab.get(cu + ".status") == "idle" &&
          lab.get(cu + ".info.filled") == "-" && lab.get(cu + ".view.show") == "1",
      "curation: seeds its keys, idle, info.* '-', view.show on");
  {
    cvc::state &phi = cvc::state::instance(app)(pt + ".cocone_phi");
    cvc::state &count = cvc::state::instance(app)(ss + ".helix_count");
    chk(phi.property("unit") == "rad" && !phi.property("doc").empty() &&
            count.property("default") == "20",
        "the parameter keys carry their properties (unit, doc, default)");
  }
  chk(lab.get(pt + ".busy") == "0" && lab.get(pt + ".status") == "idle" &&
          lab.get(pt + ".info.tunnels") == "-" && lab.get(ss + ".busy") == "0" &&
          lab.get(ss + ".status") == "idle" && lab.get(ss + ".info.helices") == "-",
      "idle at realize: busy 0, status idle, info.* '-'");
  chk(lab.get(pt + ".view.show") == "1" && lab.get(ss + ".view.helices") == "1" &&
          lab.get(ss + ".view.sheets") == "1",
      "the view keys are seeded on");
  lab.tick();
  chk(!lab.pockets->isVisible() && !lab.helices->isVisible() && !lab.sheets->isVisible() &&
          !lab.curated->isVisible(),
      "the children hide until a result is drawn");
  {
    const RealizedScene::TaggedNode *p = entry(lab.r, "mesh_pockets"),
                                    *h = entry(lab.r, "mesh_helices"),
                                    *b = entry(lab.r, "mesh_beta_sheets");
    const std::vector<std::string> pockets{"pockets"}, secondary{"secondary"};
    chk(p && p->tags == pockets && p->node.lock() == lab.pockets, "view tags: pockets");
    chk(h && h->tags == secondary && b && b->tags == secondary, "view tags: secondary");
    const RealizedScene::TaggedNode *c = entry(lab.r, "mesh_curated");
    const std::vector<std::string> curated{"curated"};
    chk(c && c->tags == curated && c->node.lock() == lab.curated, "view tags: curated");
  }

  // ── pocket_tunnel ────────────────────────────────────────────────────────────────────────────
  std::printf("== pocket_tunnel: a run ==\n");
  lab.set(ops + ".request", "pocket_tunnel");
  if (!exact) {
    chk(lab.settle(), "the request settles");
    chk(starts(lab.get(pt + ".status"), "error: ") && lab.get(pt + ".busy") == "0",
        "without Shewchuk's predicates the request reports the core's error: " +
            lab.get(pt + ".status"));
    std::printf("SKIP: the rest needs Shewchuk's predicates (CVC_WITH_SHEWCHUK)\n");
    return fails ? 1 : 0;
  }
  cvc::pocket_tunnel_params pp;
  pp.pockets = 2;
  pp.tunnels = 1;
  const cvc::pocket_tunnels expected = cvc::pocket_tunnel(tunnel, pp);
  lab.tick(); // takes the request and starts the task
  const bool busy = lab.get(pt + ".busy") == "1" && lab.get(ops + ".busy") == "1" &&
                    lab.get(pt + ".stoppable") == "1" && lab.settling();
  int last = -1, frames = 0;
  bool monotone = true;
  while (lab.get(pt + ".busy") == "1" && frames < 60000) {
    lab.tick();
    const int p = static_cast<int>(num(app, pt + ".progress"));
    monotone = monotone && p >= last;
    last = p;
    ++frames;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  chk(busy, "while it runs: busy, stoppable and mesh_ops.busy are 1, and the node is settling");
  chk(monotone, "its progress never falls");
  chk(lab.settle(), "the run settles");
  chk(lab.get(pt + ".busy") == "0" && lab.get(ops + ".busy") == "0" &&
          lab.get(pt + ".progress") == "100",
      "done: busy 0, progress 100");
  chk(!expected.features.empty() && expected.features[0].kind == cvc::pocket_kind::tunnel,
      "the ball's largest feature is a tunnel");
  chk(same(lab.pockets.get(), expected.surface) && expected.surface.num_tris() > 0,
      "the child holds pocket_tunnel's facets of the mesh's points, exactly");
  chk(lab.pockets->isVisible(), "the child shows them");
  chk(num(app, pt + ".info.points") == double(tunnel.const_points().size()) &&
          num(app, pt + ".info.tunnels") == expected.tunnels &&
          num(app, pt + ".info.pockets") == expected.pockets &&
          num(app, pt + ".info.voids") == expected.voids &&
          num(app, pt + ".info.shown") == shown_count(expected) &&
          num(app, pt + ".info.triangles") == double(expected.surface.num_tris()),
      "info.* count them");
  const std::string pt_done = "done: " + std::to_string(expected.tunnels) + " tunnels, " +
                              std::to_string(expected.pockets) + " pockets, " +
                              std::to_string(expected.voids) + " voids (" +
                              std::to_string(shown_count(expected)) + " shown) from " +
                              std::to_string(tunnel.const_points().size()) + " points";
  chk(starts(lab.get(pt + ".status"), pt_done), "status: '" + lab.get(pt + ".status") + "'");
  {
    const auto s = lab.part("pocket_tunnel", "surface");
    chk(s && same(*s, expected.surface),
        "the data channel holds them at <node>.pocket_tunnel.surface");
  }
  lab.set(pt + ".view.show", "0");
  lab.tick();
  chk(!lab.pockets->isVisible(), "view.show 0 hides them");
  lab.set(pt + ".view.show", "1");
  lab.tick();
  chk(lab.pockets->isVisible(), "view.show 1 shows them again");

  // ── curation ─────────────────────────────────────────────────────────────────────────────────
  std::printf("== curation: a run ==\n");
  {
    cvc::surface_curation_params cp;
    cp.pockets = 0;
    cp.tunnels = 0;
    const cvc::surface_curation_result want = cvc::surface_curation(tunnel, cp);
    const cvc::geometry before =
        lab.mesh->getGeometry() ? *lab.mesh->getGeometry() : cvc::geometry();
    lab.set(ops + ".request", "curation");
    lab.tick();
    chk(lab.get(cu + ".busy") == "1" && lab.get(ops + ".busy") == "1",
        "while it runs: busy and mesh_ops.busy are 1");
    chk(lab.settle(), "the run settles");
    chk(want.filled > 0 && want.surface.num_tris() > 0, "the reference fills the tunnel");
    chk(same(lab.curated.get(), want.surface) && lab.curated->isVisible(),
        "the child holds surface_curation's curated surface of the mesh, exactly, shown");
    chk(lab.mesh->getGeometry() && before.num_tris() > 0 && same(lab.mesh.get(), before),
        "the mesh itself is unchanged: the curated surface is a new one");
    int kept = 0;
    for (const cvc::curation_feature &f : want.features)
      kept += f.kept;
    chk(num(app, cu + ".info.points") == double(tunnel.const_points().size()) &&
            num(app, cu + ".info.tunnels") == want.tunnels &&
            num(app, cu + ".info.pockets") == want.pockets &&
            num(app, cu + ".info.voids") == want.voids &&
            num(app, cu + ".info.filled") == want.filled && num(app, cu + ".info.kept") == kept &&
            num(app, cu + ".info.triangles") == double(want.surface.num_tris()),
        "info.* count it");
    chk(starts(lab.get(cu + ".status"), "done: " + std::to_string(want.filled) + " of " +
                                            std::to_string(want.features.size()) +
                                            " features filled"),
        "status: '" + lab.get(cu + ".status") + "'");
    const auto s = lab.part("curation", "surface");
    chk(s && same(*s, want.surface), "the data channel holds it at <node>.curation.surface");
    lab.set(cu + ".view.show", "0");
    lab.tick();
    chk(!lab.curated->isVisible(), "view.show 0 hides it");
    lab.set(cu + ".view.show", "1");
    lab.tick();
  }

  // ── super_secondary ──────────────────────────────────────────────────────────────────────────
  std::printf("== super_secondary: a run ==\n");
  {
    const std::string sg = ops + ".super_secondary";
    chk(lab.segments != nullptr, "mesh_lab made the segments child");
    if (!lab.segments)
      return 1;
    const RealizedScene::TaggedNode *e = entry(lab.r, "mesh_segments");
    const std::vector<std::string> segment_tags{"segments"};
    chk(e && e->tags == segment_tags && !lab.segments->isVisible(),
        "view tags: segments, hidden until a result");
    const cvc::super_secondary_result want = cvc::super_secondary_structures(tunnel);
    lab.set(ops + ".request", "super_secondary");
    chk(lab.settle(), "the run settles");
    const cvc::geometry all = cvc::super_secondary_all(want.segments);
    chk(!want.segments.empty() && same(lab.segments.get(), all) && lab.segments->isVisible(),
        "the child holds super_secondary_structures' segments in one geometry, exactly, shown");
    chk(num(app, sg + ".info.segments") == double(want.features.size()) &&
            num(app, sg + ".info.shown") == double(want.segments.size()) &&
            num(app, sg + ".info.segmented_cells") == double(want.segmented_cells),
        "info.* count them");
    chk(starts(lab.get(sg + ".status"),
               "done: " + std::to_string(want.features.size()) + " segments"),
        "status: '" + lab.get(sg + ".status") + "'");
    const auto ps = lab.part("super_secondary", "segments"),
               pw = lab.part("super_secondary", "surface");
    chk(ps && same(*ps, all) && pw && same(*pw, want.surface),
        "the data channel holds the segments and the watertight surface");
  }

  // ── stop ─────────────────────────────────────────────────────────────────────────────────────
  std::printf("== stop ==\n");
  lab.set(ops + ".request", "pocket_tunnel");
  lab.ticks(); // started, not stepped: the scheduler is not pumped
  chk(lab.get(pt + ".busy") == "1", "a second run starts");
  lab.set(ops + ".request", "stop");
  lab.ticks();
  chk(lab.get(pt + ".status") == "stopping..." && lab.get(ops + ".request").empty(),
      "a stop is taken while it runs: status 'stopping...'");
  chk(lab.settle(), "the stopped run settles");
  chk(lab.get(pt + ".status") == "stopped" && lab.get(pt + ".busy") == "0",
      "it ends 'stopped', busy 0");
  chk(same(lab.pockets.get(), expected.surface) && lab.pockets->isVisible(),
      "a stop keeps the last features");

  // ── a bad value, a bad prop ──────────────────────────────────────────────────────────────────
  std::printf("== bad values ==\n");
  lab.set(pt + ".cocone_phi", "abc");
  lab.set(ops + ".request", "pocket_tunnel");
  chk(lab.settle(), "the request settles");
  chk(starts(lab.get(pt + ".status"), "error: ") &&
          lab.get(pt + ".status").find("cocone_phi") != std::string::npos &&
          lab.get(pt + ".busy") == "0",
      "a value that does not parse is reported, and nothing runs: " + lab.get(pt + ".status"));
  chk(same(lab.pockets.get(), expected.surface), "the last features stay");
  lab.set(pt + ".cocone_phi", "0.39269908169872414");
  {
    Lab bad(app, "mfb", dir, "tunnel.off",
            props_with({{"secondary_structures", {{"helix_count", "many"}}}}));
    bool warned = false;
    for (const std::string &w : bad.warnings)
      warned = warned || w.find("secondary_structures: ") != std::string::npos;
    chk(warned, "a bad secondary_structures: prop is a realize warning");
    chk(bad.get(bad.ss + ".helix_count") == "20", "... and the default stands for it");
  }

  // ── a new mesh clears the features ───────────────────────────────────────────────────────────
  std::printf("== a new mesh ==\n");
  lab.set(ops + ".request", "smooth");
  chk(lab.settle(), "smooth settles");
  chk(starts(lab.get(pt + ".status"), "cleared") && lab.get(pt + ".info.tunnels") == "-" &&
          !lab.pockets->isVisible() && !lab.part("pocket_tunnel", "surface"),
      "a new mesh clears the features: status '" + lab.get(pt + ".status") + "'");
  chk(starts(lab.get(cu + ".status"), "cleared") && lab.get(cu + ".info.filled") == "-" &&
          !lab.curated->isVisible() && !lab.part("curation", "surface"),
      "... and the curated surface: status '" + lab.get(cu + ".status") + "'");

  // ── secondary_structures, after a pocket_tunnel in one request ───────────────────────────────
  std::printf("== secondary_structures ==\n");
  Lab hl(app, "hs", dir, "hs.off");
  chk(hl.mesh && hl.helices && hl.sheets && hl.warnings.empty(), "a second node on the slab");
  if (!hl.mesh || !hl.helices || !hl.sheets)
    return 1;
  const cvc::secondary_structures want = cvc::find_secondary_structures(app, hs);
  hl.set(hl.ops + ".request", "pocket_tunnel secondary_structures");
  hl.tick();
  chk(hl.get(hl.pt + ".busy") == "1" && hl.get(hl.ss + ".busy") == "0" &&
          hl.get(hl.ops + ".request") == "secondary_structures",
      "one at a time: the second request waits in the key while the first runs");
  chk(hl.settle(), "both settle");
  chk(starts(hl.get(hl.pt + ".status"), "done: ") && starts(hl.get(hl.ss + ".status"), "done: "),
      "both ran: '" + hl.get(hl.pt + ".status") + "', '" + hl.get(hl.ss + ".status") + "'");
  chk(want.helices.size() == 3 && want.sheets.size() == 1,
      "the reference finds the three helices and the sheet (" +
          std::to_string(want.helices.size()) + ", " + std::to_string(want.sheets.size()) + ")");
  chk(same(hl.helices.get(), want.helix_geometry) && same(hl.sheets.get(), want.sheet_geometry),
      "the children hold find_secondary_structures' helices and sheets of the mesh, exactly");
  chk(hl.helices->isVisible() && hl.sheets->isVisible(), "the children show them");
  {
    std::string lengths;
    for (const cvc::secondary_helix &h : want.helices) {
      char buf[32];
      std::snprintf(buf, sizeof(buf), "%g", h.length);
      lengths += (lengths.empty() ? "" : " ") + std::string(buf);
    }
    chk(num(app, hl.ss + ".info.points") == double(hs.const_points().size()) &&
            num(app, hl.ss + ".info.helices") == double(want.helices.size()) &&
            num(app, hl.ss + ".info.sheets") == double(want.sheets.size()) &&
            num(app, hl.ss + ".info.helix_candidates") == want.helix_candidates &&
            num(app, hl.ss + ".info.sheet_candidates") == want.sheet_candidates &&
            hl.get(hl.ss + ".info.helix_lengths") == lengths,
        "info.* count them, with the helices' lengths: " + hl.get(hl.ss + ".info.helix_lengths"));
  }
  const std::string ss_done = "done: " + std::to_string(want.helices.size()) + " helices, " +
                              std::to_string(want.sheets.size()) + " sheets from " +
                              std::to_string(hs.const_points().size()) + " points";
  chk(starts(hl.get(hl.ss + ".status"), ss_done), "status: '" + hl.get(hl.ss + ".status") + "'");
  {
    const auto h = hl.part("secondary_structures", "helices"),
               s = hl.part("secondary_structures", "sheets"),
               k = hl.part("secondary_structures", "skeleton");
    chk(h && s && k && same(*h, want.helix_geometry) && same(*s, want.sheet_geometry) &&
            same(*k, want.skeleton_geometry),
        "the data channel holds the helices, sheets and skeleton");
  }
  hl.set(hl.ss + ".view.sheets", "0");
  hl.tick();
  chk(hl.helices->isVisible() && !hl.sheets->isVisible(), "view.sheets 0 hides the sheets");
  hl.set(hl.ss + ".view.sheets", "1");
  hl.set(hl.ss + ".view.helices", "0");
  hl.tick();
  chk(!hl.helices->isVisible() && hl.sheets->isVisible(), "view.helices 0 hides the helices");
  hl.set(hl.ss + ".view.helices", "1");
  // A parameter written while it runs applies to the next run, and the status says so.
  hl.set(hl.ops + ".request", "secondary_structures");
  hl.tick();
  hl.set(hl.ss + ".helix_count", "1");
  chk(hl.settle(), "a run with a parameter changed under it settles");
  chk(hl.get(hl.ss + ".status").find("the parameters changed while it ran") != std::string::npos,
      "status: '" + hl.get(hl.ss + ".status") + "'");

  // ── two apps ─────────────────────────────────────────────────────────────────────────────────
  std::printf("== two apps ==\n");
  {
    cvc::app one, two;
    cvc::gl::ariadne::register_cvcgl_extensions(one);
    cvc::gl::ariadne::register_cvcgl_extensions(two);
    Lab a(one, "one", dir, "tunnel.off"), b(two, "two", dir, "hs.off");
    chk(a.mesh && b.mesh, "a node in each app");
    if (!a.mesh || !b.mesh)
      return 1;
    a.set(a.ops + ".request", "pocket_tunnel");
    b.set(b.ops + ".request", "pocket_tunnel");
    bool settled = false;
    for (int i = 0; i < 12000 && !settled; ++i) {
      a.tick();
      b.tick();
      settled = !a.settling() && !b.settling();
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    chk(settled, "both settle");
    chk(same(a.pockets.get(), cvc::pocket_tunnel(tunnel).surface) &&
            same(b.pockets.get(), cvc::pocket_tunnel(hs).surface),
        "each app's node finds its own mesh's features, as pocket_tunnel alone does");
    chk(val(one, b.pt + ".status").empty(), "the other app's keys are not in this app's tree");
  }

  std::printf("%s (%d failed)\n", fails ? "FAILED" : "PASSED", fails);
  return fails ? 1 : 0;
}
