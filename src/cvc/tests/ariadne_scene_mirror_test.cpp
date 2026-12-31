/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The scene mirror (scene_mirror.h) and the adapter that keeps it (mirror_scene_adapter.h): a
// document's scene as a neutral node tree, in core, for a renderer with no cvcGL.

#include "temp_path.h"

#include <array>
#include <cmath>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/bind.h>
#include <cvc/ariadne/mirror_scene_adapter.h>
#include <cvc/ariadne/scene_mirror.h>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <string>
#include <vector>

namespace ca = cvc::ariadne;
namespace fs = std::filesystem;

namespace {

fs::path write_doc(const std::string &name, const std::string &text) {
  const fs::path dir = cvc_test::process_temp_path("ariadne_scene_mirror_test");
  fs::create_directories(dir);
  const fs::path p = dir / (name + ".ari");
  std::ofstream(p) << text;
  return p;
}

fs::path example(const std::string &name) {
  return fs::path(CVC_EXAMPLES_DIR) / "ariadne" / "documents" / name;
}

// What a renderer would hear: every change, by kind.
struct recorder : ca::SceneMirror::visitor {
  std::vector<std::string> order; // "+name" added, "~name" changed, "-name" removed
  int stages = 0, cameras = 0;
  void stage(const ca::Scene &) override { ++stages; }
  void removed(ca::mirror_id, const std::string &name) override { order.push_back("-" + name); }
  void changed(const ca::mirror_node &n, std::uint32_t what) override {
    order.push_back(((what & ca::mirror_dirty::added) ? "+" : "~") + n.name);
  }
  void camera(const ca::mirror_camera &) override { ++cameras; }
};

double tx(const std::array<double, 16> &m) { return m[3]; }
double ty(const std::array<double, 16> &m) { return m[7]; }
double tz(const std::array<double, 16> &m) { return m[11]; }

} // namespace

// ---- the tree ------------------------------------------------------------------------------

TEST(SceneMirror, DrainsAddsParentsFirstThenNothing) {
  ca::SceneMirror m;
  const ca::mirror_id a = m.add(0, "a", ca::mirror_kind::group);
  const ca::mirror_id b = m.add(a, "b", ca::mirror_kind::mesh);
  m.add(b, "c", ca::mirror_kind::points);
  m.add(0, "d", ca::mirror_kind::lines);
  recorder r;
  m.drain(r);
  EXPECT_EQ(r.order, (std::vector<std::string>{"+a", "+b", "+c", "+d"}));
  recorder again;
  m.drain(again);
  EXPECT_TRUE(again.order.empty());
  EXPECT_EQ(m.find("c"), m.node(b)->children.front());
  EXPECT_EQ(m.count().nodes, 4u);
}

TEST(SceneMirror, MarksOnlyWhatChanged) {
  ca::SceneMirror m;
  const ca::mirror_id a = m.add(0, "a", ca::mirror_kind::group);
  recorder r;
  m.drain(r);
  m.set_visible(a, true); // already shown: nothing
  m.set_local(a, ca::mirror_identity());
  recorder none;
  m.drain(none);
  EXPECT_TRUE(none.order.empty());
  m.set_visible(a, false);
  struct bits : ca::SceneMirror::visitor {
    std::uint32_t what = 0;
    void changed(const ca::mirror_node &, std::uint32_t w) override { what |= w; }
  } seen;
  m.drain(seen);
  EXPECT_EQ(seen.what, static_cast<std::uint32_t>(ca::mirror_dirty::visible));
}

TEST(SceneMirror, RemovesASubtreeChildrenFirst) {
  ca::SceneMirror m;
  const ca::mirror_id a = m.add(0, "a", ca::mirror_kind::group);
  const ca::mirror_id b = m.add(a, "b", ca::mirror_kind::group);
  m.add(b, "c", ca::mirror_kind::mesh);
  recorder r;
  m.drain(r);
  m.remove(a);
  recorder gone;
  m.drain(gone);
  EXPECT_EQ(gone.order, (std::vector<std::string>{"-c", "-b", "-a"}));
  EXPECT_EQ(m.size(), 0u);
  EXPECT_TRUE(m.roots().empty());
}

