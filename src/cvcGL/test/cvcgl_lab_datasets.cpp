/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// mesh_lab's and fe_lab's dataset source (mesh_nodes.h; docs/roadmap/DATA_FROM_STATE_TREE.md):
// source: { data: <name> }, { state: <key> } or { node: <id>, key }, followed on the state tree.
// Headless: the nodes' ticks are called directly and the app's scheduler pumped after them, and the
// test plays the app, writing the datasets' keys. Checked:
//   mesh_lab
//   - before its dataset is there the node realizes with no warning, draws nothing, says what it
//     waits for, has nothing pending, and a request waits with it (a stop drops it);
//   - once it is there the node takes the very geometry the app holds (no copy), publishes it at
//     <node>.mesh, and then runs the request that waited; the dataset stays as it was;
//   - the same mesh written again changes nothing (a smoothed mesh stays); another replaces it and
//     clears what was made from the last;
//   - source.up and Load place it, in a copy; source.file reads a file in its place, and emptying
//     source.file goes back to the dataset;
//   - a payload that is no mesh, and the node's own <node>.mesh, are errors in status, and the node
//     keeps what it had; points alone are taken, and a mesh operation on them says why it cannot;
//   fe_lab
//   - the same wait; its isovalue starts at the middle of the volume's range, and moves there again
//     for a volume that never reaches it; auto_mesh meshes each volume as it comes; the mesh is at
//     <node>.elements and .boundary, counted by fe.mesh_rev; a second lab takes the boundary by
//     source: { node, key }; a panel's sliders seeding the isovalues with 0 first change nothing,
//     a bound the document gives stays, and a node realized again forgets the last mesh taken;
//   - a sandboxed document's labs follow keys in its own scope only, whatever source.state says;
//   and two apps in one process, each with its own nodes and datasets ticked in turn, each keep to
//   their own; so do their documents' programs, which have the verbs the nodes' results go to
//   (skeleton.compute, tiler.tile, contours.info), and an app that registered nothing has none.
// The meshing needs CVC_ENABLE_MESHER: without it those checks are skipped. Without
// CVC_ENABLE_LIBIGL there are no lab nodes: the test skips (rc 0). Plain main, non-zero on failure
// (NDEBUG is defined in Release, so no assert()).

#include "../../cvc/tests/temp_path.h"

#include <algorithm>
#include <boost/any.hpp>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/ariadne.h> // run_init
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/value.h>
#include <cvc/core/app.h>
#include <cvc/core/async_lane.h> // cvc::pump_exec_frame
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/geometry_file_io.h>
#include <cvc/geometry/mesh_ops.h>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/ariadne/extensions.h>
#include <cvc/gl/ariadne/scene_realize.h>
#include <cvc/state/state.h>
#include <cvc/volume/volume.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using cvc::ariadne::Scene;
using cvc::ariadne::SceneNode;
using cvc::ariadne::Value;
using cvc::gl::GeometryNode;
using cvc::gl::SceneGraph;
using cvc::gl::ariadne::RealizedScene;
using mesh_ptr = std::shared_ptr<const cvc::geometry>;
using volume_ptr = std::shared_ptr<const cvc::volume>;

static int fails = 0;
static void chk(bool ok, const std::string &what) {
  std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok)
    ++fails;
}