TEST(SceneMirror, ComposesWorldTransformsAndHidesWithAParent) {
  ca::SceneMirror m;
  const ca::mirror_id a = m.add(0, "a", ca::mirror_kind::group);
  const ca::mirror_id b = m.add(a, "b", ca::mirror_kind::mesh);
  const float p[3] = {10, 0, 0}, r[3] = {0, 0, 90}, s[3] = {1, 1, 1};
  m.set_local(a, ca::mirror_trs(p, r, s)); // +x goes to +y (ARIADNE_SPEC.md 9.2)
  const float p2[3] = {2, 0, 0}, r0[3] = {0, 0, 0};
  m.set_local(b, ca::mirror_trs(p2, r0, s));
  const std::array<double, 16> w = m.world(b);
  EXPECT_NEAR(tx(w), 10.0, 1e-12);
  EXPECT_NEAR(ty(w), 2.0, 1e-12);
  EXPECT_TRUE(m.shown(b));
  m.set_visible(a, false);
  EXPECT_FALSE(m.shown(b));
}

TEST(SceneMirror, TransformIsScaleThenRotationThenPosition) {
  const float p[3] = {1, 2, 3}, r[3] = {90, 0, 0}, s[3] = {2, 3, 4};
  const std::array<double, 16> m = ca::mirror_trs(p, r, s);
  // Rx(90) S: the node's own z (scaled 4) lands on -y, its y (scaled 3) on +z.
  EXPECT_NEAR(m[0], 2.0, 1e-12);
  EXPECT_NEAR(m[6], -4.0, 1e-12);
  EXPECT_NEAR(m[9], 3.0, 1e-12);
  EXPECT_NEAR(tz(m), 3.0, 1e-12);
}

TEST(SceneMirror, BoundsCoverMeshesAndInstances) {
  ca::SceneMirror m;
  const ca::mirror_id a = m.add(0, "box", ca::mirror_kind::mesh);
  cvc::geometry g;
  g.points().push_back({-1, -1, 0});
  g.points().push_back({1, 1, 2});
  m.edit(a, ca::mirror_dirty::geometry)->mesh.geometry = std::make_shared<const cvc::geometry>(g);
  const ca::mirror_id i = m.add(0, "fleet", ca::mirror_kind::instances);
  ca::mirror_instances &in = m.edit(i, ca::mirror_dirty::instances)->instances;
  in.count = 1;
  const std::array<double, 16> pose = ca::mirror_yaw_pose(50, -20, 1, 0.3);
  in.poses.assign(pose.begin(), pose.end());
  double b[6];
  ASSERT_TRUE(m.bounds(b));
  EXPECT_DOUBLE_EQ(b[0], -1);
  EXPECT_DOUBLE_EQ(b[1], -20);
  EXPECT_DOUBLE_EQ(b[3], 50);
  EXPECT_DOUBLE_EQ(b[5], 2);
}

TEST(SceneMirror, MaterialReadsAsCvcGLsRendererDoes) {
  ca::SceneNode bare;
  const ca::mirror_material d = ca::mirror_material_of(bare);
  EXPECT_TRUE(d.vertex_colors); // a mesh's own colours, where it has them
  EXPECT_FLOAT_EQ(d.specular, 0.3f);
  ca::SceneNode n;
  n.has_material = true;
  n.color[0] = 0.25f;
  n.has_opacity = true;
  n.opacity = 0.5f;
  n.has_casts_shadow = true;
  n.casts_shadow = false;
  const ca::mirror_material m = ca::mirror_material_of(n);
  EXPECT_FALSE(m.vertex_colors); // material: { single_color } by default
  EXPECT_FLOAT_EQ(m.color[0], 0.25f);
  EXPECT_FLOAT_EQ(m.opacity, 0.5f);
  EXPECT_FALSE(m.casts_shadow);
}

// ---- the adapter ---------------------------------------------------------------------------

namespace {

// A document run headless with the mirror as its scene, a frame a 60th of a second.
struct mirrored {
  cvc::app app;
  ca::MirrorSceneAdapter adapter{app};
  ca::AppRuntime art{app, "", &adapter};
  std::vector<std::string> warnings;
  explicit mirrored(const fs::path &doc) {
    adapter.set_fixed_dt(1.0 / 60.0);
    warnings = art.load(doc.string());
  }
  void frames(int n) {
    for (int i = 0; i < n; ++i)
      art.drain();
  }
  // Frames until `done` (at most `limit` of them, a few seconds of real time).
  template <class F> bool until(F done, int limit) {
    for (int i = 0; i < limit; ++i) {
      if (done())
        return true;
      art.drain();
    }
    return done();
  }
  const ca::mirror_node *node(const std::string &name) const {
    return adapter.mirror().node(adapter.mirror().find(name));
  }
};

std::string joined(const std::vector<std::string> &v) {
  std::string s;
  for (const std::string &w : v)
    s += w + "\n";
  return s;
}

} // namespace