namespace {

namespace fs = std::filesystem;
constexpr double kPi = 3.14159265358979323846;

// A closed lat-long torus about z (core radius R, tube radius r), with a normal per vertex.
mesh_ptr torus(int nu, int nv, double R, double r) {
  auto m = std::make_shared<cvc::geometry>();
  for (int i = 0; i < nu; ++i)
    for (int k = 0; k < nv; ++k) {
      const double u = 2 * kPi * i / nu, v = 2 * kPi * k / nv;
      m->points().push_back({(R + r * std::cos(v)) * std::cos(u),
                             (R + r * std::cos(v)) * std::sin(u), r * std::sin(v)});
      m->normals().push_back({std::cos(v) * std::cos(u), std::cos(v) * std::sin(u), std::sin(v)});
    }
  const auto at = [&](int i, int k) { return static_cast<cvc::index_t>((i % nu) * nv + (k % nv)); };
  for (int i = 0; i < nu; ++i)
    for (int k = 0; k < nv; ++k) {
      m->tris().push_back({at(i, k), at(i + 1, k), at(i + 1, k + 1)});
      m->tris().push_back({at(i, k), at(i + 1, k + 1), at(i, k + 1)});
    }
  return m;
}

// A density that falls from `peak` at the centre of a 17^3 box of side 16 to `peak` - 8 sqrt(3) at
// its corners: {v >= peak - r} is the ball of radius r.
volume_ptr ball(cvc::app &app, double peak) {
  constexpr unsigned n = 17;
  auto v = std::make_shared<cvc::volume>(app, cvc::dimension(n, n, n), cvc::Float,
                                         cvc::bounding_box(-8, -8, -8, 8, 8, 8));
  for (unsigned k = 0; k < n; ++k)
    for (unsigned j = 0; j < n; ++j)
      for (unsigned i = 0; i < n; ++i)
        (*v)(i, j, k,
             peak - std::sqrt(std::pow(i - 8.0, 2) + std::pow(j - 8.0, 2) + std::pow(k - 8.0, 2)));
  return v;
}

Value map_of(const std::vector<std::pair<std::string, std::string>> &pairs) {
  Value m;
  m.kind = Value::Kind::Map;
  for (const auto &p : pairs) {
    Value v;
    v.kind = Value::Kind::Scalar;
    v.scalar = p.second;
    m.entries.emplace_back(p.first, v);
  }
  return m;
}
// Props holding source: { <pairs> } (a state or node source stays in the props).
Value source_props(const std::vector<std::pair<std::string, std::string>> &pairs) {
  Value props;
  props.kind = Value::Kind::Map;
  props.entries.emplace_back("source", map_of(pairs));
  return props;
}

SceneNode lab_node(const std::string &id, const std::string &type, const fs::path &dir) {
  SceneNode n;
  n.id = id;
  n.type = type;
  n.base_dir = dir.string();
  return n;
}

// A realized scene in `app` under `prefix`, ticked headless, and the app's side of its datasets.
struct Doc {
  cvc::app &app;
  std::string prefix;
  SceneGraph sg;
  std::vector<std::string> warnings;
  RealizedScene r;