TEST(MirrorSceneAdapter, MirrorsNodesTheirKeysAndTheirBodies) {
  mirrored m(write_doc("keys", R"(
scene:
  physics: {}
  nodes:
    - node: ground
      source: { box: { size: [20, 20, 1] } }
      transform: { position: [0, 0, -0.5] }
      material: { color: [0.2, 0.3, 0.4] }
      body: static
    - node: crate
      source: { box: { size: [1, 1, 1] } }
      transform: { position: [0, 0, 4] }
      body: { mass: 10 }
    - node: marker
      type: group
      visible: { bind: ui.marker, default: true }
      children:
        - { node: pin, source: { sphere: 0.5 }, transform: { position: [0, 0, 1] } }
)"));
  const ca::SceneMirror &mm = m.adapter.mirror();
  ASSERT_NE(m.node("ground"), nullptr) << joined(m.warnings);
  EXPECT_EQ(m.node("ground")->kind, ca::mirror_kind::mesh);
  EXPECT_NEAR(m.node("ground")->material.color[2], 0.4f, 1e-6);
  ASSERT_NE(m.node("pin"), nullptr);
  EXPECT_EQ(m.node("pin")->parent, mm.find("marker"));
  EXPECT_NEAR(tz(mm.world(mm.find("pin"))), 1.0, 1e-9);
  // A node's keys move and hide it (§9.1).
  ca::write(m.app, "graphics.root.children.marker.position", std::string("1,2,3"));
  m.frames(1);
  EXPECT_NEAR(tx(m.node("marker")->local), 1.0, 1e-12);
  EXPECT_NEAR(tz(mm.world(mm.find("pin"))), 4.0, 1e-9);
  ca::write(m.app, "ui.marker", 0);
  m.frames(1);
  EXPECT_FALSE(mm.shown(mm.find("pin")));
  // The crate falls: its body poses its node.
  const double z0 = tz(m.node("crate")->local);
  m.frames(30);
  EXPECT_LT(tz(m.node("crate")->local), z0 - 0.5);
  EXPECT_NE(m.adapter.scene_world(), nullptr);
  // The main view's camera rides along.
  EXPECT_EQ(mm.cameras().count("main"), 1u);
}

TEST(MirrorSceneAdapter, LeavesOutANodeItCannotDrawWithAWarning) {
  mirrored m(write_doc("unknown", R"(
scene:
  nodes:
    - node: vol
      type: volren
      source: { file: nothing_here.rawiv }
    - node: stray
      type: swarm_layer
      layer: agents
    - node: ok
      source: { box: 1 }
)"));
  EXPECT_EQ(m.node("vol"), nullptr);
  EXPECT_EQ(m.node("stray"), nullptr);
  EXPECT_NE(m.node("ok"), nullptr);
  bool said = false;
  for (const std::string &w : m.warnings)
    said = said || w.find("'stray'") != std::string::npos;
  EXPECT_TRUE(said) << joined(m.warnings);
}

namespace {

// The swarm's agents, once it runs: the instance node, its count, and its first agent's place.
void check_swarm_document(const std::string &doc, std::size_t agents) {
  mirrored m(example(doc));
  ca::write(m.app, "swarm.lockstep", 1); // each frame waits for its navigator step
  const auto agents_of = [&m]() { return m.node("swarm_agents_body"); };
  ASSERT_TRUE(m.until(
      [&] {
        const ca::mirror_node *n = agents_of();
        return n && n->instances.count > 0 &&
               n->instances.poses.size() == 16 * n->instances.count &&
               (n->instances.poses[3] != 0.0 || n->instances.poses[7] != 0.0);
      },
      3000))
      << doc << ": the swarm never ran\n"
      << joined(m.warnings);
  const ca::mirror_node *a = agents_of();
  EXPECT_EQ(a->kind, ca::mirror_kind::instances);
  EXPECT_EQ(a->instances.count, agents);
  EXPECT_EQ(a->instances.colors.size(), 3 * agents);
  EXPECT_EQ(a->instances.look.name, "humvee");
  // Every layer the document gives is mirrored.
  for (const char *layer :
       {"swarm_city", "swarm_agents", "swarm_flags", "swarm_goals", "swarm_trails", "swarm_path",
        "swarm_belief", "swarm_dots", "swarm_targets", "chase"})
    EXPECT_NE(m.node(layer), nullptr) << doc << ": no " << layer;
  ASSERT_NE(m.node("swarm_flags_mesh"), nullptr);
  EXPECT_EQ(m.node("swarm_flags_mesh")->instances.count, agents);
  ASSERT_NE(m.node("swarm_dots_mesh"), nullptr);
  EXPECT_EQ(m.node("swarm_dots_mesh")->points.points.size(), 3 * agents);
  EXPECT_EQ(m.node("swarm_dots_mesh")->tags, std::vector<std::string>{});
  EXPECT_EQ(m.node("swarm_dots")->tags, std::vector<std::string>{"minimap"});
  ASSERT_NE(m.node("swarm_trails_lines"), nullptr);
  EXPECT_EQ(m.node("swarm_trails_lines")->lines.segments.size() % (2 * agents), 0u);
  // The agents move.
  const std::vector<double> before = a->instances.poses;
  m.frames(120);
  const std::vector<double> &after = agents_of()->instances.poses;
  ASSERT_EQ(after.size(), before.size());
  std::size_t moved = 0;
  for (std::size_t i = 0; i < agents; ++i)
    if (std::hypot(after[16 * i + 3] - before[16 * i + 3], after[16 * i + 7] - before[16 * i + 7]) >
        0.01)
      ++moved;
  EXPECT_GT(moved, agents / 2) << doc;
  // A renderer draining it hears the stage, the nodes and the camera.
  recorder r;
  m.adapter.mirror().drain(r);
  EXPECT_EQ(m.adapter.mirror().stage().lights.size(), 1u);
}

} // namespace

TEST(MirrorSceneAdapter, NavCityDriveRunsItsSwarm) {
  check_swarm_document("nav_city_drive.ari", 60);
}

TEST(MirrorSceneAdapter, NavCitySwarmRunsItsSwarm) {
  check_swarm_document("nav_city_swarm.ari", 800);
}

TEST(MirrorSceneAdapter, NavFleetSwarmDrivesItsFleet) {
  mirrored m(example("nav_fleet_swarm.ari"));
  const ca::SceneMirror &mm = m.adapter.mirror();
  ASSERT_NE(m.node("fleet"), nullptr) << joined(m.warnings);
  const auto fleet = [&]() {
    std::size_t n = 0;
    std::vector<const ca::mirror_node *> kinds;
    mm.for_each([&](const ca::mirror_node &x) {
      if (x.type == "entity_layer" && x.kind == ca::mirror_kind::instances) {
        n += x.instances.count;
        kinds.push_back(&x);
      }
    });
    return std::make_pair(n, kinds);
  };
  ASSERT_TRUE(m.until([&] { return fleet().first >= 240; }, 600))
      << "fleet: " << fleet().first << "\n"
      << joined(m.warnings);
  const auto [count, kinds] = fleet();
  EXPECT_EQ(count, 240u);
  ASSERT_EQ(kinds.size(), 1u);
  // The archetype's node by its name each time: a navigator built again replaces it.
  const std::string car = kinds.front()->name;
  EXPECT_EQ(car, "fleet_car");
  const auto cars = [&]() -> const ca::mirror_instances & {
    const ca::mirror_node *n = m.node(car);
    EXPECT_NE(n, nullptr);
    static const ca::mirror_instances none;
    return n ? n->instances : none;
  };
  EXPECT_EQ(cars().look.k, ca::mirror_look::kind::vehicle);
  EXPECT_TRUE(cars().look.vehicle.parted()) << "the parted Humvee: chassis, wheel, rig";
  EXPECT_EQ(cars().ids.size(), 240u);
  EXPECT_GT(cars().look.size.length, 3.0);
  // Its wheels, a car's four, and the chassis poses as the world steps.
  m.frames(2);
  EXPECT_EQ(cars().wheels_per, 4);
  EXPECT_EQ(cars().wheels.size(), 240u * 4 * 6);
  const std::vector<double> before = cars().poses;
  m.frames(180);
  const std::vector<double> after = cars().poses;
  ASSERT_EQ(after.size(), before.size());
  std::size_t moved = 0;
  for (std::size_t i = 0; i < 240; ++i)
    if (std::hypot(after[16 * i + 3] - before[16 * i + 3], after[16 * i + 7] - before[16 * i + 7]) >
        0.05)
      ++moved;
  EXPECT_GT(moved, 120u);
  // The world on is the terrain: its generated world is drawn and the blocks' are not.
  ASSERT_TRUE(m.until([&] { return m.node("land_terrain") != nullptr; }, 600))
      << joined(m.warnings);
  EXPECT_GT(m.node("land_terrain")->mesh.geometry->num_tris(), 0u);
  EXPECT_TRUE(mm.shown(mm.find("land_terrain")));
  ASSERT_NE(m.node("block_00"), nullptr);
  EXPECT_FALSE(mm.shown(mm.find("block_00")));
  // The rally beacons, six groups of a pillar and a ball.
  for (int t = 0; t < 6; ++t)
    EXPECT_NE(m.node("rally_" + std::to_string(t) + "_ball"), nullptr);
}