  Doc(cvc::app &a, const std::string &p, const Scene &scene)
      : app(a), prefix(p), sg(a, p), r(cvc::gl::ariadne::realize_scene(sg, scene, p, &warnings)) {
    for (const std::string &w : warnings)
      std::printf("     warning: %s\n", w.c_str());
  }
  std::shared_ptr<GeometryNode> node(const std::string &id) {
    return std::dynamic_pointer_cast<GeometryNode>(sg.getGraphics(id));
  }
  std::string path(const std::string &id, const std::string &key) {
    return node(id)->stateName(key);
  }
  std::string get(const std::string &id, const std::string &key) {
    return cvc::state::instance(app)(path(id, key)).value();
  }
  double num(const std::string &id, const std::string &key) {
    try {
      return std::stod(get(id, key));
    } catch (...) {
      return std::nan("");
    }
  }
  void set(const std::string &id, const std::string &key, const std::string &v) {
    cvc::state::instance(app)(path(id, key)).value(v);
  }
  // The dataset's key in the document's scope, as data-put writes it.
  void put(const std::string &key, const boost::any &d) {
    cvc::state::instance(app)(prefix + "." + key).data(d);
  }
  mesh_ptr mesh_at(const std::string &id, const std::string &key) {
    const boost::any d = cvc::state::instance(app)(path(id, key)).data();
    const mesh_ptr *m = boost::any_cast<mesh_ptr>(&d);
    return m ? *m : nullptr;
  }
  void tick() {
    for (const auto &t : r.custom_ticks)
      t(nullptr);
    cvc::pump_exec_frame(app.exec_scheduler());
  }
  void ticks(int n) {
    for (int i = 0; i < n; ++i) {
      tick();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
  }
  bool settling() const {
    for (const auto &p : r.pending_work)
      if (p && p())
        return true;
    return false;
  }
  // Tick until `done`, bounded at about a minute.
  bool until(const std::function<bool()> &done) {
    for (int i = 0; i < 12000; ++i) {
      tick();
      if (done())
        return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  }
};

bool has(const std::string &s, const std::string &part) {
  return s.find(part) != std::string::npos;
}

Scene mesh_scene(const fs::path &dir) {
  Scene s;
  SceneNode m = lab_node("mesh", "mesh_lab", dir);
  m.source_data = "surface"; // source: { data: surface }
  s.nodes.push_back(m);
  return s;
}

Scene fe_scene(const fs::path &dir) {
  Scene s;
  SceneNode d = lab_node("domain", "fe_lab", dir);
  d.source_data = "volume"; // source: { data: volume }, auto_mesh: true
  d.props = map_of({{"auto_mesh", "true"}});
  s.nodes.push_back(d);
  SceneNode b = lab_node("skin", "mesh_lab", dir); // the mesh's boundary, from the other lab
  b.props = source_props({{"node", "domain"}, {"key", "boundary"}});
  s.nodes.push_back(b);
  return s;
}

std::size_t verts(const mesh_ptr &m) { return m ? m->const_points().size() : 0; }

void mesh_lab_follows(cvc::app &app, const fs::path &dir) {
  std::printf("== mesh_lab: before its dataset ==\n");
  const mesh_ptr a = torus(24, 12, 4.0, 1.0), b = torus(30, 10, 3.0, 0.8);
  cvc::write_geometry(app, *torus(12, 8, 2.0, 0.5), (dir / "small.off").string());
  Doc d(app, "ld.mesh", mesh_scene(dir));
  chk(d.warnings.empty() && d.node("mesh"), "it realizes, with no warning");
  if (!d.node("mesh"))
    return;
  chk(d.get("mesh", "mesh_ops.source.state") == "data.surface.geometry" &&
          d.get("mesh", "mesh_ops.source.file").empty(),
      "source: { data: surface } seeds source.state data.surface.geometry");
  d.ticks(3);
  chk(d.get("mesh", "mesh_ops.status") == "waiting for a mesh at data.surface.geometry",
      "status: " + d.get("mesh", "mesh_ops.status"));
  chk(d.num("mesh", "mesh_ops.stats.vertices") == 0 && !d.mesh_at("mesh", "mesh") && !d.settling(),
      "no mesh, none published, nothing pending");
  d.set("mesh", "mesh_ops.request", "smooth");
  d.ticks(3);
  chk(d.get("mesh", "mesh_ops.request") == "smooth", "a request waits with it");
  d.set("mesh", "mesh_ops.request", "stop");
  d.ticks(3);
  chk(d.get("mesh", "mesh_ops.request").empty(), "a stop drops what waits");

  std::printf("== mesh_lab: its dataset there ==\n");
  d.set("mesh", "mesh_ops.request", "smooth");
  d.put("data.surface.geometry", a);
  chk(d.settling(), "a dataset to take is pending work");
  bool took = false; // the very geometry, shown before the smooth that waited replaces it
  chk(d.until([&] {
    took = took || d.mesh_at("mesh", "mesh") == a;
    return has(d.get("mesh", "mesh_ops.status"), "smoothed");
  }),
      "the request that waited ran: " + d.get("mesh", "mesh_ops.status"));
  chk(took, "the node took the very geometry the app holds, and published it at <node>.mesh");
  const mesh_ptr smoothed = d.mesh_at("mesh", "mesh");
  chk(smoothed && smoothed != a && verts(smoothed) == verts(a) &&
          smoothed->const_points() != a->const_points(),
      "the smoothed mesh is the node's own: the dataset's points are as they were");
  chk(d.node("mesh")->getGeometry() && d.node("mesh")->getGeometry()->num_points() == verts(a),
      "the node draws it");

  d.put("data.surface.geometry", a);
  d.ticks(5);
  chk(d.mesh_at("mesh", "mesh") == smoothed, "the same mesh written again changes nothing");
  d.set("mesh", "mesh_ops.request", "load");
  chk(d.until([&] { return d.mesh_at("mesh", "mesh") == a; }), "Load goes back to the dataset's");
  d.put("data.surface.geometry", b);
  chk(d.until([&] { return d.mesh_at("mesh", "mesh") == b; }), "another mesh there replaces it");
  chk(d.until([&] { return !d.settling(); }) &&
          has(d.get("mesh", "mesh_ops.status"), "loaded data.surface.geometry: 300 vertices"),
      "status: " + d.get("mesh", "mesh_ops.status"));

  std::printf("== mesh_lab: placed, a file in its place ==\n");
  d.set("mesh", "mesh_ops.source.up", "y");
  d.set("mesh", "mesh_ops.request", "load");
  chk(d.until([&] {
    const mesh_ptr m = d.mesh_at("mesh", "mesh");
    return m && m != b && verts(m) == verts(b);
  }),
      "source.up and Load place it, in a copy");
  {
    const mesh_ptr m = d.mesh_at("mesh", "mesh");
    double z = 0.0;
    for (const auto &p : m->const_points())
      z = std::max(z, p[2]);
    chk(std::fabs(z - 3.8) < 0.05, "turned y to z: it stands " + std::to_string(z) + " up (3.8)");
  }
  d.set("mesh", "mesh_ops.source.up", "z");
  d.set("mesh", "mesh_ops.source.file", "small.off");
  d.set("mesh", "mesh_ops.request", "load");
  chk(d.until([&] { return verts(d.mesh_at("mesh", "mesh")) == 96; }),
      "source.file reads a file in its place: " + d.get("mesh", "mesh_ops.status"));
  d.put("data.surface.geometry", a);
  d.ticks(5);
  chk(verts(d.mesh_at("mesh", "mesh")) == 96, "the dataset is not followed while a file is named");
  d.set("mesh", "mesh_ops.source.file", "");
  chk(d.until([&] { return d.mesh_at("mesh", "mesh") == a; }),
      "emptying source.file goes back to the dataset, as it is now");

  std::printf("== mesh_lab: what it cannot take ==\n");
  d.put("data.surface.geometry", std::string("text"));
  d.ticks(5);
  chk(d.get("mesh", "mesh_ops.status") == "error: data.surface.geometry holds no mesh" &&
          d.mesh_at("mesh", "mesh") == a && !d.settling(),
      "no mesh there: " + d.get("mesh", "mesh_ops.status") + ", and it keeps the last");
  d.set("mesh", "mesh_ops.source.state", "/" + d.path("mesh", "mesh"));
  d.ticks(5);
  chk(has(d.get("mesh", "mesh_ops.status"), "this node's own result") &&
          d.mesh_at("mesh", "mesh") == a,
      "its own mesh: " + d.get("mesh", "mesh_ops.status"));
  auto cloud = std::make_shared<cvc::geometry>();
  cloud->points() = a->const_points();
  d.put("work.cloud", mesh_ptr(cloud));
  d.set("mesh", "mesh_ops.source.state", "work.cloud");
  chk(d.until([&] { return d.mesh_at("mesh", "mesh") == cloud; }),
      "another key, a program's: points alone are taken (the skeleton reads only points)");
  d.set("mesh", "mesh_ops.request", "smooth");
  chk(d.until([&] { return has(d.get("mesh", "mesh_ops.status"), "error"); }) &&
          has(d.get("mesh", "mesh_ops.status"), "has no triangles"),
      "a mesh operation on them: " + d.get("mesh", "mesh_ops.status"));
  d.put("work.cloud", boost::any());
  d.ticks(5);
  chk(d.mesh_at("mesh", "mesh") == cloud, "the key emptied: the node keeps what it has");
}

void fe_lab_follows(cvc::app &app, const fs::path &dir) {
  std::printf("== fe_lab: its volume from a dataset ==\n");
  const volume_ptr v1 = ball(app, 10.0), v2 = ball(app, 110.0);
  Doc d(app, "ld.fe", fe_scene(dir));
  chk(d.warnings.empty() && d.node("domain") && d.node("skin"), "both labs realize, no warning");
  if (!d.node("domain") || !d.node("skin"))
    return;
  d.ticks(3);
  chk(d.get("domain", "fe.status") == "waiting for a volume at data.volume.volume" &&
          d.get("domain", "fe.mesh.isovalue").empty() && d.get("domain", "fe.request") == "mesh",
      "status: " + d.get("domain", "fe.status") + "; auto_mesh's request waits");
#ifndef CVC_ENABLE_MESHER
  std::printf("SKIP: the meshing needs CVC_ENABLE_MESHER\n");
  (void)v1;
  (void)v2;
#else
  // A panel's sliders are drawn before the volume comes: their first frame seeds the keys.
  d.set("domain", "fe.mesh.isovalue", "0");
  d.set("domain", "fe.mesh.isovalue2", "0");
  d.put("data.volume.volume", v1);
  chk(d.until([&] { return d.num("domain", "fe.mesh_rev") == 1; }),
      "the volume comes and is meshed: " + d.get("domain", "fe.status"));
  chk(d.num("domain", "fe.mesh.isovalue2") != 0.0,
      "the second bound is its default: " + d.get("domain", "fe.mesh.isovalue2"));
  const double mid1 = 0.5 * (v1->min() + v1->max());
  chk(std::fabs(d.num("domain", "fe.mesh.isovalue") - mid1) < 1e-4,
      "with no isovalue given it is the middle of the range: " +
          d.get("domain", "fe.mesh.isovalue"));
  const mesh_ptr el = d.mesh_at("domain", "elements"), skin = d.mesh_at("domain", "boundary");
  chk(el && !el->const_tets().empty() && skin && !skin->const_tris().empty() &&
          d.num("domain", "fe.stats.tets") == double(el->const_tets().size()),
      "<node>.elements holds the tetrahedra and .boundary their surface");
  chk(skin && d.until([&] { return d.mesh_at("skin", "mesh") == skin; }),
      "a mesh_lab with source: { node: domain, key: boundary } takes that surface");
  d.put("data.volume.volume", v1);
  d.ticks(5);
  chk(d.num("domain", "fe.mesh_rev") == 1 && d.mesh_at("domain", "elements") == el,
      "the same volume written again meshes nothing");
  d.put("data.volume.volume", v2);
  chk(d.until([&] { return d.num("domain", "fe.mesh_rev") == 2; }),
      "another volume there is meshed in its turn: " + d.get("domain", "fe.status"));
  const double mid2 = 0.5 * (v2->min() + v2->max());
  chk(std::fabs(d.num("domain", "fe.mesh.isovalue") - mid2) < 1e-3,
      "an isovalue it never reaches moves to the middle of its range: " +
          d.get("domain", "fe.mesh.isovalue"));
  chk(d.until([&] {
    const mesh_ptr s = d.mesh_at("domain", "boundary");
    return s && s != skin && d.mesh_at("skin", "mesh") == s;
  }),
      "and the second lab follows the new surface");
  d.put("data.volume.volume", std::string("text"));
  d.ticks(5);
  chk(d.get("domain", "fe.status") == "error: data.volume.volume holds no volume" &&
          d.num("domain", "fe.mesh_rev") == 2,
      "no volume there: " + d.get("domain", "fe.status"));
#endif
}

// An interval whose document gives one bound, a panel's seeds, and a node realized again.
void fe_lab_bounds(cvc::app &app, const fs::path &dir) {
  std::printf("== fe_lab: an interval's bounds, and a reload ==\n");
  Scene s;
  SceneNode n = lab_node("shell", "fe_lab", dir);
  n.source_data = "volume";
  n.props = map_of({{"region", "interval"}, {"isovalue2", "7"}});
  s.nodes.push_back(n);
  const volume_ptr v = ball(app, 10.0);
  {
    Doc d(app, "ld.ivl", s);
    d.ticks(2);
    d.set("shell", "fe.mesh.isovalue", "0"); // a slider's first frame
    d.put("data.volume.volume", v);
    chk(d.until([&] { return d.num("shell", "fe.mesh.isovalue") != 0.0; }) &&
            std::fabs(d.num("shell", "fe.mesh.isovalue") - 0.5 * (v->min() + v->max())) < 1e-4,
        "the bound not given goes to the middle: " + d.get("shell", "fe.mesh.isovalue"));
    chk(d.num("shell", "fe.mesh.isovalue2") == 7.0,
        "the one the document gives stays: " + d.get("shell", "fe.mesh.isovalue2"));
    d.set("shell", "fe.stored", "1"); // as fe-controls-step leaves it
    d.put("data.volume.volume", boost::any());
  }
  Doc again(app, "ld.ivl", s);
  chk(again.num("shell", "fe.mesh_rev") == 0 && again.get("shell", "fe.stored").empty(),
      "realized again, its count starts again and the mark of the last mesh taken goes");
}

void sandboxed_labs(cvc::app &app, const fs::path &dir) {
  std::printf("== a sandboxed document's labs ==\n");
  const mesh_ptr a = torus(24, 12, 4.0, 1.0), other = torus(30, 10, 3.0, 0.8);
  const auto who = std::make_shared<cvc::ariadne::ScopePrincipal>();
  who->principal = "file:" + dir.generic_string();
  Scene s = fe_scene(dir);
  s.nodes.push_back(mesh_scene(dir).nodes.front());
  for (SceneNode &n : s.nodes)
    n.sandbox = who;
  Doc d(app, "ld.box", s);
  cvc::state::instance(app)("ld.boxes.data.x.geometry").data(boost::any(other));
  d.put("data.surface.geometry", a);
  chk(d.until([&] { return d.mesh_at("mesh", "mesh") == a; }), "its own dataset is taken");
  for (const char *key : {"/ld.boxes.data.x.geometry", "/ld.box"}) {
    d.set("mesh", "mesh_ops.source.state", key);
    d.ticks(5);
    chk(has(d.get("mesh", "mesh_ops.status"), "may not read") && d.mesh_at("mesh", "mesh") == a,
        std::string(key) + " is refused: " + d.get("mesh", "mesh_ops.status"));
  }
  d.set("domain", "fe.source.state", "/ld.boxes.data.x.geometry");
  d.ticks(5);
  chk(has(d.get("domain", "fe.status"), "may not read"), "an fe_lab's too");
  d.set("mesh", "mesh_ops.source.state", "/ld.box.data.surface.geometry");
  d.put("data.surface.geometry", other);
  chk(d.until([&] { return d.mesh_at("mesh", "mesh") == other; }),
      "a key from the root that is its own is taken (source: { node } names one)");
}

void two_apps(const fs::path &dir) {
  std::printf("== two apps, ticked in turn ==\n");
  cvc::app one, two;
  cvc::gl::ariadne::register_cvcgl_extensions(one);
  cvc::gl::ariadne::register_cvcgl_extensions(two);
  Doc d1(one, "ld.two", mesh_scene(dir)), d2(two, "ld.two", mesh_scene(dir));
  const mesh_ptr a = torus(24, 12, 4.0, 1.0), b = torus(30, 10, 3.0, 0.8);
  d1.put("data.surface.geometry", a);
  for (int i = 0; i < 2000 && d1.mesh_at("mesh", "mesh") != a; ++i) {
    d1.tick();
    d2.tick();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  chk(d1.mesh_at("mesh", "mesh") == a && !d2.mesh_at("mesh", "mesh") &&
          has(d2.get("mesh", "mesh_ops.status"), "waiting for a mesh"),
      "the first app's node took its dataset, and the second's still waits for its own");
  d2.put("data.surface.geometry", b);
  for (int i = 0; i < 2000 && d2.mesh_at("mesh", "mesh") != b; ++i) {
    d1.tick();
    d2.tick();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  chk(d1.mesh_at("mesh", "mesh") == a && d2.mesh_at("mesh", "mesh") == b,
      "each holds its own app's mesh");
}

// What `program` leaves at `r` in `app`, or how it failed.
std::string ran(cvc::app &app, const std::string &program) {
  std::vector<std::string> errors;
  if (!cvc::ariadne::run_init(app, "", "(state-set \"r\" (str " + program + "))", &errors))
    return "failed: " + (errors.empty() ? std::string("no error said") : errors.front());
  return cvc::state::instance(app)("r").value();
}

void port_verbs() {
  std::printf("== the ports' verbs, in the apps that registered them ==\n");
  cvc::app one, two, none;
  cvc::gl::ariadne::register_cvcgl_extensions(one);
  cvc::gl::ariadne::register_cvcgl_extensions(two);
  for (const char *verb : {"skeleton.compute", "tiler.tile"}) {
    const std::string p =
        std::string("(length (collections.dict-keys (params.defaults \"") + verb + "\")))";
    chk(!has(ran(one, p), "failed") && ran(one, p) != "0" && ran(two, p) == ran(one, p),
        std::string(verb) + "'s parameters in both apps: " + ran(one, p));
    chk(has(ran(none, p), "failed"),
        std::string(verb) + " is not in an app that registered nothing");
  }
  cvc::state::instance(one)("surface").data(boost::any(torus(24, 12, 4.0, 1.0)));
  const std::string run = "(get-attr (skeleton.compute \"surface\") \"warnings\")";
  const std::string first = ran(one, run), second = ran(two, run);
  chk(!has(first, "failed"), "a program of the first app skeletonizes its surface: " + first);
  chk(has(second, "failed"), "and the second app's finds none of its own: " + second);
  const std::string info = ran(one, "(contours.info \"surface\")");
  chk(has(info, "contours.info"), "contours.info answers, and takes no geometry: " + info);
}

} // namespace

int main() {
  port_verbs();
  cvc::app app;
  cvc::gl::ariadne::register_cvcgl_extensions(app);
  if (!cvc::gl::ariadne::has_scene_node_type(app, "mesh_lab")) {
    std::printf("SKIP: no mesh_lab node type (libcvc built without CVC_ENABLE_LIBIGL)\n");
    return fails ? 1 : 0;
  }
  std::error_code ec;
  const cvc_test::TempPath dir("cvcgl_lab_datasets");
  fs::create_directories(dir, ec);
  mesh_lab_follows(app, dir);
  fe_lab_follows(app, dir);
  fe_lab_bounds(app, dir);
  sandboxed_labs(app, dir);
  two_apps(dir);
  std::printf("%s (%d failure%s)\n", fails ? "FAILED" : "OK", fails, fails == 1 ? "" : "s");
  return fails ? 1 : 0;
}
