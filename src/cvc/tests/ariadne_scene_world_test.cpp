// A document's scene world with no renderer (scene_world.h; ARIADNE_WORLDS.md section 14,
// "Headless first"): the physics world and its bodies built from the scene alone, stepped on the
// world clock, publishing physics.stats.*, and run by an AppRuntime with no SceneAdapter; a
// generated_world node run here (its world, keys, Regenerate and colliders); a data node's bodies
// taken from its dataset when it is ready, and swapped when it changes. The same worlds drawn by
// cvcGL are cvcgl_ariadne_physics's test_same_world_headless_and_drawn.

#include "temp_path.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/arena_world.h>
#include <cvc/ariadne/bind.h>
#include <cvc/ariadne/conference/room_avatar.h>
#include <cvc/ariadne/conference/room_calls.h> // GB5: a joined lab's room_call_client
#include <cvc/ariadne/conference/room_entities.h>
#include <cvc/ariadne/conference/room_intrinsics.h>
#include <cvc/ariadne/conference/room_rules.h> // write_room_rules
#include <cvc/ariadne/conference/room_scene.h> // room_world_source
#include <cvc/ariadne/conference/room_wakes.h> // C6: the relay's wake record
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/holon_sync.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/requires.h>
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/scene_boat.h>
#include <cvc/ariadne/scene_generated_world.h>
#include <cvc/ariadne/scene_geometry.h>
#include <cvc/ariadne/scene_water.h>
#include <cvc/ariadne/scene_weather.h>
#include <cvc/ariadne/scene_wind.h>
#include <cvc/ariadne/scene_world.h>
#include <cvc/ariadne/server_document.h>
#include <cvc/ariadne/shown_clock.h>
#include <cvc/ariadne/vehicle_dynamics.h>
#include <cvc/ariadne/world_gym.h>
#include <cvc/ariadne/world_pack.h>
#include <cvc/ariadne/world_people.h>
#include <cvc/ariadne/world_rules.h>
#include <cvc/ariadne/world_spawns.h>
#include <cvc/ariadne/world_trace.h> // OW7j: a world trace
#include <cvc/ariadne/world_vehicles.h>
#include <cvc/ariadne/world_worker.h>
#include <cvc/core/app.h>
#include <cvc/core/async_lane.h> // pump_exec_frame: a live host's scheduler, a frame at a time
#include <cvc/core/sim_tick.h>
#include <cvc/core/sliced_task.h>
#include <cvc/core/world_clock.h>
#include <cvc/geometry/geometry_file_io.h> // write_geometry: a node source on disk
#include <cvc/geometry/height_field.h>
#include <cvc/model/model.h>         // SH17d-6f a building library, as a process sends it
#include <cvc/model/model_file_io.h> // can_write_model_to_memory: a bundle test
#include <cvc/nav/coef_mlp.h>
#include <cvc/nav/coef_train.h> // training_scene: the trainer's vehicle
#include <cvc/nav/drive.h>      // OW7i: an entity's drive_telemetry
#include <cvc/nav/policy_library.h>
#include <cvc/nav/world_grid.h>
#include <cvc/ocean/sea_surface.h>
#include <cvc/ocean/shore.h>
#include <cvc/physics/backend.h>
#include <cvc/physics/dyn_boat_plant.h> // StepBench: the tactical hull
#include <cvc/physics/g1_walker.h>
#include <cvc/physics/nav_plant.h>      // nav_plant_options
#include <cvc/physics/ocean_surface.h>  // StepBench: the water node's sea
#include <cvc/physics/wake_replica.h>   // C6: the wake mirror
#include <cvc/physics/world.h>
#include <cvc/physics/world_geometry.h> // wet_friction
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h> // GB5: a joined lab's room_call_client
#include <cvc/volume/volume.h>             // SH17d-6f a DEM, as a process sends it
#include <cvc/world/city_bundle.h>         // SC1: Austin's joiners, on a real bundle
#include <cvc/world/model_assets.h>        // a theme's models as catalog entries
#include <cvc/world/npy.h>                 // a DEM for a world identity test
#include <cvc/world/surface.h>
#include <cvc/world/weather.h>
#include <cvc/world/world_geometry.h>
#include <deque>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace cvc::ariadne;
using cvc_test::TempFiles;
using cvc_test::TempPath;
namespace fs = std::filesystem;

namespace {
// A document checked against a fresh app's registries: the built-in widget types, blocks and
// decoders only. (A test that registers its own loads against that app instead.)
[[maybe_unused]] cvc::ariadne::LoadResult fresh_load(const std::string &yaml) {
  cvc::app app;
  return cvc::ariadne::load_string(app, yaml);
}
[[maybe_unused]] cvc::ariadne::LoadResult fresh_load_file(const std::string &path) {
  cvc::app app;
  return cvc::ariadne::load_file(app, path);
}
} // namespace

namespace {

#define REQUIRE_YAML()                                                                             \
  do {                                                                                             \
    if (!AppRuntime::have_yaml())                                                                  \
      GTEST_SKIP() << "libcvc built without yaml-cpp";                                             \
  } while (0)

bool jolt() { return cvc::physics::backend_available(cvc::physics::backend::jolt); }

const char *kScene = R"(
scene:
  physics: {}
  nodes:
    - node: terrain
      source:
        heightfield:
          size: 20
          resolution: 41
          layers:
            - { kind: dome, amplitude: 1.0, radius: 6 }
      body: static
    - node: crate
      source: { box: { size: [1, 1, 1] } }
      transform: { position: [2.0, -1.5, 4.0] }
      body: { mass: 10 }
    - node: rig
      type: group
      transform: { position: [0, 0, 1] }
      children:
        - node: ball
          source: { sphere: 0.4 }
          transform: { position: [0, 0, 2] }
          body: { density: 500 }
)";

std::string val(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

fs::path write_doc(const std::string &name, const std::string &text) {
  const fs::path dir = cvc_test::process_temp_path("ariadne_scene_world_test");
  fs::create_directories(dir);
  const fs::path p = dir / (name + ".ari");
  std::ofstream(p) << text;
  return p;
}

bool any_contains(const std::vector<std::string> &v, const std::string &needle) {
  for (const std::string &s : v)
    if (s.find(needle) != std::string::npos)
      return true;
  return false;
}

SceneClock resolved_clock(const Scene &scene) {
  SceneClock c = scene.clock; // keys under the root prefix: as given
  return c;
}

} // namespace

TEST(AriadneSceneWorld, LocalMatrixIsScaleThenRotationThenPosition) {
  SceneNode n;
  n.has_transform = true;
  n.rotation[2] = 90.0; // about z: +x goes to +y
  n.scale[0] = 2.0;
  n.position[0] = 5.0;
  double m[16];
  scene_node_local_matrix(n, m);
  // Rz(90) = [[0,-1,0],[1,0,0],[0,0,1]], column 0 scaled by 2: the node's own x is stretched, then
  // turned onto +y.
  EXPECT_NEAR(m[0], 0.0, 1e-12);
  EXPECT_NEAR(m[1], -1.0, 1e-12);
  EXPECT_NEAR(m[4], 2.0, 1e-12);
  EXPECT_NEAR(m[5], 0.0, 1e-12);
  EXPECT_NEAR(m[10], 1.0, 1e-12);
  EXPECT_NEAR(m[3], 5.0, 1e-12);
  SceneNode plain;
  scene_node_local_matrix(plain, m);
  for (int k = 0; k < 16; ++k)
    EXPECT_EQ(m[k], (k % 5 == 0) ? 1.0 : 0.0);
}

// The rotation is about the parent's x, then y, then z: Rz Ry Rx.
TEST(AriadneSceneWorld, LocalMatrixTurnsAboutXThenYThenZ) {
  SceneNode n;
  n.has_transform = true;
  n.rotation[0] = 90.0; // +y to +z
  n.rotation[2] = 90.0; // then +x to +y
  double m[16];
  scene_node_local_matrix(n, m);
  // +x: x leaves it alone, z takes it to +y. +y: x takes it to +z, z leaves it.
  EXPECT_NEAR(m[0], 0.0, 1e-12); // column 0, the image of +x: (0, 1, 0)
  EXPECT_NEAR(m[4], 1.0, 1e-12);
  EXPECT_NEAR(m[8], 0.0, 1e-12);
  EXPECT_NEAR(m[1], 0.0, 1e-12); // column 1, the image of +y: (0, 0, 1)
  EXPECT_NEAR(m[5], 0.0, 1e-12);
  EXPECT_NEAR(m[9], 1.0, 1e-12);
}

// A turned node scaled along its own axes is a rigid body like any other: its box is the node's
// box stretched along the node's x, the body turned as the node is, and nothing is skewed.
TEST(AriadneSceneWorld, ATurnedNodesScaleIsAlongItsOwnAxes) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(R"(
scene:
  physics: {}
  nodes:
    - node: beam
      source: { box: { size: [1, 1, 1] } }
      transform: { position: [0, 0, 5], rotation: [0, 0, 30], scale: [4, 1, 0.5] }
      body: { mass: 10 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  EXPECT_FALSE(any_contains(warnings, "skewed"));
  ASSERT_EQ(w->bodies().size(), 1u);
  const SceneWorldBody &b = w->bodies().front();
  ASSERT_TRUE(b.desc);
  const auto *box = std::get_if<cvc::physics::box>(&b.desc->shape);
  ASSERT_NE(box, nullptr);
  EXPECT_NEAR(box->half_extents.x, 2.0, 1e-9);
  EXPECT_NEAR(box->half_extents.y, 0.5, 1e-9);
  EXPECT_NEAR(box->half_extents.z, 0.25, 1e-9);
  // 30 degrees about z, to the engine's precision (it keeps a body's rotation in floats).
  const cvc::physics::quat q = w->world().state(b.id).rotation;
  EXPECT_NEAR(std::fabs(q.w), std::cos(15.0 * 3.141592653589793 / 180.0), 1e-6);
  EXPECT_NEAR(std::fabs(q.z), std::sin(15.0 * 3.141592653589793 / 180.0), 1e-6);
  EXPECT_NEAR(q.x, 0.0, 1e-6);
  EXPECT_NEAR(q.y, 0.0, 1e-6);
}

TEST(AriadneSceneWorld, BuildsTheBodiesFromTheSceneAlone) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(kScene);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(scene_has_world(r.scene));
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  if (jolt())
    EXPECT_TRUE(warnings.empty()) << warnings.front();
  ASSERT_EQ(w->bodies().size(), 3u);
  const auto crate = w->body("crate"), ball = w->body("ball"), terrain = w->body("terrain");
  ASSERT_TRUE(crate.valid() && ball.valid() && terrain.valid());
  const cvc::physics::body_state c0 = w->world().state(crate), b0 = w->world().state(ball);
  EXPECT_NEAR(c0.position.x, 2.0, 1e-9);
  EXPECT_NEAR(c0.position.y, -1.5, 1e-9);
  EXPECT_NEAR(c0.position.z, 4.0, 1e-9);
  EXPECT_NEAR(b0.position.z, 3.0, 1e-9); // through its group
  EXPECT_NEAR(w->world().config().fixed_dt, app.world_clock().fixed_dt(), 1e-12);
  for (const SceneWorldBody &b : w->bodies())
    EXPECT_EQ(b.moves, b.node != "terrain");
}

TEST(AriadneSceneWorld, StepsOnTheClockAndPublishesItsStats) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = fresh_load(kScene);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  SceneClockDriver clock(app, resolved_clock(r.scene));
  const auto crate = w->body("crate");
  int captures = 0;
  for (int i = 0; i < 360; ++i) { // six seconds at 60 frames per second
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock(), [&] { ++captures; });
  }
  EXPECT_NEAR(app.world_clock().t(), 6.0, 0.02);
  EXPECT_GT(captures, 0);
  // The crate fell and rests on the dome's flank, well above z = 0 and below where it started.
  const cvc::physics::body_state c = w->world().state(crate);
  EXPECT_LT(c.position.z, 2.0);
  EXPECT_GT(c.position.z, 0.0);
  EXPECT_EQ(val(app, "physics.stats.tick"), std::to_string(w->world().tick()));
  EXPECT_EQ(val(app, "physics.stats.bodies"), "3");
  EXPECT_FALSE(val(app, "physics.stats.step_ms").empty());
  EXPECT_FALSE(val(app, "physics.stats.active_bodies").empty());
  EXPECT_EQ(val(app, "physics.stats.saturated"), "false");
  EXPECT_EQ(val(app, "sim.time").substr(0, 1), "6"); // the clock's own telemetry
}

// ARIADNE_SPEC.md `body:` a document poses a node's kinematic body with the keys under
// <physics>.bodies.<node>.pose: an untimed pose is reached at the end of the next step; a timed
// one along the way from where the body is, over the span since the last; a pose past the jump
// distance (20 m) at once; `matrix` instead of the numbers; and after a restart the keys again.
// The null backend moves a kinematic body exactly to its target, so no Jolt is needed.
TEST(AriadneSceneWorld, ADocumentPosesANodesKinematicBody) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(R"(
scene:
  physics: { backend: null }
  nodes:
    - node: lift
      source: { box: { size: [1, 1, 1] } }
      transform: { position: [0, 0, 1] }
      body: kinematic
    - node: crate
      source: { box: { size: [1, 1, 1] } }
      transform: { position: [0, 3, 1] }
      body: dynamic
)");
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  SceneClockDriver clock(app, resolved_clock(r.scene));
  const auto lift = w->body("lift");
  cvc::state &tree = cvc::state::instance(app);
  const auto run = [&](double seconds) {
    for (int i = 0; i < static_cast<int>(seconds * 60.0 + 0.5); ++i) {
      clock.drive(1.0 / 60.0);
      w->follow(app.world_clock());
    }
  };
  const auto pose = [&](const char *leaf, const std::string &v) {
    tree(std::string("physics.bodies.lift.pose.") + leaf).value(v);
  };
  const auto at = [&] { return w->world().state(lift).position; };
  run(0.25);
  EXPECT_DOUBLE_EQ(at().x, 0.0) << "no pose yet: where the document put it";
  EXPECT_DOUBLE_EQ(at().z, 1.0);

  pose("x", "2"); // not a pose until x, y and z are all numbers
  run(0.1);
  EXPECT_DOUBLE_EQ(at().x, 0.0);
  pose("y", "0");
  pose("z", "1.5");
  run(0.1);
  EXPECT_DOUBLE_EQ(at().x, 2.0) << "untimed: there at the end of the next step";
  EXPECT_DOUBLE_EQ(at().z, 1.5);

  // Timed: the first at once, the next from where it is over the span since the first.
  pose("t", "10");
  run(0.1);
  pose("x", "4");
  pose("t", "11");
  run(0.5);
  EXPECT_NEAR(at().x, 3.0, 0.05) << "half way through its second";
  run(0.75);
  EXPECT_DOUBLE_EQ(at().x, 4.0) << "there, and held";
  run(0.25);
  EXPECT_DOUBLE_EQ(at().x, 4.0);
  EXPECT_DOUBLE_EQ(w->world().state(lift).linear_velocity.x, 0.0) << "at rest";

  // The same time again is the same pose; one past the jump distance is taken at once.
  pose("x", "9");
  run(0.1);
  EXPECT_DOUBLE_EQ(at().x, 4.0) << "t 11 again: nothing new";
  pose("t", "");
  pose("x", "60");
  run(0.1);
  EXPECT_DOUBLE_EQ(at().x, 60.0);

  // The angles, rad (R = Rz Ry Rx); and a matrix instead of the numbers.
  pose("heading", "1.5707963267948966");
  run(0.1);
  const cvc::physics::quat q = w->world().state(lift).rotation;
  EXPECT_NEAR(q.w, std::sqrt(0.5), 1e-9);
  EXPECT_NEAR(q.z, std::sqrt(0.5), 1e-9);
  pose("matrix", "0 -1 0 55  1 0 0 6  0 0 1 7  0 0 0 1");
  run(0.1);
  EXPECT_DOUBLE_EQ(at().x, 55.0);
  EXPECT_DOUBLE_EQ(at().y, 6.0);
  EXPECT_DOUBLE_EQ(at().z, 7.0);

  // A dynamic body takes no pose.
  const auto crate = w->body("crate");
  tree("physics.bodies.crate.pose.x").value("1");
  tree("physics.bodies.crate.pose.y").value("1");
  tree("physics.bodies.crate.pose.z").value("1");
  run(0.1);
  EXPECT_DOUBLE_EQ(w->world().state(crate).position.y, 3.0);

  // Restarted, it starts where the document put it, and its keys pose it again.
  w->restart(&warnings);
  run(0.25);
  EXPECT_DOUBLE_EQ(at().x, 55.0);
  EXPECT_DOUBLE_EQ(at().y, 6.0);
  EXPECT_TRUE(warnings.empty()) << warnings.front();
}

// A geometry node's relative file source: is the declaring document's (ARIADNE_SPEC.md 9.3): read
// from its directory (SceneNode::base_dir), not the working directory, where no such file is; and
// a relative path found only in the working directory is still read from there.
TEST(AriadneSceneWorld, AGeometryNodesRelativeSourceIsTheDocuments) {
  namespace fs = std::filesystem;
  cvc::app app;
  std::error_code ec;
  const TempPath dir("ariadne_scene_relative_source");
  fs::create_directories(dir, ec);
  cvc::geometry tri;
  tri.points() = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
  tri.tris() = {{0, 1, 2}};
  cvc::write_geometry(app, tri, (dir / "ari_rel_tri.off").string());
  ASSERT_FALSE(fs::exists("ari_rel_tri.off", ec)) << "no file of that name here";
  SceneNode n;
  n.id = "tri";
  n.type = "geometry";
  n.source_file = "ari_rel_tri.off";
  n.base_dir = dir.string();
  cvc::geometry g;
  std::shared_ptr<const cvc::height_field> field;
  std::vector<std::string> warnings;
  EXPECT_TRUE(read_scene_node_geometry(app, n, g, field, &warnings))
      << (warnings.empty() ? std::string() : warnings.front());
  EXPECT_EQ(g.const_points().size(), 3u);
  // The working directory's, when the document's directory has none. Every copy of the binary
  // works there, so the file's name is this process's.
  const std::string cwd_name = "ari_rel_cwd_only_" + cvc_test::process_id() + ".off";
  cvc::write_geometry(app, tri, cwd_name);
  const ResolvedFile here = resolve_node_file(app, cwd_name, dir.string());
  EXPECT_TRUE(here.ok && fs::equivalent(here.path, fs::current_path(ec) / cwd_name, ec))
      << here.path;
  fs::remove(cwd_name, ec);
  fs::remove_all(dir, ec);
}

TEST(AriadneSceneWorld, OnlyAGeometryNodesBodyRunsWithoutARenderer) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(R"(
scene:
  nodes:
    - node: lump
      type: group
      body: { mass: 1 }
    - node: cube
      source: { box: { size: [1, 1, 1] } }
      body: { shape: hull }
)");
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  EXPECT_TRUE(any_contains(warnings, "'lump' (group): body:"));
  ASSERT_EQ(w->bodies().size(), 1u);
  EXPECT_EQ(w->bodies()[0].node, "cube");
}

TEST(AriadneSceneWorld, AHeadlessAppRuntimeRunsTheWorld) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, ""); // no SceneAdapter: nothing is drawn
  const std::vector<std::string> warns =
      art.load(write_doc("headless", std::string("requires: [scene.physics]\n") + kScene).string());
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build: scene.physics does not hold";
  EXPECT_FALSE(any_contains(warns, "scene ignored"));
  ASSERT_NE(art.scene_world(), nullptr);
  EXPECT_EQ(art.scene_world()->bodies().size(), 3u);
  // The world steps on real time: drain until a step has run.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (art.scene_world()->world().tick() == 0 && std::chrono::steady_clock::now() < deadline) {
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_GT(art.scene_world()->world().tick(), 0u);
  EXPECT_FALSE(val(app, "physics.stats.tick").empty());

  // A document without a world still says its scene is ignored here, and has no world.
  const std::vector<std::string> plain = art.load(
      write_doc("no_world", "scene:\n  nodes:\n    - node: cube\n      source: { box: { size: "
                            "[1, 1, 1] } }\n")
          .string());
  EXPECT_TRUE(any_contains(plain, "scene ignored"));
  EXPECT_EQ(art.scene_world(), nullptr);
}

// sim.step and sim.restart are built in: a step request runs quanta on a paused clock, and a
// restart puts the clock back to tick 0 and rebuilds the world, which then steps exactly as a
// world loaded fresh (the same state hash after the same steps).
TEST(AriadneSceneWorld, SimStepAndRestartAreBuiltIn) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  std::string doc = kScene;
  const std::string physics = "  physics: {}\n";
  doc.replace(doc.find(physics), physics.size(), "  clock: { paused: true }\n" + physics);
  const fs::path path = write_doc("sim_restart", doc);

  cvc::app app;
  AppRuntime art(app, "");
  art.load(path.string());
  ASSERT_NE(art.scene_world(), nullptr);
  art.drain(); // the world anchors on the paused clock
  const cvc::physics::world &w = art.scene_world()->world();
  const std::uint64_t h0 = w.state_hash();
  EXPECT_EQ(w.tick(), 0u);
  art.step_world(30);
  art.drain();
  const std::uint64_t ticks = w.tick();
  ASSERT_GT(ticks, 0u);
  const std::uint64_t h1 = w.state_hash();
  ASSERT_NE(h1, h0);

  EXPECT_TRUE(art.restart_world());
  EXPECT_EQ(app.world_clock().tick(), 0u);
  EXPECT_EQ(art.scene_world()->world().tick(), 0u);
  EXPECT_EQ(art.scene_world()->world().state_hash(), h0); // as the document built it
  EXPECT_EQ(val(app, "sim.restarts"), "1");
  art.drain();
  art.step_world(30);
  art.drain();
  EXPECT_EQ(art.scene_world()->world().tick(), ticks);
  EXPECT_EQ(art.scene_world()->world().state_hash(), h1);

  // A world loaded fresh and stepped the same way is the same world.
  cvc::app app2;
  AppRuntime fresh(app2, "");
  fresh.load(path.string());
  fresh.drain();
  fresh.step_world(30);
  fresh.drain();
  EXPECT_EQ(fresh.scene_world()->world().state_hash(), h1);

  // A document with no scene: nothing to step, and a restart rebuilds nothing.
  cvc::app app3;
  AppRuntime none(app3, "");
  none.load(
      write_doc("no_scene", "windows:\n  - window: W\n    children:\n      - text: hi\n").string());
  none.step_world(3);
  EXPECT_FALSE(none.restart_world());
  EXPECT_EQ(val(app3, "sim.step"), "");
}

TEST(AriadneSceneWorld, ScenePhysicsTokenIsTheEngine) {
  bool found = false;
  for (const CapabilityToken &t : capability_tokens())
    if (std::string(t.name) == "scene.physics")
      found = true;
  EXPECT_TRUE(found);
}

namespace {

// A small generated world (a few hundred metres, a handful of props) and a ball above it.
const char *kGenerated = R"(
scene:
  physics: {}
  nodes:
    - node: world
      type: generated_world
      seed: 5
      half: 150
      trees: 6
      rocks: 3
      buildings: 6
      body: {}
    - node: ball
      source: { sphere: 0.5 }
      transform: { position: [3, -4, 80] }
      body: { density: 400 }
)";

// The walls add_world_geometry puts around a terrain's edge, bodies of the terrain's node.
constexpr std::size_t kEdgeWalls = 4;

std::size_t collide_items(const cvc::world::generated_world &w) {
  std::size_t n = 0;
  const cvc::world::world_geometry g = w.geometry();
  for (const cvc::world::geometry_item &it : g.items())
    if (it.has(cvc::world::role_collide))
      ++n;
  return n;
}

} // namespace

TEST(AriadneSceneWorld, AGeneratedWorldRunsWithoutARenderer) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  if (jolt())
    EXPECT_TRUE(warnings.empty()) << warnings.front();
  std::shared_ptr<const cvc::world::generated_world> gw = w->generated_world("world");
  ASSERT_NE(gw, nullptr);
  ASSERT_NE(gw->terrain, nullptr);
  EXPECT_EQ(gw->params.half_m, 150.0);
  // The node's body: is the world's colliders, the terrain first: a static body each.
  const std::size_t items = collide_items(*gw);
  EXPECT_GE(items, 1u);
  EXPECT_EQ(w->bodies_of("world").size(), items + kEdgeWalls);
  EXPECT_EQ(w->world().body_count(), items + kEdgeWalls + 1);
  for (const SceneWorldBody &b : w->bodies())
    EXPECT_EQ(b.moves, b.node == "ball");
  // Of its colliders the terrain (a height field) is ground; its buildings are not.
  std::size_t terrain = 0;
  for (const SceneWorldBody &b : w->bodies())
    if (b.node == "world" && b.ground)
      ++terrain;
  EXPECT_EQ(terrain, 1u);
  // Its keys are seeded and its stats published, as a renderer's node does.
  EXPECT_EQ(val(app, "world.seed"), "5");
  EXPECT_EQ(val(app, "world.half"), "150");
  EXPECT_EQ(val(app, "world.stats.buildings"), std::to_string(gw->building_count));
  EXPECT_FALSE(gw->water.empty()); // the bodies of water, and their line in the panel
  EXPECT_EQ(val(app, "world.stats.water"), cvc::world::water_bodies_summary(gw->water));
  EXPECT_NE(val(app, "world.status").find("fbm terrain"), std::string::npos);
  EXPECT_FALSE(val(app, "world.generators.terrain").empty());

  if (!jolt())
    return;
  // The ball falls onto the generated ground and rests on it.
  SceneClockDriver clock(app, resolved_clock(r.scene));
  for (int i = 0; i < 600; ++i) {
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock());
  }
  const cvc::physics::body_state b = w->world().state(w->body("ball"));
  const double ground = gw->height(b.position.x, b.position.y);
  EXPECT_NEAR(b.position.z, ground + 0.5, 0.25);
}

// A water node with body: is one fluid field over its ground (scene_water.h), run with no
// renderer: the world flooded to 200 m, a light crate floats at the level on the cascades' sea, a
// dense one sinks; a new wind rebuilds the field and the world still holds one (the old one is
// removed with the node's revision, as a regenerated world's bodies are).
TEST(AriadneSceneWorld, AWaterNodesBodyFloatsWhatIsLighterThanWater) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(R"(
scene:
  physics: {}
  nodes:
    - node: world
      type: generated_world
      seed: 5
      half: 150
      trees: 0
      rocks: 0
      buildings: 0
      water_level: 200
      body: {}
    - node: water
      type: water
      ground: world
      level: 200
      wind_speed: 3
      body: {}
    - node: raft
      source: { box: { size: [2, 2, 2] } }
      transform: { position: [5, 5, 204] }
      body: { density: 400 }
    - node: anchor
      source: { box: { size: [1, 1, 1] } }
      transform: { position: [-5, -5, 204] }
      body: { density: 3000 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  if (!jolt())
    return;
  EXPECT_TRUE(warnings.empty()) << warnings.front();
  EXPECT_EQ(w->world().field_count(), 1u);
  EXPECT_EQ(val(app, "water.wind_speed"), "3"); // seeded from the node, as the drawn node does
  SceneClockDriver clock(app, resolved_clock(r.scene));
  for (int i = 0; i < 600; ++i) { // 10 s
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock());
  }
  const cvc::physics::body_state raft = w->world().state(w->body("raft"));
  const cvc::physics::body_state anchor = w->world().state(w->body("anchor"));
  std::printf("[water] after 10 s: raft at z %.3f (level 200), anchor at z %.3f\n", raft.position.z,
              anchor.position.z);
  // At density 400 the raft rides 40 % under: its centre 0.2 m over the water, within the 3 m/s
  // sea's waves (about 0.25 m significant).
  EXPECT_NEAR(raft.position.z, 200.2, 0.6);
  EXPECT_LT(anchor.position.z, 195.0) << "the dense crate sinks";
  // A new wind: the field is rebuilt, and the world still holds one.
  cvc::state::instance(app)("water.wind_speed").value(6.0);
  for (int i = 0; i < 30; ++i) {
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock());
  }
  EXPECT_EQ(w->world().field_count(), 1u);
  EXPECT_NEAR(w->world().state(w->body("raft")).position.z, 200.2, 1.0);
}

// A water node's ground is its ground: node alone (ARIADNE_SPEC.md 9.6). Its world: names the scene
// world it is in, as on any node (9.11), so a water with world: and no ground: makes no field and
// says so, and is a node of that world.
TEST(AriadneSceneWorld, AWaterNodesWorldIsNotItsGround) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(R"(
scene:
  physics: {}
  nodes:
    - node: island
      type: generated_world
      world: island
      seed: 5
      half: 150
      trees: 0
      rocks: 0
      buildings: 0
      water_level: 200
      body: {}
    - node: water
      type: water
      world: island
      level: 200
      body: {}
)");
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  bool said = false;
  for (const std::string &m : warnings)
    said = said || (m.find("'water' (water): no ground:") != std::string::npos);
  EXPECT_TRUE(said) << "the water says it has no ground:";
  EXPECT_EQ(w->water("water"), nullptr) << "world: is not its ground";
  EXPECT_EQ(w->world_on(), "island");
  EXPECT_EQ(val(app, "scene.world.on.water"), "1"); // a node of the world on
}

// The physics sea is the drawn one at the coast too (scene_water.h): over a beach the wind sea's
// cascades fade out as the water shoals, and a swell (swell_height) is in it, smaller where it
// breaks in the shallows. No renderer, no physics backend: the runtime's sea read directly.
// Another host makes the same sea from a keyframe (OW5q: SceneWaterSeaClock::follow): a sea grown
// along its lagged wind over a beach, through a stronger wind, a turn and a shorter open fetch, and
// one that follows each of its keyframes, have the same keyframes' h0, full fetches and fetch maps
// at every one. Before, a shorter fetch alone kept the grown sea's map, where the follower made a
// new one.
TEST(AriadneSceneWorld, ASeaFollowedFromItsKeyframesIsTheSeaGrown) {
  const int N = 201;
  std::vector<float> h(std::size_t(N) * N);
  for (int r0 = 0; r0 < N; ++r0)
    for (int c = 0; c < N; ++c)
      h[std::size_t(r0) * N + c] = float(0.1 * (c - 100)); // a beach rising along +x
  const cvc::height_field beach(N, N, -200.0, -200.0, 2.0, 2.0, h);
  SceneWaterSpec s;
  s.wind_speed = 6.0;
  s.wind_dir = 0.0;
  s.fetch = 120000.0;
  s.sea_lag = 5.0;
  s.sea_fade = 2.0;
  const std::shared_ptr<const SceneWaterShore> shore = scene_water_shore(beach, s);
  ASSERT_NE(shore, nullptr);
  SceneWaterSeaClock grown, followed;
  const auto digest = [](const std::shared_ptr<const cvc::ocean::fetch_field> &f) {
    return f ? f->digest() : std::uint64_t(0);
  };
  const auto same_h0 = [](const std::vector<cvc::ocean::h0_field> &a,
                          const std::vector<cvc::ocean::h0_field> &b) {
    if (a.size() != b.size())
      return false;
    for (std::size_t i = 0; i < a.size(); ++i)
      if (a[i].n != b[i].n || a[i].tile_m != b[i].tile_m || a[i].texels != b[i].texels)
        return false;
    return true;
  };
  std::uint64_t compared = 0, last = 0;
  double open_at_end = 0.0;
  for (int i = 0; i <= 400; ++i) {
    const double t = 0.5 * i;
    s.wind_speed = t < 60.0 ? 6.0 + 8.0 * t / 60.0 : 14.0;                    // stronger
    s.wind_dir = t < 60.0 ? 0.0 : t < 90.0 ? 40.0 * (t - 60.0) / 30.0 : 40.0; // a turn
    s.fetch = t < 120.0 ? 120000.0 : 20000.0;                                 // shorter
    grown.advance(t, s, shore);
    const std::shared_ptr<const SceneWaterSea> g = grown.sea();
    ASSERT_NE(g, nullptr);
    if (g->keyframe == last)
      continue;
    last = g->keyframe;
    SceneWaterKeyframe k;
    k.from = g->from;
    k.to = g->to;
    k.t0 = g->t0;
    k.t1 = g->t1;
    k.keyframe = g->keyframe;
    EXPECT_TRUE(followed.follow(k, s, shore));
    const std::shared_ptr<const SceneWaterSea> f = followed.sea();
    ASSERT_NE(f, nullptr);
    SCOPED_TRACE("keyframe " + std::to_string(k.keyframe));
    EXPECT_TRUE(same_h0(f->h0, g->h0));
    EXPECT_TRUE(same_h0(f->h0_from, g->h0_from));
    EXPECT_EQ(f->full, g->full);
    EXPECT_EQ(f->full_from, g->full_from);
    EXPECT_EQ(digest(f->fetch), digest(g->fetch));
    EXPECT_EQ(digest(f->fetch_from), digest(g->fetch_from));
    if (g->fetch)
      open_at_end = g->fetch->open_m;
    ++compared;
  }
  std::printf("  OW5Q %llu keyframes followed, each the grown sea's\n",
              static_cast<unsigned long long>(compared));
  EXPECT_GE(compared, 5u);
  EXPECT_EQ(open_at_end, 20000.0) << "the grown sea's map is for its last open fetch";
}

TEST(AriadneSceneWorld, AWaterNodesSeaFadesAtTheShoreAndCarriesTheSwell) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(R"(
scene:
  nodes:
    - node: water
      type: water
      ground: beach
      level: 0
      wind_speed: 9
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_FALSE(r.scene.nodes.empty());
  const SceneNode &n = r.scene.nodes.front();
  cvc::app app;
  // A beach rising along +x at 1 in 10: 20 m deep at x = -200, the waterline at x = 0.
  const int N = 401;
  std::vector<float> h(std::size_t(N) * N);
  for (int r0 = 0; r0 < N; ++r0)
    for (int c = 0; c < N; ++c)
      h[std::size_t(r0) * N + c] = float(0.1 * (c - 200));
  auto beach = std::make_shared<cvc::height_field>(N, N, -200.0, -200.0, 1.0, 1.0, h);
  WaterRuntime rt(app, n, "", [beach] { return beach; });
  ASSERT_NE(rt.sea(), nullptr);
  ASSERT_NE(rt.shore(), nullptr);
  ASSERT_NE(rt.shore()->grid, nullptr);
  EXPECT_EQ(rt.shore()->layer, nullptr) << "no swell, no shore layer";
  std::printf("[water] the coast in %.0f ms (%d x %d)\n", rt.shore()->build_ms,
              rt.shore()->grid->cols, rt.shore()->grid->rows);
  // The surface's RMS over `span` seconds at (x, 0).
  auto rms = [&](double x, double span) {
    double s = 0.0;
    int k = 0;
    for (double t = 0.0; t < span; t += 0.25, ++k) {
      const double z = rt.sea()->height(x, 0.0, t);
      s += z * z;
    }
    return std::sqrt(s / k);
  };
  const double deep = rms(-150.0, 20.0), shallow = rms(-3.0, 20.0); // 15 m and 0.3 m of water
  std::printf("[water] wind sea RMS: %.3f m in 15 m of water, %.4f m in 0.3 m\n", deep, shallow);
  EXPECT_GT(deep, 0.1);
  EXPECT_LT(shallow, 0.1 * deep) << "the cascades fade out as the water shoals";

  // A 1 m swell on a near-calm sea: the shore layer carries it. The world's clock is not running
  // here, so the sea's wind would never move off 9 m/s (it lags the wind, O13): no lag, no fade.
  cvc::state::instance(app)("water.sea_lag").value(0.0);
  cvc::state::instance(app)("water.sea_fade").value(0.0);
  cvc::state::instance(app)("water.wind_speed").value(1.0);
  cvc::state::instance(app)("water.swell_height").value(1.0);
  cvc::state::instance(app)("water.swell_dir").value(0.0); // toward the beach
  EXPECT_TRUE(rt.tick());
  ASSERT_NE(rt.shore()->layer, nullptr);
  // Over 300 s: the trains' periods are 6 % apart, so they come in sets about 170 s long.
  const double swellDeep = rms(-150.0, 300.0), swellShallow = rms(-5.0, 300.0); // 15 m, 0.5 m
  std::printf("[water] swell RMS: %.3f m in 15 m of water, %.3f m in 0.5 m\n", swellDeep,
              swellShallow);
  EXPECT_GT(swellDeep, 0.15) << "a 1 m swell is about 0.25 m RMS";
  EXPECT_LT(swellDeep, 0.45);
  EXPECT_LT(swellShallow, swellDeep) << "it breaks in the shallows (H under 0.78 d)";
  EXPECT_FALSE(rt.tick()) << "nothing changed: nothing rebuilt";

  // The swash: on the dry sand 3 m up the beach (0.3 m over the level) the surface reaches over
  // the ground as each wave runs up, and stays at the level between them; with `swash: 0` it
  // never leaves the level there.
  auto wetShare = [&](const WaterRuntime &w) {
    int wet = 0, k = 0;
    for (double t = 0.0; t < 300.0; t += 0.25, ++k)
      if (w.sea()->height(3.0, 0.0, t) > 0.3)
        ++wet;
    return double(wet) / k;
  };
  const double wet = wetShare(rt);
  LoadResult dry = fresh_load(R"(
scene:
  nodes:
    - node: water
      type: water
      ground: beach
      level: 0
      swash: 0
)");
  ASSERT_TRUE(dry.ok) << dry.error;
  WaterRuntime noSwash(app, dry.scene.nodes.front(), "", [beach] { return beach; });
  const double wetWithout = wetShare(noSwash);
  std::printf(
      "[water] the sand 0.3 m over the level is under the swash %.0f %% of the time (%.0f %% "
      "with swash: 0)\n",
      100.0 * wet, 100.0 * wetWithout);
  EXPECT_GT(wet, 0.05) << "the swash runs up over it";
  EXPECT_LT(wet, 0.95) << "and drains back";
  EXPECT_EQ(wetWithout, 0.0);
}

// The lee is calm in the physics sea too (O13, E2): a 9 m/s wind blowing toward +x past a round
// island leaves the water just downwind of it calm, so a crate floating there moves less than one
// in the open water upwind; with `lee: 0` the two seas are alike. Then a wind change crossfades the
// sea over sea_fade seconds on the world's clock, and the field is rebuilt once per keyframe.
TEST(AriadneSceneWorld, AWaterNodesLeeIsCalmerThanItsOpenWater) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(R"(
scene:
  nodes:
    - node: water
      type: water
      ground: island
      level: 0
      wind_speed: 9
      wind_dir: 0
      gustiness: 0
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode &n = r.scene.nodes.front();
  cvc::app app;
  // A round island 120 m in radius rising to 20 m, in water 20 m deep, on 1.2 km of 3 m samples.
  const int N = 401;
  const double cell = 3.0, x0 = -600.0;
  std::vector<float> h(std::size_t(N) * N);
  for (int r0 = 0; r0 < N; ++r0)
    for (int c = 0; c < N; ++c) {
      const double x = x0 + c * cell, y = x0 + r0 * cell, d = std::hypot(x, y);
      h[std::size_t(r0) * N + c] = float(d < 120.0 ? 20.0 * (1.0 - d / 120.0) + 0.5 : -20.0);
    }
  auto island = std::make_shared<cvc::height_field>(N, N, x0, x0, cell, cell, h);
  WaterRuntime rt(app, n, "", [island] { return island; });
  ASSERT_NE(rt.sea(), nullptr);
  ASSERT_NE(rt.keyframes(), nullptr);
  ASSERT_NE(rt.keyframes()->fetch, nullptr) << "a fetch map over the coast";
  const cvc::ocean::fetch_field &F = *rt.keyframes()->fetch;
  std::printf("[water] the fetch map: %d x %d samples of %.1f m in %.1f ms (the keyframe)\n",
              F.cols, F.rows, F.cell, rt.keyframes()->build_ms);
  EXPECT_LE(std::max(F.rows, F.cols), 256) << "a coarse map";
  const double leeX = 160.0, openX = -400.0; // 40 m behind the island; 280 m upwind of it
  auto rms = [](const cvc::ocean::sea_surface &s, double x, double y) {
    double s2 = 0.0;
    int k = 0;
    for (double t = 0.0; t < 30.0; t += 0.25, ++k) {
      const double z = s.height(x, y, t);
      s2 += z * z;
    }
    return std::sqrt(s2 / k);
  };
  const double lee = rms(*rt.sea(), leeX, 0.0), open = rms(*rt.sea(), openX, 0.0);
  std::printf("[water] RMS 40 m behind the island %.3f m, upwind %.3f m\n", lee, open);
  EXPECT_LT(lee, 0.3 * open) << "the lee is calm";

  if (jolt()) {
    // A crate in each, 20 s on the field.
    cvc::physics::world_config c;
    c.backend = cvc::physics::backend::jolt;
    cvc::physics::world w(c);
    w.add_field(*rt.field());
    auto crate = [&](double x) {
      cvc::physics::body_desc d;
      d.shape = cvc::physics::box{{1.0, 1.0, 1.0}};
      d.density = 500.0;
      d.position = {x, 0.0, 0.2};
      d.allow_sleeping = false;
      return w.add_body(d);
    };
    const cvc::physics::body_id a = crate(leeX), b = crate(openX);
    double za = 0.0, zb = 0.0, za2 = 0.0, zb2 = 0.0;
    int k = 0;
    for (int i = 0; i < 1200; ++i) {
      w.step();
      if (i < 180)
        continue; // settle 3 s
      const double ha = w.state(a).position.z, hb = w.state(b).position.z;
      za += ha, zb += hb, za2 += ha * ha, zb2 += hb * hb, ++k;
    }
    const double sa = std::sqrt(std::max(za2 / k - (za / k) * (za / k), 0.0));
    const double sb = std::sqrt(std::max(zb2 / k - (zb / k) * (zb / k), 0.0));
    std::printf("[water] a crate's heave over 17 s: %.3f m RMS in the lee, %.3f m in the open\n",
                sa, sb);
    EXPECT_LT(sa, 0.5 * sb) << "the crate in the lee moves less";
  }

  // lee: 0 puts the waves back behind the island.
  cvc::state::instance(app)("water.lee").value(0.0);
  EXPECT_TRUE(rt.tick());
  EXPECT_EQ(rt.keyframes()->fetch, nullptr);
  const double noLee = rms(*rt.sea(), leeX, 0.0);
  std::printf("[water] without the lee, 40 m behind the island: %.3f m\n", noLee);
  EXPECT_GT(noLee, 3.0 * lee);

  // A wind change on the world's clock (no lag, a 4 s fade): one keyframe, the field rebuilt for
  // it, the sea crossfading; a second change during the fade waits for it to end.
  cvc::state::instance(app)("water.lee").value(1.0);
  cvc::state::instance(app)("water.sea_lag").value(0.0);
  EXPECT_TRUE(rt.tick());
  SceneClockDriver clock(app, resolved_clock(r.scene));
  const std::uint64_t k0 = rt.keyframes()->keyframe;
  cvc::state::instance(app)("water.wind_dir").value(30.0);
  int rebuilds = 0;
  double midWeight = -1.0;
  for (int i = 0; i < 6 * 60; ++i) {
    if (i == 60)
      cvc::state::instance(app)("water.wind_speed").value(12.0);
    clock.drive(1.0 / 60.0);
    if (rt.tick())
      ++rebuilds;
    if (i == 2 * 60)
      midWeight = rt.keyframes()->weight(app.world_clock().t());
  }
  std::printf(
      "[water] two wind changes 1 s apart: %d keyframes, %d rebuilds; 2 s into the fade the "
      "new sea's share is %.2f\n",
      int(rt.keyframes()->keyframe - k0), rebuilds, midWeight);
  EXPECT_EQ(rt.keyframes()->keyframe - k0, 2u) << "the second waited for the first fade";
  EXPECT_EQ(rebuilds, 2);
  EXPECT_GT(midWeight, 0.2);
  EXPECT_LT(midWeight, 0.8);
}

// The water node's field is inertial (field.h): sideways it carries a floating body by the water's
// acceleration and holds it by drag, so a crate on it drifts in the scene's wind at about its
// leeway. The same field damped in every direction, as it was before, holds the crate.
TEST(AriadneSceneWorld, ACrateOnTheWaterDriftsInTheScenesWind) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(R"(
scene:
  wind: { speed: 10, dir: 0, gustiness: 0 }
  nodes:
    - node: water
      type: water
      ground: deep
      level: 0
      wave_amp: 0.1
)");
  ASSERT_TRUE(r.ok) << r.error;
  const SceneNode &n = r.scene.nodes.front();
  cvc::app app;
  seed_scene_wind(app, r.scene, "");
  const int N = 201;
  auto deep = std::make_shared<cvc::height_field>(N, N, -600.0, -600.0, 6.0, 6.0,
                                                  std::vector<float>(std::size_t(N) * N, -20.0f));
  WaterRuntime rt(app, n, "", [deep] { return deep; });
  ASSERT_NE(rt.field(), nullptr);
  EXPECT_TRUE(rt.field()->inertial);
  const std::optional<SceneWind> sw = scene_wind_set(app, "");
  ASSERT_TRUE(sw.has_value());
  if (!jolt())
    return;
  auto run = [&](bool inertial) {
    cvc::physics::world_config c;
    c.backend = cvc::physics::backend::jolt;
    cvc::physics::world w(c);
    cvc::physics::field water = *rt.field();
    water.inertial = inertial;
    w.add_field(water);
    cvc::physics::field air;
    air.kind = cvc::physics::field_kind::flow;
    air.wind = scene_wind_flow(*sw, 0.0);
    w.add_field(air);
    cvc::physics::body_desc d;
    d.shape = cvc::physics::box{{0.5, 0.5, 0.25}};
    d.density = 500.0;
    d.position = {0.0, 0.0, 0.0};
    d.linear_damping = 0.0;
    d.allow_sleeping = false;
    const cvc::physics::body_id b = w.add_body(d);
    w.step(static_cast<std::uint64_t>(30.0 / c.fixed_dt + 0.5)); // 30 s
    return w.state(b).position;
  };
  const cvc::physics::vec3 drifted = run(true), held = run(false);
  std::printf("[water] a crate on the water in a 10 m/s wind, 30 s: %.2f m downwind (%.2f m "
              "across); damped in every direction, %.2f m\n",
              drifted.x, drifted.y, held.x);
  EXPECT_GT(drifted.x, 3.0) << "it drifts downwind, about 0.15 m/s";
  // The waves' spread of directions carries it to and fro across the wind too.
  EXPECT_LT(std::fabs(drifted.y), 0.5 * drifted.x);
  EXPECT_LT(std::fabs(held.x), 0.5) << "the old damping held it";
}

TEST(AriadneSceneWorld, RegenerateMakesANewWorldAndSwapsItsBodies) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  std::shared_ptr<const cvc::world::generated_world> first = w->generated_world("world");
  ASSERT_NE(first, nullptr);

  // An edit alone only marks the world pending (world.auto is off).
  cvc::state::instance(app)("world.seed").value("11");
  w->sync(&warnings);
  EXPECT_EQ(w->generated_world("world"), first);
  EXPECT_EQ(val(app, "world.pending"), "1");

  // Regenerate makes the new world at once, and the node's bodies are its colliders now.
  cvc::state::instance(app)("world.request").value("regenerate");
  w->sync(&warnings);
  std::shared_ptr<const cvc::world::generated_world> second = w->generated_world("world");
  ASSERT_NE(second, nullptr);
  EXPECT_NE(second, first);
  EXPECT_EQ(second->params.seed, 11u);
  EXPECT_EQ(val(app, "world.request"), "");
  EXPECT_EQ(val(app, "world.pending"), "0");
  EXPECT_EQ(w->bodies_of("world").size(), collide_items(*second) + kEdgeWalls);
  EXPECT_EQ(w->world().body_count(), collide_items(*second) + kEdgeWalls + 1);
  EXPECT_TRUE(w->body("ball").valid());
}

TEST(AriadneSceneWorld, AWorldNodesGridFollowsItsWorld) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  // The node's world, and the navigator's grid over its terrain.
  std::uint64_t rev = 0;
  ASSERT_NE(w->world_geometry("world", &rev), nullptr);
  EXPECT_EQ(rev, 1u);
  EXPECT_EQ(w->world_geometry("ball"), nullptr); // a node with a body of its own makes no world
  std::shared_ptr<const cvc::nav::world_grid> g = w->grid("world", 5.0, 0.0, &warnings);
  ASSERT_NE(g, nullptr);
  const std::shared_ptr<const cvc::height_field> terrain = w->generated_world("world")->terrain;
  EXPECT_DOUBLE_EQ(g->min_x, terrain->x0());
  EXPECT_DOUBLE_EQ(g->cell(), 5.0);
  EXPECT_GT(g->occupied_count(), static_cast<std::size_t>(2 * (g->rows + g->cols) - 4));
  // Made once per world, cell and half.
  EXPECT_EQ(w->grid("world", 5.0), g);
  std::shared_ptr<const cvc::nav::world_grid> cropped = w->grid("world", 5.0, 60.0);
  ASSERT_NE(cropped, nullptr);
  EXPECT_NE(cropped, g);
  EXPECT_EQ(cropped->rows, 25);
  EXPECT_EQ(w->grid("ball", 5.0), nullptr);
  // A new world is a new grid.
  cvc::state::instance(app)("world.seed").value("11");
  cvc::state::instance(app)("world.request").value("regenerate");
  w->sync(&warnings);
  w->world_geometry("world", &rev);
  EXPECT_EQ(rev, 2u);
  std::shared_ptr<const cvc::nav::world_grid> g2 = w->grid("world", 5.0);
  ASSERT_NE(g2, nullptr);
  EXPECT_NE(g2, g);
}

TEST(AriadneSceneWorld, ADataNodesBodiesComeWithItsDataset) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(R"(
scene:
  physics: {}
  nodes:
    - node: city
      source: { data: city }
      body: {}
)");
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  EXPECT_TRUE(w->bodies_of("city").empty()); // nothing loaded yet
  w->sync(&warnings);
  EXPECT_TRUE(w->bodies_of("city").empty());

  // The dataset is ready: its terrain becomes the node's body.
  cvc::state &root = cvc::state::instance(app);
  root("data.city.terrain")
      .data(std::shared_ptr<const cvc::height_field>(
          std::make_shared<cvc::height_field>(3, 3, -10.0, -10.0, 10.0, 10.0)));
  root("data.city.rev").value("1");
  root("data.city.status").value("ready");
  w->sync(&warnings);
  ASSERT_EQ(w->bodies_of("city").size(), 1u + kEdgeWalls);
  const auto first = w->body("city");
  w->sync(&warnings); // the same rev: nothing changes
  EXPECT_EQ(w->body("city"), first);

  // A reload (a new rev) swaps it; the old body goes.
  root("data.city.terrain")
      .data(std::shared_ptr<const cvc::height_field>(
          std::make_shared<cvc::height_field>(5, 5, -10.0, -10.0, 5.0, 5.0)));
  root("data.city.rev").value("2");
  w->sync(&warnings);
  ASSERT_EQ(w->bodies_of("city").size(), 1u + kEdgeWalls);
  EXPECT_EQ(w->world().body_count(), 1u + kEdgeWalls);
  EXPECT_FALSE(w->world().contains(first));

  // Without the physics: block a data node's body warns, as cvcGL does.
  LoadResult bare = load_string(app, R"(
scene:
  nodes:
    - node: city
      source: { data: city }
      body: {}
)");
  ASSERT_TRUE(bare.ok) << bare.error;
  std::vector<std::string> bare_warnings;
  EXPECT_EQ(SceneWorld::from_scene(app, bare.scene, "", "", &bare_warnings), nullptr);
  EXPECT_TRUE(any_contains(bare_warnings, "needs the scene's physics: block"));
}

namespace {

// Three worlds a scene can be, and a ball that falls on whichever is on.
const char *kWorlds = R"(
scene:
  physics: {}
  world: { source: flat, cell: 4 }
  nodes:
    - node: land
      type: generated_world
      world: generated
      seed: 5
      half: 150
      trees: 4
      rocks: 2
      buildings: 4
      body: {}
    - node: hill
      world: terrain
      source:
        heightfield:
          size: 40
          resolution: 21
          layers:
            - { kind: dome, amplitude: 2.0, radius: 10 }
      body: static
    - node: square
      world: flat
      source: { box: { size: [60, 60, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
    - node: ball
      source: { sphere: 0.5 }
      transform: { position: [0, 0, 5] }
      body: { density: 400 }
)";

} // namespace

TEST(AriadneSceneWorld, AWorldNodesVisibilityFollowsItsWorld) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(kWorlds);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.scene.world.present);
  EXPECT_EQ(r.scene.world.source, "flat");
  EXPECT_DOUBLE_EQ(r.scene.world.cell, 4.0);
  EXPECT_FALSE(r.scene.world.thread); // the frame's thread unless the document asks
  {
    std::string threaded = kWorlds;
    threaded.replace(threaded.find("cell: 4 }"), 9, "cell: 4, thread: true }");
    const LoadResult t = fresh_load(threaded);
    ASSERT_TRUE(t.ok) << t.error;
    EXPECT_TRUE(t.scene.world.thread);
  }
  ASSERT_EQ(r.scene.nodes.size(), 4u);
  EXPECT_EQ(r.scene.nodes[0].world, "generated");
  EXPECT_EQ(r.scene.nodes[0].visible_bind, "scene.world.on.land");
  EXPECT_FALSE(r.scene.nodes[0].visible_default);     // not the world on at the start
  EXPECT_TRUE(r.scene.nodes[2].visible_default);      // the flat one is
  EXPECT_TRUE(r.scene.nodes[3].visible_bind.empty()); // the ball is in every world
  EXPECT_TRUE(scene_has_world(r.scene));
}

// A flat world's grid has what stands on its ground blocked: its other static nodes, under their
// footprints, where they rise 0.5 m or more over it. A kerb lower than that and a body that moves
// block nothing, and the grid is the same one from call to call (a new one lays a fleet out again).
TEST(AriadneSceneWorld, WhatStandsOnAFlatGroundBlocksItsGrid) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(R"(
scene:
  physics: {}
  world: { source: city, cell: 2 }
  nodes:
    - node: ground
      world: city
      source: { box: { size: [60, 60, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
    - node: block
      world: city
      source: { box: { size: [10, 10, 8] } }
      transform: { position: [12, 12, 4] }
      body: static
    - node: kerb
      world: city
      source: { box: { size: [10, 2, 0.2] } }
      transform: { position: [-12, -12, 0.1] }
      body: static
    - node: crate
      world: city
      source: { box: { size: [4, 4, 4] } }
      transform: { position: [-12, 12, 2] }
      body: { mass: 100 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  EXPECT_EQ(val(app, "scene.world.kind"), "flat");
  std::shared_ptr<const cvc::nav::world_grid> g;
  std::shared_ptr<const cvc::height_field> terrain;
  w->vehicle_ground(g, terrain);
  ASSERT_NE(g, nullptr);
  EXPECT_TRUE(g->occupied(12.0, 12.0)) << "the block's middle";
  EXPECT_TRUE(g->occupied(16.0, 8.0)) << "inside its edge";
  EXPECT_FALSE(g->occupied(20.0, 12.0)) << "past it";
  EXPECT_FALSE(g->occupied(0.0, 0.0));
  EXPECT_FALSE(g->occupied(-12.0, -12.0)) << "the kerb is 0.2 m: driven over";
  EXPECT_FALSE(g->occupied(-12.0, 12.0)) << "the crate moves";
  // The ground's own grid is the open walled square; the world's has the block's 5 x 5 samples
  // (8 to 16 m each way at 2 m) more, and scene.world.grid says so.
  const std::shared_ptr<const cvc::nav::world_grid> ground = w->grid("ground", 2.0);
  ASSERT_NE(ground, nullptr);
  EXPECT_FALSE(ground->occupied(12.0, 12.0));
  EXPECT_EQ(g->occupied_count(), ground->occupied_count() + 25);
  EXPECT_EQ(val(app, "scene.world.grid.occupied"), std::to_string(g->occupied_count()));
  std::shared_ptr<const cvc::nav::world_grid> again;
  w->vehicle_ground(again, terrain);
  EXPECT_EQ(again, g) << "the same grid while the world is";
}

TEST(AriadneSceneWorld, TheScenesWorldsAreOnOneAtATime) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(kWorlds);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  // The block's world is on; the others' bodies are out.
  EXPECT_EQ(w->world_on(), "flat");
  EXPECT_EQ(val(app, "scene.world.source"), "flat");
  EXPECT_EQ(val(app, "scene.world.sources"), "generated\nterrain\nflat");
  EXPECT_EQ(val(app, "scene.world.kind"), "flat");
  EXPECT_EQ(val(app, "scene.world.node"), "square");
  EXPECT_EQ(val(app, "scene.world.ready"), "1");
  EXPECT_EQ(val(app, "scene.world.rev"), "1");
  EXPECT_EQ(val(app, "scene.world.on.square"), "1");
  EXPECT_EQ(val(app, "scene.world.on.land"), "0");
  EXPECT_EQ(val(app, "scene.world.on.hill"), "0");
  EXPECT_EQ(w->bodies_of("square").size(), 1u);
  EXPECT_TRUE(w->bodies_of("land").empty());
  EXPECT_TRUE(w->bodies_of("hill").empty());
  EXPECT_TRUE(w->body("ball").valid());
  // The flat ground's grid: its 60 m footprint at 4 m.
  EXPECT_EQ(val(app, "scene.world.grid.rows"), "16");
  EXPECT_NE(val(app, "scene.world.grid.summary").find("16 x 16 at 4 m"), std::string::npos)
      << val(app, "scene.world.grid.summary");

  // The key switches the world: the generated one's colliders come in, the square's go.
  cvc::state::instance(app)("scene.world.source").value("generated");
  w->sync(&warnings);
  EXPECT_EQ(w->world_on(), "generated");
  const std::shared_ptr<const cvc::world::generated_world> gw = w->generated_world("land");
  ASSERT_NE(gw, nullptr);
  EXPECT_EQ(w->bodies_of("land").size(), collide_items(*gw) + kEdgeWalls);
  EXPECT_TRUE(w->bodies_of("square").empty());
  EXPECT_EQ(val(app, "scene.world.kind"), "generated");
  EXPECT_EQ(val(app, "scene.world.rev"), "2");
  EXPECT_EQ(val(app, "scene.world.on.land"), "1");
  EXPECT_EQ(val(app, "scene.world.on.square"), "0");
  EXPECT_EQ(w->world().body_count(), collide_items(*gw) + kEdgeWalls + 1);
  // A new world from the one on is a new revision.
  cvc::state::instance(app)("world.request").value("randomize");
  w->sync(&warnings);
  EXPECT_EQ(val(app, "scene.world.rev"), "3");
  EXPECT_EQ(w->bodies_of("land").size(), collide_items(*w->generated_world("land")) + kEdgeWalls);

  // set_world: the terrain, its grid its field's.
  EXPECT_TRUE(w->set_world("terrain", &warnings));
  EXPECT_EQ(val(app, "scene.world.source"), "terrain");
  EXPECT_EQ(w->bodies_of("hill").size(), 1u);
  EXPECT_TRUE(w->bodies_of("land").empty());
  EXPECT_EQ(val(app, "scene.world.grid.rows"), "11"); // 40 m at 4 m
  EXPECT_EQ(w->world().body_count(), 2u);
  // A name no node has: warned once, and the world on stays.
  warnings.clear();
  EXPECT_FALSE(w->set_world("nosuch", &warnings));
  cvc::state::instance(app)("scene.world.source").value("nosuch");
  w->sync(&warnings);
  w->sync(&warnings);
  EXPECT_EQ(w->world_on(), "terrain");
  std::size_t said = 0;
  for (const std::string &s : warnings)
    said += s.find("no world called 'nosuch'") != std::string::npos ? 1 : 0;
  EXPECT_EQ(said, 2u); // set_world's, and the key's once
  // Restart keeps the world on, and only it.
  w->restart(&warnings);
  EXPECT_EQ(w->bodies_of("hill").size(), 1u);
  EXPECT_TRUE(w->bodies_of("square").empty());
  EXPECT_TRUE(w->bodies_of("land").empty());
  EXPECT_EQ(w->world().body_count(), 2u);
}

TEST(AriadneSceneWorld, PhysicsOffHoldsTheWorldStill) {
  cvc::app app;
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_string(app, kScene);
  ASSERT_TRUE(r.ok) << r.error;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  EXPECT_EQ(val(app, "physics.enabled"), "1"); // seeded on
  SceneClockDriver clock(app, resolved_clock(r.scene));
  const auto run = [&](int frames) {
    for (int i = 0; i < frames; ++i) {
      clock.drive(1.0 / 60.0);
      w->follow(app.world_clock());
    }
  };
  run(30);
  const std::uint64_t t1 = w->world().tick();
  const cvc::physics::body_state c1 = w->world().state(w->body("crate"));
  EXPECT_GT(t1, 0u);
  // Off: the clock runs on, the world holds still.
  cvc::state::instance(app)("physics.enabled").value("0");
  run(60);
  EXPECT_EQ(w->world().tick(), t1);
  EXPECT_EQ(w->world().state(w->body("crate")).position.z, c1.position.z);
  // On again: it carries on from there, without catching up the second it was off.
  cvc::state::instance(app)("physics.enabled").value("1");
  run(1);
  EXPECT_GT(w->world().tick(), t1);
  EXPECT_LE(w->world().tick(), t1 + 4);
  // The stats: a history of step times, and the bodies by node.
  run(20);
  const std::string history = val(app, "physics.stats.step_ms_history");
  EXPECT_GE(std::count(history.begin(), history.end(), ','), 10);
  const std::string nodes = val(app, "physics.stats.nodes");
  EXPECT_NE(nodes.find("terrain  1  0"), std::string::npos) << nodes;
  EXPECT_NE(nodes.find("crate  1  "), std::string::npos) << nodes;
  EXPECT_NE(nodes.find("ball  1  "), std::string::npos) << nodes;
}

// ---------------------------------------------------------------------------------------------
// The world's vehicles (ARIADNE_WORLDS.md section 14, L2): archetypes from the world: block,
// spawned as Jolt vehicles into the scene's own physics world.

namespace {

// Two worlds, a crate, and a world: block with three vehicles.
const char *kVehicles = R"(
world:
  vehicles:
    archetypes:
      humvee:
        vehicle: humvee
        ranges: { mass: [2000, 3500], max_speed: [5, 20] }
        controllers: [nav@1, none]
      racer:
        vehicle: { preset: roboracer, max_speed: 6 }
        look: { file: racer.glb, scale: 2, yaw: 90, z: -0.05 }
        controllers: [none]
      walker:
        plant: kinematic
        vehicle: humvee
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [120, 120, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
    - node: field
      world: field
      source: { box: { size: [80, 80, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
    - node: crate
      source: { box: { size: [1, 1, 1] } }
      transform: { position: [40, 40, 2] }
      body: { mass: 10 }
)";

// A loaded scene with its world: block's vehicles, as AppRuntime gives it.
LoadResult load_vehicles(const char *text) {
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, text);
  if (r.ok)
    if (const Value *world = find_world_block(r)) {
      world_rules rules = default_world_rules();
      const std::string e = parse_world_block(*world, rules);
      EXPECT_EQ(e, "");
      r.scene.vehicles = rules.vehicles;
    }
  return r;
}

double planar(const entity_info &a, double x, double y) { return std::hypot(a.x - x, a.y - y); }

} // namespace

TEST(AriadneWorldVehicles, TheWorldBlockDeclaresVehicles) {
  REQUIRE_YAML();
  LoadResult r = load_vehicles(kVehicles);
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.vehicles.size(), 3u);
  const vehicle_archetype &h = r.scene.vehicles[0];
  EXPECT_EQ(h.id, "humvee");
  EXPECT_EQ(h.plant, "jolt");
  EXPECT_EQ(h.look.kind, ""); // the default: the Humvee model when installed, else the box
  EXPECT_EQ(h.ranges.at("mass"), (std::pair<double, double>{2000, 3500}));
  EXPECT_EQ(h.controllers, (std::vector<std::string>{"nav@1", "none"}));
  const vehicle_archetype &rr = r.scene.vehicles[1];
  EXPECT_EQ(rr.preset, "roboracer");
  EXPECT_EQ(rr.overrides.at("max_speed"), 6.0);
  EXPECT_EQ(rr.look.kind, "file");
  EXPECT_EQ(rr.look.path, "racer.glb");
  EXPECT_EQ(rr.look.yaw, 90.0);
  EXPECT_EQ(r.scene.vehicles[2].plant, "kinematic");

  // The avatars are as they were: the vehicles are a list of their own.
  world_rules rules = default_world_rules();
  EXPECT_EQ(parse_world_block(*find_world_block(r), rules), "");
  EXPECT_EQ(rules.avatar().id, "person");
  ASSERT_NE(rules.find_vehicle("racer"), nullptr);

  // What is wrong is said.
  const auto error = [](const std::string &archetype) {
    cvc::app app; // its own, with the world: block
    register_world_block(app);
    LoadResult bad =
        load_string(app, "world:\n  vehicles:\n    archetypes:\n      v: " + archetype +
                             "\nscene:\n  nodes: []\n");
    world_rules x = default_world_rules();
    const Value *block = find_world_block(bad);
    return block ? parse_world_block(*block, x) : std::string("no world: block");
  };
  EXPECT_NE(error("{ vehicle: tank }").find("not a preset"), std::string::npos);
  EXPECT_NE(error("{ plant: hover }").find("plant 'hover'"), std::string::npos);
  EXPECT_NE(error("{ controllers: [walker@1] }").find("nav@1, none, external or pose"),
            std::string::npos);
  EXPECT_NE(error("{ plant: jolt:roboracer }").find("only dynamic, dynamic4w and dynamicboat"),
            std::string::npos);
  EXPECT_NE(error("{ plant: dynamic4w:roboracer, vehicle: humvee }").find("names preset"),
            std::string::npos);
  EXPECT_EQ(error("{ plant: dynamic4w:roboracer }"), "");
  EXPECT_NE(error("{ ranges: { mass: [10, 5] } }").find("ranges: mass"), std::string::npos);
  EXPECT_NE(error("{ look: { file: '' } }").find("names nothing"), std::string::npos);
  EXPECT_EQ(error("{ vehicle: roboracer }"), "");
}

namespace {

// An environment variable set for a scope, and put back after.
struct EnvFor {
  std::string name, old;
  bool had = false;
  EnvFor(const char *n, const std::string &value) : name(n) {
    if (const char *v = std::getenv(n)) {
      had = true;
      old = v;
    }
    set(value);
  }
  ~EnvFor() { set(had ? old : std::string()); }
  void set(const std::string &v) {
#ifdef _WIN32
    _putenv_s(name.c_str(), v.c_str());
#else
    if (v.empty())
      unsetenv(name.c_str());
    else
      setenv(name.c_str(), v.c_str(), 1);
#endif
  }
};

} // namespace

TEST(AriadneWorldVehicles, LooksAreFoundWhereTheyAre) {
  cvc::app app;
  // A prefix with the vehicle-humvee package's model where cvcpkg puts it.
  const TempPath prefix("ariadne_world_vehicles_prefix");
  fs::create_directories(prefix / "share" / "cvc-scenes" / "shared");
  std::ofstream(prefix / "share" / "cvc-scenes" / "shared" / "Humvee.glb") << "glb";
  EnvFor bundle("CVC_NAV_BUNDLE", "");
  EnvFor env("CVC_PREFIX", prefix.string());
  const std::string humvee = find_vehicle_model("humvee");
  EXPECT_NE(humvee.find("Humvee.glb"), std::string::npos) << humvee;
  EXPECT_EQ(find_vehicle_model("no_such_vehicle.glb"), "");
  // A name without an extension is its .glb (the vehicle-tactical-boat package's TacticalBoat).
  std::ofstream(prefix / "share" / "cvc-scenes" / "shared" / "TacticalBoat.glb") << "glb";
  const std::string boat = find_vehicle_model("TacticalBoat");
  EXPECT_NE(boat.find("TacticalBoat.glb"), std::string::npos) << boat;
  EXPECT_EQ(find_vehicle_model("TacticalBoat.glb"), boat);

  std::vector<vehicle_archetype> v(6);
  v[0].id = "humvee"; // no look: the model, fitted
  v[1].id = "racer";  // no look and no model: its box
  v[1].preset = "roboracer";
  v[2].id = "tank"; // a model that is not installed: its box, and a warning
  v[2].look.kind = "model";
  v[2].look.path = "tank";
  v[3].id = "beside"; // a file beside the document
  v[3].look.kind = "file";
  v[3].look.path = "car.glb";
  v[4].id = "asset"; // a document asset's file
  v[4].look.kind = "asset";
  v[4].look.path = "car";
  v[5].id = "patrol"; // no look, the tactical boat preset: its model, fitted
  v[5].plant = "dynamicboat";
  v[5].preset = "tactical";
  SceneAsset car;
  car.id = "car";
  car.source.source_file = "models/car.glb";
  car.source.base_dir = (prefix / "doc").string();
  std::vector<std::string> warnings;
  resolve_vehicle_looks(v, (prefix / "doc").string(), {car}, &warnings);
  EXPECT_EQ(v[0].look.kind, "file");
  EXPECT_EQ(v[0].look.path, humvee);
  EXPECT_TRUE(v[0].look.fit);
  EXPECT_EQ(v[1].look.kind, "box");
  EXPECT_EQ(v[5].look.kind, "file");
  EXPECT_EQ(v[5].look.path, boat);
  EXPECT_TRUE(v[5].look.fit);
  EXPECT_EQ(v[2].look.kind, "box");
  EXPECT_TRUE(any_contains(warnings, "model 'tank' is not installed"));
  EXPECT_EQ(fs::path(v[3].look.path), prefix / "doc" / "car.glb");
  EXPECT_FALSE(v[3].look.fit);
  EXPECT_EQ(v[4].look.kind, "file");
  EXPECT_EQ(fs::path(v[4].look.path), prefix / "doc" / "models" / "car.glb");

  // `model:` in the world: block.
  REQUIRE_YAML();
  register_world_block(app);
  LoadResult r = load_string(app, "world:\n  vehicles:\n    archetypes:\n      h: { look: { model: "
                                  "humvee, yaw: 180 } }\nscene:\n  nodes: []\n");
  world_rules rules = default_world_rules();
  ASSERT_NE(find_world_block(r), nullptr);
  EXPECT_EQ(parse_world_block(*find_world_block(r), rules), "");
  EXPECT_EQ(rules.vehicles[0].look.kind, "model");
  EXPECT_EQ(rules.vehicles[0].look.path, "humvee");
  EXPECT_TRUE(rules.vehicles[0].look.fit);
  EXPECT_EQ(rules.vehicles[0].look.yaw, 180.0);
}

// The Humvee in parts (vehicle-humvee 1.0.0+cvc.5's humvee/chassis.glb, humvee/wheel.glb and
// humvee/rig.json beside Humvee.glb): a humvee with no look:, or `model: humvee` unplaced, resolves
// to a parted file look of the three, keeping the one-piece model's file; a placed model, a file
// named, and an install without all three keep the one piece.
TEST(AriadneWorldVehicles, TheHumveeIsInPartsWhereTheyAreInstalled) {
  const TempPath prefix("ariadne_world_vehicles_humvee_parts");
  const fs::path shared = prefix / "share" / "cvc-scenes" / "shared";
  std::error_code ec;
  fs::remove_all(prefix, ec);
  fs::create_directories(shared / "humvee");
  for (const char *f : {"Humvee.glb", "humvee/chassis.glb", "humvee/wheel.glb", "humvee/rig.json"})
    std::ofstream(shared / f) << "x";
  EnvFor bundle("CVC_NAV_BUNDLE", "");
  EnvFor env("CVC_PREFIX", prefix.string());
  EnvFor cvcpkg("CVCPKG_PREFIX", "");
  EnvFor conda("CONDA_PREFIX", "");
  const std::string one_piece = find_vehicle_model("humvee");
  ASSERT_NE(one_piece.find("Humvee.glb"), std::string::npos) << one_piece;

  const auto archetypes = [] {
    std::vector<vehicle_archetype> v(6);
    v[0].id = "default"; // no look: the parts
    v[1].id = "model";   // model: humvee, unplaced: the parts
    v[1].look.kind = "model";
    v[1].look.path = "humvee";
    v[1].look.fit = true;
    v[2].id = "turned"; // model: humvee, yaw: 180: the one piece (a parted look takes no yaw)
    v[2].look = v[1].look;
    v[2].look.yaw = 180.0;
    v[3].id = "lifted"; // model: humvee, z: 0.2: the one piece
    v[3].look = v[1].look;
    v[3].look.z = 0.2;
    v[4].id = "file"; // file: Humvee.glb: that file
    v[4].look.kind = "file";
    v[4].look.path = "Humvee.glb";
    v[5].id = "racer"; // another preset: its box
    v[5].preset = "roboracer";
    return v;
  };
  std::vector<vehicle_archetype> v = archetypes();
  std::vector<std::string> warnings;
  resolve_vehicle_looks(v, (prefix / "doc").string(), {}, &warnings);
  EXPECT_TRUE(warnings.empty());
  for (int k : {0, 1}) {
    const vehicle_look &look = v[k].look;
    SCOPED_TRACE(v[k].id);
    EXPECT_EQ(look.kind, "file");
    EXPECT_TRUE(look.parted());
    EXPECT_TRUE(look.fit);
    EXPECT_EQ(fs::path(look.chassis), shared / "humvee" / "chassis.glb");
    EXPECT_EQ(fs::path(look.wheel), shared / "humvee" / "wheel.glb");
    EXPECT_EQ(fs::path(look.rig_file), shared / "humvee" / "rig.json");
    EXPECT_TRUE(look.rig.hubs.empty()) << "the rig is its file's, read when it is drawn";
    EXPECT_EQ(look.path, one_piece) << "the one piece kept, for a relay's clients";
  }
  for (int k : {2, 3}) {
    SCOPED_TRACE(v[k].id);
    EXPECT_FALSE(v[k].look.parted());
    EXPECT_EQ(v[k].look.kind, "file");
    EXPECT_EQ(v[k].look.path, one_piece);
  }
  EXPECT_EQ(v[2].look.yaw, 180.0);
  EXPECT_EQ(v[3].look.z, 0.2);
  EXPECT_FALSE(v[4].look.parted());
  EXPECT_EQ(fs::path(v[4].look.path), prefix / "doc" / "Humvee.glb");
  EXPECT_EQ(v[5].look.kind, "box");

  // Resolved again (WorldVehicles resolves what a host passes it): the same.
  std::vector<vehicle_archetype> again = {v[0]};
  resolve_vehicle_looks(again, "", {});
  EXPECT_EQ(again[0].look, v[0].look);

  // A relay passes the look on as its kind and file: the one piece, by its file's name.
  EXPECT_EQ(fs::path(v[0].look.path).filename().string(), "Humvee.glb");

  // A host's own vehicles (a nav_swarm's agents, nav_scrub's runs) take the same look by name.
  EXPECT_EQ(vehicle_look_named("humvee"), v[0].look);
  const vehicle_look by_file = vehicle_look_named((shared / "Humvee.glb").string());
  EXPECT_EQ(by_file.kind, "file");
  EXPECT_FALSE(by_file.parted()) << "a file named is that file";
  EXPECT_TRUE(by_file.fit);
  std::vector<std::string> named_warnings;
  EXPECT_EQ(vehicle_look_named("no_such_vehicle", &named_warnings).kind, "box");
  EXPECT_TRUE(any_contains(named_warnings, "model 'no_such_vehicle' is not installed"));

  // An install without all three (no rig): the one piece.
  fs::remove(shared / "humvee" / "rig.json", ec);
  v = archetypes();
  resolve_vehicle_looks(v, "", {});
  for (int k : {0, 1}) {
    SCOPED_TRACE(v[k].id);
    EXPECT_FALSE(v[k].look.parted());
    EXPECT_EQ(v[k].look.kind, "file");
    EXPECT_EQ(v[k].look.path, one_piece);
    EXPECT_TRUE(v[k].look.fit);
  }
  // Neither: the box (and `model: humvee`'s warning), unless this program's own prefix has one.
  fs::remove_all(shared, ec);
  if (find_vehicle_model("humvee").empty()) {
    v = archetypes();
    warnings.clear();
    resolve_vehicle_looks(v, "", {}, &warnings);
    EXPECT_EQ(v[0].look.kind, "box");
    EXPECT_EQ(v[1].look.kind, "box");
    EXPECT_TRUE(any_contains(warnings, "model 'humvee' is not installed"));
  }
  fs::remove_all(prefix, ec);
}

// A look from a document's data: entry: `look: { data: NAME, file: FILE }` parses to a data look,
// fitted unless fit: false, and resolve_vehicle_looks copies the entry's source and path: into it,
// so the look is whole without the document (a client draws it from the same package); the loader
// gives the scene the entries, their relative sources made absolute.
TEST(AriadneWorldVehicles, LooksComeFromADataPackage) {
  REQUIRE_YAML();
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, R"(
data:
  humvee: { uri: cvcpkg://cy-pca/vehicle-humvee, path: share/cvc-scenes/shared, load: lazy }
  local: { uri: models/pkg, load: lazy }
world:
  vehicles:
    archetypes:
      h: { vehicle: humvee, look: { data: humvee, file: Humvee.glb } }
      flat: { look: { file: car.glb, data: local, fit: false, texture: false } }
      lost: { look: { data: no_such_entry, file: x.glb } }
scene:
  nodes: []
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.data.size(), 2u);
  EXPECT_EQ(r.scene.data[0].name, "humvee");
  EXPECT_EQ(r.scene.data[0].uri, "cvcpkg://cy-pca/vehicle-humvee");
  EXPECT_EQ(r.scene.data[0].path, "share/cvc-scenes/shared");
  world_rules rules = default_world_rules();
  ASSERT_NE(find_world_block(r), nullptr);
  EXPECT_EQ(parse_world_block(*find_world_block(r), rules), "");
  ASSERT_EQ(rules.vehicles.size(), 3u);
  EXPECT_EQ(rules.vehicles[0].look.kind, "data");
  EXPECT_EQ(rules.vehicles[0].look.data, "humvee");
  EXPECT_EQ(rules.vehicles[0].look.path, "Humvee.glb");
  EXPECT_TRUE(rules.vehicles[0].look.fit);
  EXPECT_EQ(rules.vehicles[1].look.kind, "data") << "data: and file: in either order";
  EXPECT_FALSE(rules.vehicles[1].look.fit);
  EXPECT_TRUE(rules.vehicles[0].look.texture) << "a model wears its texture by default";
  EXPECT_FALSE(rules.vehicles[1].look.texture) << "texture: false: in its entity's colours";
  std::vector<std::string> warnings;
  resolve_vehicle_looks(rules.vehicles, "", r.scene.assets, &warnings, r.scene.data);
  EXPECT_EQ(rules.vehicles[0].look.uri, "cvcpkg://cy-pca/vehicle-humvee");
  EXPECT_EQ(rules.vehicles[0].look.subpath, "share/cvc-scenes/shared");
  EXPECT_EQ(rules.vehicles[0].look.path, "Humvee.glb");
  EXPECT_EQ(rules.vehicles[2].look.kind, "box");
  EXPECT_TRUE(any_contains(warnings, "no data: entry 'no_such_entry'"));
  // Resolved once, it travels whole: resolving it again (a host that got it resolved) keeps it.
  std::vector<vehicle_archetype> again = {rules.vehicles[0]};
  resolve_vehicle_looks(again, "", {}, nullptr, {});
  EXPECT_EQ(again[0].look.uri, "cvcpkg://cy-pca/vehicle-humvee");
  EXPECT_EQ(again[0].look.kind, "data");
  // data: needs file:.
  LoadResult bad =
      load_string(app, "world:\n  vehicles:\n    archetypes:\n      h: { look: { data: "
                       "humvee } }\nscene:\n  nodes: []\n");
  world_rules br = default_world_rules();
  ASSERT_NE(find_world_block(bad), nullptr);
  EXPECT_NE(parse_world_block(*find_world_block(bad), br).find("data: needs file:"),
            std::string::npos);
  // A document on disk: its relative data sources are made absolute against its directory.
  const TempPath dir("ariadne_data_looks");
  fs::create_directories(dir);
  const fs::path doc = dir / "doc.ari";
  std::ofstream(doc) << "data:\n  local: { uri: models/pkg }\nscene:\n  nodes: []\n";
  LoadResult onfile = load_file(app, doc.string());
  ASSERT_TRUE(onfile.ok) << onfile.error;
  ASSERT_EQ(onfile.scene.data.size(), 1u);
  // Both sides canonical: the temp directory can come as a short name (C:\Users\RUNNER~1\...)
  // that the loader resolves to the long one.
  EXPECT_EQ(fs::weakly_canonical(fs::path(onfile.scene.data[0].uri)),
            fs::weakly_canonical(dir / "models" / "pkg"));
  std::error_code ec;
  fs::remove_all(dir, ec);
}

// A look in parts: `chassis:`, `wheel:` and `rig:` (inline, or a rig file: YAML, or JSON) parse to
// a parted look, on disk or with `data:` in a package; the rig's hubs, its radius, its steering
// hubs (the front axle's unless steer: names them) and its mirror; its files beside the document;
// the catalog carries it, an inline rig as its text, which reads back.
TEST(AriadneWorldVehicles, ALookInPartsTakesAChassisAWheelAndARig) {
  REQUIRE_YAML();
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, R"(
data:
  parts: { uri: cvcpkg://example/vehicle-parts, path: share/cvc-scenes/rover, load: lazy }
world:
  vehicles:
    archetypes:
      inline:
        look:
          chassis: rover/chassis.glb
          wheel: rover/wheel.glb
          rig:
            radius: 0.4
            hubs: [[1.5, 0.9, 0.4], [1.5, -0.9, 0.4], [-1.5, 0.9, 0.4], [-1.5, -0.9, 0.4]]
            mirror: reflect
      named:
        look:
          chassis: c.obj
          wheel: w.obj
          rig:
            hubs: { order: [fl, fr, rl, rr], xyz: [[1, 1, 0], [1, -1, 0], [-1, 1, 0], [-1, -1, 0]] }
            steer: [rl, 3]
      packed: { look: { data: parts, chassis: chassis.glb, wheel: wheel.glb, rig: rig.json } }
scene:
  nodes: []
)");
  ASSERT_TRUE(r.ok) << r.error;
  world_rules rules = default_world_rules();
  ASSERT_NE(find_world_block(r), nullptr);
  ASSERT_EQ(parse_world_block(*find_world_block(r), rules), "");
  ASSERT_EQ(rules.vehicles.size(), 3u);
  const vehicle_look &in = rules.vehicles[0].look;
  EXPECT_TRUE(in.parted());
  EXPECT_EQ(in.kind, "file");
  EXPECT_TRUE(in.fit);
  EXPECT_EQ(in.chassis, "rover/chassis.glb");
  EXPECT_EQ(in.wheel, "rover/wheel.glb");
  EXPECT_EQ(in.rig_file, "");
  ASSERT_EQ(in.rig.hubs.size(), 4u);
  EXPECT_EQ(in.rig.hubs[1], (std::array<double, 3>{1.5, -0.9, 0.4}));
  EXPECT_EQ(in.rig.radius, 0.4);
  EXPECT_EQ(in.rig.steers, (std::vector<bool>{true, true, false, false})) << "the front axle's";
  EXPECT_EQ(in.rig.mirror, "reflect");
  EXPECT_FALSE(in.rig.y_up);
  const vehicle_look &named = rules.vehicles[1].look;
  EXPECT_EQ(named.rig.steers, (std::vector<bool>{false, false, true, true})) << "by name, by index";
  EXPECT_EQ(named.rig.radius, 0.0) << "none given: the wheel mesh's";
  EXPECT_EQ(named.rig.mirror, "turn");
  const vehicle_look &packed = rules.vehicles[2].look;
  EXPECT_EQ(packed.kind, "data");
  EXPECT_TRUE(packed.parted());
  EXPECT_EQ(packed.rig_file, "rig.json");
  EXPECT_TRUE(packed.rig.hubs.empty()) << "read by the view, from the package";

  // Resolved: files beside the document; a data look's package copied in.
  const TempPath dir("ariadne_parted_look");
  fs::create_directories(dir / "rover");
  std::ofstream(dir / "rover" / "chassis.glb") << "x";
  std::vector<std::string> warnings;
  resolve_vehicle_looks(rules.vehicles, dir.string(), r.scene.assets, &warnings, r.scene.data);
  EXPECT_EQ(fs::path(rules.vehicles[0].look.chassis), dir / "rover" / "chassis.glb");
  EXPECT_EQ(fs::path(rules.vehicles[0].look.wheel), dir / "rover" / "wheel.glb")
      << "not there, nor installed: beside the document still";
  EXPECT_EQ(rules.vehicles[2].look.uri, "cvcpkg://example/vehicle-parts");
  EXPECT_EQ(rules.vehicles[2].look.subpath, "share/cvc-scenes/rover");
  EXPECT_EQ(rules.vehicles[2].look.chassis, "chassis.glb") << "in the package";
  EXPECT_TRUE(warnings.empty());

  // The catalog: each part, an inline rig as its text, which reads back whole.
  cvc::physics::world_config c;
  c.backend = cvc::physics::backend::null;
  cvc::physics::world world(c);
  WorldVehicles v(&app, world, rules.vehicles, "vehicles", "entities");
  EXPECT_EQ(fs::path(val(app, "vehicles.archetypes.inline.look.chassis")),
            dir / "rover" / "chassis.glb");
  EXPECT_EQ(val(app, "vehicles.archetypes.packed.look.rig"), "rig.json");
  const std::string text = val(app, "vehicles.archetypes.inline.look.rig");
  EXPECT_EQ(text, vehicle_rig_text(rules.vehicles[0].look.rig));
  Value back;
  vehicle_rig again;
  ASSERT_TRUE(parse_value(text, back));
  ASSERT_TRUE(parse_vehicle_rig(back, again));
  EXPECT_EQ(again, rules.vehicles[0].look.rig);
  std::error_code ec;
  fs::remove_all(dir, ec);

  // A rig file's shape: JSON, with its provenance beside the rig (ignored), the radius under
  // wheel:, the hubs under hubs: xyz:, glTF's frame.
  Value json;
  std::string why;
  ASSERT_TRUE(parse_value(R"({
    "source": { "title": "a test rover", "license": "CC0" },
    "frame": "metres",
    "wheel": { "radius": 0.35, "width": 0.2 },
    "hubs": { "order": ["a", "b", "c"], "xyz": [[0.8, 0.3, 1.2], [-0.8, 0.3, 1.2], [0, 0.3, -1]] },
    "up": "y",
    "size": [2, 1.5, 3]
  })",
                          json, &why))
      << why;
  vehicle_rig rig;
  ASSERT_TRUE(parse_vehicle_rig(json, rig, &why)) << why;
  EXPECT_EQ(rig.radius, 0.35);
  EXPECT_TRUE(rig.y_up);
  EXPECT_EQ(rig.steers, (std::vector<bool>{true, true, false})) << "forward is +z in glTF's frame";

  // What is not a rig, or not a parted look.
  for (const auto &[bad, says] : std::vector<std::pair<std::string, std::string>>{
           {"{ hubs: [] }", "hubs:"},
           {"{ hubs: [[1, 2]] }", "three numbers"},
           {"{ hubs: [[1, 0, 0]], radius: -1 }", "radius:"},
           {"{ hubs: [[1, 0, 0]], steer: [front] }", "names no hub"},
           {"{ hubs: [[1, 0, 0]], mirror: flip }", "mirror:"},
           {"{ hubs: [[1, 0, 0]], up: x }", "up:"}}) {
    Value v2;
    ASSERT_TRUE(parse_value(bad, v2));
    std::string w;
    vehicle_rig r2;
    EXPECT_FALSE(parse_vehicle_rig(v2, r2, &w)) << bad;
    EXPECT_NE(w.find(says), std::string::npos) << bad << ": " << w;
  }
  for (const auto &[look, says] : std::vector<std::pair<std::string, std::string>>{
           {"{ chassis: c.glb, rig: r.json }", "needs chassis:, wheel: and rig:"},
           {"{ chassis: c.glb, wheel: w.glb }", "needs chassis:, wheel: and rig:"},
           {"{ model: humvee, chassis: c.glb, wheel: w.glb, rig: r.json }", "drop model:"},
           {"{ chassis: c.glb, wheel: w.glb, rig: { hubs: [] } }", "rig: hubs:"}}) {
    LoadResult bad =
        load_string(app, "world:\n  vehicles:\n    archetypes:\n      h: { look: " + look +
                             " }\nscene:\n  nodes: []\n");
    ASSERT_TRUE(bad.ok) << bad.error;
    world_rules br = default_world_rules();
    EXPECT_NE(parse_world_block(*find_world_block(bad), br).find(says), std::string::npos) << look;
  }
}

TEST(AriadneWorldVehicles, ArchetypeStatsAndSettings) {
  vehicle_archetype a;
  a.id = "humvee";
  a.ranges["mass"] = {2000.0, 3500.0};
  a.ranges["max_speed"] = {5.0, 20.0};
  const cvc::physics::vehicle_desc d = vehicle_desc_of(a);
  // The preset's mass, its top speed held to the range.
  EXPECT_DOUBLE_EQ(d.mass, cvc::physics::vehicle_desc::humvee().mass);
  EXPECT_DOUBLE_EQ(d.max_speed, 20.0);
  // A spawn's settings, held to the ranges.
  EXPECT_DOUBLE_EQ(vehicle_desc_of(a, 9000.0, 1.0).mass, 3500.0);
  EXPECT_DOUBLE_EQ(vehicle_desc_of(a, 9000.0, 1.0).max_speed, 5.0);
  EXPECT_DOUBLE_EQ(vehicle_desc_of(a, 2500.0, 12.0).mass, 2500.0);
  const vehicle_stats s = vehicle_stats_of(cvc::physics::vehicle_desc::humvee());
  EXPECT_NEAR(s.length, 4.84, 1e-9);
  EXPECT_NEAR(s.wheelbase, 3.30, 1e-9);
  EXPECT_GT(s.power_kw, 50.0);
  EXPECT_LT(s.power_kw, 400.0);
  a.preset = "tank";
  EXPECT_THROW(vehicle_desc_of(a), std::invalid_argument);
}

TEST(AriadneWorldVehicles, VehiclesDriveInTheScenesPhysicsWorld) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_vehicles(kVehicles);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles *v = w->vehicles();
  ASSERT_NE(v, nullptr);
  // The catalog, in the document's order, and the panel's keys seeded.
  EXPECT_EQ(val(app, "vehicles.archetypes.names"), "humvee\nracer\nwalker");
  EXPECT_EQ(val(app, "vehicles.archetypes.humvee.length"), "4.84");
  EXPECT_EQ(val(app, "vehicles.archetypes.racer.look.kind"), "file");
  EXPECT_EQ(val(app, "vehicles.archetypes.humvee.ranges.mass.hi"), "3500");
  EXPECT_EQ(val(app, "vehicles.selected"), "humvee");
  EXPECT_NE(val(app, "vehicles.selection.summary").find("4.84 x 2.18"), std::string::npos)
      << val(app, "vehicles.selection.summary");

  w->sync(&warnings); // the ground: the square's grid
  EXPECT_EQ(v->status(), "ready");
  const std::size_t bodies = w->world().body_count();
  entity_spec driver;
  driver.archetype = "humvee";
  driver.name = "Ada";
  driver.team = 2;
  driver.metadata["note"] = "first";
  driver.placed = true;
  driver.x = -30.0;
  driver.y = -30.0;
  std::string why;
  const std::uint64_t a = v->spawn(driver, &why);
  ASSERT_NE(a, 0u) << why;
  entity_spec parked;
  parked.archetype = "racer"; // its first controller: none
  parked.placed = true;
  parked.x = 20.0;
  parked.y = -20.0;
  const std::uint64_t b = v->spawn(parked, &why);
  ASSERT_NE(b, 0u) << why;
  EXPECT_EQ(w->world().vehicle_count(), 2u);
  EXPECT_EQ(w->world().body_count(), bodies + 2); // each chassis is a body in the scene's world
  const std::vector<entity_info> start = v->entities();
  ASSERT_EQ(start.size(), 2u);
  EXPECT_TRUE(start[0].placed);
  EXPECT_EQ(start[0].spec.controller, "nav@1");
  EXPECT_EQ(start[1].spec.controller, "none");
  EXPECT_EQ(start[1].spec.name, "racer 2");
  EXPECT_DOUBLE_EQ(start[1].spec.max_speed, 6.0);

  // The world clock runs them with the scene's bodies: nav@1 drives off, none holds still on the
  // ground.
  SceneClockDriver clock(app, resolved_clock(r.scene));
  for (int i = 0; i < 360; ++i) { // 6 s
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock());
  }
  const std::vector<entity_info> now = v->entities();
  EXPECT_GT(planar(now[0], start[0].x, start[0].y), 5.0) << now[0].x << "," << now[0].y;
  EXPECT_GT(now[0].distance, 5.0);
  EXPECT_GT(now[0].energy_wh, 0.0);
  EXPECT_GT(now[0].wheel_load, 1000.0); // its weight on the square
  EXPECT_LT(planar(now[1], start[1].x, start[1].y), 0.5);
  EXPECT_GT(now[1].z, 0.0);
  EXPECT_LT(now[1].z, 1.0); // a roboracer standing on the square, not through it
  // Their keys and the telemetry.
  EXPECT_EQ(val(app, "entities.ids"), "1,2");
  EXPECT_EQ(val(app, "entities.count"), "2");
  EXPECT_EQ(val(app, "entities.1.name"), "Ada");
  EXPECT_EQ(val(app, "entities.1.team"), "2");
  EXPECT_EQ(val(app, "entities.1.metadata.note"), "first");
  EXPECT_EQ(val(app, "entities.1.controller"), "nav@1");
  EXPECT_EQ(val(app, "entities.2.archetype"), "racer");
  EXPECT_FALSE(val(app, "entities.1.speed").empty());
  const std::string lines = val(app, "physics.stats.vehicles");
  EXPECT_NE(lines.find("1  Ada  "), std::string::npos) << lines;
  EXPECT_NE(lines.find("2  racer 2  "), std::string::npos) << lines;

  // Removed: its vehicle leaves the world and its keys go.
  EXPECT_TRUE(v->despawn(b));
  EXPECT_EQ(w->world().vehicle_count(), 1u);
  clock.drive(1.0 / 60.0);
  w->follow(app.world_clock());
  EXPECT_EQ(val(app, "entities.ids"), "1");
  EXPECT_EQ(cvc::state::instance(app).findDescendant("entities.2"), nullptr);
}

TEST(AriadneWorldVehicles, SpawnsAndRemovesFromTheKeys) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_vehicles(kVehicles);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  cvc::state &st = cvc::state::instance(app);
  w->sync(&warnings);
  // The settings: a fraction of the archetype's range, shown as the vehicle a spawn would make.
  st("vehicles.spawn.mass_t").value("1");
  w->sync(&warnings);
  EXPECT_EQ(val(app, "vehicles.selection.mass"), "3500");
  EXPECT_EQ(val(app, "vehicles.selection.mass_text"), "3500 kg (2000-3500 kg)");
  // A spawn: the panel's keys, then a new request.
  st("vehicles.spawn.name").value("Bo");
  st("vehicles.spawn.team").value("3");
  st("vehicles.spawn.color").value("1,0,0");
  st("vehicles.spawn.color2").value("0,0,1");
  st("vehicles.spawn.metadata").value("call=red one, squad=a");
  st("vehicles.spawn.controller").value("none");
  st("vehicles.spawn.at").value("10,5,90");
  st("vehicles.spawn.request").value("1");
  w->sync(&warnings);
  EXPECT_EQ(val(app, "vehicles.spawn.status"), "spawned 1: Bo")
      << val(app, "vehicles.spawn.status");
  ASSERT_EQ(w->vehicles()->size(), 1u);
  const entity_info e = w->vehicles()->entities()[0];
  EXPECT_EQ(e.spec.team, 3);
  EXPECT_EQ(e.spec.color[0], 1.0f);
  EXPECT_EQ(e.spec.color2[2], 1.0f);
  EXPECT_EQ(e.spec.metadata.at("call"), "red one");
  EXPECT_EQ(e.spec.metadata.at("squad"), "a");
  EXPECT_DOUBLE_EQ(e.spec.mass, 3500.0);
  EXPECT_NEAR(e.yaw, 3.14159265 / 2.0, 0.05);
  // The same request again is not another spawn; a refused one says why.
  w->sync(&warnings);
  EXPECT_EQ(w->vehicles()->size(), 1u);
  st("vehicles.selected").value("racer");
  st("vehicles.spawn.controller").value("nav@1");
  st("vehicles.spawn.request").value("2");
  w->sync(&warnings);
  EXPECT_EQ(val(app, "vehicles.spawn.status"), "vehicle 'racer' does not allow controller 'nav@1'");
  // A plant that is not one is refused; a kinematic one (nav's bicycle) spawns, its chassis box a
  // kinematic body in the physics world (not a vehicle there).
  st("vehicles.selected").value("walker");
  st("vehicles.spawn.controller").value("");
  st("vehicles.spawn.plant").value("hover");
  st("vehicles.spawn.request").value("3");
  w->sync(&warnings);
  EXPECT_NE(val(app, "vehicles.spawn.status").find("no plant 'hover'"), std::string::npos);
  EXPECT_EQ(w->vehicles()->size(), 1u);
  st("vehicles.spawn.plant").value("");
  st("vehicles.spawn.at").value("20,-20");
  st("vehicles.spawn.request").value("4");
  w->sync(&warnings);
  EXPECT_EQ(val(app, "vehicles.spawn.status"), "spawned 2: Bo"); // a kinematic plant
  EXPECT_EQ(w->vehicles()->size(), 2u);
  EXPECT_EQ(w->world().vehicle_count(), 1u);
  EXPECT_EQ(w->vehicles()->entities()[1].plant, "kinematic");
  EXPECT_EQ(w->vehicles()->entities()[1].spec.plant, "kinematic");
  EXPECT_TRUE(w->vehicles()->entities()[1].chassis.valid());
  // Removed by id, then a clear.
  st("vehicles.selected").value("humvee");
  st("vehicles.spawn.at").value("");
  st("vehicles.spawn.request").value("5");
  w->sync(&warnings);
  EXPECT_EQ(w->vehicles()->size(), 3u);
  st("vehicles.remove.id").value("1");
  st("vehicles.remove.request").value("1");
  w->sync(&warnings);
  EXPECT_EQ(w->vehicles()->size(), 2u);
  EXPECT_EQ(w->world().vehicle_count(), 1u); // the humvee; the walker's box is not a vehicle
  st("vehicles.clear.request").value("1");
  w->sync(&warnings);
  EXPECT_EQ(w->vehicles()->size(), 0u);
  EXPECT_EQ(w->world().vehicle_count(), 0u);
}

TEST(AriadneWorldVehicles, RestartAndASwitchPlaceThemAgain) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_vehicles(kVehicles);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles *v = w->vehicles();
  w->sync(&warnings);
  entity_spec s;
  s.archetype = "humvee";
  s.placed = true;
  s.x = -20.0;
  s.y = 10.0;
  ASSERT_NE(v->spawn(s), 0u);
  const entity_info start = v->entities()[0];
  SceneClockDriver clock(app, resolved_clock(r.scene));
  for (int i = 0; i < 240; ++i) {
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock());
  }
  EXPECT_GT(planar(v->entities()[0], start.x, start.y), 3.0);
  // Restart: a fresh physics world, the vehicle back where it started, at rest.
  const std::uint64_t rev = v->revision();
  w->restart(&warnings);
  EXPECT_GT(v->revision(), rev);
  EXPECT_EQ(w->world().vehicle_count(), 1u);
  const entity_info back = v->entities()[0];
  EXPECT_TRUE(back.placed);
  EXPECT_LT(planar(back, start.x, start.y), 0.5);
  EXPECT_NEAR(back.speed, 0.0, 1e-6);
  // Another world: the vehicle on its ground (its start is free there too).
  EXPECT_TRUE(w->set_world("field", &warnings));
  w->sync(&warnings);
  EXPECT_EQ(w->world().vehicle_count(), 1u);
  EXPECT_TRUE(v->entities()[0].placed);
  EXPECT_LT(planar(v->entities()[0], start.x, start.y), 0.5);
}

TEST(AriadneWorldVehicles, AHeadlessAppRuntimeTakesTheDocumentsVehicles) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "");
  const std::vector<std::string> warns = art.load(
      write_doc("vehicles", std::string("requires: [scene.physics]\n") + kVehicles).string());
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  ASSERT_NE(art.scene_world(), nullptr);
  ASSERT_NE(art.scene_world()->vehicles(), nullptr);
  EXPECT_EQ(val(app, "vehicles.archetypes.names"), "humvee\nracer\nwalker");
  // A file look is a path beside the document.
  const std::string path = val(app, "vehicles.archetypes.racer.look.path");
  EXPECT_NE(path.find("ariadne_scene_world_test"), std::string::npos) << path;
  EXPECT_NE(path.find("racer.glb"), std::string::npos) << path;
  cvc::state::instance(app)("vehicles.spawn.request").value("1");
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (art.scene_world()->vehicles()->size() == 0 &&
         std::chrono::steady_clock::now() < deadline) {
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  EXPECT_EQ(art.scene_world()->vehicles()->size(), 1u) << val(app, "vehicles.spawn.status");
  EXPECT_FALSE(any_contains(warns, "world:"));
}

// Vehicles steer around each other (WorldVehicles::set_avoid, on by default): two driving head on
// with their goals swapped pass with more room than they do without it, on one plant and across
// two (the other plant's vehicles are the navigator's foreign agents).
namespace {
const char *kAvoid = R"(
world:
  vehicles:
    archetypes:
      car: { plant: kinematic, vehicle: { preset: humvee, max_speed: 6 }, controllers: [nav@1] }
      bike: { plant: dynamic, vehicle: { preset: humvee, max_speed: 6 }, controllers: [nav@1] }
scene:
  physics: {}
  world: { source: square, cell: 1 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [120, 120, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";

// Two vehicles driving at each other from 50 m apart, 0.5 m off one line: the closest they come,
// and where each ends (the car drives west, the second east).
struct pass_result {
  double closest = 1e9, car_x = 0.0, second_x = 0.0;
};
pass_result closest_pass(const char *second, bool avoid) {
  LoadResult r = load_vehicles(kAvoid);
  EXPECT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  pass_result out;
  if (!w)
    return out;
  WorldVehicles *v = w->vehicles();
  v->set_avoid(avoid);
  v->set_wander(false);
  w->sync(&warnings);
  // The second faces +x from the west; the car faces it from the east.
  entity_spec a;
  a.archetype = "car";
  a.placed = true;
  a.x = 25.0;
  a.y = 0.5;
  a.yaw = 3.14159265358979323846;
  entity_spec b = a;
  b.archetype = second;
  b.x = -25.0;
  b.y = 0.0;
  b.yaw = 0.0;
  const std::uint64_t ia = v->spawn(a), ib = v->spawn(b);
  EXPECT_NE(ia, 0u);
  EXPECT_NE(ib, 0u);
  v->set_goal(ia, -30.0, 0.5);
  v->set_goal(ib, 30.0, 0.0);
  SceneClockDriver clock(app, resolved_clock(r.scene));
  for (int i = 0; i < 900; ++i) {
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock());
    const std::vector<entity_info> e = v->entities();
    if (e.size() == 2 && e[0].placed && e[1].placed) {
      out.closest = std::min(out.closest, std::hypot(e[0].x - e[1].x, e[0].y - e[1].y));
      out.car_x = e[0].x;
      out.second_x = e[1].x;
    }
  }
  return out;
}
} // namespace

TEST(AriadneWorldVehicles, VehiclesSteerAroundEachOtherOnOneAndManyPlants) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  for (const char *second : {"car", "bike"}) {
    const pass_result off = closest_pass(second, false), on = closest_pass(second, true);
    std::printf("  head on, car and %s: without avoiding closest %.2f m, ends at x %.1f and %.1f; "
                "with, %.2f m, %.1f and %.1f\n",
                second, off.closest, off.car_x, off.second_x, on.closest, on.car_x, on.second_x);
    // With it, each swings right and drives on past the other, with room between them.
    EXPECT_LT(on.car_x, -20.0) << "car and " << second << ": the car got past";
    EXPECT_GT(on.second_x, 20.0) << "car and " << second << ": the " << second << " got past";
    EXPECT_GT(on.closest, 2.0) << "car and " << second;
    // Without, they meet: two kinematic boxes drive through each other, and a kinematic box
    // shoves a dynamic chassis back the way it came.
    if (std::string(second) == "car")
      EXPECT_LT(off.closest, 1.0);
    else
      EXPECT_LT(off.second_x, 0.0) << "the bike never got past the car";
  }
  // The key turns it off and on, and says which.
  LoadResult r = load_vehicles(kAvoid);
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles *v = w->vehicles();
  EXPECT_TRUE(v->avoid());
  EXPECT_EQ(val(app, "vehicles.avoid"), "1");
  cvc::state::instance(app)("vehicles.avoid").value("0");
  v->poll();
  EXPECT_FALSE(v->avoid());
}

// What the navigators know (WorldVehicles::set_sense, the vehicles.sense key): the world's grid
// whole (known, the default), or nothing at first and what their vehicles' rays find (fog).
TEST(AriadneWorldVehicles, UnderFogTheNavigatorsSenseTheWorld) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const char *doc = R"(
world:
  vehicles:
    archetypes:
      car: { plant: kinematic, vehicle: { preset: humvee, max_speed: 6 }, controllers: [nav@1] }
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [120, 120, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
    - { node: b1, source: { box: { size: [10, 10, 6] } }, transform: { position: [-20, 0, 3] },
        body: static }
    - { node: b2, source: { box: { size: [10, 10, 6] } }, transform: { position: [20, 0, 3] },
        body: static }
    - { node: b3, source: { box: { size: [10, 10, 6] } }, transform: { position: [0, 20, 3] },
        body: static }
)";
  const auto blocked = [](const std::vector<std::uint8_t> &occ) {
    std::size_t n = 0;
    for (std::uint8_t c : occ)
      n += c ? 1 : 0;
    return n;
  };
  LoadResult r = load_vehicles(doc);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles *v = w->vehicles();
  EXPECT_EQ(v->sense(), "known");
  EXPECT_EQ(val(app, "vehicles.sense"), "known");
  w->sync(&warnings);
  for (int i = 0; i < 3; ++i) {
    entity_spec e;
    e.archetype = "car";
    ASSERT_NE(v->spawn(e), 0u);
  }
  SceneClockDriver clock(app, resolved_clock(r.scene));
  const auto run = [&](int frames) {
    for (int k = 0; k < frames; ++k) {
      clock.drive(1.0 / 60.0);
      w->follow(app.world_clock());
    }
  };
  run(10);
  std::vector<std::uint8_t> known;
  int rows = 0, cols = 0;
  ASSERT_TRUE(v->belief("kinematic", known, rows, cols));
  ASSERT_EQ(known.size(), static_cast<std::size_t>(rows) * static_cast<std::size_t>(cols));
  const std::size_t truth = blocked(known);
  EXPECT_GT(truth, 0u) << "known: the grid, blocks and all";

  EXPECT_FALSE(v->set_sense("xray"));
  ASSERT_TRUE(v->set_sense("fog"));
  EXPECT_EQ(val(app, "vehicles.sense"), "fog");
  run(1);
  std::vector<std::uint8_t> fog;
  ASSERT_TRUE(v->belief("kinematic", fog, rows, cols));
  const std::size_t first = blocked(fog);
  EXPECT_LT(first, truth) << "fog: it starts knowing less than the grid";
  run(600);
  ASSERT_TRUE(v->belief("kinematic", fog, rows, cols));
  const std::size_t later = blocked(fog);
  EXPECT_GT(later, first) << "its rays found blocks";
  EXPECT_LE(later, truth + truth / 4) << "and what it found is (about) what is there";
  std::printf("  fog: %zu blocked cells at first, %zu after 10 s; the grid has %zu\n", first, later,
              truth);
  // The key sets it back.
  cvc::state::instance(app)("vehicles.sense").value("known");
  v->poll();
  EXPECT_EQ(v->sense(), "known");
}

// ---------------------------------------------------------------------------------------------
// Entity intents (ARIADNE_WORLDS.md section 14, S1): an entity steered from outside, by its keys,
// a table of intents, a C++ (or Python) setter and a server document's published namespace.

namespace {

const char *kIntents = R"(
world:
  vehicles:
    intents: /drive
    archetypes:
      humvee:
        vehicle: humvee
        controllers: [nav@1, none, external]
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [160, 160, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";

LoadResult load_intents() {
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, kIntents);
  if (r.ok)
    if (const Value *world = find_world_block(r)) {
      world_rules rules = default_world_rules();
      EXPECT_EQ(parse_world_block(*world, rules), "");
      r.scene.vehicles = rules.vehicles;
      r.scene.vehicle_intents = rules.vehicle_intents;
    }
  return r;
}

// One entity of `controller` at (x, y) facing +x.
std::uint64_t spawn_at(WorldVehicles &v, const std::string &controller, double x, double y,
                       const std::string &name = std::string()) {
  entity_spec s;
  s.archetype = "humvee";
  s.controller = controller;
  s.name = name;
  s.placed = true;
  s.x = x;
  s.y = y;
  s.yaw = 0.0;
  std::string why;
  const std::uint64_t id = v.spawn(s, &why);
  EXPECT_NE(id, 0u) << why;
  return id;
}

entity_info entity(const WorldVehicles &v, std::uint64_t id) {
  for (const entity_info &e : v.entities())
    if (e.id == id)
      return e;
  ADD_FAILURE() << "no entity " << id;
  return entity_info{};
}

void run(cvc::app &app, SceneWorld &w, SceneClockDriver &clock, int frames) {
  for (int i = 0; i < frames; ++i) {
    clock.drive(1.0 / 60.0);
    w.follow(app.world_clock());
  }
}

} // namespace

// world: vehicles: start: (the vehicles a world starts with): parsed in order, its archetypes
// checked against archetypes: wherever that is, and spawned when the world's vehicles are made.
TEST(AriadneWorldVehicles, TheWorldStartsWithItsStartVehicles) {
  REQUIRE_YAML();
  const auto parse = [](const std::string &start, world_rules &x) {
    cvc::app app;
    register_world_block(app);
    LoadResult r = load_string(app, "world:\n  vehicles:\n    start: " + start +
                                        "\n    archetypes:\n      v: { plant: kinematic, "
                                        "vehicle: humvee }\nscene:\n  nodes: []\n");
    x = default_world_rules();
    const Value *block = find_world_block(r);
    return block ? parse_world_block(*block, x) : std::string("no world: block");
  };
  world_rules x;
  ASSERT_EQ(parse("[{archetype: v, count: 3, name: car, team: 2}, {archetype: v, at: [4, 5], "
                  "heading: 90, controller: none}]",
                  x),
            "");
  ASSERT_EQ(x.vehicle_starts.size(), 2u);
  EXPECT_EQ(x.vehicle_starts[0].count, 3);
  EXPECT_EQ(x.vehicle_starts[0].name, "car");
  EXPECT_EQ(x.vehicle_starts[0].team, 2);
  EXPECT_FALSE(x.vehicle_starts[0].placed);
  EXPECT_TRUE(x.vehicle_starts[1].placed);
  EXPECT_DOUBLE_EQ(x.vehicle_starts[1].x, 4.0);
  EXPECT_TRUE(x.vehicle_starts[1].has_heading);
  EXPECT_EQ(x.vehicle_starts[1].controller, "none");
  EXPECT_NE(parse("[{archetype: w}]", x).find("names archetype 'w'"), std::string::npos);
  EXPECT_NE(parse("[{count: 2}]", x).find("names no archetype"), std::string::npos);
  EXPECT_NE(parse("[{archetype: v, count: 0}]", x).find("count: expects a whole number"),
            std::string::npos);
  EXPECT_NE(parse("[{archetype: v, count: 257}]", x).find("count: expects a whole number"),
            std::string::npos);
  EXPECT_NE(parse("[{archetype: v, plant: hover}]", x).find("plant: 'hover' is not one"),
            std::string::npos);
  EXPECT_NE(parse("{archetype: v}", x).find("start: expects a list"), std::string::npos);

  // A headless runtime spawns them with the world, before anything asks.
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("start", R"(requires: [scene.physics]
world:
  vehicles:
    archetypes:
      v: { plant: kinematic, vehicle: humvee, controllers: [nav@1, none] }
    start:
      - { archetype: v, at: [10, -10], heading: 90, controller: none }
      - { archetype: v, count: 3, name: car }
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [120, 120, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)")
               .string());
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  ASSERT_NE(v, nullptr);
  art.drain();
  const std::vector<entity_info> e = v->entities();
  ASSERT_EQ(e.size(), 4u);
  EXPECT_EQ(e[0].spec.name, "v 1");
  EXPECT_EQ(e[0].spec.controller, "none");
  // at: is the kinematic bicycle's rear axle; the table has its box's centre, ahead of it along
  // the heading (+y) by the axle's offset.
  EXPECT_NEAR(e[0].x, 10.0, 0.5);
  EXPECT_GT(e[0].y, -10.5);
  EXPECT_LT(e[0].y, -7.5);
  EXPECT_EQ(e[1].spec.name, "car 1");
  EXPECT_EQ(e[3].spec.name, "car 3");
}

// A fleet is a named start: entry (fleet:): up to 4096 vehicles, with its layout, seed, rally
// points, colours and keys; an unnamed entry stays at 256 and its fleet keys are ignored.
TEST(AriadneWorldVehicles, AFleetIsANamedStartEntry) {
  REQUIRE_YAML();
  std::vector<std::string> warnings;
  const auto parse = [&](const std::string &start, world_rules &x) {
    cvc::app app;
    register_world_block(app);
    LoadResult r = load_string(app, "world:\n  vehicles:\n    start: " + start +
                                        "\n    archetypes:\n      v: { plant: kinematic, "
                                        "vehicle: humvee }\nscene:\n  nodes: []\n");
    x = default_world_rules();
    warnings.clear();
    const Value *block = find_world_block(r);
    return block ? parse_world_block(*block, x, &warnings) : std::string("no world: block");
  };
  world_rules x;
  ASSERT_EQ(parse("[{fleet: city, archetype: v, count: 800, spawn: opposed, seed: 7, rally: "
                  "{count: 16, assign: latitude}, colors: hsv, keys: summary, plant: kinematic}]",
                  x),
            "");
  ASSERT_EQ(x.vehicle_starts.size(), 1u);
  const vehicle_start &f = x.vehicle_starts[0];
  EXPECT_EQ(f.fleet, "city");
  EXPECT_EQ(f.count, 800);
  EXPECT_EQ(f.layout, "opposed");
  EXPECT_EQ(f.seed, 7u);
  EXPECT_EQ(f.rally, 16);
  EXPECT_EQ(f.assign, "latitude");
  EXPECT_EQ(f.colors, "hsv");
  EXPECT_EQ(f.keys, "summary");
  EXPECT_TRUE(warnings.empty());
  ASSERT_EQ(parse("[{fleet: c, archetype: v, rally: 3}]", x), ""); // rally: T is rally: {count: T}
  EXPECT_EQ(x.vehicle_starts[0].rally, 3);
  ASSERT_EQ(parse("[{archetype: v, count: 2, rally: 4}]", x), "");
  EXPECT_EQ(x.vehicle_starts[0].rally, 0);
  ASSERT_EQ(warnings.size(), 1u);
  EXPECT_NE(warnings[0].find("rally: is a fleet's"), std::string::npos);
  const auto error = [&](const std::string &start, const std::string &says) {
    world_rules y;
    const std::string e = parse(start, y);
    EXPECT_NE(e.find(says), std::string::npos) << start << ": " << e;
  };
  error("[{archetype: v, count: 300}]", "name a fleet: for more");
  error("[{fleet: c, archetype: v, count: 4097}]", "count: expects a whole number");
  error("[{fleet: \"two words\", archetype: v}]", "is not a state name");
  error("[{fleet: c, archetype: v}, {fleet: c, archetype: v}]", "is named twice");
  error("[{fleet: c, archetype: v, at: [1, 2]}]", "laid out by spawn:, not at:");
  error("[{fleet: c, archetype: v, controller: pose}]", "controller: pose places one");
  error("[{fleet: c, archetype: v, sense: sonar}]", "sense: 'sonar' is not one");
  error("[{fleet: c, archetype: v, belief: hive}]", "belief: 'hive' is not one");
  error("[{fleet: c, archetype: v, policy: {path: a.cvcnav}}]",
        "policy: expects a uri: or a data:");
  error("[{fleet: c, archetype: v, policy: {uri: a, data: b}}]", "not both");
  {
    world_rules y;
    ASSERT_EQ(parse("[{fleet: c, archetype: v, sense: fog, belief: private, policy: {uri: "
                    "'cvcpkg://o/w', path: share/w/a.cvcnav, sha256: ab}}, {fleet: d, archetype: "
                    "v, policy: {data: weights}}]",
                    y),
              "");
    ASSERT_EQ(y.vehicle_starts.size(), 2u);
    EXPECT_EQ(y.vehicle_starts[0].sense, "fog");
    EXPECT_EQ(y.vehicle_starts[0].belief, "private");
    EXPECT_EQ(y.vehicle_starts[0].policy, "cvcpkg://o/w");
    EXPECT_EQ(y.vehicle_starts[0].policy_path, "share/w/a.cvcnav");
    EXPECT_EQ(y.vehicle_starts[0].policy_sha256, "ab");
    EXPECT_EQ(y.vehicle_starts[1].policy_data, "weights");
  }
  error("[{fleet: c, archetype: v, spawn: ring}]", "spawn: 'ring' is not one");
  error("[{fleet: c, archetype: v, rally: 0}]", "rally: expects a count");
  error("[{fleet: c, archetype: v, rally: {count: 65}}]", "rally: expects a count");
  error("[{fleet: c, archetype: v, rally: {count: 2, assign: longitude}}]", "assign: 'longitude'");
  error("[{fleet: c, archetype: v, colors: rainbow}]", "colors: 'rainbow' is not one");
  error("[{fleet: c, archetype: v, keys: some}]", "keys: 'some' is not one");
  error("[{fleet: c, archetype: v, seed: -1}]", "seed: expects a whole number");
  // righting: off by default; true (after 2 s), false, or seconds (on after that long; 0 off): 1
  // is a second, not true.
  {
    world_rules y;
    ASSERT_EQ(parse("[{fleet: a, archetype: v}, {fleet: b, archetype: v, righting: false}, "
                    "{fleet: c, archetype: v, righting: 1}, {fleet: d, archetype: v, righting: "
                    "true}, {fleet: e, archetype: v, righting: 0.5}, {fleet: f, archetype: v, "
                    "righting: 0}]",
                    y),
              "");
    ASSERT_EQ(y.vehicle_starts.size(), 6u);
    const auto on_after = [&](std::size_t k) {
      const vehicle_start &st = y.vehicle_starts[k];
      return st.righting ? st.righting_after : 0.0;
    };
    EXPECT_FALSE(y.vehicle_starts[0].righting) << "off by default";
    EXPECT_EQ(on_after(1), 0.0);
    EXPECT_EQ(on_after(2), 1.0);
    EXPECT_EQ(on_after(3), 2.0);
    EXPECT_EQ(on_after(4), 0.5);
    EXPECT_EQ(on_after(5), 0.0);
  }
  error("[{fleet: c, archetype: v, righting: -1}]", "righting: expects true, false or seconds");
  error("[{fleet: c, archetype: v, righting: soon}]", "righting:");
  // Its plants (FL1c): a list its vehicles cycle over, or each team's; and its metric.
  {
    world_rules y;
    ASSERT_EQ(parse("[{fleet: c, archetype: v, plant: [jolt, kinematic], metric: trained}, "
                    "{fleet: d, archetype: v, rally: 3, plant: {0: jolt, 2: dynamic}}]",
                    y),
              "");
    ASSERT_EQ(y.vehicle_starts.size(), 2u);
    EXPECT_EQ(y.vehicle_starts[0].plants.cycle, (std::vector<std::string>{"jolt", "kinematic"}));
    EXPECT_EQ(y.vehicle_starts[0].plant, "jolt");
    EXPECT_EQ(y.vehicle_starts[0].metric, "trained");
    EXPECT_EQ(y.vehicle_starts[0].plants.of(3, -1), "kinematic");
    EXPECT_EQ(y.vehicle_starts[1].plants.text(), "0: jolt, 2: dynamic");
    EXPECT_EQ(y.vehicle_starts[1].plants.of(5, 2), "dynamic");
    EXPECT_EQ(y.vehicle_starts[1].plants.of(5, 1), ""); // the archetype's
    EXPECT_EQ(y.vehicle_starts[1].plant, "");
  }
  error("[{fleet: c, archetype: v, plant: [jolt, hover]}]", "'hover' is not a plant");
  error("[{fleet: c, archetype: v, plant: {0: jolt}}]", "(it has no rally points)");
  error("[{fleet: c, archetype: v, rally: 2, plant: {2: jolt}}]", "team 2 is not one of the "
                                                                  "fleet's 0 to 1");
  error("[{fleet: c, archetype: v, plant: [jolt, dynamicboat]}]", "all float");
  error("[{fleet: c, archetype: v, metric: lidar}]", "metric: 'lidar' is not one");
  ASSERT_EQ(parse("[{archetype: v, plant: [jolt, kinematic], metric: trained}]", x), "");
  EXPECT_EQ(x.vehicle_starts[0].plant, "jolt");
  EXPECT_TRUE(x.vehicle_starts[0].plants.empty());
  EXPECT_EQ(x.vehicle_starts[0].metric, "");
  ASSERT_EQ(warnings.size(), 2u);
  // The live key's text: the rest cycle, the named teams their own.
  fleet_plants p;
  EXPECT_EQ(parse_fleet_plants("kinematic, 1: jolt", p, 2), "");
  EXPECT_EQ(p.of(0, 1), "jolt");
  EXPECT_EQ(p.of(0, 0), "kinematic");
  EXPECT_EQ(p.text(), "kinematic, 1: jolt");
  EXPECT_NE(parse_fleet_plants("1: jolt, 1: kinematic", p).find("named twice"), std::string::npos);
  EXPECT_NE(parse_fleet_plants(" , ", p).find("names no plant"), std::string::npos);
}

namespace {

const char *kFleetDoc = R"(requires: [scene.physics]
world:
  vehicles:
    archetypes:
      v: { plant: kinematic, vehicle: humvee, controllers: [nav@1, none] }
    start:
      - { fleet: city, archetype: v, count: 64, spawn: opposed, seed: 7, rally: { count: 4 },
          policy: builtin }
      - { archetype: v, name: solo, controller: none, at: [0, 0] }
scene:
  clock: { paused: true }
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [400, 400, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";

double fleet_mean_x(const std::vector<entity_info> &es) {
  double sum = 0.0;
  int n = 0;
  for (const entity_info &e : es)
    if (e.fleet == "city") {
      sum += e.x;
      ++n;
    }
  return n ? sum / n : 0.0;
}

} // namespace

// A fleet is laid out as the nav demos' swarms are: starts in the west 30 % of the grid, goals in
// the east 30 %, teams by the goals' latitude, each team's goal held at its rally point and its
// colour the team's. The rally points are keys (a write moves the team), a restart puts the fleet
// back where it started and a reseed lays it out anew; a summary fleet writes no per-entity keys
// but for the vehicles vehicles.watch names. The layout is its seed's: the same in another runtime.
TEST(AriadneWorldVehicles, AFleetIsLaidOutInTeamsAtRallyPoints) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const fs::path path = write_doc("fleet_rally", kFleetDoc);
  cvc::app app;
  AppRuntime art(app, "");
  art.load(path.string());
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  ASSERT_NE(v, nullptr);
  art.drain();
  ASSERT_EQ(v->fleets(), std::vector<std::string>{"city"});
  const std::vector<entity_info> es = v->entities();
  ASSERT_EQ(es.size(), 65u);

  std::array<std::array<double, 2>, 4> rally{};
  for (int t = 0; t < 4; ++t) {
    ASSERT_TRUE(v->rally("city", t, rally[t][0], rally[t][1]));
    EXPECT_GT(rally[t][0], 200.0 * 0.4 - 4.0) << t; // in the east 30 % of [-200, 200]
    if (t > 0)
      EXPECT_GT(rally[t][1], rally[t - 1][1]) << t; // one per latitude band, south to north
  }
  EXPECT_FALSE(v->rally("city", 4, rally[0][0], rally[0][1]));
  std::array<int, 4> per_team{};
  std::array<std::array<float, 3>, 4> color{};
  for (int k = 0; k < 64; ++k) {
    const entity_info &e = es[static_cast<std::size_t>(k)];
    EXPECT_EQ(e.spec.name, "city " + std::to_string(k + 1));
    EXPECT_EQ(e.fleet, "city");
    ASSERT_GE(e.rally, 0);
    ASSERT_LT(e.rally, 4);
    EXPECT_EQ(e.spec.team, e.rally);
    EXPECT_LT(e.x, -200.0 * 0.4 + 4.0) << k; // in the west 30 % (the chassis ahead of its axle)
    EXPECT_DOUBLE_EQ(e.goal_x, rally[e.rally][0]);
    EXPECT_DOUBLE_EQ(e.goal_y, rally[e.rally][1]);
    if (per_team[e.rally]++ == 0)
      color[e.rally] = e.spec.color;
    EXPECT_EQ(e.spec.color, color[e.rally]) << k; // the team's colour
  }
  for (int t = 0; t < 4; ++t) {
    EXPECT_GT(per_team[t], 0) << t;
    if (t > 0)
      EXPECT_NE(color[t], color[t - 1]);
  }
  EXPECT_EQ(es[64].spec.name, "solo");
  EXPECT_EQ(es[64].fleet, "");
  EXPECT_EQ(es[64].rally, -1);

  // Its keys, and a summary fleet's entities: only the unnamed entry's have keys.
  art.step_world(6);
  art.drain();
  cvc::state &st = cvc::state::instance(app);
  EXPECT_EQ(val(app, "vehicles.fleets.names"), "city");
  EXPECT_EQ(val(app, "vehicles.fleets.city.count"), "64");
  EXPECT_EQ(val(app, "vehicles.fleets.city.placed"), "64");
  EXPECT_EQ(val(app, "vehicles.fleets.city.teams"), "4");
  EXPECT_EQ(val(app, "vehicles.fleets.city.seed"), "7");
  EXPECT_EQ(val(app, "vehicles.fleets.city.rally.count"), "4");
  EXPECT_NE(val(app, "vehicles.fleets.city.rally.3.color"), "");
  EXPECT_NE(val(app, "vehicles.fleets.city.status").find("laid out: 64 v opposed"),
            std::string::npos);
  const std::string solo = std::to_string(es[64].id), first = std::to_string(es[0].id);
  EXPECT_EQ(val(app, "entities.ids"), solo);
  EXPECT_EQ(val(app, "entities.count"), "65");
  EXPECT_EQ(st.findDescendant("entities." + first), nullptr);
  EXPECT_NE(val(app, "entities.summary").find("fleet city  64 v (keys: summary)"),
            std::string::npos);
  // The physics stats likewise: the fleet's one line, the unnamed entry's own.
  const std::string stats = val(app, "physics.stats.vehicles");
  EXPECT_NE(stats.find("fleet city  64 v (keys: summary)"), std::string::npos) << stats;
  EXPECT_NE(stats.find(solo + "  solo  "), std::string::npos) << stats;
  EXPECT_EQ(stats.find(first + "  city 1  "), std::string::npos) << stats;
  st("vehicles.watch").value(first); // a camera follows it: it has keys
  art.step_world(6);
  art.drain();
  EXPECT_EQ(val(app, "entities.ids"), first + "," + solo);
  EXPECT_NE(val(app, "entities." + first + ".x"), "");
  EXPECT_NE(val(app, "physics.stats.vehicles").find(first + "  city 1  "), std::string::npos);
  EXPECT_NE(val(app, "physics.stats.vehicles").find("fleet city  63 v (keys: summary)"),
            std::string::npos);
  EXPECT_EQ(val(app, "entities." + first + ".team"), std::to_string(es[0].rally));
  st("vehicles.watch").value("");
  art.step_world(6);
  art.drain();
  EXPECT_EQ(st.findDescendant("entities." + first), nullptr);

  // A rally point's keys move its team; they drive toward it.
  const double x0 = fleet_mean_x(v->entities());
  st("vehicles.fleets.city.rally.0.x").value("150");
  st("vehicles.fleets.city.rally.0.y").value("-20");
  art.step_world(6);
  art.drain();
  double rx = 0.0, ry = 0.0;
  ASSERT_TRUE(v->rally("city", 0, rx, ry));
  EXPECT_DOUBLE_EQ(rx, 150.0);
  EXPECT_DOUBLE_EQ(ry, -20.0);
  for (const entity_info &e : v->entities())
    if (e.fleet == "city" && e.rally == 0) {
      EXPECT_DOUBLE_EQ(e.goal_x, 150.0);
      EXPECT_DOUBLE_EQ(e.goal_y, -20.0);
    } else if (e.fleet == "city") {
      EXPECT_DOUBLE_EQ(e.goal_x, rally[e.rally][0]);
    }
  EXPECT_TRUE(v->move_rally("city", 1, 1e6, 0.0)); // held to the grid
  ASSERT_TRUE(v->rally("city", 1, rx, ry));
  EXPECT_LE(rx, 201.0);
  EXPECT_FALSE(v->move_rally("city", 9, 0.0, 0.0));
  EXPECT_FALSE(v->move_rally("town", 0, 0.0, 0.0));
  // 3 s, whatever the clock's quantum: from rest they are ~9 m east by then (4.4 m at 2 s).
  art.step_world(static_cast<int>(std::lround(3.0 / cvc::kSimQuantum)));
  art.drain();
  EXPECT_GT(fleet_mean_x(v->entities()), x0 + 5.0); // under way, east

  // A restart: every vehicle back at its start, the rally points as laid out.
  ASSERT_TRUE(v->restart_fleet("city", false));
  std::vector<entity_info> again = v->entities();
  ASSERT_EQ(again.size(), 65u);
  for (std::size_t k = 0; k < 64; ++k) {
    EXPECT_NEAR(again[k].x, es[k].x, 1e-3) << k;
    EXPECT_NEAR(again[k].y, es[k].y, 1e-3) << k;
    EXPECT_EQ(again[k].rally, es[k].rally) << k;
  }
  ASSERT_TRUE(v->rally("city", 0, rx, ry));
  EXPECT_DOUBLE_EQ(rx, rally[0][0]);
  // A reseed by its key: another layout.
  st("vehicles.fleets.city.reseed.request").value("1");
  art.step_world(6);
  art.drain();
  EXPECT_EQ(val(app, "vehicles.fleets.city.seed"), "8");
  again = v->entities();
  int moved = 0;
  for (std::size_t k = 0; k < 64; ++k)
    moved += std::hypot(again[k].x - es[k].x, again[k].y - es[k].y) > 1.0 ? 1 : 0;
  EXPECT_GT(moved, 48);
  EXPECT_FALSE(v->restart_fleet("town", false));

  // The same seed in another runtime: the same layout.
  cvc::app app2;
  AppRuntime art2(app2, "");
  art2.load(path.string());
  ASSERT_NE(art2.scene_world(), nullptr);
  art2.drain();
  const std::vector<entity_info> es2 = art2.scene_world()->vehicles()->entities();
  ASSERT_EQ(es2.size(), es.size());
  for (std::size_t k = 0; k < es.size(); ++k) {
    EXPECT_EQ(es2[k].x, es[k].x) << k;
    EXPECT_EQ(es2[k].y, es[k].y) << k;
    EXPECT_EQ(es2[k].goal_x, es[k].goal_x) << k;
  }
}

// keys: all keeps a fleet's per-entity keys; colors: spawn keeps the spawn's colour; a fleet with
// no rally points holds each vehicle at its own goal (it does not wander from it).
TEST(AriadneWorldVehicles, AFleetWithoutRallyPointsHoldsItsOwnGoals) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  std::string doc = kFleetDoc;
  const std::string entry = "{ fleet: city, archetype: v, count: 64, spawn: opposed, seed: 7, "
                            "rally: { count: 4 },\n          policy: builtin }";
  doc.replace(doc.find(entry), entry.size(),
              "{ fleet: city, archetype: v, count: 12, seed: 3, keys: all, colors: spawn, "
              "policy: builtin }");
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("fleet_own_goals", doc).string());
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  art.drain();
  const std::vector<entity_info> es = v->entities();
  ASSERT_EQ(es.size(), 13u);
  int spread = 0;
  for (std::size_t k = 0; k < 12; ++k) {
    EXPECT_EQ(es[k].rally, -1);
    EXPECT_EQ(es[k].spec.team, 0);
    EXPECT_EQ(es[k].spec.color, entity_spec{}.color); // the spawn's
    spread += std::abs(es[k].x) > 80.0 ? 0 : 1;       // scattered: anywhere free
  }
  EXPECT_GT(spread, 0);
  double rx = 0.0, ry = 0.0;
  EXPECT_FALSE(v->rally("city", 0, rx, ry));
  art.step_world(6);
  art.drain();
  EXPECT_EQ(val(app, "vehicles.fleets.city.teams"), "0");
  EXPECT_NE(val(app, "entities." + std::to_string(es[0].id) + ".x"), ""); // keys: all
  int listed = 1;
  for (char c : val(app, "entities.ids"))
    listed += c == ',' ? 1 : 0;
  EXPECT_EQ(listed, 13);
  // Held: after a long drive every goal is still the one laid out.
  art.step_world(1200);
  art.drain();
  const std::vector<entity_info> later = v->entities();
  for (std::size_t k = 0; k < 12; ++k) {
    EXPECT_DOUBLE_EQ(later[k].goal_x, es[k].goal_x) << k;
    EXPECT_DOUBLE_EQ(later[k].goal_y, es[k].goal_y) << k;
  }
}

// A fleet's navigator is its own (FL1b): made with its sense: and belief: (grouped: max(2, n / 64)
// planes, teammates together; private: one a vehicle), and made again when its keys change them.
// Its policy: is the built-in net, a .cvcnav checked against its sha256, or trained (here
// $CVC_NAV_WEIGHTS), each said in .drives, and .policy switches it live. Weights that can't be had
// fall back to the built-in net, and .drives says why.
TEST(AriadneWorldVehicles, AFleetHasANavigatorAndAPolicyOfItsOwn) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  TempFiles tmp;
  const std::string weights = tmp.add("fleet_policy.cvcnav").generic_string();
  cvc::nav::coef_mlp::default_biased().save(weights, "a fleet test's weights");
  const std::string key = cvc::nav::policy_library().get({weights, ""}).key; // sha256:<hex>
  std::string doc = kFleetDoc;
  const std::string entry = "{ fleet: city, archetype: v, count: 64, spawn: opposed, seed: 7, "
                            "rally: { count: 4 },\n          policy: builtin }";
  doc.replace(doc.find(entry), entry.size(),
              "{ fleet: city, archetype: v, count: 130, spawn: opposed, seed: 7, rally: { count: "
              "4 }, belief: grouped, policy: builtin }\n      - { fleet: scouts, archetype: v, "
              "count: 6, seed: 2, sense: fog, belief: private, policy: { uri: '" +
                  weights + "', sha256: " + key.substr(7) + " } }");
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("fleet_navigators", doc).string());
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  art.drain();
  ASSERT_EQ(v->fleets(), (std::vector<std::string>{"city", "scouts"}));
  ASSERT_EQ(v->entities().size(), 137u);
  art.step_world(1);
  art.drain();
  const auto key_of = [&](const std::string &fleet, const std::string &leaf) {
    return val(app, "vehicles.fleets." + fleet + "." + leaf);
  };
  EXPECT_EQ(key_of("city", "sense"), "known"); // the world's
  EXPECT_EQ(key_of("city", "belief"), "grouped");
  EXPECT_EQ(key_of("city", "planes"), "2");
  EXPECT_EQ(key_of("city", "drives"), "builtin");
  EXPECT_EQ(key_of("city", "plans"), "vehicle"); // the built-in net: each plant's own (D9)
  EXPECT_EQ(key_of("scouts", "sense"), "fog");
  EXPECT_EQ(key_of("scouts", "belief"), "private");
  EXPECT_EQ(key_of("scouts", "planes"), "6");
  EXPECT_EQ(key_of("scouts", "drives"), "weights (" + weights + ", " + key + ")");
  EXPECT_EQ(key_of("scouts", "plans"), "trained"); // weights: the trainer's vehicle
  EXPECT_EQ(key_of("scouts", "metric"), "policy");
  // Each fleet's navigator, beside the plant's for the unnamed vehicle.
  std::vector<std::uint8_t> occ;
  int rows = 0, cols = 0;
  EXPECT_TRUE(v->belief("kinematic/city", occ, rows, cols));
  EXPECT_TRUE(v->belief("kinematic/scouts", occ, rows, cols));
  EXPECT_TRUE(v->belief("kinematic", occ, rows, cols));

  // The keys switch them: a shared belief, then what drives, live.
  cvc::state::instance(app)("vehicles.fleets.scouts.belief").value(std::string("shared"));
  art.step_world(1);
  art.drain();
  EXPECT_EQ(key_of("scouts", "planes"), "1");
  int placed = 0;
  for (const entity_info &e : v->entities())
    placed += e.fleet == "scouts" && e.placed ? 1 : 0;
  EXPECT_EQ(placed, 6);
  cvc::state::instance(app)("vehicles.fleets.scouts.policy").value(std::string("builtin"));
  art.step_world(1);
  art.drain();
  EXPECT_EQ(key_of("scouts", "drives"), "builtin");
  EXPECT_EQ(key_of("scouts", "plans"), "vehicle");
  {
    EnvFor env("CVC_NAV_WEIGHTS", weights);
    cvc::state::instance(app)("vehicles.fleets.scouts.policy").value(std::string("trained"));
    art.step_world(1);
    art.drain();
    EXPECT_EQ(key_of("scouts", "drives"), "trained (" + weights + ", " + key + ")");
    EXPECT_EQ(key_of("scouts", "plans"), "trained");
  }
  // Weights that can't be had: the built-in net drives, and says why.
  cvc::state::instance(app)("vehicles.fleets.scouts.policy")
      .value(std::string("C:/no/such/weights.cvcnav"));
  art.step_world(1);
  art.drain();
  EXPECT_EQ(key_of("scouts", "drives").rfind("builtin: no trained weights (", 0), 0u)
      << key_of("scouts", "drives");
  EXPECT_EQ(key_of("scouts", "plans"), "vehicle"); // the fallback's built-in net
  // trained without $CVC_NAV_WEIGHTS: a copy installed, else the download (D8). The test's network
  // is off and its registry isn't there (for the package below too), so the download's why is said.
  cvc::state::instance(app)("sys.data.cvcpkg.registry").value(std::string("http://127.0.0.1:9"));
  {
    EnvFor no_override("CVC_NAV_WEIGHTS", "");
    const std::string installed = cvc::nav::coef_mlp::default_weights_path();
    cvc::state::instance(app)("vehicles.fleets.scouts.policy").value(std::string("trained"));
    art.step_world(1);
    art.drain();
    if (fs::is_regular_file(installed)) {
      EXPECT_EQ(key_of("scouts", "drives").rfind("trained (" + installed, 0), 0u)
          << key_of("scouts", "drives");
    } else {
      for (int k = 0; k < 400 && key_of("scouts", "drives").rfind("builtin: no trained", 0) != 0;
           ++k) {
        art.step_world(1);
        art.drain();
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
      }
      EXPECT_NE(key_of("scouts", "drives").find("grl-snam-weights"), std::string::npos)
          << "the download, not " << key_of("scouts", "drives");
      EXPECT_EQ(key_of("scouts", "plans"), "vehicle");
    }
  }
  cvc::state::instance(app)("vehicles.fleets.scouts.policy")
      .value(std::string("cvcpkg://cvc/no-such-weights-for-a-test"));
  art.step_world(1);
  art.drain();
  EXPECT_EQ(key_of("scouts", "drives").rfind("builtin: ", 0), 0u) << key_of("scouts", "drives");
  for (int k = 0; k < 400 && key_of("scouts", "drives").rfind("builtin: no trained", 0) != 0; ++k) {
    art.step_world(1);
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
  }
  EXPECT_EQ(key_of("scouts", "drives").rfind("builtin: no trained weights (", 0), 0u)
      << key_of("scouts", "drives");
  EXPECT_EQ(key_of("scouts", "drives").find("no/such"), std::string::npos); // this one's why
  EXPECT_EQ(key_of("scouts", "plans"), "vehicle");
  placed = 0;
  for (const entity_info &e : v->entities())
    placed += e.fleet == "scouts" && e.placed ? 1 : 0;
  EXPECT_EQ(placed, 6); // each change made the navigator again, its vehicles still in the world
}

// A fleet's plants (FL1c): a list its vehicles cycle over, or each team's (a team not named on the
// archetype's), each plant a navigator of the fleet's own; `.plant` switches them live, its
// vehicles at rest where they were. Its metric (D9) follows the policy unless `metric:` says, and
// `.metric` switches it: the trainer's vehicle (here the kinematic bicycle's 3 m disc and 18 m/s)
// or each plant's own.
TEST(AriadneWorldVehicles, AFleetHasPlantsAndAMetric) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  std::string doc = kFleetDoc;
  const std::string entry = "{ fleet: city, archetype: v, count: 64, spawn: opposed, seed: 7, "
                            "rally: { count: 4 },\n          policy: builtin }";
  doc.replace(doc.find(entry), entry.size(),
              "{ fleet: mix, archetype: v, count: 8, seed: 3, plant: [kinematic, dynamic], "
              "policy: builtin }\n      - { fleet: teams, archetype: v, count: 16, spawn: opposed, "
              "seed: 5, rally: { count: 2 }, plant: { 0: dynamic }, policy: builtin }");
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("fleet_plants", doc).string());
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  art.drain();
  art.step_world(1);
  art.drain();
  const auto key_of = [&](const std::string &fleet, const std::string &leaf) {
    return val(app, "vehicles.fleets." + fleet + "." + leaf);
  };
  const auto of = [&](const std::string &fleet) {
    std::vector<entity_info> out;
    for (const entity_info &e : v->entities())
      if (e.fleet == fleet)
        out.push_back(e);
    return out;
  };
  std::vector<entity_info> mix = of("mix"), teams = of("teams");
  ASSERT_EQ(mix.size(), 8u);
  ASSERT_EQ(teams.size(), 16u);
  for (std::size_t k = 0; k < mix.size(); ++k) {
    EXPECT_EQ(mix[k].plant, k % 2 == 0 ? "kinematic" : "dynamic") << k;
    EXPECT_TRUE(mix[k].placed) << k;
  }
  int on_dynamic = 0;
  for (const entity_info &e : teams) {
    ASSERT_GE(e.rally, 0);
    EXPECT_EQ(e.plant, e.rally == 0 ? "dynamic" : "kinematic") << e.id;
    on_dynamic += e.plant == "dynamic" ? 1 : 0;
  }
  EXPECT_GT(on_dynamic, 0);
  EXPECT_LT(on_dynamic, 16);
  EXPECT_EQ(key_of("mix", "plant"), "kinematic, dynamic");
  EXPECT_EQ(key_of("teams", "plant"), "0: dynamic");
  std::vector<std::uint8_t> occ;
  int rows = 0, cols = 0;
  for (const char *nav : {"kinematic/mix", "dynamic/mix", "kinematic/teams", "dynamic/teams"})
    EXPECT_TRUE(v->belief(nav, occ, rows, cols)) << nav;
  EXPECT_FALSE(v->belief("dynamic", occ, rows, cols)); // no unnamed vehicle on it

  // .plant switches them: every vehicle on the new plant, where it was, at rest.
  art.step_world(120);
  art.drain();
  mix = of("mix");
  cvc::state::instance(app)("vehicles.fleets.mix.plant").value(std::string("dynamic4w"));
  art.step_world(1);
  art.drain();
  const std::vector<entity_info> moved = of("mix");
  ASSERT_EQ(moved.size(), 8u);
  for (std::size_t k = 0; k < moved.size(); ++k) {
    EXPECT_EQ(moved[k].plant, "dynamic4w") << k;
    EXPECT_TRUE(moved[k].placed) << k;
    EXPECT_LT(std::hypot(moved[k].x - mix[k].x, moved[k].y - mix[k].y), 3.0) << k;
    EXPECT_LT(std::fabs(moved[k].speed), 1.0) << k;
  }
  EXPECT_FALSE(v->belief("kinematic/mix", occ, rows, cols)); // its old navigators are gone
  EXPECT_TRUE(v->belief("dynamic4w/mix", occ, rows, cols));
  // A bad one is said, and changes nothing.
  cvc::state::instance(app)("vehicles.fleets.teams.plant").value(std::string("0: hover"));
  art.step_world(1);
  art.drain();
  EXPECT_NE(v->status().find("fleet 'teams': plant: 'hover' is not a plant"), std::string::npos)
      << v->status();
  cvc::state::instance(app)("vehicles.fleets.teams.plant").value(std::string("5: jolt"));
  art.step_world(1);
  art.drain();
  EXPECT_NE(v->status().find("team 5 is not one of the fleet's 0 to 1"), std::string::npos)
      << v->status();
  for (const entity_info &e : of("teams"))
    EXPECT_EQ(e.plant, e.rally == 0 ? "dynamic" : "kinematic") << e.id;

  // The metric: the built-in net plans with each plant's own, metric: trained with the trainer's.
  const auto kinematic_limits = [&](const std::string &fleet) {
    for (const entity_info &e : of(fleet))
      if (e.plant == "kinematic")
        for (const entity_plant &p : v->plants())
          if (p.id == e.id)
            return p.limits;
    return cvc::nav::diff::bike_veh{};
  };
  EXPECT_EQ(key_of("teams", "plans"), "vehicle");
  const double own = kinematic_limits("teams").rr;
  EXPECT_GT(own, 0.5);
  EXPECT_LT(own, 2.0); // a Humvee's 1.2 m
  cvc::state::instance(app)("vehicles.fleets.teams.metric").value(std::string("trained"));
  art.step_world(1);
  art.drain();
  EXPECT_EQ(key_of("teams", "plans"), "trained");
  const cvc::nav::training_scene ts;
  EXPECT_NEAR(kinematic_limits("teams").rr, ts.rr / 0.05, 1e-4);     // 3 m
  EXPECT_NEAR(kinematic_limits("teams").vmax, ts.vmax / 0.05, 1e-3); // 18 m/s
  int still = 0;
  for (const entity_info &e : of("teams"))
    still += e.placed ? 1 : 0;
  EXPECT_EQ(still, 16);
  cvc::state::instance(app)("vehicles.fleets.teams.metric").value(std::string("policy"));
  art.step_world(1);
  art.drain();
  EXPECT_EQ(key_of("teams", "plans"), "vehicle");
  EXPECT_NEAR(kinematic_limits("teams").rr, own, 1e-6);
}

// A colliding fleet (collide:) keeps its vehicles apart: 24 kinematic Humvees driven to one rally
// point pile into each other without it, and with it (the key switches it live) no two centres
// come closer than nav's gap, nine tenths of a Humvee's length.
TEST(AriadneWorldVehicles, ACollidingFleetsVehiclesStayApart) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("fleet_collide", R"(requires: [scene.physics]
world:
  vehicles:
    archetypes:
      v: { plant: kinematic, vehicle: humvee, controllers: [nav@1, none] }
    start:
      - { fleet: pack, archetype: v, count: 24, spawn: scattered, seed: 3, rally: { count: 1 },
          policy: builtin }
scene:
  clock: { paused: true }
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [120, 120, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)")
               .string());
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  art.drain();
  const auto closest = [&] {
    art.step_world(1);
    art.drain();
    const std::shared_ptr<const fleet_poses> p = v->poses("pack");
    double best = 1e30;
    for (std::size_t i = 0; p && i < p->size(); ++i)
      for (std::size_t j = i + 1; j < p->size(); ++j)
        best = std::min(best, std::hypot(double(p->x[i] - p->x[j]), double(p->y[i] - p->y[j])));
    return best;
  };
  EXPECT_EQ(val(app, "vehicles.fleets.pack.collide"), "0");
  // To the rally point: 20 s of world time.
  art.step_world(2400);
  const double piled = closest();
  const double gap = 0.9 * 4.84 * 0.99; // nine tenths of its length (kCollideGap x its radius)
  EXPECT_LT(piled, gap) << "without collide: they pile into each other";
  cvc::state::instance(app)("vehicles.fleets.pack.collide").value(std::string("1"));
  art.step_world(240);
  const double apart = closest();
  EXPECT_GE(apart, gap) << "with collide: kept apart";
  EXPECT_GT(apart, piled);
}

// A fleet of Humvees on Jolt drives through a city of blocks: nearly all of them get going and
// some arrive. Two things stopped them where they met a block. The plant turned nav's stop at a
// few cm/s into a change of gear, ahead or astern by the sign of the springs' jitter, and an
// automatic gearbox's shift leaves the clutch out for most of a second, so they sat idling, the
// gear flipping dozens of times. And nav's plant arm could not turn where it had no room to creep
// round, as a vehicle with a turning circle cannot: now it backs up with its wheels the other way
// (sim_world::config::plant_turns). Without the fixes 6 to 7 of these 12 moved, the gear of one
// flipping 16 to 35 times in 25 s.
TEST(AriadneWorldVehicles, AJoltFleetDrivesThroughABlockCity) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  std::string blocks;
  for (const int x : {-38, 0, 38})
    for (const int y : {-38, 0, 38})
      if (x != 0 || y != 0) // a plaza in the middle
        blocks += "    - { node: block_" + std::to_string(x + 38) + "_" + std::to_string(y + 38) +
                  ", world: blocks, body: static, source: { box: { size: [26, 26, 12] } }, "
                  "transform: { position: [" +
                  std::to_string(x) + ", " + std::to_string(y) + ", 6] } }\n";
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("fleet_jolt_blocks", R"(requires: [scene.physics]
world:
  vehicles:
    archetypes:
      v: { plant: jolt, vehicle: humvee, controllers: [nav@1, none] }
    start:
      - { fleet: pack, archetype: v, count: 12, spawn: scattered, seed: 7, rally: { count: 2 },
          policy: builtin, collide: true }
scene:
  clock: { paused: true }
  physics: {}
  world: { source: blocks, cell: 2 }
  nodes:
    - node: ground
      world: blocks
      source: { box: { size: [140, 140, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)" + blocks)
               .string());
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  ASSERT_NE(v, nullptr);
  art.drain();
  const std::vector<entity_info> e0 = v->entities();
  ASSERT_EQ(e0.size(), 12u);
  std::vector<double> gone(e0.size(), 0.0);
  std::vector<int> flips(e0.size(), 0), gear(e0.size(), 0);
  std::vector<bool> arrived(e0.size(), false);
  const int per_s = static_cast<int>(std::lround(1.0 / cvc::kSimQuantum));
  for (int q = 0; q < 25 * per_s; ++q) {
    art.step_world(1);
    if (q % 6 != 5) // 20 looks a second
      continue;
    art.drain();
    const std::vector<entity_info> es = v->entities();
    ASSERT_EQ(es.size(), e0.size());
    for (std::size_t k = 0; k < es.size(); ++k) {
      gone[k] = std::max(gone[k], std::hypot(es[k].x - e0[k].x, es[k].y - e0[k].y));
      arrived[k] =
          arrived[k] || std::hypot(es[k].goal_x - es[k].x, es[k].goal_y - es[k].y) < es[k].reach;
      const int g = es[k].gear > 0 ? 1 : (es[k].gear < 0 ? -1 : 0); // ahead, astern, neutral
      if (g != 0 && gear[k] != 0 && g != gear[k])
        ++flips[k];
      if (g != 0)
        gear[k] = g;
    }
  }
  int moved = 0, there = 0, most_flips = 0;
  for (std::size_t k = 0; k < e0.size(); ++k) {
    moved += gone[k] > 10.0 ? 1 : 0;
    there += arrived[k] ? 1 : 0;
    most_flips = std::max(most_flips, flips[k]);
  }
  std::printf("[jolt fleet] in 25 s %d of 12 moved more than 10 m, %d arrived; the most changes "
              "between ahead and astern %d\n",
              moved, there, most_flips);
  EXPECT_GE(moved, 11) << "nearly all get going";
  EXPECT_GE(there, 2) << "and some arrive";
  EXPECT_LE(most_flips, 12) << "a gear flipping back and forth is a vehicle stuck at a block";
}

// With righting: true, a fleet's Jolt vehicle that has lain on its roof or its side for 2 s is set
// back on its wheels where it lay (nav_plant_options::right_after): its heading kept, upright on
// the ground and at rest. One on its wheels is left alone, and one on its roof is not righted
// before its 2 s.
TEST(AriadneWorldVehicles, AJoltFleetsVehicleOnItsRoofIsSetBackOnItsWheels) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("fleet_righting", R"(requires: [scene.physics]
world:
  vehicles:
    archetypes:
      v: { plant: jolt, vehicle: humvee, controllers: [nav@1, none] }
    start:
      - { fleet: pack, archetype: v, count: 3, spawn: scattered, seed: 5, controller: none,
          policy: builtin, keys: all, righting: true }
scene:
  clock: { paused: true }
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [120, 120, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)")
               .string());
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  ASSERT_NE(v, nullptr);
  art.drain();
  const int per_s = static_cast<int>(std::lround(1.0 / cvc::kSimQuantum));
  art.step_world(per_s); // settled on their wheels
  art.drain();
  std::vector<entity_info> es = v->entities();
  ASSERT_EQ(es.size(), 3u);
  cvc::physics::world &w = art.scene_world()->world();
  const auto up_z = [&](const entity_info &e) {
    const cvc::physics::quat q = w.state(e.chassis).rotation;
    return 1.0 - 2.0 * (q.x * q.x + q.y * q.y);
  };
  const auto yaw_of = [&](const entity_info &e) {
    const cvc::physics::quat q = w.state(e.chassis).rotation;
    return std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z));
  };
  // The first onto its roof, the second onto its right side, each 1.5 m up where it stood.
  const double z_ride = w.state(es[2].chassis).position.z;
  std::array<double, 3> yaw{}, x{}, y{};
  for (int k = 0; k < 3; ++k) {
    EXPECT_GT(up_z(es[k]), 0.98) << k;
    yaw[k] = yaw_of(es[k]);
    const cvc::physics::body_state s = w.state(es[k].chassis);
    x[k] = s.position.x;
    y[k] = s.position.y;
    if (k == 2)
      continue;
    const double roll = k == 0 ? 3.14159265358979323846 : 0.5 * 3.14159265358979323846;
    const cvc::physics::quat qy{std::cos(0.5 * yaw[k]), 0.0, 0.0, std::sin(0.5 * yaw[k])};
    const double c = std::cos(0.5 * roll), sr = std::sin(0.5 * roll); // about its own length
    cvc::physics::body_state f = s;
    f.rotation = {qy.w * c, qy.w * sr, qy.z * sr, qy.z * c};
    f.position.z = s.position.z + 1.5;
    f.linear_velocity = f.angular_velocity = {};
    w.set_state(es[k].chassis, f);
  }
  art.step_world(per_s + per_s / 2); // down, but not yet for 2 s
  art.drain();
  es = v->entities();
  ASSERT_EQ(es.size(), 3u);
  EXPECT_LT(up_z(es[0]), -0.9) << "on its roof";
  EXPECT_LT(std::fabs(up_z(es[1])), 0.2) << "on its side";
  art.step_world(2 * per_s);
  art.drain();
  es = v->entities();
  for (int k = 0; k < 3; ++k) {
    const cvc::physics::body_state s = w.state(es[k].chassis);
    EXPECT_GT(up_z(es[k]), 0.98) << k << ": on its wheels";
    EXPECT_NEAR(std::remainder(yaw_of(es[k]) - yaw[k], 2.0 * 3.14159265358979323846), 0.0, 0.05)
        << k;
    EXPECT_LT(std::hypot(s.position.x - x[k], s.position.y - y[k]), 1.5) << k << ": where it lay";
    EXPECT_NEAR(s.position.z, z_ride, 0.1) << k << ": on the ground";
    EXPECT_LT(std::fabs(es[k].speed), 0.2) << k;
  }
  EXPECT_LT(std::hypot(w.state(es[2].chassis).position.x - x[2],
                       w.state(es[2].chassis).position.y - y[2]),
            0.05)
      << "the one on its wheels was left alone";
}

// Righting is off by default: a fleet's rolled vehicle stays where it lies until the fleet is laid
// out again, which puts it back on its wheels at its start. Its key (1 or 0, as the swarm demo's
// checkbox writes it) switches righting on live, and the one lying down is righted from then on,
// after .righting_after seconds.
TEST(AriadneWorldVehicles, AJoltFleetWithoutRightingLeavesItsVehicleDown) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("fleet_no_righting", R"(requires: [scene.physics]
world:
  vehicles:
    archetypes:
      v: { plant: jolt, vehicle: humvee, controllers: [nav@1, none] }
    start:
      - { fleet: pack, archetype: v, count: 2, spawn: scattered, seed: 5, controller: none,
          policy: builtin }
scene:
  clock: { paused: true }
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [120, 120, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)")
               .string());
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  ASSERT_NE(v, nullptr);
  art.drain();
  EXPECT_EQ(val(app, "vehicles.fleets.pack.righting"), "0");
  EXPECT_EQ(val(app, "vehicles.fleets.pack.righting_after"), "2");
  const int per_s = static_cast<int>(std::lround(1.0 / cvc::kSimQuantum));
  art.step_world(per_s);
  art.drain();
  cvc::physics::world &w = art.scene_world()->world();
  const auto up_z = [&](const entity_info &e) {
    const cvc::physics::quat q = w.state(e.chassis).rotation;
    return 1.0 - 2.0 * (q.x * q.x + q.y * q.y);
  };
  // Each onto its roof, 1.5 m up where it stood.
  const auto roll_over = [&](const entity_info &e) {
    cvc::physics::body_state f = w.state(e.chassis);
    const double yaw =
        std::atan2(2.0 * (f.rotation.w * f.rotation.z), 1.0 - 2.0 * f.rotation.z * f.rotation.z);
    f.rotation = {0.0, std::cos(0.5 * yaw), std::sin(0.5 * yaw), 0.0}; // yaw, then half a roll
    f.position.z += 1.5;
    f.linear_velocity = f.angular_velocity = {};
    w.set_state(e.chassis, f);
  };
  std::vector<entity_info> es = v->entities();
  ASSERT_EQ(es.size(), 2u);
  const std::array<double, 2> start_x{es[0].x, es[1].x}, start_y{es[0].y, es[1].y};
  roll_over(es[0]);
  roll_over(es[1]);
  art.step_world(5 * per_s);
  art.drain();
  es = v->entities();
  EXPECT_LT(up_z(es[0]), -0.9) << "still on its roof after 5 s";
  EXPECT_LT(up_z(es[1]), -0.9);

  // Righting on, live, after 1 s: they are set back on their wheels 1 s on.
  cvc::state::instance(app)("vehicles.fleets.pack.righting_after").value(std::string("1"));
  cvc::state::instance(app)("vehicles.fleets.pack.righting").value(std::string("1"));
  art.step_world(per_s / 2);
  art.drain();
  EXPECT_LT(up_z(es[0]), -0.9) << "not before its 1 s";
  art.step_world(2 * per_s);
  art.drain();
  es = v->entities();
  EXPECT_GT(up_z(es[0]), 0.98) << "righted";
  EXPECT_GT(up_z(es[1]), 0.98);

  // Off again, rolled again; a restart lays the fleet out again, on its wheels where it started.
  cvc::state::instance(app)("vehicles.fleets.pack.righting").value(std::string("0"));
  art.step_world(1);
  roll_over(es[0]);
  art.step_world(4 * per_s);
  art.drain();
  es = v->entities();
  EXPECT_LT(up_z(es[0]), -0.9) << "down again, and left there";
  ASSERT_TRUE(v->restart_fleet("pack", false));
  art.step_world(per_s);
  art.drain();
  es = v->entities();
  ASSERT_EQ(es.size(), 2u);
  for (int k = 0; k < 2; ++k) {
    EXPECT_GT(up_z(es[k]), 0.98) << k << ": on its wheels after the restart";
    EXPECT_NEAR(es[k].x, start_x[k], 1.0) << k << ": at its start";
    EXPECT_NEAR(es[k].y, start_y[k], 1.0) << k;
  }
}

namespace {
// A street 12 m wide between two blocks 120 m long.
const char *kStreet = R"(
world:
  vehicles:
    archetypes:
      car: { plant: jolt, vehicle: humvee, controllers: [nav@1] }
scene:
  physics: {}
  world: { source: street, cell: 1 }
  nodes:
    - node: ground
      world: street
      source: { box: { size: [140, 60, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
    - node: north
      world: street
      source: { box: { size: [120, 20, 8] } }
      transform: { position: [0, 16, 4] }
      body: static
    - node: south
      world: street
      source: { box: { size: [120, 20, 8] } }
      transform: { position: [0, -16, 4] }
      body: static
)";
} // namespace

// Two Humvees on Jolt meet head on in a 12 m street, on one line, and both get past. nav's plant
// arm braked for walls and people but not for the other vehicles, and a Jolt body cannot be moved
// as nav's de-overlap moves a kinematic box: the two met nose to nose and pushed at full throttle,
// the engines at the torque converter's stall speed, going nowhere (sim_world::config::
// plant_give_way). Now each brakes short of the other, backs off with its wheels the other way and
// passes on its right.
TEST(AriadneWorldVehicles, TwoJoltHumveesMeetingHeadOnInAStreetBothGetPast) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_vehicles(kStreet);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles *v = w->vehicles();
  ASSERT_NE(v, nullptr);
  v->set_wander(false);
  w->sync(&warnings);
  entity_spec a;
  a.archetype = "car";
  a.placed = true;
  a.x = -25.0;
  a.y = 0.0;
  a.yaw = 0.0;
  entity_spec b = a;
  b.x = 25.0;
  b.yaw = 3.14159265358979323846;
  const std::uint64_t ia = v->spawn(a), ib = v->spawn(b);
  ASSERT_NE(ia, 0u);
  ASSERT_NE(ib, 0u);
  v->set_goal(ia, 40.0, 0.0);
  v->set_goal(ib, -40.0, 0.0);
  SceneClockDriver clock(app, resolved_clock(r.scene));
  double closest = 1e9, pushing_s = 0.0, touching_s = 0.0, past_s[2] = {-1.0, -1.0};
  int flips[2] = {0, 0}, gear[2] = {0, 0};
  entity_info e[2];
  const int frames = 45 * 60;
  for (int f = 0; f < frames; ++f) {
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock());
    for (const entity_info &x : v->entities())
      e[x.id == ia ? 0 : 1] = x;
    closest = std::min(closest, std::hypot(e[0].x - e[1].x, e[0].y - e[1].y));
    for (int k = 0; k < 2; ++k) {
      // Pushing: full throttle, at rest, the other close in front (behind, in reverse).
      const entity_info &me = e[k], &it = e[1 - k];
      const double dir = me.gear < 0 ? -1.0 : 1.0;
      const double dx = it.x - me.x, dy = it.y - me.y, dd = std::hypot(dx, dy);
      if (me.throttle > 0.8 && std::fabs(me.speed) < 0.3 && dd < 6.5 &&
          dir * (dx * std::cos(me.yaw) + dy * std::sin(me.yaw)) > 0.8 * dd)
        pushing_s += 1.0 / 60.0;
      if (me.vehicle_contact)
        touching_s += 1.0 / 60.0;
      if (past_s[k] < 0.0 && (k == 0 ? me.x > 25.0 : me.x < -25.0)) // past the other's start
        past_s[k] = f / 60.0;
      const int g = me.gear > 0 ? 1 : (me.gear < 0 ? -1 : 0);
      if (g != 0 && gear[k] != 0 && g != gear[k])
        ++flips[k];
      if (g != 0)
        gear[k] = g;
    }
  }
  std::printf("[head on] past the other's start at %.1f s and %.1f s; ends at x %.1f and %.1f; "
              "closest %.2f m; pushing %.1f s, touching %.1f s; gear flips %d and %d\n",
              past_s[0], past_s[1], e[0].x, e[1].x, closest, pushing_s, touching_s, flips[0],
              flips[1]);
  EXPECT_GT(e[0].x, 25.0) << "the one from the west got past";
  EXPECT_LT(e[1].x, -25.0) << "the one from the east got past";
  EXPECT_LT(pushing_s, 1.0) << "neither pushes into the other";
  EXPECT_LE(std::max(flips[0], flips[1]), 6) << "a gear flipping back and forth is a vehicle stuck";
  for (int k = 0; k < 2; ++k)
    EXPECT_LT(std::fabs(e[k].y), 6.0) << k << ": in the street";
}

// A fleet's size key (vehicles.fleets.<f>.size) starts at its count: writing it adds vehicles
// after its last or takes its last ones off, and the fleet is laid out again from its seed. A
// size out of range is held to 1..256, and the key says what the fleet holds.
// vehicles.pick.at "x,y" answers in vehicles.pick.id with the placed vehicle nearest the point (of
// vehicles.pick.fleet's fleet when it names one), and counts its answers in pick.rev: a map view's
// click follows a vehicle with it. The same point again (a third field after it) picks again.
TEST(AriadneWorldVehicles, APickFindsTheNearestVehicle) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("fleet_pick", R"(requires: [scene.physics]
world:
  vehicles:
    archetypes:
      v: { plant: kinematic, vehicle: humvee, controllers: [nav@1, none] }
    start:
      - { fleet: pack, archetype: v, count: 12, spawn: scattered, seed: 3, rally: { count: 3 },
          policy: builtin }
      - { fleet: lone, archetype: v, count: 1, spawn: scattered, seed: 9, policy: builtin }
scene:
  clock: { paused: true }
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [160, 160, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)")
               .string());
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  const auto settle = [&] {
    art.drain();
    art.step_world(1);
    art.drain();
  };
  settle();
  const std::vector<entity_info> ents = v->entities();
  ASSERT_EQ(ents.size(), 13u);
  const entity_info *target = nullptr, *lone = nullptr;
  for (const entity_info &e : ents) {
    if (e.fleet == "pack" && !target)
      target = &e;
    if (e.fleet == "lone")
      lone = &e;
  }
  ASSERT_TRUE(target && lone && target->placed && lone->placed);
  EXPECT_EQ(val(app, "vehicles.pick.id"), ""); // nothing asked yet
  cvc::state &at = cvc::state::instance(app)("vehicles.pick.at");
  at.value(std::to_string(target->x + 0.5) + "," + std::to_string(target->y - 0.5));
  settle();
  EXPECT_EQ(val(app, "vehicles.pick.id"), std::to_string(target->id));
  EXPECT_EQ(val(app, "vehicles.pick.rev"), "1");
  // Only the lone fleet's, however near the pack's is.
  cvc::state::instance(app)("vehicles.pick.fleet").value(std::string("lone"));
  at.value(std::to_string(target->x) + "," + std::to_string(target->y) + ",2");
  settle();
  EXPECT_EQ(val(app, "vehicles.pick.id"), std::to_string(lone->id));
  EXPECT_EQ(val(app, "vehicles.pick.rev"), "2");
  // No such fleet: no vehicle.
  cvc::state::instance(app)("vehicles.pick.fleet").value(std::string("none"));
  at.value(std::to_string(target->x) + "," + std::to_string(target->y) + ",3");
  settle();
  EXPECT_EQ(val(app, "vehicles.pick.id"), "");
  // Not a point: nothing changes.
  at.value(std::string("here"));
  settle();
  EXPECT_EQ(val(app, "vehicles.pick.rev"), "3");
}

TEST(AriadneWorldVehicles, AFleetsSizeKeyAddsAndTakesOffVehicles) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("fleet_size", R"(requires: [scene.physics]
world:
  vehicles:
    archetypes:
      v: { plant: kinematic, vehicle: humvee, controllers: [nav@1, none] }
    start:
      - { fleet: pack, archetype: v, count: 12, spawn: scattered, seed: 3, rally: { count: 3 },
          policy: builtin }
scene:
  clock: { paused: true }
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [160, 160, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)")
               .string());
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  const auto settle = [&] {
    art.drain();
    art.step_world(1);
    art.drain();
  };
  const auto placed = [&] {
    const std::shared_ptr<const fleet_poses> p = v->poses("pack");
    return p ? p->size() : std::size_t{0};
  };
  const auto members = [&] {
    std::size_t n = 0;
    for (const entity_info &e : v->entities())
      n += e.fleet == "pack" ? 1 : 0;
    return n;
  };
  settle();
  EXPECT_EQ(val(app, "vehicles.fleets.pack.size"), "12");
  EXPECT_EQ(placed(), 12u);
  cvc::state &size = cvc::state::instance(app)("vehicles.fleets.pack.size");
  size.value(std::string("30"));
  settle();
  EXPECT_EQ(members(), 30u);
  EXPECT_EQ(placed(), 30u);
  EXPECT_EQ(val(app, "vehicles.fleets.pack.count"), "30");
  size.value(std::string("5"));
  settle();
  EXPECT_EQ(members(), 5u);
  EXPECT_EQ(placed(), 5u);
  size.value(std::string("100000"));
  settle();
  EXPECT_EQ(members(), 256u);
  EXPECT_EQ(val(app, "vehicles.fleets.pack.size"), "256");
  size.value(std::string("0"));
  settle();
  EXPECT_EQ(members(), 1u);
  EXPECT_EQ(val(app, "vehicles.fleets.pack.size"), "1");
  size.value(std::string("lots")); // not a number: nothing changes
  settle();
  EXPECT_EQ(members(), 1u);
}

// A fleet's poses are a snapshot (FL1d): poses(fleet) gives its placed vehicles as the last
// publish left them (ids, chassis centres, headings, speeds, teams, the box they lie in and the
// tick), the same the fleet's .tick and .bounds keys say. A snapshot held stays as it was while the
// world steps on, another thread reads them without a lock, and a fleet gone has none.
TEST(AriadneWorldVehicles, AFleetsPosesAreASnapshot) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("fleet_poses", kFleetDoc).string());
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  art.drain();
  art.step_world(1);
  art.drain();
  const std::shared_ptr<const fleet_poses> p = v->poses("city");
  ASSERT_NE(p, nullptr);
  ASSERT_EQ(p->size(), 64u);
  EXPECT_EQ(p->tick, art.scene_world()->world().tick());
  EXPECT_EQ(v->poses("solo"), nullptr); // an unnamed vehicle is no fleet's
  EXPECT_EQ(v->poses("town"), nullptr);
  std::vector<entity_info> city;
  for (const entity_info &e : v->entities())
    if (e.fleet == "city")
      city.push_back(e);
  ASSERT_EQ(city.size(), 64u);
  for (std::size_t k = 0; k < 64; ++k) {
    EXPECT_EQ(p->id[k], city[k].id) << k;
    EXPECT_NEAR(p->x[k], city[k].x, 1e-3) << k;
    EXPECT_NEAR(p->y[k], city[k].y, 1e-3) << k;
    EXPECT_NEAR(p->yaw[k], city[k].yaw, 1e-4) << k;
    EXPECT_EQ(p->team[k], city[k].rally) << k;
    EXPECT_GE(p->x[k], p->min_x - 1e-3);
    EXPECT_LE(p->x[k], p->max_x + 1e-3);
    EXPECT_GE(p->y[k], p->min_y - 1e-3);
    EXPECT_LE(p->y[k], p->max_y + 1e-3);
  }
  EXPECT_LT(p->max_x, -200.0 * 0.4 + 4.0); // laid out in the west 30 %
  EXPECT_EQ(val(app, "vehicles.fleets.city.tick"), std::to_string(p->tick));
  double b[4] = {};
  ASSERT_EQ(std::sscanf(val(app, "vehicles.fleets.city.bounds").c_str(), "%lf,%lf,%lf,%lf", &b[0],
                        &b[1], &b[2], &b[3]),
            4);
  EXPECT_NEAR(b[0], p->min_x, 1e-3);
  EXPECT_NEAR(b[3], p->max_y, 1e-3);

  // A reader on another thread while the world steps: every snapshot whole, and newer ones come.
  const std::uint64_t held_tick = p->tick;
  const std::vector<float> held_x = p->x;
  std::atomic<bool> stop{false};
  std::atomic<int> reads{0}, torn{0};
  std::atomic<std::uint64_t> latest{0};
  std::thread reader([&] {
    while (!stop.load()) {
      if (const std::shared_ptr<const fleet_poses> q = v->poses("city")) {
        if (q->size() != 64 || q->x.size() != 64 || q->team.size() != 64)
          ++torn;
        latest = q->tick;
        ++reads;
      }
      std::this_thread::yield();
    }
  });
  for (int k = 0; k < 120; ++k) // a batch publishes once, at its end: a step a batch, 120 swaps
    art.step_world(1);
  art.drain();
  const std::shared_ptr<const fleet_poses> later = v->poses("city");
  const std::uint64_t newest = later ? later->tick : 0;
  // The reader takes the newest too, in its own time: a loaded runner may not have run it since.
  for (int k = 0; k < 5000 && latest.load() < newest; ++k)
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  stop = true;
  reader.join();
  ASSERT_NE(later, nullptr);
  EXPECT_GT(reads.load(), 0);
  EXPECT_EQ(torn.load(), 0);
  EXPECT_EQ(latest.load(), newest);
  EXPECT_GT(newest, p->tick);
  EXPECT_EQ(p->tick, held_tick); // the one held is as it was
  EXPECT_EQ(p->x, held_x);
  EXPECT_NE(later->x, p->x); // they drove

  // Its vehicles gone, it has none.
  v->clear();
  art.step_world(1);
  art.drain();
  EXPECT_EQ(v->poses("city"), nullptr);
  EXPECT_TRUE(v->starts().empty());
}

// A gym lays a document's fleet out at each reset (FL1d, gym_options::fleets): its vehicles are
// the agents (after any of the options' own), laid out from the fleet's seed plus the reset's, so
// each seed has its layout and the same seed the same one. Their goals are held, and the episode
// ends with every one of them at its own.
TEST(AriadneWorldGym, AFleetIsTheGymsAgents) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  std::string doc = kFleetDoc;
  const std::string entry = "{ fleet: city, archetype: v, count: 64, spawn: opposed, seed: 7, "
                            "rally: { count: 4 },\n          policy: builtin }";
  doc.replace(doc.find(entry), entry.size(),
              "{ fleet: squad, archetype: v, count: 6, seed: 4, policy: builtin }");
  const std::string path = write_doc("gym_fleet", doc).string();
  {
    gym_options bad;
    bad.fleets = {"armada"};
    try {
      WorldGym refused(path, bad);
      ADD_FAILURE() << "a fleet the document does not declare";
    } catch (const std::runtime_error &e) {
      EXPECT_NE(std::string(e.what()).find("has no fleet 'armada' (its fleets: squad)"),
                std::string::npos)
          << e.what();
    }
  }
  gym_options o;
  o.fleets = {"squad"};
  o.max_steps = 2000;
  WorldGym gym(path, o);
  const gym_observation first = gym.reset(1);
  ASSERT_EQ(first.n, 6u); // the fleet's alone: the document's solo is not an agent
  for (std::size_t i = 0; i < first.n; ++i) {
    EXPECT_EQ(first.plant[i], "kinematic");
    EXPECT_GT(first.goal_dist[i], 1.0) << i;
  }
  EXPECT_EQ(gym.vehicles().fleets(), std::vector<std::string>{"squad"});
  const std::vector<double> none(6, std::numeric_limits<double>::quiet_NaN());
  gym.step(none, none);
  EXPECT_EQ(val(gym.app(), "vehicles.fleets.squad.seed"), "5"); // its 4, plus the reset's 1
  const gym_observation other = gym.reset(2);
  ASSERT_EQ(other.n, 6u);
  EXPECT_NE(other.x, first.x);
  const gym_observation again = gym.reset(1);
  ASSERT_EQ(again.n, 6u);
  for (std::size_t i = 0; i < 6; ++i) {
    EXPECT_DOUBLE_EQ(again.x[i], first.x[i]) << i;
    EXPECT_DOUBLE_EQ(again.goal_x[i], first.goal_x[i]) << i;
  }
  // The navigator drives them all to their goals, and the episode ends.
  gym_step s;
  for (std::uint64_t k = 0; k < o.max_steps; ++k) {
    s = gym.step(none, none);
    if (s.terminated || s.truncated)
      break;
  }
  EXPECT_TRUE(s.terminated) << "step " << s.observation.step;
  for (std::size_t i = 0; i < 6; ++i)
    EXPECT_EQ(s.observation.reached[i], 1) << i;
  for (std::size_t i = 0; i < 6; ++i) // held: the goals laid out, not wandered from
    EXPECT_DOUBLE_EQ(s.observation.goal_x[i], again.goal_x[i]) << i;

  // The options' own agents come first.
  gym_options both = o;
  entity_spec lead;
  lead.archetype = "v";
  lead.name = "lead";
  lead.controller = "none";
  both.agents = {lead};
  WorldGym mixed(path, both);
  const gym_observation m = mixed.reset(1);
  ASSERT_EQ(m.n, 7u);
  EXPECT_EQ(mixed.vehicles().entities().front().spec.name, "lead");
}

TEST(AriadneWorldVehicles, TheWorldBlockTakesIntentsAndTheExternalController) {
  REQUIRE_YAML();
  LoadResult r = load_intents();
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.scene.vehicle_intents, "/drive");
  ASSERT_EQ(r.scene.vehicles.size(), 1u);
  EXPECT_EQ(r.scene.vehicles[0].controllers.back(), "external");
  const auto error = [](const std::string &intents) {
    cvc::app app;
    register_world_block(app);
    LoadResult bad = load_string(app, "world:\n  vehicles:\n    intents: " + intents +
                                          "\n    archetypes:\n      v: { vehicle: humvee }\n"
                                          "scene:\n  nodes: []\n");
    world_rules x = default_world_rules();
    const Value *block = find_world_block(bad);
    return block ? parse_world_block(*block, x) : std::string("no world: block");
  };
  EXPECT_EQ(error("drive.cars"), "");
  EXPECT_NE(error("\"a..b\"").find("intents: expects a state path"), std::string::npos);
  EXPECT_NE(error("\"two words\"").find("intents: expects a state path"), std::string::npos);
  entity_intent::mode m = entity_intent::mode::off;
  EXPECT_TRUE(parse_intent_mode("blend", m));
  EXPECT_EQ(m, entity_intent::mode::blend);
  EXPECT_FALSE(parse_intent_mode("steer", m));
  EXPECT_STREQ(intent_mode_name(entity_intent::mode::replace), "replace");
}

TEST(AriadneWorldVehicles, AnIntentDrivesAnExternalEntity) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_intents();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles &v = *w->vehicles();
  EXPECT_EQ(v.intents_key(), "drive");
  w->sync(&warnings);
  const std::uint64_t id = spawn_at(v, "external", -40.0, 0.0);
  SceneClockDriver clock(app, resolved_clock(r.scene));

  // No intent: it holds still where it was put.
  run(app, *w, clock, 120);
  const entity_info start = entity(v, id);
  EXPECT_LT(planar(start, -40.0, 0.0), 3.0); // the chassis centre, ahead of the point
  EXPECT_LT(std::fabs(start.speed), 0.05);
  EXPECT_EQ(val(app, "entities.1.command.by"), "hold");

  // The setter: straight ahead at 2 m/s^2.
  entity_intent go;
  go.command = entity_intent::mode::replace;
  go.accel = 2.0;
  EXPECT_TRUE(v.set_intent(id, go));
  EXPECT_EQ(v.intent(id), go);
  EXPECT_FALSE(v.set_intent(99, go)) << "not an entity";
  entity_intent bad = go;
  bad.weight = 2.0;
  EXPECT_FALSE(v.set_intent(id, bad));
  run(app, *w, clock, 180); // 3 s
  const entity_info moved = entity(v, id);
  EXPECT_GT(moved.x - start.x, 4.0) << moved.x;
  EXPECT_LT(std::fabs(moved.y - start.y), 0.5) << moved.y;
  EXPECT_GT(moved.speed, 2.0);
  EXPECT_EQ(moved.intent, go);
  EXPECT_NEAR(moved.command_accel, 2.0, 1e-3);
  EXPECT_EQ(val(app, "entities.1.command.by"), "intent");

  // Its keys: turn left. A change of a key replaces the setter's intent.
  cvc::state &st = cvc::state::instance(app);
  st("entities.1.intent.steer").value("0.3");
  st("entities.1.intent.accel").value("0.5");
  run(app, *w, clock, 120);
  const entity_info turned = entity(v, id);
  EXPECT_EQ(v.intent(id).command, entity_intent::mode::replace) << "a steer with no mode replaces";
  EXPECT_NEAR(v.intent(id).steer, 0.3, 1e-12);
  EXPECT_GT(turned.yaw, moved.yaw + 0.3) << turned.yaw;
  EXPECT_NEAR(turned.command_steer, 0.3, 1e-6);

  // Off: it brakes to a stop and holds there.
  st("entities.1.intent.mode").value("off");
  run(app, *w, clock, 240);
  const entity_info held = entity(v, id);
  EXPECT_LT(std::fabs(held.speed), 0.05) << held.speed;
  run(app, *w, clock, 60);
  EXPECT_LT(planar(entity(v, id), held.x, held.y), 0.05);

  // The intents table, by name: the entity's own keys have not changed, so the table's does.
  const std::uint64_t named = spawn_at(v, "external", 30.0, -40.0, "lead");
  run(app, *w, clock, 30);
  st("drive.lead.intent.accel").value("1.5");
  run(app, *w, clock, 120);
  EXPECT_DOUBLE_EQ(v.intent(named).accel, 1.5);
  EXPECT_GT(entity(v, named).speed, 1.0);
  // Removed: its intent goes with it.
  EXPECT_TRUE(v.despawn(named));
  EXPECT_FALSE(v.set_intent(named, go));
  EXPECT_EQ(v.intent(named), entity_intent{});
}

TEST(AriadneWorldVehicles, ABlendIsTheWeightedCommandAndAForcePushesTheDrive) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_intents();
  ASSERT_TRUE(r.ok) << r.error;
  // Three worlds alike, but for the intent on their one nav@1 entity: none, a replace, a blend.
  struct one {
    cvc::app app;
    std::unique_ptr<SceneWorld> w;
    std::unique_ptr<SceneClockDriver> clock;
    std::uint64_t id = 0;
  };
  const auto make = [&](one &o) {
    std::vector<std::string> warnings;
    o.w = SceneWorld::from_scene(o.app, r.scene, "", "physics", &warnings);
    ASSERT_NE(o.w, nullptr);
    o.w->sync(&warnings);
    o.id = spawn_at(*o.w->vehicles(), "nav@1", -40.0, -10.0);
    o.clock = std::make_unique<SceneClockDriver>(o.app, resolved_clock(r.scene));
  };
  one plain, mine, half;
  make(plain);
  make(mine);
  make(half);
  entity_intent in;
  in.command = entity_intent::mode::replace;
  in.steer = 0.2;
  in.accel = 1.0;
  ASSERT_TRUE(mine.w->vehicles()->set_intent(mine.id, in));
  in.command = entity_intent::mode::blend;
  in.weight = 0.25;
  ASSERT_TRUE(half.w->vehicles()->set_intent(half.id, in));
  for (one *o : {&plain, &mine, &half})
    run(o->app, *o->w, *o->clock, 2); // the clock anchors, then the first navigator tick
  const entity_info a = entity(*plain.w->vehicles(), plain.id);
  const entity_info b = entity(*mine.w->vehicles(), mine.id);
  const entity_info c = entity(*half.w->vehicles(), half.id);
  EXPECT_NEAR(b.command_steer, 0.2, 1e-6);
  EXPECT_NEAR(c.command_steer, 0.75 * a.command_steer + 0.25 * 0.2, 1e-5)
      << a.command_steer << " " << c.command_steer;
  EXPECT_NEAR(c.command_accel, 0.75 * a.command_accel + 0.25 * 1.0, 1e-4)
      << a.command_accel << " " << c.command_accel;
  EXPECT_EQ(val(half.app, "entities.1.command.by"), "blend");
  EXPECT_EQ(val(plain.app, "entities.1.command.by"), "nav@1");

  // A force north on the drive: the same nav@1 run ends north of the plain one, and the plain
  // drive is untouched by a force of zero.
  one pushed, zero;
  make(pushed);
  make(zero);
  entity_intent north;
  north.force_y = 3.0;
  ASSERT_TRUE(pushed.w->vehicles()->set_intent(pushed.id, north));
  ASSERT_TRUE(zero.w->vehicles()->set_intent(zero.id, entity_intent{}));
  run(plain.app, *plain.w, *plain.clock, 238);
  run(pushed.app, *pushed.w, *pushed.clock, 240);
  run(zero.app, *zero.w, *zero.clock, 240);
  const entity_info p = entity(*plain.w->vehicles(), plain.id);
  const entity_info q = entity(*pushed.w->vehicles(), pushed.id);
  EXPECT_GT(q.y, p.y + 0.5) << p.x << "," << p.y << " vs " << q.x << "," << q.y;
  EXPECT_EQ(zero.w->world().state_hash(), plain.w->world().state_hash());
}

// Intents may be set from another thread while the world steps: a writer keeps replacing a's
// intent (and blending b's) as the frames run, and the last one set wins. The frames start once
// the writer has landed its first intent, and go on past 120 until another lands while the world
// steps. A thread may start late, or be descheduled: on a busy machine all 120 frames (a few tens
// of milliseconds) can pass before it runs. Then none of its intents reach a, which sits still,
// and only the last 6 frames move it (0.108 m/s, what Windows CI read on #1318).
TEST(AriadneWorldVehicles, IntentsMaybeSetFromAnotherThread) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_intents();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  const std::uint64_t a = spawn_at(v, "external", -40.0, 20.0);
  const std::uint64_t b = spawn_at(v, "nav@1", 20.0, 20.0);
  SceneClockDriver clock(app, resolved_clock(r.scene));
  std::atomic<bool> done{false};
  std::atomic<int> landed{0}; // the writer's intents a took
  std::thread writer([&] {
    for (int i = 0; !done.load(); ++i) {
      entity_intent in;
      in.command = entity_intent::mode::replace;
      in.accel = 1.0 + (i % 3);
      in.force_x = (i % 5) * 0.5;
      if (v.set_intent(a, in))
        landed.fetch_add(1);
      in.command = entity_intent::mode::blend;
      v.set_intent(b, in);
      (void)v.intent(a);
    }
  });
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (landed.load() == 0 && std::chrono::steady_clock::now() < deadline)
    std::this_thread::yield();
  const int before = landed.load();
  run(app, *w, clock, 120);
  // The writer may be descheduled for all 120 frames: step on, a frame at a time, until one of its
  // intents lands while the world steps (10 s at most).
  const auto more = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (landed.load() == before && std::chrono::steady_clock::now() < more)
    run(app, *w, clock, 1);
  const int during = landed.load() - before;
  done = true;
  writer.join();
  const std::vector<entity_info> all = v.entities();
  const bool there =
      std::any_of(all.begin(), all.end(), [a](const entity_info &e) { return e.id == a; });
  const double moving = there ? entity(v, a).speed : -1.0;
  ASSERT_GT(before, 0) << "the writer landed no intent in 10 s";
  EXPECT_GT(during, 0) << "no intent landed while the frames ran";
  entity_intent last;
  last.command = entity_intent::mode::replace;
  last.accel = 2.5;
  ASSERT_TRUE(v.set_intent(a, last));
  run(app, *w, clock, 6);
  EXPECT_EQ(entity(v, a).intent, last);
  EXPECT_GT(entity(v, a).speed, 0.5)
      << "after the 120 threaded frames a's speed was " << moving << " m/s, " << during
      << " intents landed during them, and a " << (there ? "existed" : "was missing");
}

TEST(AriadneWorldVehicles, AServerDocumentSteersThroughItsPublishedNamespace) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_intents();
  ASSERT_TRUE(r.ok) << r.error;
  // The relay's document publishes `drive`; the world here reads it as its intents table (a
  // client's world reads the same keys once the relay replicates them).
  cvc::app app;
  const fs::path doc = write_doc("drive_server", R"(meta: { name: driver, min_libcvc: 3.7.5 }
server:
  publish: [drive]
on_tick: |
  (if (> (int (state-get "sim.tick")) 240)
    (state-set "drive.lead.intent.accel" "2")
    (state-set "drive.lead.intent.accel" "0"))
)");
  ServerDocument server(app, "garage");
  ASSERT_EQ(server.read(doc.string()), "");
  for (const std::string &warning : server.load(doc.string()))
    ADD_FAILURE() << "warning: " << warning;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  const std::uint64_t id = spawn_at(v, "external", -40.0, -40.0, "lead");
  SceneClockDriver clock(app, resolved_clock(r.scene));
  std::uint64_t tick = 0;
  const auto steps = [&](int frames) {
    for (int i = 0; i < frames; ++i) {
      tick += 2; // the relay's 120 Hz under a 60 Hz frame
      server.step(tick, tick / 120.0);
      clock.drive(1.0 / 60.0);
      w->follow(app.world_clock());
    }
  };
  steps(60);
  EXPECT_EQ(val(app, "drive.lead.intent.accel"), "0");
  EXPECT_LT(std::fabs(entity(v, id).speed), 0.1);
  steps(180);
  EXPECT_EQ(val(app, "drive.lead.intent.accel"), "2");
  EXPECT_DOUBLE_EQ(v.intent(id).accel, 2.0);
  EXPECT_GT(entity(v, id).speed, 2.0);
}

// ---------------------------------------------------------------------------------------------
// Entity poses (the `pose` controller): an entity an outside simulation places, by its keys, a
// packed value, a table of poses, a C++ (or Python) setter and a server document's published
// namespace. No plant integrates it; its chassis is a kinematic box at each pose.

namespace {

const char *kPoses = R"(
world:
  vehicles:
    poses: /fleet
    archetypes:
      humvee:
        vehicle: humvee
        controllers: [pose, nav@1]
      racer:
        plant: kinematic
        vehicle: roboracer
        controllers: [nav@1]
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [160, 160, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
    - node: crate
      source: { box: { size: [1, 1, 1] } }
      transform: { position: [40, 30, 0.5] }
      body: { mass: 50 }
)";

LoadResult load_poses() {
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, kPoses);
  if (r.ok)
    if (const Value *world = find_world_block(r)) {
      world_rules rules = default_world_rules();
      EXPECT_EQ(parse_world_block(*world, rules), "");
      r.scene.vehicles = rules.vehicles;
      r.scene.vehicle_poses = rules.vehicle_poses;
    }
  return r;
}

// A `pose` humvee, with no pose yet (or at a spawn's place when `at` is given).
std::uint64_t spawn_posed(WorldVehicles &v, const std::string &name = std::string()) {
  entity_spec s;
  s.archetype = "humvee";
  s.controller = "pose";
  s.name = name;
  std::string why;
  const std::uint64_t id = v.spawn(s, &why);
  EXPECT_NE(id, 0u) << why;
  return id;
}

// The scripted track: where entity `id`'s keys put it at frame k (exactly representable numbers).
entity_pose track(int k) {
  entity_pose p;
  p.x = -20.0 + 0.25 * k;
  p.y = 10.0 - 0.125 * k;
  p.heading = -0.5 + 0.0078125 * k;
  p.speed = 15.0;
  p.steer = 0.0625 * ((k / 30) % 2 ? 1 : -1);
  return p;
}

void write_track(cvc::state &st, std::uint64_t id, const entity_pose &p) {
  const std::string at = "entities." + std::to_string(id) + ".pose.";
  char buf[32];
  const auto put = [&](const char *leaf, double v) {
    std::snprintf(buf, sizeof(buf), "%.17g", v);
    st(at + leaf).value(std::string(buf));
  };
  put("x", p.x);
  put("y", p.y);
  put("heading", p.heading);
  put("speed", p.speed);
  put("steer", p.steer);
}

// The chassis's height a kinematic box stands at on the square's top (z = 0): its wheels' radius
// and half its height.
double stand_height() {
  const cvc::physics::vehicle_desc d = cvc::physics::vehicle_desc::humvee();
  return d.half_extents.z + d.axles.front().wheel_radius;
}

} // namespace

TEST(AriadneWorldVehicles, TheWorldBlockTakesPosesAndThePoseController) {
  REQUIRE_YAML();
  LoadResult r = load_poses();
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.scene.vehicle_poses, "/fleet");
  ASSERT_EQ(r.scene.vehicles.size(), 2u);
  EXPECT_EQ(r.scene.vehicles[0].controllers.front(), "pose");
  EXPECT_TRUE(vehicle_controller_known("pose"));
  const auto error = [](const std::string &poses) {
    cvc::app app;
    register_world_block(app);
    LoadResult bad = load_string(app, "world:\n  vehicles:\n    poses: " + poses +
                                          "\n    archetypes:\n      v: { vehicle: humvee }\n"
                                          "scene:\n  nodes: []\n");
    world_rules x = default_world_rules();
    const Value *block = find_world_block(bad);
    return block ? parse_world_block(*block, x) : std::string("no world: block");
  };
  EXPECT_EQ(error("fleet.cars"), "");
  EXPECT_NE(error("\"a..b\"").find("poses: expects a state path"), std::string::npos);

  // The packed records: written and read back exactly, a bad record skipped.
  entity_pose a;
  a.x = 1.0 / 3.0;
  a.y = -2.5e7;
  a.heading = 3.0;
  a.speed = 7.25;
  a.time = 0.06;
  entity_pose b;
  b.x = 4.0;
  b.y = 5.0;
  b.z = 1.5;
  b.pitch = 0.1;
  b.roll = -0.2;
  b.steer = 0.3;
  b.rear_axle = true;
  const std::string text = pack_poses({{"1", a}, {"lead", b}});
  std::vector<std::pair<std::string, entity_pose>> back;
  EXPECT_TRUE(parse_poses(text, back));
  ASSERT_EQ(back.size(), 2u);
  EXPECT_EQ(back[0].first, "1");
  EXPECT_EQ(back[0].second.x, a.x);
  EXPECT_EQ(back[0].second.y, a.y);
  EXPECT_TRUE(std::isnan(back[0].second.z));
  EXPECT_EQ(back[0].second.time, 0.06);
  EXPECT_FALSE(back[0].second.rear_axle);
  EXPECT_EQ(back[1].first, "lead");
  EXPECT_EQ(back[1].second.z, 1.5);
  EXPECT_EQ(back[1].second.roll, -0.2);
  EXPECT_TRUE(back[1].second.rear_axle);
  EXPECT_TRUE(std::isnan(back[1].second.time));
  EXPECT_FALSE(
      parse_poses(text + "\nbad 1 2\n2 1 2 nan 0 0 0 0 0 nan;3 inf 0 0 0 0 0 0 0 nan", back));
  ASSERT_EQ(back.size(), 3u) << "the good ones, the bad two left";
  EXPECT_EQ(back[2].first, "2");
  // Numbers read as std::stod reads them, in any spelling: a sign, an exponent, hex, separators;
  // one out of range (or not a number) makes its record bad.
  EXPECT_TRUE(parse_poses("p +1.5 -2e1 nan 0x10 0 0 0.25 0 nan\r\n", back));
  ASSERT_EQ(back.size(), 1u);
  EXPECT_EQ(back[0].first, "p");
  EXPECT_EQ(back[0].second.x, 1.5);
  EXPECT_EQ(back[0].second.y, -20.0);
  EXPECT_EQ(back[0].second.heading, 16.0);
  EXPECT_EQ(back[0].second.speed, 0.25);
  EXPECT_TRUE(parse_poses("q,1,2,nan,0,0,0,0,0,nan;;", back));
  ASSERT_EQ(back.size(), 1u);
  EXPECT_EQ(back[0].second.y, 2.0);
  EXPECT_FALSE(parse_poses("r 1e400 0 nan 0 0 0 0 0 nan\ns 1 0 nan 0 0 0 0 0x nan", back));
  EXPECT_TRUE(back.empty());
}

// Poses on the keys, each frame, with no plant integrating the entity: it is exactly where they
// say, standing on the ground, its chassis a kinematic body there; its wheels steer and roll.
TEST(AriadneWorldVehicles, APoseEntityFollowsAScriptedTrackExactly) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_poses();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  EXPECT_EQ(v.poses_key(), "fleet");
  const std::uint64_t id = spawn_posed(v, "lead");
  SceneClockDriver clock(app, resolved_clock(r.scene));
  const std::size_t bodies = w->world().body_count();

  // No pose yet: it waits, out of the world.
  run(app, *w, clock, 10);
  EXPECT_FALSE(entity(v, id).placed);
  EXPECT_FALSE(entity(v, id).posed);
  EXPECT_EQ(val(app, "entities.1.controller"), "pose");

  cvc::state &st = cvc::state::instance(app);
  const double h = stand_height();
  const std::uint64_t t0 = w->world().tick(); // its chassis goes in at the next step
  for (int k = 0; k < 240; ++k) {
    write_track(st, id, track(k));
    run(app, *w, clock, 1);
    const entity_info e = entity(v, id);
    const entity_pose want = track(k);
    ASSERT_TRUE(e.placed && e.posed) << "frame " << k;
    // Exactly the pose, bit for bit: x, y, the heading, the speed and the steer.
    EXPECT_EQ(e.x, want.x) << "frame " << k;
    EXPECT_EQ(e.y, want.y) << "frame " << k;
    EXPECT_EQ(e.yaw, want.heading) << "frame " << k;
    EXPECT_EQ(e.speed, want.speed);
    EXPECT_EQ(e.steer, want.steer);
    EXPECT_EQ(e.z, h) << "standing on the square's top";
    // Its chassis is a body there (as the physics world keeps it, in floats).
    const cvc::physics::body_state b = w->world().state(e.chassis);
    EXPECT_NEAR(b.position.x, want.x, 1e-4);
    EXPECT_NEAR(b.position.y, want.y, 1e-4);
    EXPECT_NEAR(b.position.z, h, 1e-4);
  }
  EXPECT_EQ(w->world().body_count(), bodies + 1) << "one body: its chassis";
  EXPECT_EQ(val(app, "entities.1.command.by"), "pose");
  // No plant has it, and none was made for it.
  const std::vector<entity_plant> plants = v.plants();
  ASSERT_EQ(plants.size(), 1u);
  EXPECT_EQ(plants[0].model, "pose");
  // Its wheels: the front ones steered by the pose's steer, every one rolled at its speed.
  const std::vector<entity_wheel> wheels = v.wheels(id);
  ASSERT_EQ(wheels.size(), 4u);
  EXPECT_DOUBLE_EQ(wheels[0].steer, track(239).steer);
  EXPECT_DOUBLE_EQ(wheels[3].steer, 0.0);
  const double r0 = cvc::physics::vehicle_desc::humvee().axles.front().wheel_radius;
  // 15 m/s, every step after the one that put it in
  const double rolled =
      15.0 * static_cast<double>(w->world().tick() - t0 - 1) * w->world().config().fixed_dt;
  EXPECT_NEAR(std::cos(wheels[0].spin), std::cos(rolled / r0), 1e-6);
  EXPECT_NEAR(std::sin(wheels[0].spin), std::sin(rolled / r0), 1e-6);
  EXPECT_NEAR(wheels[0].z, -h + r0, 1e-9) << "on the ground under it";

  // A matrix: its translation and rotation (here pitched nose down and rolled).
  const double p = 0.1, rl = -0.05, hd = 0.75;
  const double cp = std::cos(p), sp = std::sin(p), cr = std::cos(rl), sr = std::sin(rl),
               ch = std::cos(hd), sh = std::sin(hd);
  // R = Rz(hd) Ry(p) Rx(rl), row-major, with (5, -6, 1.75) its translation.
  const double m[16] = {ch * cp,
                        ch * sp * sr - sh * cr,
                        ch * sp * cr + sh * sr,
                        5.0,
                        sh * cp,
                        sh * sp * sr + ch * cr,
                        sh * sp * cr - ch * sr,
                        -6.0,
                        -sp,
                        cp * sr,
                        cp * cr,
                        1.75,
                        0.0,
                        0.0,
                        0.0,
                        1.0};
  std::string text;
  for (int i = 0; i < 16; ++i) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%s%.17g", i ? "," : "", m[i]);
    text += buf;
  }
  st("entities.1.pose.matrix").value(text);
  run(app, *w, clock, 30);
  const entity_info e = entity(v, id);
  EXPECT_NEAR(e.x, 5.0, 1e-12);
  EXPECT_NEAR(e.y, -6.0, 1e-12);
  EXPECT_NEAR(e.z, 1.75, 1e-12);
  EXPECT_NEAR(e.yaw, hd, 1e-12);
  EXPECT_NEAR(e.pose.pitch, p, 1e-12);
  EXPECT_NEAR(e.pose.roll, rl, 1e-12);
  const cvc::physics::quat q = w->world().state(e.chassis).rotation;
  // Its nose (the body's +x) points along the matrix's first column.
  const double nx = 1.0 - 2.0 * (q.y * q.y + q.z * q.z), ny = 2.0 * (q.x * q.y + q.w * q.z),
               nz = 2.0 * (q.x * q.z - q.w * q.y);
  EXPECT_NEAR(nx, m[0], 1e-5);
  EXPECT_NEAR(ny, m[4], 1e-5);
  EXPECT_NEAR(nz, m[8], 1e-5);

  // A rear axle's point: its centre is ahead of it along the heading.
  st("entities.1.pose.matrix").value("");
  st("entities.1.pose.x").value("0");
  st("entities.1.pose.y").value("0");
  st("entities.1.pose.heading").value("1.5707963267948966");
  st("entities.1.pose.ref").value("rear");
  run(app, *w, clock, 30);
  const entity_info rear = entity(v, id);
  double axle = 0.0;
  for (const cvc::physics::axle_desc &a : cvc::physics::vehicle_desc::humvee().axles)
    axle = std::min(axle, a.x);
  EXPECT_NEAR(rear.x, 0.0, 1e-9);
  EXPECT_NEAR(rear.y, -axle, 1e-9);
  entity_pose given;
  ASSERT_TRUE(v.pose(id, given));
  EXPECT_TRUE(given.rear_axle) << "pose() is what was given";
  EXPECT_EQ(given.x, 0.0);

  // The state after the track, pinned on every platform (a cross-platform-deterministic Jolt, as
  // physics_world_test's golden scene): no plant, so the poses and the crate decide it.
  const std::uint64_t hash = w->world().state_hash();
  std::printf("[pose-track] state hash after %llu ticks: %016llx\n",
              static_cast<unsigned long long>(w->world().tick()),
              static_cast<unsigned long long>(hash));
  EXPECT_EQ(w->world().tick(), 618u); // 1/120 s steps (cvc::kSimQuantum)
  if (cvc::physics::backend_capabilities(cvc::physics::backend::jolt) &
      cvc::physics::cap_determinism_cross_platform)
    EXPECT_EQ(hash, 0xe6d183c87bbc907eull) << std::hex << "state hash " << hash;
}

// The telemetry's rate (physics.telemetry_hz, kSceneTelemetryHz by default). Each frame that steps
// writes the world's tick and time; an entity's pose and books, and the stats' lines, only on the
// frame whose steps cross into a new tenth of a second of world time (counted in steps from tick 0,
// so at the same ticks at any frame rate). 0 writes them every frame that steps, and a world that
// stops writes them once more, where it stopped. Only what changed is written.
TEST(AriadneWorldVehicles, TheTelemetryIsWrittenAtItsRate) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_poses();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  const std::uint64_t id = spawn_posed(v, "lead");
  SceneClockDriver clock(app, resolved_clock(r.scene));
  cvc::state &st = cvc::state::instance(app);
  EXPECT_EQ(val(app, "physics.telemetry_hz"), "10") << "seeded";
  const auto writes = [&](const std::string &path) { return st(path).revision(); };
  const std::string x_key = "entities." + std::to_string(id) + ".x";

  int k = 0;
  write_track(st, id, track(k));
  run(app, *w, clock, 10); // placed at its first pose
  ASSERT_TRUE(entity(v, id).placed);
  const double dt = w->world().config().fixed_dt;
  const auto every =
      static_cast<std::uint64_t>(std::llround(0.1 / dt)); // steps a tenth of a second

  // Two seconds at 60 frames a second, the entity moving every frame.
  const std::uint64_t tick0 = w->world().tick();
  const std::uint64_t x0 = writes(x_key), tick_writes0 = writes("physics.stats.tick");
  const std::uint64_t history0 = writes("physics.stats.step_ms_history");
  std::uint64_t stepped = 0;
  for (int f = 0; f < 120; ++f) {
    write_track(st, id, track(++k));
    const std::uint64_t before = w->world().tick();
    run(app, *w, clock, 1);
    stepped += w->world().tick() != before;
    ASSERT_EQ(val(app, "physics.stats.tick"), std::to_string(w->world().tick())) << "every frame";
  }
  const std::uint64_t periods = w->world().tick() / every - tick0 / every;
  EXPECT_GE(periods, 19u);
  EXPECT_LE(periods, 21u);
  EXPECT_EQ(writes("physics.stats.tick") - tick_writes0, stepped);
  EXPECT_EQ(writes(x_key) - x0, periods) << "once a period: it moved in each";
  EXPECT_EQ(writes("physics.stats.step_ms_history") - history0, periods);
  EXPECT_EQ(val(app, "entities." + std::to_string(id) + ".command.by"), "pose");

  // 0: every frame that steps.
  st("physics.telemetry_hz").value("0");
  const std::uint64_t x1 = writes(x_key);
  stepped = 0;
  for (int f = 0; f < 30; ++f) {
    write_track(st, id, track(++k));
    const std::uint64_t before = w->world().tick();
    run(app, *w, clock, 1);
    stepped += w->world().tick() != before;
  }
  EXPECT_EQ(writes(x_key) - x1, stepped);

  // Back at 10, then the world stops: the next frame writes where it stopped, and only that one.
  st("physics.telemetry_hz").value("10");
  for (int f = 0; f < 7; ++f) {
    write_track(st, id, track(++k));
    run(app, *w, clock, 1);
  }
  st("physics.enabled").value("0");
  run(app, *w, clock, 1);
  char at[32];
  std::snprintf(at, sizeof(at), "%.6g", entity(v, id).x);
  EXPECT_EQ(val(app, x_key), at);
  EXPECT_EQ(val(app, "physics.stats.tick"), std::to_string(w->world().tick()));
  const std::uint64_t x2 = writes(x_key), history2 = writes("physics.stats.step_ms_history");
  run(app, *w, clock, 30);
  EXPECT_EQ(writes(x_key), x2) << "a world that holds still writes nothing more";
  EXPECT_EQ(writes("physics.stats.step_ms_history"), history2);

  // Something else writes a key the telemetry writes: the next write puts it back.
  st("physics.enabled").value("1");
  st(x_key).value("not where it is");
  st("physics.telemetry_hz").value("0");
  write_track(st, id, track(k)); // where it already is
  run(app, *w, clock, 1);
  std::snprintf(at, sizeof(at), "%.6g", entity(v, id).x);
  EXPECT_EQ(val(app, x_key), at);
}

// Timed poses (set_pose's): drawn between the last two, a span behind; held when the next is late;
// a jump, a time gone back or the first one taken at once; the same time again changes nothing.
// A `pose` entity's model, as a relay sends it to its clients (conference::room_entities_of): its
// base hangs the vehicle's stand height below its chassis (stand_height, where its chassis stands
// when a pose gives no z), however high over the grid's ground its poses put it.
TEST(AriadneWorldVehicles, APoseEntitysModelHangsItsStandHeightBelowIt) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_poses();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  const std::uint64_t id = spawn_posed(v);
  const auto step = [&](int n) {
    for (int i = 0; i < n; ++i) {
      v.before_step();
      w->world().step();
      v.after_step();
    }
  };
  ASSERT_EQ(r.scene.vehicles.size(), 2u);
  const double stand = stand_height(vehicle_desc_of(r.scene.vehicles[0]));
  EXPECT_DOUBLE_EQ(stand, 0.45 + 0.47) << "the Humvee's: half its 0.9 m box, its 0.47 m wheels";
  for (const double z : {6.0, 2.5}) {
    entity_pose p;
    p.x = 10.0;
    p.y = 2.0;
    p.z = z;
    ASSERT_TRUE(v.set_pose(id, p));
    step(2);
    const entity_info e = entity(v, id);
    ASSERT_TRUE(e.posed);
    EXPECT_DOUBLE_EQ(e.z, z);
    EXPECT_NEAR(e.ground_z, 0.0, 1e-9) << "the square's top";
    const std::vector<conference::room_entity> wire = conference::room_entities_of(v);
    ASSERT_EQ(wire.size(), 1u);
    EXPECT_DOUBLE_EQ(wire[0].base_z, -stand) << "at z " << z << ", not the ground's depth under it";
  }
  // Without a z, it stands on the ground: its model's base is the ground.
  entity_pose p;
  p.x = 12.0;
  p.y = 2.0;
  ASSERT_TRUE(v.set_pose(id, p));
  step(2);
  const entity_info e = entity(v, id);
  EXPECT_NEAR(e.z + conference::room_entities_of(v)[0].base_z, e.ground_z, 1e-9);
}

TEST(AriadneWorldVehicles, TimedPosesAreDrawnBetweenTheLastTwo) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_poses();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  const std::uint64_t id = spawn_posed(v);
  const double dt = w->world().config().fixed_dt;
  const auto step = [&](int n) {
    for (int i = 0; i < n; ++i) {
      v.before_step();
      w->world().step();
      v.after_step();
    }
  };
  const auto at = [&](double x, double t, double heading = 0.0) {
    entity_pose p;
    p.x = x;
    p.y = 2.0;
    p.heading = heading;
    p.speed = 10.0;
    p.time = t;
    return p;
  };
  EXPECT_FALSE(v.set_pose(id + 1, at(0.0, 0.0))) << "not an entity";
  entity_pose bad = at(0.0, 0.0);
  bad.y = std::numeric_limits<double>::infinity();
  EXPECT_FALSE(v.set_pose(id, bad));
  ASSERT_TRUE(v.set_pose(id, at(0.0, 0.0, 3.0)));
  step(1);
  EXPECT_EQ(entity(v, id).x, 0.0) << "the first: there at once";
  // The next, six physics steps on (span): over the next six steps of world time it moves there,
  // the heading the short way round (3 rad to -3 rad is 0.28 rad, not 6).
  const double span = 6 * dt;
  ASSERT_TRUE(v.set_pose(id, at(0.6, span, -3.0)));
  const double arc = std::remainder(-3.0 - 3.0, 2.0 * 3.14159265358979323846);
  for (int k = 1; k <= 6; ++k) {
    step(1);
    const entity_info e = entity(v, id);
    const double s = std::min(1.0, k * dt / span);
    EXPECT_NEAR(e.x, 0.6 * s, 1e-12) << "step " << k;
    EXPECT_NEAR(std::remainder(e.yaw - (3.0 + s * arc), 2.0 * 3.14159265358979323846), 0.0, 1e-12);
    EXPECT_NEAR(e.pose.time, span * s, 1e-12);
  }
  EXPECT_EQ(entity(v, id).x, 0.6) << "there exactly, at the span's end";
  step(5);
  EXPECT_EQ(entity(v, id).x, 0.6) << "the next is late: it holds";
  // The same time again: the same pose, nothing changes.
  ASSERT_TRUE(v.set_pose(id, at(5.0, span)));
  step(2);
  EXPECT_EQ(entity(v, id).x, 0.6);
  // A jump (farther than pose_jump): at once, its chassis teleported.
  ASSERT_TRUE(v.set_pose(id, at(50.0, 2 * span)));
  step(1);
  EXPECT_EQ(entity(v, id).x, 50.0);
  EXPECT_NEAR(w->world().state(entity(v, id).chassis).position.x, 50.0, 1e-4);
  // A time gone back (the outside simulation restarted): at once.
  ASSERT_TRUE(v.set_pose(id, at(49.0, 0.0)));
  step(1);
  EXPECT_EQ(entity(v, id).x, 49.0);
  // An untimed one: at the end of the next step.
  entity_pose still = at(48.0, std::numeric_limits<double>::quiet_NaN());
  ASSERT_TRUE(v.set_pose(id, still));
  step(1);
  EXPECT_EQ(entity(v, id).x, 48.0);
  EXPECT_THROW(v.set_pose_jump(0.0), std::invalid_argument);
  v.set_pose_jump(100.0);
  EXPECT_EQ(v.pose_jump(), 100.0);
}

// Many at once: set_poses, the packed `entities.poses` value, and set_poses from another thread
// while the world steps.
TEST(AriadneWorldVehicles, ManyPosesAtOnceAndFromAnotherThread) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_poses();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  std::vector<std::uint64_t> ids;
  for (int i = 0; i < 8; ++i)
    ids.push_back(spawn_posed(v));
  SceneClockDriver clock(app, resolved_clock(r.scene));
  std::vector<entity_pose_update> batch;
  for (std::size_t i = 0; i < ids.size(); ++i) {
    entity_pose p;
    p.x = 8.0 * static_cast<double>(i) - 30.0;
    p.y = -10.0;
    batch.push_back({ids[i], p});
  }
  batch.push_back({999, entity_pose{}}); // not an entity: left
  EXPECT_EQ(v.set_poses(batch), ids.size());
  run(app, *w, clock, 2);
  for (std::size_t i = 0; i < ids.size(); ++i)
    EXPECT_EQ(entity(v, ids[i]).x, 8.0 * static_cast<double>(i) - 30.0);

  // The packed value: one write for all of them.
  std::vector<std::pair<std::string, entity_pose>> records;
  for (std::size_t i = 0; i < ids.size(); ++i) {
    entity_pose p;
    p.x = 1.5 * static_cast<double>(i);
    p.y = 20.0;
    p.heading = 0.25;
    records.emplace_back(std::to_string(ids[i]), p);
  }
  cvc::state::instance(app)("entities.poses").value(pack_poses(records));
  run(app, *w, clock, 2);
  for (std::size_t i = 0; i < ids.size(); ++i) {
    const entity_info e = entity(v, ids[i]);
    EXPECT_EQ(e.x, 1.5 * static_cast<double>(i));
    EXPECT_EQ(e.y, 20.0);
    EXPECT_EQ(e.yaw, 0.25);
  }
  // Unchanged, the packed value does not undo a setter's pose.
  ASSERT_TRUE(v.set_pose(ids[0], batch[0].pose));
  run(app, *w, clock, 2);
  EXPECT_EQ(entity(v, ids[0]).x, -30.0);

  // From another thread, while frames run: no tearing, and the last one holds.
  std::atomic<bool> done{false};
  std::thread writer([&] {
    for (int k = 0; k <= 400; ++k) {
      std::vector<entity_pose_update> b;
      for (std::size_t i = 0; i < ids.size(); ++i) {
        entity_pose p;
        p.x = static_cast<double>(k) * 0.05;
        p.y = static_cast<double>(i) * 6.0;
        b.push_back({ids[i], p});
      }
      v.set_poses(b);
      std::this_thread::yield();
    }
    done = true;
  });
  while (!done)
    run(app, *w, clock, 1);
  writer.join();
  run(app, *w, clock, 2);
  for (std::size_t i = 0; i < ids.size(); ++i) {
    EXPECT_EQ(entity(v, ids[i]).x, 20.0);
    EXPECT_EQ(entity(v, ids[i]).y, static_cast<double>(i) * 6.0);
  }
}

// The poses table (world: vehicles: poses:): its entries that name an archetype spawn their
// entities, its packed value places them by entry, an entry removed removes its entity; a pose
// entity is a body the others meet: it pushes a crate, and a world restart puts it back where its
// last pose is.
TEST(AriadneWorldVehicles, APosesTableSpawnsAndPlacesItsEntities) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_poses();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  SceneClockDriver clock(app, resolved_clock(r.scene));
  cvc::state &st = cvc::state::instance(app);
  st("fleet.alpha.archetype").value("humvee");
  st("fleet.alpha.name").value("Alpha 1");
  st("fleet.alpha.team").value("2");
  st("fleet.alpha.color").value("0.1,0.2,0.3");
  st("fleet.bravo.archetype").value("humvee");
  st("fleet.nope.archetype").value("racer"); // no pose controller: refused, once
  run(app, *w, clock, 2);
  ASSERT_EQ(v.size(), 2u) << v.status();
  EXPECT_NE(v.status().find("'nope'"), std::string::npos) << v.status();
  std::vector<entity_info> es = v.entities();
  EXPECT_EQ(es[0].spec.name, "Alpha 1");
  EXPECT_EQ(es[0].spec.team, 2);
  EXPECT_FLOAT_EQ(es[0].spec.color[2], 0.3f);
  EXPECT_EQ(es[0].spec.controller, "pose");
  EXPECT_EQ(es[1].spec.name, "bravo");
  EXPECT_FALSE(es[0].placed) << "no pose yet";

  // The packed value, by entry; then one's own keys, by entry too.
  entity_pose a, b;
  a.x = 36.0;
  a.y = 30.0;
  a.speed = 4.0;
  b.x = -40.0;
  b.y = -40.0;
  b.heading = 1.0;
  st("fleet.poses").value(pack_poses({{"alpha", a}, {"bravo", b}}));
  run(app, *w, clock, 2);
  es = v.entities();
  EXPECT_EQ(es[0].x, 36.0);
  EXPECT_EQ(es[1].yaw, 1.0);
  st("fleet.bravo.pose.x").value("-41");
  st("fleet.bravo.pose.y").value("-40");
  run(app, *w, clock, 2);
  EXPECT_EQ(entity(v, es[1].id).x, -41.0);

  // Alpha drives into the crate (at x 40) at 4 m/s, and pushes it.
  const std::vector<cvc::physics::body_id> crate = w->bodies_of("crate");
  ASSERT_EQ(crate.size(), 1u);
  const double crate_x = w->world().state(crate[0]).position.x;
  for (int k = 1; k <= 120; ++k) {
    a.x = 36.0 + 4.0 * k / 60.0;
    st("fleet.poses").value(pack_poses({{"alpha", a}, {"bravo", b}}));
    run(app, *w, clock, 1);
  }
  EXPECT_GT(w->world().state(crate[0]).position.x, crate_x + 2.0) << "the crate was pushed";

  // A restart: the world made afresh, each pose entity back in at its last pose.
  const std::uint64_t alpha = es[0].id;
  w->restart(&warnings);
  run(app, *w, clock, 2);
  EXPECT_TRUE(entity(v, alpha).placed);
  EXPECT_EQ(entity(v, alpha).x, a.x);

  // Its entry gone: it goes; a new archetype there: another in its place.
  st("fleet").removeChild("bravo");
  run(app, *w, clock, 2);
  ASSERT_EQ(v.size(), 1u);
  EXPECT_EQ(v.entities()[0].spec.name, "Alpha 1");
  st("fleet.alpha.name").value("Alpha One");
  run(app, *w, clock, 2);
  ASSERT_EQ(v.size(), 1u);
  EXPECT_EQ(v.entities()[0].spec.name, "Alpha One");
  EXPECT_NE(v.entities()[0].id, alpha);
}

// The pose document arigl runs offscreen (ctest arigl_pose_entities,
// data/ariadne_pose_entities.ari), run headless: its three pose entities (two from start:, one from
// its table) in the world with the ground and nothing else, and at tick 60 the state hash arigl
// prints, pinned in both.
TEST(AriadneWorldVehicles, APoseDocumentsHashIsPinned) {
  REQUIRE_YAML();
  const fs::path path = fs::path(__FILE__).parent_path() / "data" / "ariadne_pose_entities.ari";
  if (!fs::exists(path))
    GTEST_SKIP() << "no source tree beside this test: " << path.string();
  cvc::app app;
  AppRuntime art(app, "");
  art.load(path.string());
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  art.drain();
  SceneWorld *w = art.scene_world();
  ASSERT_NE(w, nullptr);
  ASSERT_NE(w->vehicles(), nullptr);
  cvc::world_clock::config cc;
  cc.fixed_dt = w->world().config().fixed_dt;
  cvc::world_clock clock(cc);
  w->follow(clock); // anchors, and spawns the table's entry
  while (w->world().tick() < 60) {
    clock.advance_ticks(1);
    w->follow(clock);
  }
  ASSERT_EQ(w->world().tick(), 60u);
  WorldVehicles &v = *w->vehicles();
  ASSERT_EQ(v.size(), 3u) << v.status();
  for (const entity_info &e : v.entities())
    EXPECT_TRUE(e.placed && e.posed) << e.spec.name;
  const entity_info third = v.entities()[2];
  EXPECT_EQ(third.spec.name, "third");
  EXPECT_EQ(third.x, 12.0);
  EXPECT_EQ(third.pose.pitch, 0.0625);
  EXPECT_EQ(w->world().body_count(), 4u) << "the ground and three chassis";
  EXPECT_EQ(w->world().vehicle_count(), 0u);
  EXPECT_EQ(val(app, "physics.stats.tick"), "60");
  const std::uint64_t hash = w->world().state_hash();
  char hex[24];
  std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(hash));
  EXPECT_EQ(val(app, "physics.stats.hash"), hex) << "published while physics.hash is 1";
  std::printf("[pose-document] state hash at tick 60: %s\n", hex);
  if (cvc::physics::backend_capabilities(cvc::physics::backend::jolt) &
      cvc::physics::cap_determinism_cross_platform)
    EXPECT_EQ(hash, 0xcbe4b2596cd56330ull) << "state hash " << hex;
}

// The same document's world in the host's local holon on the frame's thread, as arigl runs it
// (OW7e): the host's clock a frame of ticks at a time, the holon caught up to it and what ran
// published, each frame. The world reads the table where its host's follow() would, so the hash at
// tick 60 is the one pinned above.
TEST(AriadneWorldVehicles, APoseDocumentInTheHostsHolonHashesAsFollowed) {
  REQUIRE_YAML();
  const fs::path path = fs::path(__FILE__).parent_path() / "data" / "ariadne_pose_entities.ari";
  if (!fs::exists(path))
    GTEST_SKIP() << "no source tree beside this test: " << path.string();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const auto run = [&](bool holon, std::uint64_t per_frame) {
    cvc::app app;
    AppRuntime art(app, "");
    art.load(path.string());
    art.drain();
    SceneWorld *w = art.scene_world();
    if (!w || !w->vehicles())
      return std::string("no world");
    art.set_world_external(true);
    cvc::world_clock &wc = app.world_clock();
    std::unique_ptr<world_worker> ww;
    if (holon) {
      world_worker::options o;
      o.threaded = false;
      ww = std::make_unique<world_worker>(*w, wc, o);
    } else {
      w->follow(wc);
    }
    for (int i = 0; i < 400 && w->world().tick() < 60; ++i) {
      wc.advance_ticks(per_frame);
      if (ww) {
        ww->catch_up();
        w->publish_due();
      } else {
        w->follow(wc);
      }
      art.drain();
    }
    char hex[24];
    std::snprintf(hex, sizeof(hex), "%016llx",
                  static_cast<unsigned long long>(w->world().state_hash()));
    return std::to_string(w->world().tick()) + " " + hex + " " +
           std::to_string(w->vehicles()->size());
  };
  for (const std::uint64_t per_frame : {std::uint64_t{1}, std::uint64_t{4}}) {
    const std::string followed = run(false, per_frame), in_holon = run(true, per_frame);
    EXPECT_EQ(in_holon, followed) << per_frame << " ticks a frame";
    std::printf("[pose-document] %llu ticks a frame: followed %s, in the holon %s\n",
                static_cast<unsigned long long>(per_frame), followed.c_str(), in_holon.c_str());
  }
}

// A server document places entities through its published namespace: its program writes the
// table (an entry and its pose each tick); the world here reads it, as a relay client's does once
// the relay replicates it.
TEST(AriadneWorldVehicles, AServerDocumentPlacesThroughItsPublishedNamespace) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_poses();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  const fs::path doc = write_doc("pose_server", R"(meta: { name: placer, min_libcvc: 3.7.5 }
server:
  publish: [fleet]
init: |
  (state-set "fleet.lead.archetype" "humvee")
on_tick: |
  (state-set "fleet.lead.pose.x" (* 0.05 (int (state-get "sim.tick"))))
  (state-set "fleet.lead.pose.y" "-12")
  (state-set "fleet.lead.pose.t" (/ (int (state-get "sim.tick")) 120.0))
)");
  ServerDocument server(app, "garage");
  ASSERT_EQ(server.read(doc.string()), "");
  for (const std::string &warning : server.load(doc.string()))
    ADD_FAILURE() << "warning: " << warning;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  SceneClockDriver clock(app, resolved_clock(r.scene));
  std::uint64_t tick = 0;
  const auto steps = [&](int frames) {
    for (int i = 0; i < frames; ++i) {
      tick += 2; // the relay's 120 Hz under a 60 Hz frame
      server.step(tick, tick / 120.0);
      clock.drive(1.0 / 60.0);
      w->follow(app.world_clock());
    }
  };
  steps(120);
  ASSERT_EQ(v.size(), 1u) << v.status();
  const entity_info e = v.entities()[0];
  EXPECT_EQ(e.spec.name, "lead");
  EXPECT_TRUE(e.placed);
  // Its timed poses, drawn a tick behind: within one step's travel of the server's last.
  EXPECT_NEAR(e.x, 0.05 * static_cast<double>(tick), 0.05 * 2.0 + 1e-9);
  EXPECT_EQ(e.y, -12.0);
}

// ---------------------------------------------------------------------------------------------
// Every plant in a scene world (ARIADNE_WORLDS.md section 14, L2b): the kinematic bicycle and the
// dynamic models beside Jolt, each stepped on the world's clock, against its buildings.

namespace {

const char *kPlants = R"(
world:
  vehicles:
    archetypes:
      jolt: { plant: jolt, vehicle: humvee, controllers: [nav@1, external] }
      bike: { plant: dynamic, vehicle: humvee, controllers: [nav@1, external] }
      four: { plant: "dynamic4w:humvee", controllers: [nav@1, external] }
      walker: { plant: kinematic, vehicle: humvee, controllers: [nav@1, external] }
scene:
  physics: {}
  world: { source: yard, cell: 2 }
  nodes:
    - node: yard
      world: yard
      source:
        heightfield:
          size: 200
          resolution: 101
          layers:
            - { kind: dome, amplitude: 1.5, radius: 25 }
      body: static
    - node: wall
      source: { box: { size: [2, 60, 6] } }
      transform: { position: [60, 0, 3] }
      body: static
    - node: crate
      source: { box: { size: [1, 1, 1] } }
      transform: { position: [-20, -60, 0.6] }
      body: { mass: 200 }
)";

LoadResult load_plants() {
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, kPlants);
  if (r.ok)
    if (const Value *world = find_world_block(r)) {
      world_rules rules = default_world_rules();
      EXPECT_EQ(parse_world_block(*world, rules), "");
      r.scene.vehicles = rules.vehicles;
    }
  return r;
}

std::uint64_t spawn_one(WorldVehicles &v, const std::string &archetype,
                        const std::string &controller, double x, double y, double yaw = 0.0) {
  entity_spec s;
  s.archetype = archetype;
  s.controller = controller;
  s.placed = true;
  s.x = x;
  s.y = y;
  s.yaw = yaw;
  std::string why;
  const std::uint64_t id = v.spawn(s, &why);
  EXPECT_NE(id, 0u) << archetype << ": " << why;
  return id;
}

entity_info entity_of(const WorldVehicles &v, std::uint64_t id) {
  for (const entity_info &e : v.entities())
    if (e.id == id)
      return e;
  ADD_FAILURE() << "no entity " << id;
  return entity_info{};
}

void drive(cvc::app &app, SceneWorld &w, SceneClockDriver &clock, int frames) {
  for (int i = 0; i < frames; ++i) {
    clock.drive(1.0 / 60.0);
    w.follow(app.world_clock());
  }
}

} // namespace

TEST(AriadneWorldVehicles, EveryPlantDrivesInTheScenesWorld) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_plants();
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.vehicles.size(), 4u);
  EXPECT_EQ(r.scene.vehicles[2].plant, "dynamic4w");
  EXPECT_EQ(r.scene.vehicles[2].preset, "humvee");
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles &v = *w->vehicles();
  w->sync(&warnings);
  ASSERT_EQ(v.status(), "ready");
  EXPECT_EQ(val(app, "vehicles.archetypes.four.plant"), "dynamic4w");
  const std::size_t bodies = w->world().body_count();
  const std::array<std::string, 4> kinds{"jolt", "bike", "four", "walker"};
  std::array<std::uint64_t, 4> ids{};
  for (std::size_t k = 0; k < 4; ++k)
    ids[k] = spawn_one(v, kinds[k], "nav@1", -50.0 + 25.0 * k, 40.0, -1.5);
  EXPECT_EQ(w->world().body_count(), bodies + 4) << "each one's chassis is a body in the world";
  std::array<entity_info, 4> start;
  for (std::size_t k = 0; k < 4; ++k)
    start[k] = entity_of(v, ids[k]);
  EXPECT_EQ(start[1].plant, "dynamic");
  EXPECT_EQ(start[3].plant, "kinematic");
  SceneClockDriver clock(app, resolved_clock(r.scene));
  drive(app, *w, clock, 480); // 8 s
  for (std::size_t k = 0; k < 4; ++k) {
    const entity_info e = entity_of(v, ids[k]);
    EXPECT_GT(planar(e, start[k].x, start[k].y), 5.0) << kinds[k] << " " << e.x << "," << e.y;
    EXPECT_GT(e.distance, 5.0) << kinds[k];
    EXPECT_GT(e.z, e.ground_z) << kinds[k] << ": above the ground";
    EXPECT_LT(e.z, e.ground_z + 3.0) << kinds[k] << ": on it, not flying";
    if (kinds[k] != "walker")
      EXPECT_GT(e.energy_wh, 0.0) << kinds[k];
  }
  const std::string lines = val(app, "physics.stats.vehicles");
  for (const char *plant : {"  jolt  ", "  dynamic  ", "  dynamic4w  ", "  kinematic  "})
    EXPECT_NE(lines.find(plant), std::string::npos) << plant << " in\n" << lines;

  // Every plant's wheels roll at its speed: over a second, each turns by about the way its
  // chassis went over its radius (a Jolt wheel by its own rotation, slip and all); each says its
  // radius and whether its axle steers.
  const double r0 = cvc::physics::vehicle_desc::humvee().axles.front().wheel_radius;
  std::array<double, 4> turned{}, rolled{}, spin{}, speed{};
  for (std::size_t k = 0; k < 4; ++k) {
    const std::vector<entity_wheel> now = v.wheels(ids[k]);
    ASSERT_EQ(now.size(), 4u) << kinds[k];
    for (std::size_t j = 0; j < 4; ++j) {
      EXPECT_DOUBLE_EQ(now[j].radius, r0) << kinds[k] << " " << j;
      EXPECT_EQ(now[j].steered, j < 2) << kinds[k] << " " << j << ": the front axle steers";
    }
    spin[k] = now[2].spin;
    speed[k] = entity_of(v, ids[k]).speed;
  }
  for (int f = 0; f < 60; ++f) {
    drive(app, *w, clock, 1);
    for (std::size_t k = 0; k < 4; ++k) {
      const double s = v.wheels(ids[k])[2].spin, u = entity_of(v, ids[k]).speed;
      turned[k] += std::remainder(s - spin[k], 2.0 * 3.14159265358979);
      rolled[k] += 0.5 * (u + speed[k]) / 60.0 / r0;
      spin[k] = s;
      speed[k] = u;
    }
  }
  for (std::size_t k = 0; k < 4; ++k) {
    EXPECT_GT(std::fabs(rolled[k]), 0.2) << kinds[k] << ": it drove";
    EXPECT_NEAR(turned[k], rolled[k], 0.2 * std::fabs(rolled[k])) << kinds[k];
  }

  // The four-wheeler's wheels as drawn: on the ground, below its box, the front ones steered.
  const std::uint64_t turning = spawn_one(v, "four", "external", -60.0, -30.0, 0.0);
  entity_intent turn;
  turn.command = entity_intent::mode::replace;
  turn.steer = 0.3;
  turn.accel = 0.5;
  ASSERT_TRUE(v.set_intent(turning, turn));
  drive(app, *w, clock, 120);
  const std::vector<entity_wheel> wheels = v.wheels(turning);
  ASSERT_EQ(wheels.size(), 4u);
  for (std::size_t k = 0; k < 4; ++k) {
    EXPECT_TRUE(wheels[k].down) << k;
    EXPECT_LT(wheels[k].z, 0.0) << k << ": below the box's centre";
    EXPECT_EQ(wheels[k].x > 0.0, k < 2) << k << ": front, then rear";
    EXPECT_EQ(wheels[k].y > 0.0, k % 2 == 0) << k << ": left, then right";
  }
  EXPECT_GT(wheels[0].steer, 0.2);
  EXPECT_GT(wheels[1].steer, 0.2);
  EXPECT_DOUBLE_EQ(wheels[2].steer, 0.0);
  EXPECT_GT(wheels[0].steer, wheels[1].steer) << "Ackermann: the inner wheel turns more";
  EXPECT_EQ(v.wheels(ids[0]).size(), 4u);
  EXPECT_TRUE(v.wheels(999).empty());
  EXPECT_TRUE(v.despawn(turning));

  // Removed: their bodies go.
  for (const std::uint64_t id : ids)
    EXPECT_TRUE(v.despawn(id));
  EXPECT_EQ(w->world().body_count(), bodies);
}

TEST(AriadneWorldVehicles, TheDynamicPlantsMeetTheBuildings) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_plants();
  ASSERT_TRUE(r.ok) << r.error;
  // Each driven at the wall at x = 59 (its face) from x = 30, on its own: the wall stops it.
  for (const char *kind : {"jolt", "bike", "four"}) {
    cvc::app app;
    std::vector<std::string> warnings;
    std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
    ASSERT_NE(w, nullptr);
    w->sync(&warnings);
    WorldVehicles &v = *w->vehicles();
    const std::uint64_t id = spawn_one(v, kind, "external", 30.0, 0.0, 0.0);
    entity_intent go;
    go.command = entity_intent::mode::replace;
    go.accel = 2.5;
    ASSERT_TRUE(v.set_intent(id, go));
    SceneClockDriver clock(app, resolved_clock(r.scene));
    drive(app, *w, clock, 600); // 10 s: far enough to pass it twice over
    const entity_info e = entity_of(v, id);
    EXPECT_LT(e.x, 59.0) << kind << ": stopped by the wall, not through it";
    EXPECT_GT(e.x, 45.0) << kind << ": it got there";
    EXPECT_LT(std::fabs(e.speed), 2.0) << kind;
  }
  // The kinematic one pushes what it meets: the crate in its way moves.
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  const cvc::physics::body_id crate = w->body("crate");
  SceneClockDriver clock(app, resolved_clock(r.scene));
  drive(app, *w, clock, 60); // the crate settles
  const double crate_x = w->world().state(crate).position.x;
  const std::uint64_t id = spawn_one(v, "walker", "external", -35.0, -60.0, 0.0);
  entity_intent go;
  go.command = entity_intent::mode::replace;
  go.accel = 2.0;
  ASSERT_TRUE(v.set_intent(id, go));
  drive(app, *w, clock, 360);
  EXPECT_GT(entity_of(v, id).x, -20.0) << "it drove through the crate's place";
  EXPECT_GT(w->world().state(crate).position.x, crate_x + 2.0) << "and pushed it along";
}

TEST(AriadneWorldVehicles, ARestartKeepsTheScenesBodiesWithDynamicPlants) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_plants();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  const std::size_t bodies = w->world().body_count();
  // Driven by their intents (nav@1 draws new goals after a restart, so it does not replay).
  std::vector<std::uint64_t> ids;
  for (const char *kind : {"bike", "four", "walker", "jolt"}) {
    ids.push_back(spawn_one(v, kind, "external", -40.0 + 20.0 * ids.size(), -20.0, 1.2));
    entity_intent go;
    go.command = entity_intent::mode::replace;
    go.steer = 0.1;
    go.accel = 1.5;
    EXPECT_TRUE(v.set_intent(ids.back(), go));
  }
  SceneClockDriver clock(app, resolved_clock(r.scene));
  drive(app, *w, clock, 180);
  // Restart: a fresh world with the scene's bodies made again under the same ids, and each
  // entity back at its start. The old vehicles' bodies are not removed from the new world.
  w->restart(&warnings);
  EXPECT_EQ(w->world().body_count(), bodies + ids.size());
  EXPECT_TRUE(w->body("crate").valid());
  EXPECT_TRUE(w->body("wall").valid());
  for (std::size_t k = 0; k < ids.size(); ++k) {
    const entity_info e = entity_of(v, ids[k]);
    EXPECT_TRUE(e.placed);
    EXPECT_NEAR(e.speed, 0.0, 1e-6);
  }
  // It steps again as a new world: the same run twice over gives the same state.
  drive(app, *w, clock, 120);
  const std::uint64_t once = w->world().state_hash();
  w->restart(&warnings);
  drive(app, *w, clock, 120);
  EXPECT_EQ(w->world().state_hash(), once);
}

// ---------------------------------------------------------------------------------------------
// Where the vehicles start (ARIADNE_WORLDS.md section 14, L3): spawn points, their policy, a
// minimap's picks, and points suggested along the roads.

namespace {

const char *kSpawns = R"(
world:
  vehicles:
    archetypes:
      humvee: { vehicle: humvee, controllers: [none, nav@1] }
      racer: { vehicle: roboracer, controllers: [none] }
  spawns:
    policy: round_robin
    scope: team
    points:
      - { at: [-40, -40], heading: 90, team: 0, world: square }
      - { at: [40, -40], heading: 90, team: 0, world: square }
      - { at: [0, 40], heading: 180, team: 1, archetype: racer, world: square }
      - { at: [0, 0], world: field }
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [120, 120, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
    - node: field
      world: field
      source: { box: { size: [80, 80, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";

LoadResult load_spawns(const char *text) {
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, text);
  if (r.ok)
    if (const Value *world = find_world_block(r)) {
      world_rules rules = default_world_rules();
      EXPECT_EQ(parse_world_block(*world, rules), "");
      r.scene.vehicles = rules.vehicles;
      r.scene.spawns = rules.spawns;
    }
  return r;
}

// A pick on the minimap, as a viewport writes it.
void click(cvc::app &app, double x, double y) {
  cvc::state &st = cvc::state::instance(app);
  st("spawns.pick.x").value(std::to_string(x));
  st("spawns.pick.y").value(std::to_string(y));
  st("spawns.pick.hit").value("1");
  st("spawns.pick.phase").value("down");
  const std::string seq = st("spawns.pick.seq").value();
  st("spawns.pick.seq").value(std::to_string(seq.empty() ? 1 : std::stoi(seq) + 1));
}

} // namespace

TEST(AriadneWorldSpawns, TheWorldBlockDeclaresSpawnPoints) {
  REQUIRE_YAML();
  LoadResult r = load_spawns(kSpawns);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.scene.spawns.policy, "round_robin");
  EXPECT_EQ(r.scene.spawns.scope, "team");
  ASSERT_EQ(r.scene.spawns.points.size(), 4u);
  EXPECT_EQ(r.scene.spawns.points[0].x, -40.0);
  EXPECT_EQ(r.scene.spawns.points[0].heading, 90.0);
  EXPECT_EQ(r.scene.spawns.points[2].team, 1);
  EXPECT_EQ(r.scene.spawns.points[2].archetype, "racer");
  EXPECT_EQ(r.scene.spawns.points[3].world, "field");
  EXPECT_EQ(r.scene.spawns.points[3].team, -1);
  const auto error = [](const std::string &spawns) {
    cvc::app app; // its own, with the world: block
    register_world_block(app);
    LoadResult bad =
        load_string(app, "world:\n  vehicles:\n    archetypes:\n      v: { vehicle: humvee "
                         "}\n  spawns: " +
                             spawns + "\nscene:\n  nodes: []\n");
    world_rules x = default_world_rules();
    const Value *block = find_world_block(bad);
    return block ? parse_world_block(*block, x) : std::string("no world: block");
  };
  EXPECT_NE(error("{ policy: closest }").find("policy 'closest'"), std::string::npos);
  EXPECT_NE(error("{ scope: colour }").find("scope 'colour'"), std::string::npos);
  EXPECT_NE(error("{ points: [ { heading: 3 } ] }").find("has no at:"), std::string::npos);
  EXPECT_NE(error("{ points: [ { at: [1, 2], archetype: tank } ] }")
                .find("'tank', which is neither a vehicle"),
            std::string::npos);
  EXPECT_EQ(error("{ policy: nearest_free, scope: all, points: [ { at: [1, 2] } ] }"), "");
}

TEST(AriadneWorldSpawns, PointsBelongToTheirWorldAndTheMinimapEditsThem) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_spawns(kSpawns);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  ASSERT_NE(w->vehicles(), nullptr);
  w->sync(&warnings);
  WorldSpawns &sp = w->vehicles()->spawns();
  // The square's three; the field's is not in the table.
  EXPECT_EQ(sp.points().size(), 3u);
  EXPECT_EQ(val(app, "spawns.ids"), "1,2,3");
  EXPECT_EQ(val(app, "spawns.world"), "square");
  EXPECT_EQ(val(app, "spawns.points.3.archetype"), "racer");
  EXPECT_EQ(val(app, "spawns.policy"), "round_robin");
  EXPECT_EQ(val(app, "spawns.tool"), "add");

  // A click adds a point facing the heading, tagged as the tag keys say.
  cvc::state &st = cvc::state::instance(app);
  st("spawns.heading").value("270");
  st("spawns.tag.team").value("2");
  click(app, 20.0, 20.0);
  w->sync(&warnings);
  ASSERT_EQ(sp.points().size(), 4u);
  const WorldSpawns::entry added = sp.points().back();
  EXPECT_DOUBLE_EQ(added.point.x, 20.0);
  EXPECT_DOUBLE_EQ(added.point.heading, 270.0);
  EXPECT_EQ(added.point.team, 2);
  EXPECT_EQ(added.point.world, "square");
  EXPECT_EQ(val(app, "spawns.points.5.team"), "2");
  // Refused: off the world, and too near another.
  click(app, 500.0, 0.0);
  w->sync(&warnings);
  EXPECT_NE(val(app, "spawns.status").find("off the world"), std::string::npos)
      << val(app, "spawns.status");
  click(app, 22.0, 21.0);
  w->sync(&warnings);
  EXPECT_NE(val(app, "spawns.status").find("within"), std::string::npos);
  EXPECT_EQ(sp.points().size(), 4u);
  // Tag the nearest, then remove it.
  st("spawns.tool").value("tag");
  st("spawns.tag.team").value("-1");
  st("spawns.tag.archetype").value("humvee");
  click(app, 21.0, 19.0);
  w->sync(&warnings);
  EXPECT_EQ(sp.points().back().point.team, -1);
  EXPECT_EQ(sp.points().back().point.archetype, "humvee");
  st("spawns.tool").value("remove");
  click(app, 19.0, 20.0);
  w->sync(&warnings);
  EXPECT_EQ(sp.points().size(), 3u);
  EXPECT_EQ(cvc::state::instance(app).findDescendant("spawns.points.5"), nullptr);

  // Another world: its own points.
  EXPECT_TRUE(w->set_world("field", &warnings));
  w->sync(&warnings);
  ASSERT_EQ(sp.points().size(), 1u);
  EXPECT_EQ(sp.points()[0].point.world, "field");
  EXPECT_EQ(val(app, "spawns.ids"), "4");
  st("spawns.clear.request").value("1");
  w->sync(&warnings);
  EXPECT_TRUE(sp.points().empty());
  EXPECT_TRUE(w->set_world("square", &warnings));
  w->sync(&warnings);
  EXPECT_EQ(sp.points().size(), 3u); // the square's kept
}

TEST(AriadneWorldSpawns, ThePolicyPicksTheSpawnsPoint) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_spawns(kSpawns);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  const auto start_of = [&](int team, const std::string &archetype) {
    entity_spec s;
    s.archetype = archetype;
    s.team = team;
    std::string why;
    const std::uint64_t id = v.spawn(s, &why);
    EXPECT_NE(id, 0u) << why;
    for (const entity_info &e : v.entities())
      if (e.id == id)
        return std::array<double, 2>{e.x, e.y};
    return std::array<double, 2>{1e9, 1e9};
  };
  const auto near_point = [](const std::array<double, 2> &at, double x, double y) {
    return std::hypot(at[0] - x, at[1] - y) < 4.0; // the chassis centre, ahead of the point
  };
  // round_robin per team: team 0 takes its two points in turn, the third spawn moves aside.
  const auto a = start_of(0, "humvee");
  const auto b = start_of(0, "humvee");
  EXPECT_TRUE(near_point(a, -40, -40)) << a[0] << "," << a[1];
  EXPECT_TRUE(near_point(b, 40, -40)) << b[0] << "," << b[1];
  const auto c = start_of(0, "humvee");
  EXPECT_GT(std::hypot(c[0] - a[0], c[1] - a[1]), 3.0); // not on the first one's vehicle
  // The racer point is team 1's, for racers only; a team 1 humvee has no point: a free one.
  const auto d = start_of(1, "racer");
  EXPECT_TRUE(near_point(d, 0, 40)) << d[0] << "," << d[1];
  const auto e = start_of(1, "humvee");
  EXPECT_FALSE(near_point(e, 0, 40));
  // fixed: always the first that fits; nearest_free: the first no vehicle is near.
  v.clear();
  cvc::state &st = cvc::state::instance(app);
  st("spawns.policy").value("nearest_free");
  w->sync(&warnings);
  const auto f = start_of(0, "humvee");
  const auto g = start_of(0, "humvee");
  EXPECT_TRUE(near_point(f, -40, -40));
  EXPECT_TRUE(near_point(g, 40, -40)) << g[0] << "," << g[1];
  v.clear();
  st("spawns.policy").value("random");
  w->sync(&warnings);
  for (int i = 0; i < 4; ++i) {
    const auto h = start_of(0, "humvee");
    v.clear();
    EXPECT_TRUE(near_point(h, -40, -40) || near_point(h, 40, -40)) << h[0] << "," << h[1];
  }
}

TEST(AriadneWorldSpawns, PointsAreSuggestedAlongTheRoads) {
  REQUIRE_YAML();
  LoadResult r = load_spawns(R"(
world:
  vehicles:
    archetypes:
      humvee: { vehicle: humvee }
scene:
  physics: {}
  world: { source: city, cell: 4 }
  nodes:
    - node: land
      type: generated_world
      world: city
      seed: 5
      half: 150
      trees: 4
      rocks: 2
      buildings: 12
      body: {}
)");
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  const std::shared_ptr<const cvc::world::generated_world> gw = w->generated_world("land");
  ASSERT_NE(gw, nullptr);
  if (gw->streets.empty())
    GTEST_SKIP() << "this world has no streets";
  cvc::state &st = cvc::state::instance(app);
  st("spawns.suggest.count").value("8");
  st("spawns.suggest.spacing").value("40");
  st("spawns.suggest.request").value("1");
  w->sync(&warnings);
  WorldSpawns &sp = w->vehicles()->spawns();
  ASSERT_FALSE(sp.suggestions().empty()) << sp.status();
  EXPECT_LE(sp.suggestions().size(), 8u);
  for (const spawn_point &p : sp.suggestions()) {
    int seg = -1;
    EXPECT_LT(gw->streets.distance_to_road(p.x, p.y, &seg), 12.0) << p.x << "," << p.y;
  }
  EXPECT_EQ(val(app, "spawns.suggestions.count"), std::to_string(sp.suggestions().size()));
  // The same world suggests the same points.
  const std::vector<spawn_point> first = sp.suggestions();
  st("spawns.suggest.request").value("2");
  w->sync(&warnings);
  EXPECT_EQ(sp.suggestions(), first);
  // Accepted: they are points.
  st("spawns.accept.request").value("1");
  w->sync(&warnings);
  EXPECT_TRUE(sp.suggestions().empty());
  EXPECT_GE(sp.points().size(), 1u);
  EXPECT_LE(sp.points().size(), first.size());
}

// --- boats, and spawns by medium (ARIADNE_WORLDS.md §14; OCEAN-AND-WEATHER-ROADMAP.md D4) -----

namespace {

// A 300 m square of flat ground at 0 m with a bowl 6 m deep at its centre (radius 40 m), and the
// water node's water at -1 m over it: a round lake about 107 m across, 5 m deep in the middle.
// Points: two untagged in the lake, two untagged ashore, a boat's ashore and a car's in the lake.
const char *kLake = R"(
world:
  vehicles:
    archetypes:
      humvee: { vehicle: humvee, controllers: [none, nav@1] }
      launch: { plant: dynamicboat:launch, controllers: [none, nav@1] }
  spawns:
    policy: fixed
    scope: all
    points:
      - { at: [0, 0] }
      - { at: [-30, 10] }
      - { at: [80, 80] }
      - { at: [-90, 60] }
      - { at: [100, -100], archetype: launch }
      - { at: [10, -20], archetype: humvee }
scene:
  physics: {}
  world: { source: lakeside, cell: 2 }
  nodes:
    - node: terrain
      world: lakeside
      source:
        heightfield:
          size: 300
          resolution: 151
          layers:
            - { kind: dome, amplitude: -6, radius: 40 }
      body: static
    - node: water
      type: water
      ground: terrain
      level: -1
      wind_speed: 0.5
      wave_amp: 0.1
      body: {}
)";

// The lake's depth at (x, y): the water at -1 m over the bowl.
double lake_depth(double x, double y) {
  return -1.0 + 6.0 * std::exp(-(x * x + y * y) / (40.0 * 40.0));
}

std::array<double, 2> spawned_at(WorldVehicles &v, const std::string &archetype, std::string *why,
                                 bool placed = false, double x = 0.0, double y = 0.0) {
  entity_spec s;
  s.archetype = archetype;
  s.controller = "none";
  s.placed = placed;
  s.x = x;
  s.y = y;
  const std::uint64_t id = v.spawn(s, why);
  if (!id)
    return {1e9, 1e9};
  for (const entity_info &e : v.entities())
    if (e.id == id)
      return {e.x, e.y};
  return {1e9, 1e9};
}

} // namespace

// The lake world's grid carries the water's depth (the water node's level over the terrain), and
// the archetypes' needs come from their plants: a humvee on land, a launch on water with its draft
// (0.2 m: its propeller's, under the keel's 0.15 m) and half its length. The points say what they
// are free for.
TEST(AriadneWorldBoats, TheGridCarriesTheWaterAndThePlantsSayTheirMedium) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_spawns(kLake);
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.vehicles.size(), 2u);
  EXPECT_EQ(r.scene.vehicles[1].plant, "dynamicboat");
  EXPECT_EQ(r.scene.vehicles[1].preset, "launch");
  EXPECT_DOUBLE_EQ(r.scene.spawns.ford_depth, 0.3);
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  const auto g = w->grid("terrain", 2.0, 0.0);
  ASSERT_NE(g, nullptr);
  ASSERT_TRUE(g->has_water());
  EXPECT_DOUBLE_EQ(g->water_level, -1.0);
  EXPECT_NEAR(g->depth_at(0.0, 0.0), 5.0, 0.01);
  EXPECT_LT(g->depth_at(80.0, 80.0), 0.0);
  WorldSpawns &sp = w->vehicles()->spawns();
  EXPECT_EQ(sp.need_of("humvee").medium, cvc::nav::plant_medium::land);
  const spawn_need boat = sp.need_of("launch");
  EXPECT_EQ(boat.medium, cvc::nav::plant_medium::water);
  EXPECT_NEAR(boat.draft, 0.2, 1e-9);
  EXPECT_NEAR(boat.half_length, 2.0, 1e-9);
  EXPECT_EQ(val(app, "vehicles.archetypes.launch.medium"), "water");
  const std::vector<WorldSpawns::entry> pts = sp.points();
  ASSERT_EQ(pts.size(), 6u);
  const char *medium[6] = {"water", "water", "land", "land", "", ""};
  for (std::size_t i = 0; i < 6; ++i) {
    EXPECT_EQ(pts[i].medium, medium[i]) << "point " << pts[i].id;
    EXPECT_EQ(pts[i].free, i < 4) << "point " << pts[i].id;
  }
  EXPECT_EQ(val(app, "spawns.points.1.medium"), "water");
  EXPECT_EQ(val(app, "spawns.points.5.free"), "0") << "a boat's point ashore";
  // Edits: an untagged point in the lake is taken (a boat's), a car's in the lake is refused.
  spawn_point p;
  p.x = 20.0;
  p.y = 20.0;
  EXPECT_NE(sp.add(p), 0);
  std::string why;
  p.x = -20.0;
  p.archetype = "humvee";
  EXPECT_EQ(sp.add(p, &why), 0);
  EXPECT_NE(why.find("humvee's ground"), std::string::npos) << why;
}

// The owner's ask: cars never start in water deeper than a ford, over many spawns and every
// policy; boats start only on water deep enough for their draft and open for half their length
// round them. The untagged points serve each archetype where its medium is; the tagged points
// off their medium serve nothing.
// Where people start in a world that names no avatar spawns (ARISRV_SCENES SC1): the open ground
// nearest the middle, kept off a building, deep water and a steep slope, spaced apart, facing the
// middle, and only where the caller's check (a server's ray down) accepts.
TEST(AriadneWorldSpawns, OpenGroundSpawnsKeepOffBuildingsWaterAndSlopes) {
  // 100 m square at 1 m: a 12 m building on the origin, deep water past x = 30, and a 45-degree
  // bank south of y = -30.
  cvc::nav::world_grid g = cvc::nav::flat_grid(-50.0, -50.0, 50.0, 50.0, 1.0);
  ASSERT_EQ(g.rows, 101);
  g.water_level = 0.0;
  g.water_depth.assign(g.occupancy.size(), -1.0f);
  for (int r = 0; r < g.rows; ++r)
    for (int c = 0; c < g.cols; ++c) {
      const double x = g.min_x + c, y = g.min_y + r;
      const std::size_t i = static_cast<std::size_t>(r) * g.cols + c;
      if (std::fabs(x) <= 6.0 && std::fabs(y) <= 6.0)
        g.occupancy[i] = 1;
      if (x >= 30.0)
        g.water_depth[i] = 1.0f;
      if (y < -30.0)
        g.height[i] = static_cast<float>(-30.0 - y);
    }
  const std::vector<spawn_point> pts =
      open_ground_spawn_points(g, 0.0, 0.0, 8, 4.0, 2.0, 0.3, 0.6, 100.0);
  ASSERT_EQ(pts.size(), 8u);
  for (std::size_t i = 0; i < pts.size(); ++i) {
    const spawn_point &p = pts[i];
    SCOPED_TRACE("point " + std::to_string(i) + " at (" + std::to_string(p.x) + ", " +
                 std::to_string(p.y) + ")");
    EXPECT_GE(std::max(std::fabs(p.x), std::fabs(p.y)), 8.0 - 1e-9) << "2 m off the building";
    EXPECT_LE(std::hypot(p.x, p.y), 12.0) << "as near the middle as that allows";
    EXPECT_LT(p.x, 30.0 - 2.0 + 1e-9) << "out of the water, with room";
    EXPECT_GE(p.y, -30.0) << "off the bank";
    const double face = std::atan2(-p.y, -p.x) * 180.0 / 3.14159265358979323846;
    EXPECT_NEAR(std::remainder(p.heading - face, 360.0), 0.0, 1e-6) << "facing the middle";
    for (std::size_t j = 0; j < i; ++j)
      EXPECT_GE(std::hypot(p.x - pts[j].x, p.y - pts[j].y), 4.0) << "apart from point " << j;
  }
  EXPECT_EQ(open_ground_spawn_points(g, 0.0, 0.0, 8, 4.0, 2.0, 0.3, 0.6, 100.0), pts)
      << "the same every time";

  // The caller's check: only x >= 0 here.
  const std::vector<spawn_point> east = open_ground_spawn_points(
      g, 0.0, 0.0, 8, 4.0, 2.0, 0.3, 0.6, 100.0, [](double x, double, double) { return x >= 0.0; });
  ASSERT_EQ(east.size(), 8u);
  for (const spawn_point &p : east)
    EXPECT_GE(p.x, 0.0);

  // A first reach with no room in it widens until it has room.
  const std::vector<spawn_point> wide =
      open_ground_spawn_points(g, 0.0, 0.0, 8, 4.0, 2.0, 0.3, 0.6, 3.0);
  EXPECT_EQ(wide.size(), 8u) << "the 3 m round the middle is all building";

  // A ford is shallow enough to start in; the deep water isn't.
  cvc::nav::world_grid ford = g;
  for (float &d : ford.water_depth)
    d = d > 0.0f ? 0.2f : d;
  bool in_ford = false;
  for (const spawn_point &p :
       open_ground_spawn_points(ford, 40.0, 0.0, 8, 4.0, 2.0, 0.3, 0.6, 100.0))
    in_ford = in_ford || p.x >= 30.0;
  EXPECT_TRUE(in_ford) << "0.2 m of water is under the 0.3 m ford depth";

  // Nowhere free: nothing.
  cvc::nav::world_grid shut = g;
  std::fill(shut.occupancy.begin(), shut.occupancy.end(), std::uint8_t{1});
  EXPECT_TRUE(open_ground_spawn_points(shut, 0.0, 0.0, 8, 4.0, 2.0, 0.3, 0.6, 100.0).empty());
}

TEST(AriadneWorldBoats, SpawnsKeepCarsOutOfTheLakeAndBoatsInIt) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_spawns(kLake);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  WorldSpawns &sp = v.spawns();
  const WorldSpawns::start_ground boats = sp.ground_for("launch");
  cvc::state &st = cvc::state::instance(app);
  int cars = 0, launches = 0;
  for (const char *policy : {"fixed", "random", "round_robin", "nearest_free"}) {
    st("spawns.policy").value(std::string(policy));
    w->sync(&warnings);
    for (int i = 0; i < 12; ++i) {
      std::string why;
      const std::array<double, 2> c = spawned_at(v, "humvee", &why);
      ASSERT_LT(c[0], 1e8) << policy << ": " << why;
      EXPECT_LE(lake_depth(c[0], c[1]), 0.3) << policy << ": a humvee at " << c[0] << ", " << c[1];
      ++cars;
    }
    for (int i = 0; i < 6; ++i) {
      std::string why;
      const std::array<double, 2> b = spawned_at(v, "launch", &why);
      ASSERT_LT(b[0], 1e8) << policy << ": " << why;
      EXPECT_GE(lake_depth(b[0], b[1]), 0.5) << policy << ": a launch at " << b[0] << ", " << b[1];
      EXPECT_TRUE(boats.free_at(b[0], b[1])) << policy << ": " << b[0] << ", " << b[1];
      ++launches;
    }
    // fixed takes the first point that fits each: the boat the lake's centre, the car (80, 80).
    if (std::string(policy) == "fixed") {
      bool centre = false, ashore = false;
      for (const entity_info &e : v.entities()) {
        centre = centre || (e.spec.archetype == "launch" && std::hypot(e.x, e.y) < 3.0);
        ashore =
            ashore || (e.spec.archetype == "humvee" && std::hypot(e.x - 80.0, e.y - 80.0) < 4.0);
      }
      EXPECT_TRUE(centre) << "an untagged point in the lake serves the launch";
      EXPECT_TRUE(ashore) << "an untagged point ashore serves the humvee";
    }
    v.clear();
  }
  std::printf("[boats] %d humvees and %d launches over four policies, each on its medium\n", cars,
              launches);

  // No points: the free_points fallback draws each on its medium too.
  sp.clear();
  EXPECT_TRUE(sp.points().empty());
  for (int i = 0; i < 8; ++i) {
    std::string why;
    const std::array<double, 2> c = spawned_at(v, "humvee", &why);
    const std::array<double, 2> b = spawned_at(v, "launch", &why);
    ASSERT_LT(c[0], 1e8) << why;
    ASSERT_LT(b[0], 1e8) << why;
    EXPECT_LE(lake_depth(c[0], c[1]), 0.3) << c[0] << ", " << c[1];
    EXPECT_GE(lake_depth(b[0], b[1]), 0.5) << b[0] << ", " << b[1];
    EXPECT_TRUE(boats.free_at(b[0], b[1]));
  }
}

// A car placed at a point in the lake is moved, not refused: to a free point ashore, as a start
// that is blocked has always moved (a regenerated world can flood a start a document gave). A
// boat placed ashore is moved into the lake the same way.
TEST(AriadneWorldBoats, AStartOffItsMediumIsMovedToIt) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_spawns(kLake);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  std::string why;
  const std::array<double, 2> car = spawned_at(v, "humvee", &why, true, 0.0, 0.0);
  ASSERT_LT(car[0], 1e8) << why;
  EXPECT_LE(lake_depth(car[0], car[1]), 0.3) << car[0] << ", " << car[1];
  EXPECT_GT(std::hypot(car[0], car[1]), 45.0);
  const std::array<double, 2> boat = spawned_at(v, "launch", &why, true, 80.0, 80.0);
  ASSERT_LT(boat[0], 1e8) << why;
  EXPECT_GE(lake_depth(boat[0], boat[1]), 0.5) << boat[0] << ", " << boat[1];
  // A place on its medium is kept.
  const std::array<double, 2> kept = spawned_at(v, "launch", &why, true, -20.0, -20.0);
  EXPECT_NEAR(kept[0], -20.0, 0.5);
  EXPECT_NEAR(kept[1], -20.0, 0.5);
}

// A boat's suggestions are over the water, free for it; a land vehicle's are along the roads, and
// this world has none.
TEST(AriadneWorldBoats, ABoatsSuggestionsAreOverTheWater) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_spawns(kLake);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldSpawns &sp = w->vehicles()->spawns();
  cvc::state &st = cvc::state::instance(app);
  st("spawns.tag.archetype").value(std::string("launch"));
  const std::vector<spawn_point> s = sp.suggest(6, 20.0);
  ASSERT_FALSE(s.empty()) << sp.status();
  EXPECT_LE(s.size(), 6u);
  for (const spawn_point &p : s)
    EXPECT_TRUE(sp.ground_for("launch").free_at(p.x, p.y)) << p.x << ", " << p.y;
  EXPECT_NE(sp.status().find("over the water"), std::string::npos) << sp.status();
  st("spawns.tag.archetype").value(std::string("humvee"));
  EXPECT_TRUE(sp.suggest(6, 20.0).empty());
  // water_spawn_points gives every body of water with room a point: two ponds, one each.
  cvc::nav::world_grid g = cvc::nav::flat_grid(-50.0, -20.0, 50.0, 20.0, 1.0, 0.0f);
  for (int r2 = 0; r2 < g.rows; ++r2)
    for (int c = 0; c < g.cols; ++c) {
      const double x = g.min_x + c, y = g.min_y + r2;
      const bool pond = std::hypot(x + 30.0, y) < 10.0 || std::hypot(x - 30.0, y) < 6.0;
      g.height[static_cast<std::size_t>(r2) * g.cols + c] = pond ? -2.0f : 1.0f;
    }
  cvc::nav::set_water(g, 0.0);
  const cvc::nav::world_grid water = cvc::nav::medium_grid(g, cvc::nav::plant_medium::water, 0.5);
  const std::vector<spawn_point> two = water_spawn_points(water, 2, 50.0, 2.0);
  ASSERT_EQ(two.size(), 2u);
  EXPECT_NE(two[0].x < 0.0, two[1].x < 0.0) << "one in each pond";
}

// The roadmap's D4 exit as a world vehicle: a launch on nav@1 starts placed in the lake and the
// navigator drives it to goal after goal it draws on the water, never into water shallower than
// its draft nor onto the shore (no contact with the terrain).
TEST(AriadneWorldBoats, NavDrivesABoatAcrossTheLake) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_spawns(kLake);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  WorldVehicles &v = *w->vehicles();
  entity_spec s;
  s.archetype = "launch";
  s.controller = "nav@1";
  s.placed = true;
  s.x = -35.0;
  s.y = 0.0;
  s.yaw = 0.0;
  std::string why;
  const std::uint64_t id = v.spawn(s, &why);
  ASSERT_NE(id, 0u) << why;
  const auto me = [&]() {
    for (const entity_info &e : v.entities())
      if (e.id == id)
        return e;
    return entity_info{};
  };
  entity_info e = me();
  ASSERT_TRUE(e.placed);
  EXPECT_NEAR(e.x, -35.0, 0.5);
  EXPECT_NEAR(e.z, -1.0 + 0.15, 0.05) << "afloat at its draft";
  SceneClockDriver clock(app, resolved_clock(r.scene));
  double goal_x = e.goal_x, goal_y = e.goal_y, min_depth = 1e9, travelled = 0.0;
  double px = e.x, py = e.y;
  int goals = 0, frames = 0;
  const double first = std::hypot(goal_x - e.x, goal_y - e.y);
  for (; frames < 60 * 240 && goals < 2; ++frames) { // up to 4 minutes
    const int i = frames;
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock());
    if (i % 6)
      continue;
    e = me();
    min_depth = std::min(min_depth, lake_depth(e.x, e.y));
    travelled += std::hypot(e.x - px, e.y - py);
    px = e.x;
    py = e.y;
    if (e.goal_x != goal_x || e.goal_y != goal_y) { // reached: nav@1 drew the next
      ++goals;
      goal_x = e.goal_x;
      goal_y = e.goal_y;
    }
  }
  std::printf("[boats] the launch reached %d goals in %.1f s (the first %.1f m off), travelling "
              "%.1f m; the shallowest water under it %.2f m\n",
              goals, frames / 60.0, first, travelled, min_depth);
  EXPECT_GE(goals, 2) << "nav did not drive it to its goals";
  EXPECT_GT(min_depth, 0.2) << "it reached water shallower than its draft";
  EXPECT_GT(travelled, 40.0);
}

// What a boat fleet's physics step costs: N tactical boats (dynamicboat:tactical, nav@1) scattered
// on a lake under the water node's sea, as the boat-fleet bench (boat_fleet_bench.ari) floats them,
// headless. Prints the median of 120 steps' step_ms, its fields' and engine's shares, per boat;
// then what one boat's hull reads of the sea cost, piece by piece. A benchmark, not a check: it
// runs only with CVC_BOAT_BENCH=1 (CVC_BOAT_BENCH_SIZES: the fleet sizes, by default 1 60 240).
namespace {

std::string boat_bench_doc(int n) {
  return "requires: [scene.physics]\n"
         "world:\n"
         "  vehicles:\n"
         "    archetypes:\n"
         "      boat: { plant: \"dynamicboat:tactical\", controllers: [nav@1, none] }\n"
         "    start:\n"
         "      - { fleet: harbour, archetype: boat, count: " +
         std::to_string(n) +
         ", spawn: scattered, seed: 7, policy: builtin, rally: { count: 6 } }\n" + R"(
scene:
  clock: { paused: true }
  physics: {}
  world: { source: lake, cell: 4 }
  nodes:
    - node: terrain
      world: lake
      source:
        heightfield:
          size: 640
          resolution: 161
          layers:
            - { kind: dome, amplitude: -10, radius: 230 }
      body: static
    - node: water
      type: water
      ground: terrain
      level: -1
      wind_speed: 3
      wave_amp: 0.25
      body: {}
)";
}

double median_of(std::vector<double> v) {
  if (v.empty())
    return 0.0;
  std::sort(v.begin(), v.end());
  const std::size_t m = v.size() / 2;
  return v.size() % 2 ? v[m] : 0.5 * (v[m - 1] + v[m]);
}

void boat_step_bench(int n, int steps) {
  const fs::path path = write_doc("boat_step_bench", boat_bench_doc(n));
  cvc::app app;
  AppRuntime art(app, "");
  art.load(path.string());
  art.drain();
  SceneWorld *w = art.scene_world();
  if (!w || !w->vehicles()) {
    std::printf("[boat bench] no world\n");
    return;
  }
  for (int i = 0; i < 30; ++i) {
    art.step_world(1);
    art.drain();
  }
  using clk = std::chrono::steady_clock;
  std::vector<double> step, fields, engine, wall;
  for (int i = 0; i < steps; ++i) {
    const auto a = clk::now();
    art.step_world(1);
    art.drain();
    wall.push_back(std::chrono::duration<double, std::milli>(clk::now() - a).count());
    const cvc::physics::step_report r = w->world().last_report();
    step.push_back(r.step_ms);
    fields.push_back(r.fields_ms);
    engine.push_back(r.engine_ms);
  }
  const std::size_t boats = w->vehicles()->size();
  const double s = median_of(step), f = median_of(fields), e = median_of(engine);
  std::printf("[boat bench] n=%3zu step %8.3f ms (%.3f a boat): fields %8.3f, engine %8.3f, "
              "boats' pre-step and the rest %8.3f; with the plants and nav %8.3f\n",
              boats, s, boats ? s / boats : 0.0, f, e, s - f - e, median_of(wall));

  // One boat's sea reads, piece by piece, at the hull's vertices where it floats now: the sea's
  // fields for a new time; each vertex's height at that time with its lattice corners not yet
  // found (as each step's first reads are) and found; the source and one move alone; the velocity;
  // and the same through the step's held surface.
  const cvc::physics::world_snapshot snap = w->world().snapshot();
  std::shared_ptr<const cvc::physics::fluid_surface> surface;
  for (const cvc::physics::field_snapshot &fs : snap.fields)
    if (fs.desc.kind == cvc::physics::field_kind::fluid && fs.desc.surface)
      surface = fs.desc.surface;
  const auto *ocean = dynamic_cast<const cvc::physics::ocean_surface *>(surface.get());
  const cvc::physics::body_snapshot *hull = nullptr;
  for (const cvc::physics::body_snapshot &b : snap.bodies)
    if (b.motion == cvc::physics::motion_type::dynamic && b.settings.mass > 1000.0) {
      hull = &b;
      break;
    }
  if (!ocean || !hull)
    return;
  const cvc::ocean::sea_surface &sea = ocean->sea();
  const cvc::physics::dyn_boat_desc tactical = cvc::physics::dyn_boat_desc::tactical();
  const std::vector<cvc::physics::vec3> &local = tactical.boat.hull.hull->vertices;
  const cvc::physics::quat q = hull->state.rotation;
  std::vector<cvc::physics::vec3> pts;
  for (const cvc::physics::vec3 &v : local) {
    const cvc::physics::vec3 u{q.x, q.y, q.z};
    const auto cr = [](const cvc::physics::vec3 &a, const cvc::physics::vec3 &b) {
      return cvc::physics::vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z,
                                a.x * b.y - a.y * b.x};
    };
    const cvc::physics::vec3 t = cr(u, v) * 2.0;
    pts.push_back(hull->state.position + v + t * q.w + cr(u, t));
  }
  const auto us = [](clk::time_point a, clk::time_point b) {
    return std::chrono::duration<double, std::micro>(b - a).count();
  };
  const double t0 = w->world().field_time();
  const int reps = 40;
  double frame = 0.0, cold = 0.0, warm = 0.0, src = 0.0, mv = 0.0, vel = 0.0, held = 0.0,
         heldv = 0.0, sink = 0.0;
  for (int k = 1; k <= reps; ++k) {
    const double t = t0 + 1000.0 + k / 120.0; // a time no step has read
    auto a = clk::now();
    (void)sea.at(t);
    auto b = clk::now();
    frame += us(a, b);
    for (const auto &p : pts)
      sink += surface->height(p.x, p.y, t);
    a = clk::now();
    cold += us(b, a);
    for (const auto &p : pts)
      sink += surface->height(p.x, p.y, t);
    b = clk::now();
    warm += us(a, b);
    for (const auto &p : pts)
      sink += sea.source(p.x, p.y, t)[0];
    a = clk::now();
    src += us(b, a);
    for (const auto &p : pts)
      sink += sea.displacement(p.x, p.y, t)[0];
    b = clk::now();
    mv += us(a, b);
    for (const auto &p : pts)
      sink += surface->velocity(p, t).x;
    a = clk::now();
    vel += us(b, a);
    const std::shared_ptr<const cvc::physics::fluid_surface> h = surface->at(t, nullptr);
    const cvc::physics::fluid_surface &hs = h ? *h : *surface;
    b = clk::now();
    for (const auto &p : pts) {
      cvc::physics::surface_memo memo;
      sink += hs.height_with(p.x, p.y, t, memo);
    }
    a = clk::now();
    held += us(b, a);
    for (const auto &p : pts) {
      cvc::physics::surface_memo memo;
      sink += hs.velocity_with(p, t, memo).x;
    }
    b = clk::now();
    heldv += us(a, b);
  }
  const double nv = static_cast<double>(pts.size()) * reps;
  std::printf("[boat bench]   one hull's %zu vertices (us a read): the sea's frame %.0f us; "
              "height %.2f cold, %.2f warm, held %.2f; source %.2f, a move %.2f; velocity %.2f, "
              "held %.2f (%g)\n",
              pts.size(), frame / reps, cold / nv, warm / nv, held / nv, src / nv, mv / nv,
              vel / nv, heldv / nv, sink > 0.0 ? 0.0 : 1.0);
}

} // namespace

TEST(AriadneWorldBoats, StepBench) {
  REQUIRE_YAML();
  if (!std::getenv("CVC_BOAT_BENCH"))
    GTEST_SKIP() << "a benchmark: set CVC_BOAT_BENCH=1";
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const char *sizes = std::getenv("CVC_BOAT_BENCH_SIZES");
  std::stringstream in(sizes ? sizes : "1 60 240");
  for (int n = 0; in >> n;)
    if (n > 0)
      boat_step_bench(n, 120);
}

// A world with water and no water node (a generated world flooded to 200 m): the runtime adds
// still water at the world's level for its boats once it has the grid, and a jonboat floats on it.
TEST(AriadneWorldBoats, WithoutAWaterNodeTheBoatsGetStillWater) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_spawns(R"(
world:
  vehicles:
    archetypes:
      jonboat: { plant: dynamicboat, vehicle: jonboat, controllers: [none] }
scene:
  physics: {}
  world: { source: sea, cell: 4 }
  nodes:
    - node: world
      type: generated_world
      world: sea
      seed: 5
      half: 150
      trees: 0
      rocks: 0
      buildings: 0
      water_level: 200
      body: {}
)");
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  EXPECT_EQ(w->world().field_count(), 0u) << "no water node";
  w->sync(&warnings);
  EXPECT_EQ(w->world().field_count(), 1u) << "the still water the runtime added";
  WorldVehicles &v = *w->vehicles();
  std::string why;
  const std::array<double, 2> b = spawned_at(v, "jonboat", &why);
  ASSERT_LT(b[0], 1e8) << why;
  EXPECT_EQ(w->world().field_count(), 1u);
  SceneClockDriver clock(app, resolved_clock(r.scene));
  for (int i = 0; i < 300; ++i) {
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock());
  }
  for (const entity_info &e : v.entities())
    EXPECT_NEAR(e.z, 200.0 + 0.25 - 350.0 / (3.6 * 1.4 * 1000.0), 0.05) << "afloat";
}

// The world: block takes a boat archetype and the spawns' knobs, and refuses what it cannot run.
TEST(AriadneWorldBoats, TheWorldBlockTakesBoatsAndTheSpawnKnobs) {
  REQUIRE_YAML();
  const auto parse = [](const std::string &block, world_rules &out) {
    cvc::app app;
    register_world_block(app);
    LoadResult lr = load_string(app, block + "\nscene:\n  nodes: []\n");
    const Value *b = find_world_block(lr);
    out = default_world_rules();
    return b ? parse_world_block(*b, out) : std::string("no world: block");
  };
  world_rules rules;
  EXPECT_EQ(parse(R"(world:
  vehicles:
    archetypes:
      a: { plant: dynamicboat, vehicle: jonboat }
      b: { plant: "dynamicboat:launch", vehicle: { mass: 1000, max_speed: 3 } }
  spawns: { ford_depth: 0.5, keel_clearance: 0.2, shore_clearance: 1.5 })",
                  rules),
            "");
  ASSERT_EQ(rules.vehicles.size(), 2u);
  EXPECT_EQ(rules.vehicles[1].preset, "launch");
  EXPECT_DOUBLE_EQ(rules.spawns.ford_depth, 0.5);
  EXPECT_DOUBLE_EQ(rules.spawns.keel_clearance, 0.2);
  EXPECT_DOUBLE_EQ(rules.spawns.shore_clearance, 1.5);
  EXPECT_TRUE(vehicle_plant_floats("dynamicboat"));
  EXPECT_FALSE(vehicle_plant_floats("dynamic"));
  EXPECT_NE(parse("world:\n  vehicles:\n    archetypes:\n      a: { plant: dynamicboat, vehicle: "
                  "humvee }",
                  rules)
                .find("boat preset"),
            std::string::npos);
  EXPECT_NE(parse("world:\n  vehicles:\n    archetypes:\n      a: { plant: jolt, vehicle: launch }",
                  rules)
                .find("is not a preset"),
            std::string::npos);
  EXPECT_NE(parse("world:\n  vehicles:\n    archetypes:\n      a: { plant: dynamicboat, vehicle: "
                  "{ preset: launch, max_steer: 0.3 } }",
                  rules)
                .find("not a boat's"),
            std::string::npos);
  EXPECT_NE(parse("world:\n  spawns: { ford_depth: -1 }", rules).find("zero or more"),
            std::string::npos);
  // The boat's vehicle as the runtime reads one: its hull's box, mass and envelope, no wheels.
  vehicle_archetype a;
  a.id = "b";
  a.plant = "dynamicboat";
  a.preset = "launch";
  a.ranges["mass"] = {800.0, 1000.0};
  const cvc::physics::vehicle_desc d = vehicle_desc_of(a, 2000.0);
  EXPECT_DOUBLE_EQ(d.mass, 1000.0) << "held to the range";
  EXPECT_DOUBLE_EQ(d.half_extents.x, 2.0);
  EXPECT_TRUE(d.axles.empty());
  EXPECT_DOUBLE_EQ(boat_desc_of(a).boat.hull.mass, 900.0);
  a.preset = "humvee";
  EXPECT_THROW(boat_desc_of(a), std::invalid_argument);
}

// --- the boat node (OCEAN-AND-WEATHER-ROADMAP.md D6) -------------------------------------------

namespace {

// The lake of kLake's world, with a launch as a boat node at its west side.
const char *kBoatNode = R"(
scene:
  physics: {}
  nodes:
    - node: terrain
      source:
        heightfield:
          size: 300
          resolution: 151
          layers:
            - { kind: dome, amplitude: -6, radius: 40 }
      body: static
    - node: water
      type: water
      ground: terrain
      level: -1
      wind_speed: 0.5
      wave_amp: 0.1
      body: {}
    - node: skiff
      type: boat
      water: water
      preset: launch
      transform: { position: [-30, 0, 0] }
      goal: [30, 10]
)";

} // namespace

// The node puts its boat in the world at its draft once the water's grid is ready; its keys drive
// it (a helm: it moves and turns); drive: nav takes it to its goal across the lake without water
// under it shallower than its draft; a restart puts it back where it started.
TEST(AriadneBoatNode, FloatsSteersFromItsKeysAndNavTakesItToItsGoal) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = fresh_load(kBoatNode);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  EXPECT_TRUE(warnings.empty()) << warnings.front();
  ASSERT_EQ(w->boats().size(), 1u);
  BoatRuntime *b = w->boat("skiff");
  ASSERT_NE(b, nullptr);
  ASSERT_TRUE(b->placed()) << b->status();
  EXPECT_EQ(val(app, "skiff.placed"), "1");
  EXPECT_EQ(val(app, "skiff.drive"), "keys");
  EXPECT_NEAR(b->draft(), 0.2, 1e-9);
  cvc::physics::boat_state s = b->state();
  EXPECT_NEAR(s.body.position.x, -30.0, 1e-6);
  EXPECT_NEAR(s.body.position.z, -1.0 + 0.15, 0.01) << "afloat at its draft";

  SceneClockDriver clock(app, resolved_clock(r.scene));
  const auto run = [&](double seconds) {
    for (int i = 0; i < static_cast<int>(seconds * 60.0); ++i) {
      clock.drive(1.0 / 60.0);
      w->follow(app.world_clock());
    }
  };
  run(2.0);
  s = b->state();
  EXPECT_NEAR(s.body.position.z, -1.0 + 0.15, 0.05) << "still afloat, at rest";
  EXPECT_LT(std::fabs(s.speed), 0.05);
  // The helm: full ahead and half rudder (left).
  cvc::state &st = cvc::state::instance(app);
  st("skiff.throttle").value(1.0);
  st("skiff.rudder").value(0.5);
  const double h0 = s.heading;
  run(12.0);
  s = b->state();
  std::printf("[boat node] on the helm for 12 s: at (%.1f, %.1f), %.2f m/s, turned %.2f rad\n",
              s.body.position.x, s.body.position.y, s.speed, s.heading - h0);
  EXPECT_GT(s.speed, 1.5);
  EXPECT_GT(std::remainder(s.heading - h0, 2.0 * 3.14159265358979), 0.5) << "turned left";
  EXPECT_GT(std::hypot(s.body.position.x + 30.0, s.body.position.y), 5.0);
  EXPECT_NE(val(app, "skiff.speed"), "");

  // drive: nav, to its goal.
  st("skiff.drive").value(std::string("nav"));
  double shallowest = 1e9;
  int frames = 0;
  for (; frames < 60 * 120 && val(app, "skiff.reached") != "1"; ++frames) {
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock());
    const cvc::physics::vec3 p = b->state().body.position;
    shallowest = std::min(shallowest, lake_depth(p.x, p.y));
  }
  s = b->state();
  std::printf("[boat node] nav took it to (%.1f, %.1f) in %.1f s; the shallowest water under it "
              "%.2f m\n",
              s.body.position.x, s.body.position.y, frames / 60.0, shallowest);
  EXPECT_EQ(val(app, "skiff.reached"), "1");
  EXPECT_LT(std::hypot(s.body.position.x - 30.0, s.body.position.y - 10.0), 8.0);
  EXPECT_GT(shallowest, 0.2);

  // A restart: the boat back where it started, at rest.
  w->restart(&warnings);
  w->sync(&warnings);
  ASSERT_TRUE(b->placed());
  s = b->state();
  EXPECT_NEAR(s.body.position.x, -30.0, 1e-6);
  EXPECT_NEAR(s.body.position.y, 0.0, 1e-6);
}

// terrain_lab.ari's launch (D6): run headless, it floats on the lake by the crates, on the water
// node's 9 m/s sea with its 0.8 m swell, and nav takes it to its goal 45 m across the lake, clear
// of the crates (the navigator's grid has the lake's shores, not its floating bodies).
TEST(AriadneBoatNode, NavTakesTerrainLabsLaunchAcrossTheLake) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const fs::path doc = fs::path(CVC_EXAMPLES_DIR) / "ariadne" / "documents" / "terrain_lab.ari";
  LoadResult r = fresh_load_file(doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  BoatRuntime *b = w->boat("launch");
  ASSERT_NE(b, nullptr);
  ASSERT_TRUE(b->placed()) << b->status();
  const auto g = w->grid("world", 2.0, 0.0);
  ASSERT_NE(g, nullptr);
  EXPECT_GT(g->depth_at(0.0, 170.0), 5.0);
  EXPECT_GT(g->depth_at(40.0, 150.0), 5.0);
  cvc::physics::boat_state s = b->state();
  EXPECT_NEAR(s.body.position.x, 0.0, 1e-6);
  EXPECT_NEAR(s.body.position.z, 0.15, 1.0) << "on the sea's surface, at its draft";
  cvc::state::instance(app)("launch.drive").value(std::string("nav"));
  SceneClockDriver clock(app, resolved_clock(r.scene));
  double shallowest = 1e9;
  int frames = 0;
  for (; frames < 60 * 150 && val(app, "launch.reached") != "1"; ++frames) {
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock());
    const cvc::physics::vec3 p = b->state().body.position;
    shallowest = std::min(shallowest, g->depth_at(p.x, p.y));
  }
  s = b->state();
  std::printf("[boat node] terrain_lab's launch reached (%.1f, %.1f) in %.1f s; the shallowest "
              "water under it %.1f m\n",
              s.body.position.x, s.body.position.y, frames / 60.0, shallowest);
  EXPECT_EQ(val(app, "launch.reached"), "1");
  EXPECT_GT(shallowest, 1.0);
}

// ---------------------------------------------------------------------------------------------
// C5 (D6): with the water node's `wake_push`, the waves the floating bodies make push the others
// (cvc::physics::field_wake), inside the physics step.

namespace {

// kBoatNode's lake with two launches: `runner` at its west side, heading east, and `moored` 22 m
// on and 5 m to the north of its line, broadside to it (heading north). wake_push as given.
std::string two_boats(bool wake_push) {
  return std::string(R"(
scene:
  physics: {}
  nodes:
    - node: terrain
      source:
        heightfield:
          size: 300
          resolution: 151
          layers:
            - { kind: dome, amplitude: -6, radius: 40 }
      body: static
    - node: water
      type: water
      ground: terrain
      level: -1
      wind_speed: 0.5
      wave_amp: 0.1
      wake_push: )") +
         (wake_push ? "1" : "0") + R"(
      body: {}
    - node: runner
      type: boat
      water: water
      preset: launch
      transform: { position: [-28, 0, 0] }
    - node: moored
      type: boat
      water: water
      preset: launch
      transform: { position: [-6, 5, 0], rotation: [0, 0, 90] }
)";
}

// The water node's field's wake, from the world's fields (an invalid id without one).
cvc::physics::field_id wake_field(const SceneWorld &w) {
  for (const cvc::physics::field_snapshot &f : w.world().snapshot().fields)
    if (f.desc.wake.on())
      return f.id;
  return {};
}

} // namespace

// The runner, at full throttle, passes the moored launch 5 m off. With wake_push its wake rocks
// and pushes the moored one (the physics' wake has both boats as its sources); without it the
// moored launch sits as it would alone, since the runner's wake was only ever drawn.
TEST(AriadneBoatNode, WakePushLetsOneBoatsWakeMoveAnother) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  struct sample {
    cvc::physics::vec3 p;
    double tilt = 0.0;
  };
  struct result {
    std::vector<sample> moored;
    cvc::physics::vec3 runner;
    std::size_t sources = 0;
    bool wake = false;
  };
  const auto run = [&](bool push) {
    result out;
    LoadResult r = fresh_load(two_boats(push));
    EXPECT_TRUE(r.ok) << r.error;
    cvc::app app;
    std::vector<std::string> warnings;
    std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
    if (!w) {
      ADD_FAILURE() << "no world";
      return out;
    }
    w->sync(&warnings);
    EXPECT_TRUE(warnings.empty()) << warnings.front();
    BoatRuntime *runner = w->boat("runner"), *moored = w->boat("moored");
    if (!runner || !moored || !runner->placed() || !moored->placed()) {
      ADD_FAILURE() << "the boats are not afloat";
      return out;
    }
    cvc::state::instance(app)("runner.throttle").value(1.0);
    SceneClockDriver clock(app, resolved_clock(r.scene));
    for (int i = 0; i < 60 * 18; ++i) {
      clock.drive(1.0 / 60.0);
      w->follow(app.world_clock());
      const cvc::physics::boat_state s = moored->state();
      const cvc::physics::quat &q = s.body.rotation;
      out.moored.push_back(
          {s.body.position, std::acos(std::min(1.0, 1.0 - 2.0 * (q.x * q.x + q.y * q.y)))});
    }
    out.runner = runner->state().body.position;
    const cvc::physics::field_id f = wake_field(*w);
    out.wake = f.valid();
    if (f.valid())
      out.sources = w->world().field_wake_info(f).sources.size();
    return out;
  };
  const result off = run(false), on = run(true);
  ASSERT_EQ(off.moored.size(), on.moored.size());
  ASSERT_FALSE(off.moored.empty());
  EXPECT_FALSE(off.wake);
  EXPECT_TRUE(on.wake);
  EXPECT_EQ(on.sources, 2u) << "both boats make waves";
  // How far each run's moored launch strays from where it was after the first second, and how far
  // the two runs' moored launches are apart.
  const auto stray = [](const result &res, double &heave, double &drift, double &tilt) {
    const cvc::physics::vec3 p0 = res.moored[60].p;
    const double tilt0 = res.moored[60].tilt;
    heave = drift = tilt = 0.0;
    for (std::size_t i = 60; i < res.moored.size(); ++i) {
      const sample &s = res.moored[i];
      heave = std::max(heave, std::fabs(s.p.z - p0.z));
      drift = std::max(drift, std::hypot(s.p.x - p0.x, s.p.y - p0.y));
      tilt = std::max(tilt, std::fabs(s.tilt - tilt0));
    }
  };
  double off_heave, off_drift, off_tilt, on_heave, on_drift, on_tilt;
  stray(off, off_heave, off_drift, off_tilt);
  stray(on, on_heave, on_drift, on_tilt);
  double apart = 0.0;
  for (std::size_t i = 0; i < on.moored.size(); ++i) {
    const cvc::physics::vec3 a = on.moored[i].p, b = off.moored[i].p;
    apart = std::max(apart, std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) +
                                      (a.z - b.z) * (a.z - b.z)));
  }
  std::printf("[wake push] the runner ends at (%.1f, %.1f); the moored launch over 17 s: without "
              "wake_push heave %.4f m, drift %.4f m, tilt %.4f rad; with it heave %.4f m, drift "
              "%.4f m, tilt %.4f rad; the two runs %.4f m apart at most\n",
              on.runner.x, on.runner.y, off_heave, off_drift, off_tilt, on_heave, on_drift, on_tilt,
              apart);
  EXPECT_GT(on.runner.x, -6.0) << "the runner went past the moored launch";
  EXPECT_LT(off_heave, 0.01);
  EXPECT_LT(off_tilt, 0.01);
  EXPECT_GT(on_heave, 3.0 * off_heave + 0.01) << "its wake heaves the moored launch";
  EXPECT_GT(on_tilt, 3.0 * off_tilt + 0.01) << "and rolls it";
  EXPECT_GT(apart, 0.02);
}

// The wake is stepped inside the physics step on the world clock's ticks, so it is the same
// whatever the frames: one run takes a frame per clock quantum, another frames of 0.137 s, which
// the clock caps at 8 quanta each (world_clock::max_steps_per_advance), and wherever the second is
// looked at, the world (its bodies, the boats and the wake's waves, all in its state hash) is the
// first's. TheWakesPushIsTheSameAtUnevenFrames, below, takes frames of uneven length.
TEST(AriadneBoatNode, TheWakesPushIsTheSameAtAnyFramePacing) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  struct result {
    std::map<std::uint64_t, std::uint64_t> hashes; // tick -> state hash
    std::size_t sources = 0;
  };
  const auto run = [&](double frame_dt, double seconds, int every) {
    result out;
    LoadResult r = fresh_load(two_boats(true));
    EXPECT_TRUE(r.ok) << r.error;
    cvc::app app;
    std::vector<std::string> warnings;
    std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
    if (!w) {
      ADD_FAILURE() << "no world";
      return out;
    }
    w->sync(&warnings);
    cvc::state::instance(app)("runner.throttle").value(1.0);
    cvc::state::instance(app)("runner.rudder").value(0.3);
    SceneClockDriver clock(app, resolved_clock(r.scene));
    // Anchored at t = 0, as a drawn scene's first frame (its clock driven 0 s): the world's field
    // time, which the wake's waves are read at and its state hash holds, is the clock's from there.
    w->follow(app.world_clock());
    int frame = 0;
    while (app.world_clock().t() < seconds) {
      clock.drive(frame_dt);
      w->follow(app.world_clock());
      if (++frame % every == 0)
        out.hashes[w->world().tick()] = w->world().state_hash();
    }
    const cvc::physics::field_id f = wake_field(*w);
    if (f.valid())
      out.sources = w->world().field_wake_info(f).sources.size();
    return out;
  };
  cvc::app probe;
  const result fine = run(probe.world_clock().fixed_dt(), 12.0, 1);
  const result coarse = run(0.137, 12.0, 1);
  EXPECT_EQ(fine.sources, 2u);
  EXPECT_EQ(coarse.sources, 2u);
  int compared = 0;
  for (const auto &[tick, hash] : coarse.hashes) {
    const auto it = fine.hashes.find(tick);
    if (it == fine.hashes.end())
      continue;
    ++compared;
    EXPECT_EQ(hash, it->second) << "at tick " << tick;
  }
  std::printf("[wake push] %d ticks compared between frames of a quantum and of 0.137 s "
              "(8 quanta)\n",
              compared);
  EXPECT_GT(compared, 5);
}

// The wake at uneven frame pacing that the clock does not cap (it takes at most 8 quanta a frame):
// frames of 1, 3, 2, 5 and 7 quanta in turn, none a multiple of the waves' 4-step period (1/30 s at
// the clock's 120 Hz), against a frame per quantum, have the same state hash at every tick they
// share.
TEST(AriadneBoatNode, TheWakesPushIsTheSameAtUnevenFrames) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const auto run = [&](const std::vector<int> &frames, double seconds) {
    std::map<std::uint64_t, std::uint64_t> hashes;
    LoadResult r = fresh_load(two_boats(true));
    EXPECT_TRUE(r.ok) << r.error;
    cvc::app app;
    std::vector<std::string> warnings;
    std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
    if (!w) {
      ADD_FAILURE() << "no world";
      return hashes;
    }
    w->sync(&warnings);
    cvc::state::instance(app)("runner.throttle").value(1.0);
    cvc::state::instance(app)("runner.rudder").value(0.3);
    SceneClockDriver clock(app, resolved_clock(r.scene));
    const double quantum = app.world_clock().fixed_dt();
    for (std::size_t f = 0; app.world_clock().t() < seconds; ++f) {
      clock.drive(frames[f % frames.size()] * quantum);
      w->follow(app.world_clock());
      hashes[w->world().tick()] = w->world().state_hash();
    }
    return hashes;
  };
  const auto fine = run({1}, 10.0);
  const auto uneven = run({1, 3, 2, 5, 7}, 10.0);
  int compared = 0;
  std::set<std::uint64_t> gaps;
  std::uint64_t last = 0;
  for (const auto &[tick, hash] : uneven) {
    if (tick > last) // a frame that ran no step (the first, the anchor) is not a gap
      gaps.insert(tick - last);
    last = tick;
    const auto it = fine.find(tick);
    if (it == fine.end())
      continue;
    ++compared;
    EXPECT_EQ(hash, it->second) << "at tick " << tick;
  }
  std::string seen;
  for (const std::uint64_t g : gaps)
    seen += " " + std::to_string(g);
  std::printf("[wake push] %d ticks compared; the uneven frames advanced by%s ticks\n", compared,
              seen.c_str());
  EXPECT_GT(gaps.size(), 3u) << "the frames were uneven";
  EXPECT_GT(compared, 100);
}

// A new keyframe of the sea (the wind changed) sets the water's field in place when it has a wake:
// the field keeps its id and the wake its waves, read the same just before and just after the
// swap.
TEST(AriadneBoatNode, TheWakesWavesSurviveANewSea) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = fresh_load(two_boats(true));
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  cvc::state &st = cvc::state::instance(app);
  st("runner.throttle").value(1.0);
  SceneClockDriver clock(app, resolved_clock(r.scene));
  for (int i = 0; i < 60 * 6; ++i) { // the runner under way, its wake in the window
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock());
  }
  const cvc::physics::field_id id = wake_field(*w);
  ASSERT_TRUE(id.valid());
  const auto surface_of = [&]() -> const void * {
    for (const cvc::physics::field_snapshot &f : w->world().snapshot().fields)
      if (f.id == id)
        return f.desc.surface.get();
    return nullptr;
  };
  // The wind rises, the sea follows at once (no lag, a short crossfade): a new keyframe.
  st("water.sea_lag").value(0.0);
  st("water.sea_fade").value(0.5);
  st("water.wind_speed").value(8.0);
  int swaps = 0;
  for (int i = 0; i < 60 * 4 && swaps == 0; ++i) {
    clock.drive(1.0 / 60.0);
    const void *before = surface_of();
    const cvc::physics::wake_info info0 = w->world().field_wake_info(id);
    const cvc::physics::vec3 p = w->boat("runner")->state().body.position;
    const double h0 = w->world().field_wake_height(id, p.x - 6.0, p.y);
    w->sync(&warnings); // the swap, if the sea took a keyframe, before any step
    if (surface_of() != before) {
      ++swaps;
      const cvc::physics::wake_info info1 = w->world().field_wake_info(id);
      EXPECT_TRUE(wake_field(*w) == id) << "the same field, set in place";
      EXPECT_EQ(info1.windows, info0.windows);
      EXPECT_EQ(info1.sources, info0.sources);
      EXPECT_EQ(w->world().field_wake_height(id, p.x - 6.0, p.y), h0);
      std::printf("[wake push] a new sea at %.2f s: the wake's %d states and its height %.4f m "
                  "behind the runner kept\n",
                  app.world_clock().t(), info1.windows, h0);
      EXPECT_NE(h0, 0.0);
    }
    w->follow(app.world_clock());
  }
  EXPECT_EQ(swaps, 1) << "the wind change made a new sea";
}

// ---------------------------------------------------------------------------------------------
// The scene's one wind (scene_wind.h, O14): `scene: wind:` seeds wind.speed / wind.dir /
// wind.gustiness, and the physics pushes every body in the air with it.

namespace {

// kPlants with a 30 m/s wind toward +y (dir 90): a gale across the yard.
LoadResult load_plants_in_wind(bool wind) {
  std::string doc = kPlants;
  if (wind) {
    const std::string at = "scene:\n  physics: {}\n";
    const std::size_t p = doc.find(at);
    EXPECT_NE(p, std::string::npos);
    doc.insert(p + at.size(), "  wind: { speed: 30, dir: 90, gustiness: 0 }\n");
  }
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, doc);
  if (r.ok)
    if (const Value *world = find_world_block(r)) {
      world_rules rules = default_world_rules();
      EXPECT_EQ(parse_world_block(*world, rules), "");
      r.scene.vehicles = rules.vehicles;
    }
  return r;
}

} // namespace

// Every plant feels the wind: a jolt vehicle through its aero drag (physics reads the wind field),
// the dynamic models and the kinematic bicycle through their drive (WorldVehicles::set_wind). Each
// one's push points downwind, and each one's path over 8 s bends from the one it takes in still
// air (its navigator steering back against the push: the four-wheeler, heaviest for its area,
// least).
TEST(AriadneWorldVehicles, TheSceneWindPushesEveryPlant) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const std::array<std::string, 4> kinds{"jolt", "bike", "four", "walker"};
  struct run {
    cvc::app app;
    std::unique_ptr<SceneWorld> w;
    std::array<std::uint64_t, 4> ids{};
  };
  auto start = [&](run &r, bool wind) {
    LoadResult doc = load_plants_in_wind(wind);
    ASSERT_TRUE(doc.ok) << doc.error;
    EXPECT_EQ(doc.scene.wind.present, wind);
    std::vector<std::string> warnings;
    r.w = SceneWorld::from_scene(r.app, doc.scene, "", "physics", &warnings);
    ASSERT_NE(r.w, nullptr);
    r.w->sync(&warnings);
    EXPECT_EQ(r.w->wind_field().valid(), wind) << "the wind is a flow field in the world";
    for (std::size_t k = 0; k < 4; ++k)
      r.ids[k] = spawn_one(*r.w->vehicles(), kinds[k], "nav@1", -50.0 + 25.0 * k, 40.0, -1.5);
    SceneClockDriver clock(r.app, resolved_clock(doc.scene));
    drive(r.app, *r.w, clock, 480); // 8 s
  };
  run still, blown;
  start(still, false);
  start(blown, true);
  for (std::size_t k = 0; k < 4; ++k) {
    const entity_info a = entity_of(*still.w->vehicles(), still.ids[k]);
    const entity_info b = entity_of(*blown.w->vehicles(), blown.ids[k]);
    const double bend = std::hypot(b.x - a.x, b.y - a.y);
    std::printf("[wind] %s (%s): the wind's push (%.0f, %.0f) N; its path bent %.2f m in 8 s\n",
                kinds[k].c_str(), b.plant.c_str(), b.wind_fx, b.wind_fy, bend);
    EXPECT_EQ(a.wind_fx, 0.0) << kinds[k] << ": no push in still air";
    EXPECT_EQ(a.wind_fy, 0.0) << kinds[k];
    EXPECT_GT(b.wind_fy, 100.0) << kinds[k] << ": pushed downwind (+y)";
    EXPECT_GT(bend, 0.05) << kinds[k] << ": its path bends in the wind";
  }
}

// A body in the air is carried downwind, and turns with wind.dir: a light ball (1 kg, 1 m across, a
// beach ball that falls at some 4 m/s) dropped from 40 m rides the wind as it falls; the water
// follows the same wind (its own keys left alone).
TEST(AriadneSceneWorld, TheSceneWindCarriesWhatFallsAndTurnsWithItsKey) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(R"(
scene:
  physics: {}
  wind: { speed: 12, dir: 0, gustiness: 0 }
  nodes:
    - node: floor
      source: { box: { size: [400, 400, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
    - node: ball
      source: { sphere: { radius: 0.5 } }
      transform: { position: [0, 0, 40] }
      body: { mass: 1 }
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_TRUE(r.scene.wind.present);
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  EXPECT_EQ(val(app, "wind.speed"), "12");
  if (!jolt())
    return;
  ASSERT_TRUE(w->wind_field().valid());
  SceneClockDriver clock(app, resolved_clock(r.scene));
  for (int i = 0; i < 240; ++i) { // 4 s: it falls, carried downwind
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock());
  }
  const cvc::physics::body_state carried = w->world().state(w->body("ball"));
  std::printf("[wind] a 1 kg ball dropped from 40 m in a 12 m/s wind, 4 s on: (%.2f, %.2f, %.2f)\n",
              carried.position.x, carried.position.y, carried.position.z);
  EXPECT_GT(carried.position.x, 1.0) << "carried downwind (+x)";
  EXPECT_NEAR(carried.position.y, 0.0, 0.05);
  // One key turns it: toward +y now; the ball, lifted back up, is carried that way.
  cvc::state::instance(app)("wind.dir").value(90.0);
  cvc::physics::body_state up = carried;
  up.position = {0.0, 0.0, 40.0};
  up.linear_velocity = {0.0, 0.0, 0.0};
  w->world().set_state(w->body("ball"), up);
  for (int i = 0; i < 240; ++i) {
    clock.drive(1.0 / 60.0);
    w->follow(app.world_clock());
  }
  const cvc::physics::body_state turned = w->world().state(w->body("ball"));
  std::printf("[wind] after wind.dir 90, 4 s on: (%.2f, %.2f, %.2f)\n", turned.position.x,
              turned.position.y, turned.position.z);
  EXPECT_GT(turned.position.y, 1.0) << "carried toward +y";
  // No wind: the field leaves the world.
  cvc::state::instance(app)("wind.speed").value(std::string());
  w->sync(&warnings);
  EXPECT_FALSE(w->wind_field().valid());
}

// The water follows the scene's wind (scene_water_spec through scene_wind): its spectrum's wind is
// the scene's, its own water.wind_* stay as they were, and with wind.speed cleared it takes them
// again.
TEST(AriadneSceneWorld, TheWaterFollowsTheScenesWind) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(R"(
scene:
  wind: { speed: 11, dir: 45, gustiness: 0.4 }
  nodes:
    - node: water
      type: water
      ground: beach
      level: 0
      wind_speed: 4
      wind_dir: 200
      sea_lag: 0
      sea_fade: 0
)");
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  seed_scene_wind(app, r.scene, "");
  const SceneNode &n = r.scene.nodes.front();
  SceneWaterSpec s = scene_water_spec(app, n, "");
  EXPECT_EQ(s.wind_speed, 11.0);
  EXPECT_EQ(s.wind_dir, 45.0);
  EXPECT_EQ(s.gustiness, 0.4);
  EXPECT_EQ(val(app, "water.wind_speed"), "4") << "its own key stays";
  const int N = 101;
  auto flat = std::make_shared<cvc::height_field>(N, N, -100.0, -100.0, 2.0, 2.0,
                                                  std::vector<float>(std::size_t(N) * N, -10.0f));
  WaterRuntime rt(app, n, "", [flat] { return flat; });
  ASSERT_NE(rt.keyframes(), nullptr);
  EXPECT_NEAR(rt.keyframes()->to.dir_rad, 45.0 * 3.14159265358979323846 / 180.0, 1e-12);
  cvc::state::instance(app)("wind.dir").value(-30.0);
  EXPECT_TRUE(rt.tick());
  EXPECT_NEAR(rt.keyframes()->to.dir_rad, -30.0 * 3.14159265358979323846 / 180.0, 1e-12)
      << "one key turns the sea";
  cvc::state::instance(app)("wind.speed").value(std::string());
  s = scene_water_spec(app, n, "");
  EXPECT_EQ(s.wind_speed, 4.0);
  EXPECT_EQ(s.wind_dir, 200.0);
}

// The gym (ARIADNE_WORLDS.md section 14, L4): a world document driven by reset, step and observe.

namespace {

const char *kGymVehicles = R"(
world:
  vehicles:
    archetypes:
      humvee: { vehicle: humvee, controllers: [nav@1, none] }
)";

const char *kGymSquare = R"(
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [120, 120, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";

// Two spawn points facing +x, and a wall 30 m ahead of the first.
const char *kGymSpawns = R"(  spawns:
    policy: round_robin
    scope: all
    points:
      - { at: [0, 0], heading: 0 }
      - { at: [0, 30], heading: 0 }
)";

const char *kGymWall = R"(    - node: wall
      source: { box: { size: [2, 80, 4] } }
      transform: { position: [30, 0, 2] }
      body: static
)";

std::string gym_doc(bool spawns, bool wall) {
  return std::string("requires: [scene.physics]\n") + kGymVehicles + (spawns ? kGymSpawns : "") +
         kGymSquare + (wall ? kGymWall : "");
}

gym_options agents(int n) {
  gym_options o;
  o.count = n;
  return o;
}

const double kNaN = std::numeric_limits<double>::quiet_NaN();

// A dynamic plant's ground on a flat world, as a twin of it samples it: its grip (a double, as
// the plant holds it) and no height.
struct flat_twin_ground {
  double mu = 0.9;
  template <class S> void at(S, S, S &m, S &h) const {
    m = S(mu);
    h = S(0);
  }
};

} // namespace

TEST(AriadneWorldGym, ResetStepAndObserve) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  WorldGym gym(write_doc("gym", gym_doc(true, true)).string(), agents(2));
  EXPECT_NEAR(gym.dt(), cvc::kSimTick, 1e-12);                      // libcvc's one simulation tick
  EXPECT_THROW(gym.step({0.0, 0.0}, {0.0, 0.0}), std::logic_error); // no episode yet

  const gym_observation o = gym.reset(1);
  ASSERT_EQ(o.n, 2u);
  EXPECT_EQ(gym.agents(), 2u);
  EXPECT_EQ(o.episode, 1u);
  EXPECT_EQ(o.step, 0u);
  // At the spawn points, round-robin, facing +x (the chassis's centre ahead of the point, which is
  // the rear axle's); the body and envelope of a Humvee.
  EXPECT_NEAR(o.x[0], 0.0, 2.5);
  EXPECT_NEAR(o.y[0], 0.0, 1.0);
  EXPECT_NEAR(o.y[1], 30.0, 1.0);
  EXPECT_NEAR(o.yaw[0], 0.0, 0.05);
  EXPECT_GT(o.length[0], 4.0);
  EXPECT_GT(o.max_steer[0], 0.1);
  EXPECT_GT(o.max_speed[0], 1.0);
  // The rays: 16 around the heading; the one straight ahead (k = 8) meets the grid's edge ~60 m on.
  ASSERT_EQ(o.ray_angles.size(), 16u);
  ASSERT_EQ(o.ranges.size(), 32u);
  EXPECT_NEAR(o.ray_angles[8], 0.0, 1e-12);
  EXPECT_GT(o.ranges[8], 50.0f);
  EXPECT_LE(o.ranges[8], 60.0f);
  EXPECT_EQ(val(gym.app(), "gym.episode"), "1");

  EXPECT_THROW(gym.step({0.0}, {0.0}), std::invalid_argument); // one value per agent

  // A step is one navigator tick of physics steps on the paused clock.
  const std::uint64_t t0 = gym.world().world().tick();
  gym_step s = gym.step({0.0, 0.0}, {2.0, 2.0});
  EXPECT_EQ(gym.world().world().tick() - t0,
            static_cast<std::uint64_t>(gym.vehicles().steps_per_tick()));
  EXPECT_EQ(s.observation.step, 1u);
  EXPECT_NEAR(s.observation.time, gym.dt(), 1e-12);
  ASSERT_EQ(s.reward.size(), 2u);
  // Straight ahead under throttle: the first agent gains speed along +x; the second, left to
  // nav@1 (NaN), drives to its own goal.
  for (int i = 0; i < 60; ++i)
    s = gym.step({0.0, kNaN}, {2.0, kNaN});
  EXPECT_GT(s.observation.speed[0], 2.0);
  EXPECT_GT(s.observation.x[0], 3.0);
  EXPECT_NEAR(s.observation.y[0], 0.0, 1.5);
  EXPECT_EQ(val(gym.app(), "gym.step"), "61");
  // Nothing else steps it: the world holds still between steps.
  const std::uint64_t held = gym.world().world().tick();
  gym.runtime().drain();
  EXPECT_EQ(gym.world().world().tick(), held);
}

// Local is the same (OW7a): the gym runs its world in a server-role holon of its own, as a relay
// runs its world, and the world takes the steps it took on the gym's own clock, to the bit: two
// agents, one steered and one on nav@1, toward the wall, for two episodes (the reset in between
// takes the holon's clock back to tick 0). Every body's state is the same at the end of each
// episode, run in the holon or not, and on a second run in the holon. (The holon adds the
// avatars' material to the world, which its saved state counts; the bodies are what moved.)
namespace {
struct gym_run_result {
  std::vector<cvc::physics::body_state> end1, end2;
  std::uint64_t tick = 0;
  bool in_holon = false;
};
std::vector<cvc::physics::body_state> bodies_of(const cvc::physics::world &w) {
  std::vector<cvc::physics::body_state> out;
  for (const cvc::physics::body_snapshot &b : w.snapshot().bodies)
    out.push_back(b.state);
  return out;
}
bool same_bodies(const std::vector<cvc::physics::body_state> &a,
                 const std::vector<cvc::physics::body_state> &b) {
  if (a.size() != b.size())
    return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    const cvc::physics::body_state &p = a[i], &q = b[i];
    if (p.position.x != q.position.x || p.position.y != q.position.y ||
        p.position.z != q.position.z || p.rotation.w != q.rotation.w ||
        p.rotation.x != q.rotation.x || p.rotation.y != q.rotation.y ||
        p.rotation.z != q.rotation.z || p.linear_velocity.x != q.linear_velocity.x ||
        p.linear_velocity.y != q.linear_velocity.y || p.linear_velocity.z != q.linear_velocity.z ||
        p.angular_velocity.x != q.angular_velocity.x ||
        p.angular_velocity.y != q.angular_velocity.y ||
        p.angular_velocity.z != q.angular_velocity.z)
      return false;
  }
  return true;
}
gym_run_result run_the_gym(bool in_holon) {
  gym_run_result r;
  gym_options o = agents(2);
  o.holon = in_holon;
  WorldGym gym(write_doc("gym_run", gym_doc(true, true)).string(), o);
  r.in_holon = gym.local_holon() != nullptr;
  gym.reset(3);
  for (int i = 0; i < 120; ++i)
    gym.step({0.15, kNaN}, {2.0, kNaN});
  r.end1 = bodies_of(gym.world().world());
  gym.reset(5);
  for (int i = 0; i < 90; ++i)
    gym.step({-0.1, kNaN}, {1.5, kNaN});
  r.end2 = bodies_of(gym.world().world());
  r.tick = gym.world().world().tick();
  return r;
}
} // namespace

TEST(AriadneWorldGym, TheGymsWorldRunsInALocalServerHolonAsOnItsOwnClock) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const gym_run_result held = run_the_gym(true), again = run_the_gym(true),
                       own = run_the_gym(false);
  std::printf("  OW7A the gym's world in its holon: %zu bodies, tick %llu; the same as on its own "
              "clock: %s, %s\n",
              held.end2.size(), static_cast<unsigned long long>(held.tick),
              same_bodies(held.end1, own.end1) ? "yes" : "no",
              same_bodies(held.end2, own.end2) ? "yes" : "no");
  EXPECT_TRUE(held.in_holon) << "the world in the gym's holon";
  EXPECT_FALSE(own.in_holon) << "gym_options::holon off";
  EXPECT_EQ(held.tick, own.tick);
  EXPECT_TRUE(same_bodies(held.end1, own.end1)) << "the first episode, to the bit";
  EXPECT_TRUE(same_bodies(held.end2, own.end2)) << "after the reset, to the bit";
  EXPECT_TRUE(same_bodies(held.end2, again.end2)) << "and every run";
}

// People in the gym (OW7a): avatars in its holon's world beside the cars, as on a relay. A car
// commanded straight at a person standing 15 m ahead shoves them aside and has hit a person
// (hit_person, a collision; no obstacle: the holon tells the vehicles which bodies are people); a
// car on nav@1 driving to a goal past a person steers around them (the holon hands its avatars to
// the navigators, OW4) and touches no one. A walking person walks. Without the holon there are no
// people.
TEST(AriadneWorldGym, PeopleAreInTheGymsWorld) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const std::string doc = write_doc("gym_people", gym_doc(true, false)).string();
  // Commanded straight at a person standing in its way.
  {
    gym_options o = agents(1);
    gym_person p;
    p.x = 15.0;
    p.y = 0.0;
    o.people.push_back(p);
    gym_person walker;
    walker.x = -20.0;
    walker.y = 40.0;
    walker.walk = 1.2;
    o.people.push_back(walker);
    WorldGym gym(doc, o);
    ASSERT_NE(gym.local_holon(), nullptr);
    gym_observation obs = gym.reset(1);
    ASSERT_EQ(obs.people, 2u);
    EXPECT_NEAR(obs.person_x[0], 15.0, 1e-9);
    bool touched = false, obstacle = false, collided = false;
    for (int i = 0; i < 120; ++i) {
      const gym_step s = gym.step({0.0}, {2.0});
      touched = touched || s.observation.hit_person[0] != 0;
      obstacle = obstacle || s.observation.hit_obstacle[0] != 0;
      collided = collided || s.observation.collided[0] != 0;
      obs = s.observation;
    }
    const double pushed = std::hypot(obs.person_x[0] - 15.0, obs.person_y[0]);
    std::printf("  OW7A a car commanded at a standing person: it touched them %s; they were "
                "shoved %.2f m; the walker went %.2f m\n",
                touched ? "yes" : "no", pushed, obs.person_x[1] + 20.0);
    EXPECT_TRUE(touched) << "the car hit the person";
    EXPECT_FALSE(obstacle) << "a person, not an obstacle";
    EXPECT_TRUE(collided) << "a collision all the same";
    EXPECT_GT(pushed, 1.0) << "and shoved them";
    EXPECT_NEAR(obs.person_x[1] + 20.0, 1.2 * gym.dt() * 120, 1.0) << "the walker walks";
  }
  // On nav@1 to a goal past a person: around them.
  {
    gym_options o = agents(1);
    gym_person p;
    p.x = 20.0;
    p.y = 0.0;
    o.people.push_back(p);
    WorldGym gym(doc, o);
    gym_observation obs = gym.reset(1);
    ASSERT_TRUE(gym.set_goal(obs.id[0], 45.0, 0.0));
    bool touched = false;
    double closest = 1e9;
    for (int i = 0; i < 400; ++i) {
      const gym_step s = gym.step({kNaN}, {kNaN});
      touched = touched || s.observation.hit_person[0] != 0 || s.observation.hit_obstacle[0] != 0;
      obs = s.observation;
      closest =
          std::min(closest, std::hypot(obs.x[0] - obs.person_x[0], obs.y[0] - obs.person_y[0]));
      if (s.terminated)
        break;
    }
    const double pushed = std::hypot(obs.person_x[0] - 20.0, obs.person_y[0]);
    std::printf("  OW7A nav@1 past a person: closest %.2f m (centre to feet), touched %s, at its "
                "goal %s, the person moved %.3f m\n",
                closest, touched ? "yes" : "no", obs.reached[0] ? "yes" : "no", pushed);
    EXPECT_FALSE(touched) << "steered around them";
    EXPECT_LT(pushed, 0.05);
    EXPECT_TRUE(obs.reached[0]) << "and got to its goal";
  }
  // A car parked across a walking person's way (OW7d): they walk round its end and on, touching
  // it never (people_walk.h); one who walked straight on would push into it and stop there.
  {
    gym_options o;
    entity_spec parked;
    parked.controller = "none";
    parked.placed = true;
    parked.x = 0.0;
    parked.y = 0.0;
    parked.yaw = 0.5 * 3.14159265358979323846; // across the way, along y
    o.agents.push_back(parked);
    gym_person p;
    p.x = -15.0;
    p.y = 0.3;
    p.walk = 1.2;
    o.people.push_back(p);
    WorldGym gym(doc, o);
    gym_observation obs = gym.reset(1);
    bool touched = false;
    double off = 0.0;
    for (int i = 0; i < 400; ++i) {
      const gym_step s = gym.step({kNaN}, {kNaN});
      touched = touched || s.observation.hit_person[0] != 0;
      obs = s.observation;
      off = std::max(off, std::fabs(obs.person_y[0] - 0.3));
    }
    std::printf("  OW7D a person walking at a parked car across their way: past it to x %.1f, "
                "%.2f m off their line at most, touched it %s\n",
                obs.person_x[0], off, touched ? "yes" : "no");
    EXPECT_GT(obs.person_x[0], 10.0) << "round it and on";
    EXPECT_FALSE(touched) << "never touching it";
    EXPECT_LT(off, 6.0) << "round its end, not far off their way";
  }
  // Without the holon: no people.
  {
    gym_options o = agents(1);
    o.holon = false;
    gym_person p;
    p.x = 15.0;
    o.people.push_back(p);
    WorldGym gym(doc, o);
    EXPECT_EQ(gym.local_holon(), nullptr);
    EXPECT_EQ(gym.reset(1).people, 0u);
  }
}

TEST(AriadneWorldGym, OneSeedAndOneListOfCommandsGiveOneWorld) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const std::string path = write_doc("gym_drawn", gym_doc(false, false)).string();
  const auto run = [&](WorldGym &gym, std::uint64_t seed) {
    gym.reset(seed);
    gym_step s;
    for (int i = 0; i < 40; ++i)
      s = gym.step({0.2, -0.1}, {1.5, 1.0});
    return s.observation;
  };
  WorldGym a(path, agents(2)), b(path, agents(2));
  const gym_observation a1 = run(a, 11);
  const gym_observation b1 = run(b, 11);
  for (std::size_t i = 0; i < 2; ++i) {
    EXPECT_EQ(a1.x[i], b1.x[i]);
    EXPECT_EQ(a1.y[i], b1.y[i]);
    EXPECT_EQ(a1.yaw[i], b1.yaw[i]);
  }
  // A reset with the seed again is the episode again, in the same gym.
  const gym_observation a2 = run(a, 11);
  EXPECT_EQ(a2.x[0], a1.x[0]);
  EXPECT_EQ(a2.y[1], a1.y[1]);
  EXPECT_EQ(a2.episode, 2u);
  EXPECT_EQ(a2.id[0], a1.id[0]); // ids start again at each reset
  // Another seed: other starts.
  const gym_observation s1 = a.reset(11);
  const gym_observation s2 = a.reset(12);
  EXPECT_GT(std::hypot(s1.x[0] - s2.x[0], s1.y[0] - s2.y[0]), 1.0);
}

TEST(AriadneWorldGym, TheEpisodeEndsTheRewardIsYoursAndTheLogKeepsIt) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  gym_options o;
  o.max_steps = 5;
  WorldGym gym(write_doc("gym_end", gym_doc(true, true)).string(), o);
  gym.reset(3);
  int calls = 0;
  gym.set_reward([&](const gym_observation &before, const std::vector<double> &steer,
                     const std::vector<double> &, const gym_observation &after) {
    ++calls;
    EXPECT_EQ(after.step, before.step + 1);
    return std::vector<double>(after.n, steer[0]);
  });
  gym_step s;
  for (int i = 0; i < 5; ++i) {
    s = gym.step({0.25}, {1.0});
    EXPECT_EQ(s.truncated, i == 4);
    EXPECT_FALSE(s.terminated);
  }
  EXPECT_EQ(calls, 5);
  EXPECT_DOUBLE_EQ(s.reward[0], 0.25);
  EXPECT_EQ(val(gym.app(), "gym.done"), "1");
  EXPECT_EQ(val(gym.app(), "gym.return"), "1.25");

  // The log: a row per agent at the reset and at each step, written as CSV.
  const gym_log &log = gym.log();
  EXPECT_EQ(log.size(), 6u);
  EXPECT_EQ(log.step.front(), 0u);
  EXPECT_TRUE(std::isnan(log.steer_cmd.front()));
  EXPECT_DOUBLE_EQ(log.steer_cmd.back(), 0.25);
  TempFiles tmp;
  const fs::path csv = tmp.add("ariadne_world_gym_log.csv");
  ASSERT_TRUE(gym.save_log(csv.string()));
  {
    std::ifstream in(csv);
    std::string header, line;
    std::getline(in, header);
    EXPECT_EQ(header.rfind("episode,step,id,time,x,y", 0), 0u) << header;
    int rows = 0;
    while (std::getline(in, line))
      ++rows;
    EXPECT_EQ(rows, 6);
  }
  fs::remove(csv);
  gym.clear_log();
  EXPECT_EQ(gym.log().size(), 0u);

  // A reward of the wrong size is refused.
  gym.set_reward([](const gym_observation &, const std::vector<double> &,
                    const std::vector<double> &,
                    const gym_observation &) { return std::vector<double>{}; });
  EXPECT_THROW(gym.step({0.0}, {0.0}), std::runtime_error);
  gym.set_reward(nullptr); // the progress reward again
  EXPECT_NO_THROW(gym.step({0.0}, {0.0}));
}

TEST(AriadneWorldGym, TheNavigatorDrivesWhatTheCommandsLeaveAndAWallIsAContact) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  WorldGym gym(write_doc("gym_nav", gym_doc(true, true)).string(), agents(2));
  const gym_observation o = gym.reset(4);
  // The first agent, full throttle at the wall 30 m ahead; the second, left to nav@1, given a goal
  // ahead and to its left, past the wall's end.
  ASSERT_TRUE(gym.set_goal(o.id[1], 20.0, 50.0));
  EXPECT_DOUBLE_EQ(gym.observe().goal_x[1], 20.0); // in the observation at once
  const double d0 = std::hypot(20.0 - o.x[1], 50.0 - o.y[1]);
  int hits = 0;
  double best = d0;
  for (int i = 0; i < 240; ++i) {
    const gym_step s = gym.step({0.0, kNaN}, {3.0, kNaN});
    hits += s.observation.collided[0];
    best = std::min(best, s.observation.goal_dist[1]);
    EXPECT_DOUBLE_EQ(s.observation.goal_x[1], 20.0); // held: no wandering
  }
  EXPECT_GT(hits, 0) << "no contact with the wall";
  EXPECT_LT(gym.observe().x[0], 29.0); // stopped by it
  EXPECT_LT(best, d0 - 10.0) << "nav@1 made no way to its goal";
}

// The world has an edge (the square ends at 60 m) and nothing walls it in the physics: a vehicle
// driven off it is out of the world, and the episode ends.
TEST(AriadneWorldGym, AnAgentOffTheWorldEndsTheEpisode) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  gym_options o;
  entity_spec s;
  s.archetype = "humvee";
  s.controller = "none";
  s.placed = true;
  s.x = 40.0;
  s.y = 0.0;
  s.yaw = 0.0;
  o.agents = {s};
  WorldGym gym(write_doc("gym_edge", gym_doc(false, false)).string(), o);
  gym.reset(0);
  EXPECT_FALSE(gym.observe().out[0]);
  gym_step st;
  int steps = 0;
  for (; steps < 400; ++steps) {
    st = gym.step({0.0}, {3.0});
    if (st.terminated)
      break;
  }
  ASSERT_TRUE(st.terminated) << "never left the world: x " << st.observation.x[0];
  EXPECT_TRUE(st.observation.out[0]);
  EXPECT_GT(st.observation.x[0], 55.0);
  EXPECT_FALSE(st.truncated);
}

// Every plant runs in the scene's physics world: a Jolt vehicle, nav's bicycle as a kinematic box,
// the dynamic single-track and four-wheel models as their chassis boxes. Each drives on the
// commands, the same way twice.
TEST(AriadneWorldGym, EveryPlantDrivesInTheWorld) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  gym_options o;
  const char *plants[] = {"jolt", "kinematic", "dynamic", "dynamic4w"};
  for (int k = 0; k < 4; ++k) {
    entity_spec s;
    s.archetype = "humvee";
    s.controller = "none";
    s.plant = plants[k];
    s.placed = true;
    s.x = -30.0;
    s.y = -30.0 + 20.0 * k;
    s.yaw = 0.0;
    o.agents.push_back(s);
  }
  const std::string path = write_doc("gym_plants", gym_doc(false, false)).string();
  const auto run = [&](WorldGym &gym) {
    gym.reset(2);
    gym_step st;
    for (int i = 0; i < 60; ++i)
      st = gym.step({0.0, 0.0, 0.0, 0.0}, {2.0, 2.0, 2.0, 2.0});
    return st.observation;
  };
  WorldGym a(path, o), b(path, o);
  const gym_observation oa = run(a), ob = run(b);
  ASSERT_EQ(oa.n, 4u);
  EXPECT_EQ(a.world().world().vehicle_count(), 1u); // the Jolt one; the others are boxes there
  for (int k = 0; k < 4; ++k) {
    EXPECT_GT(oa.x[k], -30.0 + 3.0) << plants[k] << " drove ahead";
    EXPECT_NEAR(oa.y[k], -30.0 + 20.0 * k, 1.5) << plants[k] << " kept straight";
    EXPECT_GT(oa.speed[k], 1.0) << plants[k];
    EXPECT_FALSE(oa.collided[k]) << plants[k];
    EXPECT_EQ(oa.x[k], ob.x[k]) << plants[k] << ": the same twice";
    EXPECT_EQ(oa.y[k], ob.y[k]) << plants[k];
  }
}

// A world with vehicles runs on the simulation hosts' clock: the 1/120 s quantum, physics at
// 120 Hz, real time catching up 0.25 s a frame. The gym's tick is libcvc's one simulation tick,
// seven physics steps; gym_options::tick sets another, held to whole physics steps.
TEST(AriadneWorldGym, TheTickIsLibcvcsOneSimulationTick) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const std::string path = write_doc("gym_tick", gym_doc(false, false)).string();
  WorldGym gym(path, agents(1));
  EXPECT_EQ(gym.app().world_clock().fixed_dt(), cvc::kSimQuantum);
  EXPECT_EQ(gym.app().world_clock().current_config().max_steps_per_advance, 30);
  EXPECT_TRUE(gym.app().world_clock().current_config().cap_scales_with_rate);
  EXPECT_EQ(gym.world().world().config().fixed_dt, cvc::kSimQuantum);
  const gym_observation o0 = gym.reset(1);
  EXPECT_NEAR(gym.dt(), cvc::kSimTick, 1e-12);
  EXPECT_EQ(gym.vehicles().steps_per_tick(), cvc::kSimTickQuanta);
  const gym_step st = gym.step({kNaN}, {kNaN});
  EXPECT_NEAR(st.observation.time - o0.time, cvc::kSimTick, 1e-9);

  gym_options o = agents(1);
  o.tick = 0.05;
  WorldGym five(path, o);
  five.reset(1);
  EXPECT_NEAR(five.dt(), 0.05, 1e-12);
  EXPECT_EQ(five.vehicles().steps_per_tick(), 6);

  o.tick = 0.055; // not whole physics steps: held to the nearest, and the status says so
  WorldGym odd(path, o);
  odd.reset(1);
  EXPECT_EQ(odd.vehicles().steps_per_tick(),
            static_cast<int>(std::lround(0.055 / cvc::kSimQuantum)));
  EXPECT_NE(odd.vehicles().status().find("not a whole number"), std::string::npos)
      << odd.vehicles().status();
  EXPECT_THROW(gym.vehicles().set_tick(0.0), std::invalid_argument);
}

// What a differentiable twin of the world reads: the navigator's own grid, its signed distance and
// gradient, the ground's grip, and the navigator's settings.
TEST(AriadneWorldGym, TheFieldsAreTheNavigatorsGrid) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  WorldGym gym(write_doc("gym_fields", gym_doc(false, true)).string(), agents(1));
  EXPECT_THROW(gym.fields(), std::logic_error); // no episode yet
  EXPECT_THROW(gym.plants(), std::logic_error);
  gym.reset(3);
  const gym_fields f = gym.fields();
  const std::shared_ptr<const cvc::nav::world_grid> g = gym.vehicles().grid();
  ASSERT_TRUE(g);
  ASSERT_EQ(f.rows, g->rows);
  ASSERT_EQ(f.cols, g->cols);
  EXPECT_EQ(f.cell, g->cell());
  EXPECT_EQ(f.min_x, g->min_x);
  EXPECT_EQ(f.min_y, g->min_y);
  const std::size_t cells = static_cast<std::size_t>(f.rows) * static_cast<std::size_t>(f.cols);
  ASSERT_EQ(f.occupancy, g->occupancy);
  ASSERT_EQ(f.height.size(), cells);
  ASSERT_EQ(f.mu.size(), cells);
  EXPECT_EQ(f.mu.front(), 0.9);
  // The navigator's own signed distance, bit for bit: + free, - blocked.
  ASSERT_EQ(f.sdf, cvc::nav::signed_distance(*g));
  ASSERT_EQ(f.sdf_dx.size(), cells);
  ASSERT_EQ(f.sdf_dy.size(), cells);
  std::size_t free = 0, blocked = 0;
  for (std::size_t k = 0; k < cells; ++k) {
    if (f.occupancy[k]) {
      ++blocked;
      EXPECT_LE(f.sdf[k], 0.0f) << k;
    } else {
      ++free;
      EXPECT_GT(f.sdf[k], 0.0f) << k;
    }
  }
  EXPECT_GT(free, 0u);
  EXPECT_GT(blocked, 0u);
  // The gradient points away from the square's walls: east of the west wall, north of the south.
  const int r = f.rows / 2, c = f.cols / 2;
  const auto at = [&](const std::vector<float> &v, int rr, int cc) {
    return v[static_cast<std::size_t>(rr) * static_cast<std::size_t>(f.cols) +
             static_cast<std::size_t>(cc)];
  };
  EXPECT_GT(at(f.sdf_dx, r, 3), 0.5f);
  EXPECT_LT(at(f.sdf_dx, r, f.cols - 4), -0.5f);
  EXPECT_GT(at(f.sdf_dy, 3, c), 0.5f);
  EXPECT_LT(at(f.sdf_dy, f.rows - 4, c), -0.5f);
  // The navigator: nav's normalized units per metre, its tick, the arrival radius.
  EXPECT_TRUE(f.navigator.ready);
  EXPECT_EQ(f.navigator.scale, 0.05);
  EXPECT_NEAR(f.navigator.tick, gym.dt(), 1e-6);
  EXPECT_GT(f.navigator.reach, 0.0);
  EXPECT_GT(f.navigator.vmax, 0.0f);
}

// Each agent's plant as a model: on dynamic4w the plant's own four-wheel model, its parameters and
// state, and what it took of the command in each substep, so that replaying the model from the
// state before a tick gives the state after it, to the last bit. The other plants give theirs.
TEST(AriadneWorldGym, ThePlantsAreModelsATwinReplays) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  gym_options o;
  const char *plants[] = {"jolt", "kinematic", "dynamic", "dynamic4w"};
  const char *models[] = {"dyn4", "bike", "dyn_bike", "dyn4"};
  for (int k = 0; k < 4; ++k) {
    entity_spec sp;
    sp.archetype = "humvee";
    sp.controller = "none";
    sp.plant = plants[k];
    sp.placed = true;
    sp.x = -30.0;
    sp.y = -30.0 + 20.0 * k;
    sp.yaw = 0.0;
    o.agents.push_back(sp);
  }
  WorldGym gym(write_doc("gym_twin", gym_doc(false, false)).string(), o);
  gym.reset(4);
  gym_step st;
  for (int i = 0; i < 20; ++i)
    st = gym.step({0.05, 0.05, 0.05, 0.05}, {2.0, 2.0, 2.0, 2.0});
  const std::vector<entity_plant> before = gym.plants();
  st = gym.step({0.08, 0.08, 0.08, 0.08}, {1.5, 1.5, 1.5, 1.5});
  const std::vector<entity_plant> after = gym.plants();
  ASSERT_EQ(after.size(), 4u);
  for (int k = 0; k < 4; ++k) {
    const entity_plant &p = after[static_cast<std::size_t>(k)];
    EXPECT_EQ(p.id, st.observation.id[static_cast<std::size_t>(k)]) << plants[k];
    EXPECT_EQ(p.plant, plants[k]);
    EXPECT_TRUE(p.placed) << plants[k];
    EXPECT_EQ(p.model, models[k]) << plants[k];
    EXPECT_EQ(p.exact, k != 0) << plants[k];
    EXPECT_GE(p.substeps, 1) << plants[k];
    EXPECT_GT(p.limits.hdt, 0.0f) << plants[k];
  }
  // Jolt: the four-wheel model's numbers for a Humvee, its heading and speed from the chassis.
  const entity_plant &j = after[0];
  EXPECT_GT(j.dyn4.m, 1000.0f);
  EXPECT_GT(j.dyn4.lf + j.dyn4.lr, 2.5f);
  EXPECT_NEAR(j.dyn4_state.psi, st.observation.yaw[0], 1e-9);
  EXPECT_NEAR(j.dyn4_state.vx, st.observation.speed[0], 0.5);
  EXPECT_TRUE(j.applied_accel.empty());
  // nav's bicycle: the rear axle and heading the navigator holds, in metres.
  const entity_plant &b = after[1];
  EXPECT_NEAR(b.bike_state.psi, st.observation.yaw[1], 1e-6);
  EXPECT_NEAR(b.bike_state.vx, st.observation.speed[1], 1e-4);
  EXPECT_NEAR(b.bike_state.x, st.observation.x[1] + b.rear_x * std::cos(b.bike_state.psi), 1e-3);
  // The dynamic single-track model: its parameters and a value per model step.
  const entity_plant &d = after[2];
  EXPECT_GT(d.bike.m, 1000.0f);
  EXPECT_EQ(d.applied_accel.size(), d.applied_grade.size());
  EXPECT_EQ(static_cast<int>(d.applied_accel.size()), d.substeps);
  // The four-wheel model: replayed from the state before the tick with the command it took.
  const entity_plant &w0 = before[3], &w = after[3];
  ASSERT_EQ(static_cast<int>(w.applied_accel.size()), w.substeps);
  EXPECT_EQ(w.collisions_tick, 0);
  EXPECT_NEAR(w.steer_command, 0.08, 1e-6);
  EXPECT_GT(w.accel_command, 0.0);
  const flat_twin_ground ground{w.mu};
  cvc::nav::diff::dyn4_state<double> s = w0.dyn4_state, next{};
  for (int k = 0; k < w.substeps; ++k) {
    cvc::nav::diff::dyn4_ph_books<double> books{};
    cvc::nav::diff::dyn4_plant_books<double>(w.dyn4, w.limits, ground, s, w.steer_command,
                                             w.applied_accel[static_cast<std::size_t>(k)], next,
                                             books);
    s = next;
  }
  for (int i = 0; i < cvc::nav::diff::dyn4_state<double>::size; ++i)
    EXPECT_EQ(s[i], w.dyn4_state[i]) << "state " << i;
  EXPECT_GT(w.dyn4_state.vx, 1.0);
}

// What a twin replays of the drive: each agent's coefficients, carrot and the external force it
// summed (an intent's), reported after a tick; capturing it changes nothing the drive does.
TEST(AriadneWorldGym, TheDriveATwinReplaysAndTheForceItSummed) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  gym_options o;
  for (int k = 0; k < 2; ++k) {
    entity_spec sp;
    sp.archetype = "humvee";
    sp.controller = "nav@1";
    sp.plant = "dynamic4w";
    sp.placed = true;
    sp.x = -30.0;
    sp.y = -10.0 + 20.0 * k;
    sp.yaw = 0.0;
    o.agents.push_back(sp);
  }
  const std::string path = write_doc("gym_drive", gym_doc(false, false)).string();
  gym_options off = o;
  off.drive_telemetry = false;
  WorldGym a(path, o), b(path, off);
  const std::vector<double> nan(2, std::numeric_limits<double>::quiet_NaN());
  for (WorldGym *g : {&a, &b}) {
    g->reset(9);
    EXPECT_FALSE(g->plants()[0].drive.known);
    entity_intent in;
    in.force_x = 0.5;
    in.force_y = 1.5;
    ASSERT_TRUE(g->vehicles().set_intent(g->observe().id[0], in));
  }
  EXPECT_TRUE(a.vehicles().drive_telemetry());
  EXPECT_FALSE(b.vehicles().drive_telemetry());
  for (int i = 0; i < 30; ++i) {
    const gym_step sa = a.step(nan, nan), sb = b.step(nan, nan);
    for (std::size_t k = 0; k < 2; ++k) { // the same drive, captured or not
      EXPECT_EQ(sa.observation.x[k], sb.observation.x[k]) << "tick " << i;
      EXPECT_EQ(sa.observation.y[k], sb.observation.y[k]) << "tick " << i;
    }
  }
  const std::vector<entity_plant> pa = a.plants(), pb = b.plants();
  ASSERT_EQ(pa.size(), 2u);
  EXPECT_FALSE(pb[0].drive.known);
  for (const entity_plant &p : pa) {
    EXPECT_TRUE(p.drive.known);
    EXPECT_GT(p.drive.beta, 0.0);
    EXPECT_GT(p.drive.gamma, 0.0);
    EXPECT_TRUE(std::isfinite(p.drive.goal_x) && std::isfinite(p.drive.goal_y));
  }
  EXPECT_NEAR(pa[0].drive.force_x, 0.5, 1e-6);
  EXPECT_NEAR(pa[0].drive.force_y, 1.5, 1e-6);
  EXPECT_EQ(pa[1].drive.force_x, 0.0);
  EXPECT_EQ(pa[1].drive.force_y, 0.0);
  // The carrot is ahead of the agent, toward its goal.
  const gym_observation &ob = a.observe();
  EXPECT_LT(std::hypot(pa[1].drive.goal_x - ob.goal_x[1], pa[1].drive.goal_y - ob.goal_y[1]),
            std::hypot(ob.x[1] - ob.goal_x[1], ob.y[1] - ob.goal_y[1]));
}

// The limits the drive planned each command with on the plant (plants()' plan): the vehicle's
// own, as nav_plant_options sizes them from its body; and the park brake the plan announces.
TEST(AriadneWorldGym, ThePlanTheDriveCommandedThePlantWith) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  gym_options o;
  for (const char *plant : {"dynamic4w", "kinematic"}) {
    entity_spec sp;
    sp.archetype = "humvee";
    sp.controller = "nav@1";
    sp.plant = plant;
    sp.placed = true;
    sp.x = -30.0;
    sp.y = -10.0 + 20.0 * static_cast<double>(o.agents.size());
    sp.yaw = 0.0;
    o.agents.push_back(sp);
  }
  WorldGym g(write_doc("gym_plan", gym_doc(false, false)).string(), o);
  const gym_observation o0 = g.reset(3);
  ASSERT_TRUE(g.set_goal(o0.id[0], o0.x[0] + 25.0, o0.y[0]));
  std::vector<entity_plant> ps = g.plants();
  ASSERT_EQ(ps.size(), 2u);
  EXPECT_FALSE(ps[1].plan.known); // nav's bicycle has no plant arm
  const entity_plan &p = ps[0].plan;
  ASSERT_TRUE(p.known); // from the start
  const cvc::physics::vehicle_desc &d = ps[0].desc;
  const cvc::physics::nav_plant_options po; // the plant's defaults
  EXPECT_NEAR(p.latency, po.latency, 1e-6);
  EXPECT_NEAR(p.a_brake, po.brake_margin * d.max_decel, 1e-4);
  EXPECT_NEAR(p.a_max, po.accel_margin * d.max_accel, 1e-4);
  EXPECT_NEAR(p.vmax, d.max_speed, 1e-4);
  EXPECT_GT(p.a_lat, 0.0);
  EXPECT_LE(p.a_lat, po.lateral_g * 9.81 + 1e-3);
  EXPECT_NEAR(p.wheelbase, d.wheelbase(), 1e-5);
  EXPECT_NEAR(p.max_steer, d.max_steer, 1e-6);
  EXPECT_NEAR(p.steer_rate, d.max_steer_rate, 1e-6);
  EXPECT_TRUE(p.footprint);
  EXPECT_GT(p.body_rr, 0.5 * d.half_extents.y);
  for (std::size_t b = 1; b < p.body_offsets.size(); ++b)
    EXPECT_GT(p.body_offsets[b], p.body_offsets[b - 1]); // tail to nose
  EXPECT_FALSE(p.parked);
  EXPECT_FALSE(p.modulated);

  // Its steering now is the plant's actuator, as the model's state holds it.
  const std::vector<double> nan(2, kNaN);
  for (int i = 0; i < 5; ++i)
    g.step(nan, nan);
  ps = g.plants();
  EXPECT_DOUBLE_EQ(ps[0].plan.steer_now,
                   static_cast<double>(static_cast<float>(ps[0].dyn4_state.delta)));

  // Driven to its goal, it parks: the next tick brakes to a stop at most at a_brake.
  bool parked = false;
  for (int i = 0; i < 400 && !parked; ++i) {
    g.step(nan, nan);
    parked = g.plants()[0].plan.parked;
  }
  ASSERT_TRUE(parked);
  const double v = g.plants()[0].dyn4_state.vx, dt = g.fields().navigator.dt;
  g.step(nan, nan);
  const entity_plant q = g.plants()[0];
  EXPECT_NEAR(q.accel_command, std::clamp(-v / dt, -q.plan.a_brake, q.plan.a_max), 1e-3);
}

// nav@1 comes to rest at its goal (WorldVehicles turns on sim_world's stop_at_goal and
// park_hold): three agents sent 35-95 m, on dynamic4w and on nav's bicycle, arrive one by one, and
// the episode ends with each at rest within its reach and staying there. Without it each met its
// goal at speed and stopped past it (the bicycle drove on), so they were never all there at once.
TEST(AriadneWorldGym, NavAtOneComesToRestAtItsGoalAndTheEpisodeEnds) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  gym_options o;
  for (const char *plant : {"dynamic4w", "dynamic4w", "kinematic"}) {
    entity_spec sp;
    sp.archetype = "humvee";
    sp.controller = "nav@1";
    sp.plant = plant;
    sp.placed = true;
    sp.x = -50.0;
    sp.y = -30.0 + 30.0 * static_cast<double>(o.agents.size());
    sp.yaw = 0.0;
    o.agents.push_back(sp);
  }
  WorldGym g(write_doc("gym_arrive", gym_doc(false, false)).string(), o);
  const gym_observation o0 = g.reset(4);
  EXPECT_TRUE(g.fields().navigator.stop_at_goal);
  EXPECT_TRUE(g.fields().navigator.park_hold);
  const double gx[3] = {-15.0, 15.0, 45.0};
  for (std::size_t k = 0; k < 3; ++k)
    ASSERT_TRUE(g.set_goal(o0.id[k], gx[k], o0.y[k]));
  const std::vector<double> nan(3, kNaN);
  int t = 0;
  bool done = false;
  for (; t < 1500 && !done; ++t)
    done = g.step(nan, nan).terminated;
  ASSERT_TRUE(done) << "every agent at its goal at once";
  for (int k = 0; k < 100; ++k)
    g.step(nan, nan);
  const gym_observation &ob = g.observe();
  for (std::size_t k = 0; k < 3; ++k) {
    EXPECT_TRUE(ob.reached[k]) << "agent " << k << " stays at its goal, " << ob.goal_dist[k]
                               << " m from it";
    EXPECT_LT(std::fabs(ob.speed[k]), 0.05) << "agent " << k << " at rest";
  }
}

// Vehicles on different plants meet in the one physics world. Nav's bicycle is a kinematic box,
// which no building stops: it touches what is blocked in the grid.
TEST(AriadneWorldGym, VehiclesOnOtherPlantsAndTheBicycleTouch) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  gym_options o;
  entity_spec bike;
  bike.archetype = "humvee";
  bike.controller = "none";
  bike.plant = "kinematic";
  bike.placed = true;
  bike.x = 0.0;
  bike.y = 0.0;
  bike.yaw = 0.0;
  entity_spec parked = bike;
  parked.plant = "jolt";
  parked.x = 20.0;
  o.agents = {bike, parked};
  WorldGym gym(write_doc("gym_touch", gym_doc(false, false)).string(), o);
  gym.reset(0);
  bool touched = false;
  for (int i = 0; i < 200 && !touched; ++i) {
    const gym_step st = gym.step({0.0, kNaN}, {2.0, kNaN});
    touched = st.observation.hit_vehicle[0] && st.observation.hit_vehicle[1];
  }
  EXPECT_TRUE(touched) << "the bicycle drove through the parked Humvee untouched";
  // The bicycle on to the grid's wall at the square's edge.
  gym_options edge;
  bike.y = 30.0;
  edge.agents = {bike};
  WorldGym walled(write_doc("gym_bike_wall", gym_doc(false, false)).string(), edge);
  walled.reset(0);
  bool hit = false;
  for (int i = 0; i < 400 && !hit; ++i)
    hit = walled.step({0.0}, {3.0}).observation.hit_obstacle[0];
  EXPECT_TRUE(hit) << "the bicycle met no wall: x " << walled.observe().x[0];
}

// With regenerate each reset makes the generated world from its seed: another seed, another
// world; the seed again, the world again.
TEST(AriadneWorldGym, EachEpisodeCanHaveAWorldOfItsOwn) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const std::string doc = std::string("requires: [scene.physics]\n") + kGymVehicles +
                          R"(scene:
  physics: {}
  world: { source: land, cell: 4 }
  nodes:
    - node: land
      type: generated_world
      world: land
      seed: 5
      half: 100
      trees: 6
      rocks: 3
      buildings: 8
      body: {}
)";
  gym_options o;
  o.regenerate = true;
  WorldGym gym(write_doc("gym_regen", doc).string(), o);
  const auto occupancy = [&] { return gym.vehicles().grid()->occupancy; };
  const auto heights = [&] { return gym.vehicles().grid()->height; };
  gym.reset(11);
  EXPECT_EQ(val(gym.app(), "world.seed"), "11");
  const std::vector<float> h11 = heights();
  const std::vector<std::uint8_t> o11 = occupancy();
  gym.reset(12);
  EXPECT_EQ(val(gym.app(), "world.seed"), "12");
  EXPECT_NE(heights(), h11) << "another seed made the same world";
  gym.reset(11);
  EXPECT_EQ(heights(), h11);
  EXPECT_EQ(occupancy(), o11);
  for (int i = 0; i < 20; ++i)
    gym.step({kNaN}, {kNaN});
  EXPECT_FALSE(gym.observe().out[0]);
}

TEST(AriadneWorldGym, ADocumentWithoutVehiclesOrAWorldIsRefused) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  try {
    WorldGym gym(
        write_doc("gym_none", std::string("requires: [scene.physics]\n") + kGymSquare).string());
    FAIL() << "a document without vehicles loaded";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("no vehicles"), std::string::npos) << e.what();
  }
  try {
    WorldGym gym(write_doc("gym_nothing", "windows:\n  - window: W\n").string());
    FAIL() << "a document without a world loaded";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("runs no world"), std::string::npos) << e.what();
  }
}

// ---------------------------------------------------------------------------------------------
// A generated world's ground under its vehicles: its collider is where the navigator's grid says
// the ground is, and a vehicle started on a slope starts on it, not partly inside it.

namespace {

// world_gym.ari's generated world: hills, and buildings along its streets.
const char *kGymLand = R"(
scene:
  physics: {}
  world: { source: land, cell: 2 }
  nodes:
    - node: land
      type: generated_world
      world: land
      seed: 5
      half: 150
      trees: 60
      rocks: 20
      buildings: 24
      body: {}
)";

} // namespace

TEST(AriadneSceneWorld, AGeneratedWorldsColliderIsUnderEveryFreeCell) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  cvc::app app;
  LoadResult r = load_string(app, kGymLand);
  ASSERT_TRUE(r.ok) << r.error;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  ASSERT_GT(w->generated_world("land")->building_count, 0);
  std::shared_ptr<const cvc::nav::world_grid> g = w->grid("land", 2.0, 0.0, &warnings);
  ASSERT_NE(g, nullptr);
  // Straight down at every free sample (the buildings' too are next to them): the ground, where
  // the grid has it.
  int free = 0, missed = 0, off = 0;
  for (int row = 0; row < g->rows; ++row)
    for (int c = 0; c < g->cols; ++c) {
      const std::size_t i = static_cast<std::size_t>(row) * g->cols + c;
      if (g->occupancy[i])
        continue;
      ++free;
      const double x = g->min_x + c * g->cell(), y = g->min_y + row * g->cell();
      const std::optional<cvc::physics::ray_hit> hit =
          w->world().raycast({x, y, 500.0}, {x, y, -500.0});
      if (!hit)
        ++missed;
      else if (std::fabs(hit->point.z - g->height[i]) > 0.1)
        ++off;
    }
  EXPECT_GT(free, g->rows * g->cols / 2);
  EXPECT_EQ(missed, 0);
  EXPECT_EQ(off, 0);
}

TEST(AriadneWorldGym, AVehicleStartedOnASlopeStaysOnTheGround) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const std::string path =
      write_doc("gym_land", std::string("requires: [scene.physics]\n") + kGymVehicles + kGymLand)
          .string();
  // Free places on the world's slopes (1 in 3 to 1 in 1), apart, each facing up its slope or across
  // it. A vehicle placed level at one sample of the ground starts with its uphill end in the
  // ground, and on the steeper ones its body too: it falls through the terrain from the first step
  // (world_gym.ari's generated world, episode seed 1).
  std::vector<std::array<double, 3>> spots; // x, y, heading
  {
    cvc::app app;
    LoadResult r = load_string(app, kGymLand);
    ASSERT_TRUE(r.ok) << r.error;
    std::vector<std::string> warnings;
    std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
    ASSERT_NE(w, nullptr);
    std::shared_ptr<const cvc::world::generated_world> gw = w->generated_world("land");
    std::shared_ptr<const cvc::nav::world_grid> g = w->grid("land", 2.0);
    ASSERT_NE(g, nullptr);
    for (double y = -120.0; y <= 120.0 && spots.size() < 12; y += 6.0)
      for (double x = -120.0; x <= 120.0 && spots.size() < 12; x += 6.0) {
        bool clear = true;
        for (double dy = -6.0; dy <= 6.0 && clear; dy += 2.0)
          for (double dx = -6.0; dx <= 6.0 && clear; dx += 2.0)
            clear = !g->occupied(x + dx, y + dy);
        bool apart = true;
        for (const auto &s : spots)
          apart = apart && std::hypot(s[0] - x, s[1] - y) > 25.0;
        if (!clear || !apart)
          continue;
        const double gx = (gw->height(x + 2.5, y) - gw->height(x - 2.5, y)) / 5.0,
                     gy = (gw->height(x, y + 2.5) - gw->height(x, y - 2.5)) / 5.0;
        const double slope = std::hypot(gx, gy);
        if (slope < 0.33 || slope > 1.0)
          continue;
        const double up = std::atan2(gy, gx);
        spots.push_back({x, y, spots.size() % 2 ? up + 0.5 * 3.14159265358979 : up});
      }
  }
  ASSERT_GE(spots.size(), 4u);
  gym_options o;
  for (const auto &s : spots) {
    entity_spec e;
    e.archetype = "humvee";
    e.controller = "none";
    e.placed = true;
    e.x = s[0];
    e.y = s[1];
    e.yaw = s[2];
    o.agents.push_back(e);
  }
  WorldGym gym(path, o);
  const gym_observation o0 = gym.reset(1);
  ASSERT_EQ(o0.n, spots.size());
  std::shared_ptr<const cvc::world::generated_world> land = gym.world().generated_world("land");
  // Each starts above the ground under it, tilted onto its slope.
  for (std::size_t i = 0; i < spots.size(); ++i) {
    EXPECT_GT(o0.z[i], land->height(o0.x[i], o0.y[i]) + 0.5)
        << "agent " << i << " starts in the ground at " << spots[i][0] << ", " << spots[i][1];
    EXPECT_NEAR(o0.yaw[i], std::remainder(spots[i][2], 2.0 * 3.14159265358979), 0.05);
  }
  const std::vector<double> none(spots.size(), kNaN); // each parks where it is
  gym_step st;
  for (int i = 0; i < 60; ++i) // 3 s
    st = gym.step(none, none);
  // And is on it 3 s later (the steepest slide a few metres down theirs, parked).
  for (std::size_t i = 0; i < spots.size(); ++i) {
    const double ground = land->height(st.observation.x[i], st.observation.y[i]);
    EXPECT_FALSE(st.observation.out[i])
        << "agent " << i << " at " << spots[i][0] << ", " << spots[i][1];
    EXPECT_GT(st.observation.z[i], ground) << "agent " << i << " fell into the ground";
    EXPECT_LT(st.observation.z[i], ground + 2.5) << "agent " << i;
  }
}

// A generated world's terrain has walls at its edge: a vehicle driven flat out at the edge stops
// against it, a contact with an obstacle, and stays in the world. Without them it drives off the
// terrain and out (world_gym.ari's generated world, episode seed 1: a vehicle slid down the
// slippery underwater slope at the west edge and off it).
TEST(AriadneWorldGym, AGeneratedWorldsEdgeHoldsAVehicleIn) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const std::string path = write_doc("gym_land_edge", std::string("requires: [scene.physics]\n") +
                                                          kGymVehicles + kGymLand)
                               .string();
  // Free places 12-30 m from each edge, apart, each facing its edge.
  std::vector<std::array<double, 3>> spots; // x, y, heading
  {
    cvc::app app;
    LoadResult r = load_string(app, kGymLand);
    ASSERT_TRUE(r.ok) << r.error;
    std::vector<std::string> warnings;
    std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
    ASSERT_NE(w, nullptr);
    std::shared_ptr<const cvc::nav::world_grid> g = w->grid("land", 2.0);
    ASSERT_NE(g, nullptr);
    const double pi = 3.14159265358979;
    const std::array<std::array<double, 3>, 4> edges = {
        {{-1, 0, pi}, {1, 0, 0}, {0, -1, -0.5 * pi}, {0, 1, 0.5 * pi}}};
    for (const auto &e : edges) {
      bool found = false;
      for (double in = 12.0; in <= 30.0 && !found; in += 2.0)
        for (double along = -100.0; along <= 100.0 && !found; along += 4.0) {
          const double x = e[0] != 0 ? e[0] * (150.0 - in) : along,
                       y = e[1] != 0 ? e[1] * (150.0 - in) : along;
          bool clear = true;
          for (double dy = -6.0; dy <= 6.0 && clear; dy += 2.0)
            for (double dx = -6.0; dx <= 6.0 && clear; dx += 2.0)
              clear = !g->occupied(x + dx, y + dy);
          if (clear) {
            spots.push_back({x, y, e[2]});
            found = true;
          }
        }
    }
  }
  ASSERT_GE(spots.size(), 2u);
  gym_options o;
  for (const auto &s : spots) {
    entity_spec e;
    e.archetype = "humvee";
    e.controller = "none";
    e.placed = true;
    e.x = s[0];
    e.y = s[1];
    e.yaw = s[2];
    o.agents.push_back(e);
  }
  WorldGym gym(path, o);
  gym.reset(1);
  const std::vector<double> straight(spots.size(), 0.0), flat_out(spots.size(), 3.0);
  std::vector<int> hit(spots.size(), 0);
  std::vector<double> reach(spots.size(), 0.0); // the farthest each got toward its edge
  gym_step st;
  for (int i = 0; i < 400; ++i) { // 20 s
    st = gym.step(straight, flat_out);
    for (std::size_t k = 0; k < spots.size(); ++k) {
      hit[k] += st.observation.hit_obstacle[k];
      reach[k] = std::max(reach[k],
                          std::max(std::abs(st.observation.x[k]), std::abs(st.observation.y[k])));
      ASSERT_FALSE(st.observation.out[k])
          << "agent " << k << " from " << spots[k][0] << ", " << spots[k][1]
          << " left the world at " << st.observation.x[k] << ", " << st.observation.y[k];
    }
    if (st.terminated || st.truncated)
      break;
  }
  // Some stall on a steep slope short of their edge; the rest drive into the wall and stop there.
  int stopped = 0;
  for (std::size_t k = 0; k < spots.size(); ++k) {
    EXPECT_LT(reach[k], 150.0) << "agent " << k;
    if (hit[k] > 0) {
      ++stopped;
      EXPECT_GT(reach[k], 145.0) << "agent " << k << " hit something short of its edge";
    }
  }
  EXPECT_GE(stopped, 1) << "no agent met a wall";
}

// A generated_world node's `edge:` picks what is at the world's edge: `shore` lines it with a beach
// and the sea and leaves out the walls, so the node's bodies are its colliders alone.
TEST(AriadneSceneWorld, AGeneratedWorldsEdgeCanBeAShore) {
  REQUIRE_YAML();
  std::string doc = kGymLand;
  const std::string at = "      body: {}\n";
  ASSERT_NE(doc.find(at), std::string::npos);
  doc.insert(doc.find(at), "      edge: shore\n");
  cvc::app app;
  LoadResult r = load_string(app, doc);
  ASSERT_TRUE(r.ok) << r.error;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  std::shared_ptr<const cvc::world::generated_world> gw = w->generated_world("land");
  ASSERT_NE(gw, nullptr);
  EXPECT_EQ(gw->params.edge, int(cvc::world::world_edge::shore));
  EXPECT_EQ(w->bodies_of("land").size(), collide_items(*gw));         // no walls
  EXPECT_LT(gw->height(-149.9, 0.0), gw->params.water_level_m - 5.0); // the sea at the edge
}

// A shore-edged world's beach takes the swell's swash all round, as the water node's coast builds
// it (scene_water_shore): terrain_lab's world and swell (0.8 m, 9 s, travelling toward 200 deg, so
// the east side is windward and the west the lee). Its surf zone shoals the swell, and the runup
// carried up the beach from the waterline reaches well over the first dry ground on every side,
// highest to windward. Before, the sea floor rose almost sheer to a 1 in 50 beach, the waterline's
// slope came out of half a cell's distance, and the lee had none: 0.18 m to windward, 0.02 in the
// lee, so the edge's beaches showed no swash.
TEST(AriadneSceneWorld, AShoreEdgedWorldsBeachTakesTheSwashAllRound) {
  cvc::app app;
  cvc::world::generated_world_params p; // terrain_lab's world, its ground alone
  p.trees = 0;
  p.rocks = 0;
  p.buildings = 0;
  p.city = "none";
  p.edge = int(cvc::world::world_edge::shore);
  const cvc::world::generated_world w = cvc::world::generate_world(app, p);
  ASSERT_NE(w.terrain, nullptr);
  SceneWaterSpec s;
  s.swell_height = 0.8;
  s.swell_period = 9.0;
  s.swell_dir = 200.0;
  const std::shared_ptr<const SceneWaterShore> sh = scene_water_shore(*w.terrain, s);
  ASSERT_NE(sh, nullptr);
  ASSERT_NE(sh->layer, nullptr);
  const cvc::ocean::shore_layer &L = *sh->layer;
  // Walking in from the middle of each side: the waves in the surf zone, and the runup and height
  // of the first dry ground.
  struct side {
    const char *name;
    double x, y, dx, dy;
  };
  const double h = p.half_m;
  for (const side &sd : {side{"east (windward)", h, 0, -1, 0}, side{"north", 0, h, 0, -1},
                         side{"west (lee)", -h, 0, 1, 0}, side{"south", 0, -h, 0, 1}}) {
    double wave = 0.0, runup = -1.0, ground = 0.0;
    for (double t = 0.0; t < 0.5 * h; t += 1.0) {
      const double x = sd.x + sd.dx * t, y = sd.y + sd.dy * t, z = w.height(x, y);
      if (z < p.water_level_m) {
        wave = std::max(wave, L.sample_field(L.amplitude, x, y));
        continue;
      }
      runup = L.sample_field(L.runup, x, y);
      ground = z - p.water_level_m;
      break;
    }
    std::printf("[shore edge] %s: surf zone waves to %.2f m, runup %.2f m over the first dry "
                "ground (%.2f m up)\n",
                sd.name, wave, runup, ground);
    EXPECT_GT(wave, 0.08) << sd.name << ": the swell reaches its surf zone";
    EXPECT_GT(runup, 0.2) << sd.name;
    EXPECT_GT(runup, ground + 0.15) << sd.name << ": the swash runs up over it";
    if (sd.dx < 0.0) // the east side, square to the swell
      EXPECT_GT(runup, 0.8) << sd.name;
  }
}

// The world's edge is a live setting (world.edge, the World panel's Edge), seeded from the node's
// `edge:`: an edit waits for Regenerate like the others, and the new world has that edge, its
// walls going with it.
TEST(AriadneSceneWorld, TheWorldsEdgeIsALiveSetting) {
  REQUIRE_YAML();
  cvc::app app;
  LoadResult r = load_string(app, kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  std::shared_ptr<const cvc::world::generated_world> first = w->generated_world("world");
  ASSERT_NE(first, nullptr);
  EXPECT_EQ(val(app, "world.edge"), "0"); // the node's default: walls
  const std::size_t items = collide_items(*first);
  EXPECT_EQ(w->bodies_of("world").size(), items + kEdgeWalls);

  cvc::state::instance(app)("world.edge").value("1"); // shore
  w->sync(&warnings);
  EXPECT_EQ(w->generated_world("world"), first);
  EXPECT_EQ(val(app, "world.pending"), "1");
  cvc::state::instance(app)("world.request").value("regenerate");
  w->sync(&warnings);
  std::shared_ptr<const cvc::world::generated_world> shore = w->generated_world("world");
  ASSERT_NE(shore, nullptr);
  EXPECT_NE(shore, first);
  EXPECT_EQ(shore->params.edge, int(cvc::world::world_edge::shore));
  EXPECT_EQ(shore->params.seed, first->params.seed);              // the same world but its edge
  EXPECT_EQ(w->bodies_of("world").size(), collide_items(*shore)); // no walls

  cvc::state::instance(app)("world.edge").value("0"); // back to walls
  cvc::state::instance(app)("world.request").value("regenerate");
  w->sync(&warnings);
  ASSERT_NE(w->generated_world("world"), nullptr);
  EXPECT_EQ(w->generated_world("world")->params.edge, int(cvc::world::world_edge::wall));
  EXPECT_EQ(w->bodies_of("world").size(), collide_items(*w->generated_world("world")) + kEdgeWalls);
}

// O20 (F6): the rain's friction is the scene's world's (WeatherFriction), set inside the physics
// step on the world clock's ticks. So a world without a renderer applies it, and it changes at the
// same clock tick whatever the frames: one run takes a frame per clock quantum (every step seen),
// another uneven 0.137 s frames, and wherever the second is looked at it has the first's friction.
// weather.friction 0 gives the surfaces their dry friction back at the next step.
TEST(AriadneSceneWeather, TheRainsFrictionIsSetInTheStepOnTheClocksTicks) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const cvc::world::surface_registry &surfaces = cvc::world::surface_registry::builtin();
  const cvc::world::surface_class &asphalt = surfaces[surfaces.by_name("asphalt")];
  const float dry = static_cast<float>(asphalt.mu);
  const float soaked = static_cast<float>(cvc::physics::wet_friction(asphalt, 1.0));
  ASSERT_LT(soaked, dry);
  // A full storm born over the terrain at t = 0; the weather runs 50 times the world's time, so its
  // rain soaks the ground (2 weather seconds) well inside the first half second.
  cvc::world::weather_event e;
  e.t = 0.0;
  e.x = 0.0;
  e.y = 0.0;
  e.radius = 400.0;
  e.peak = 1.0;
  e.life = 3000.0;
  const std::string events = cvc::world::format_weather_events({e});
  struct sample {
    std::uint64_t tick;
    float friction;
  };
  struct run_result {
    std::vector<sample> samples;
    double wetness = -1.0;
    std::string published;
    float off = 0.0f; // the friction a frame after weather.friction went to 0
  };
  const auto run = [&](double frame_dt, double seconds) {
    LoadResult r = fresh_load(kScene);
    EXPECT_TRUE(r.ok) << r.error;
    SceneNode wn;
    wn.id = "weather";
    wn.type = "weather";
    wn.props.kind = Value::Kind::Map;
    for (const auto &[k, v] :
         std::vector<std::pair<const char *, std::string>>{{"chance", "0"},
                                                           {"area", "100"},
                                                           {"soak", "2"},
                                                           {"dry", "600"},
                                                           {"time_scale", "50"},
                                                           {"events", events}}) {
      Value s;
      s.kind = Value::Kind::Scalar;
      s.scalar = v;
      wn.props.entries.emplace_back(k, s);
    }
    r.scene.nodes.push_back(wn);
    cvc::app app;
    std::vector<std::string> warnings;
    std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
    run_result out;
    if (!w || w->weathers().size() != 1) {
      ADD_FAILURE() << "no world, or not one weather runtime";
      return out;
    }
    const cvc::physics::material_id m =
        w->world().add_material({"asphalt", dry, 0.0f, asphalt.rolling_resistance});
    SceneClockDriver clock(app, resolved_clock(r.scene));
    while (app.world_clock().t() < seconds) {
      clock.drive(frame_dt);
      w->follow(app.world_clock());
      out.samples.push_back({app.world_clock().tick(), w->world().get_material(m).friction});
    }
    out.wetness = w->weathers()[0]->applied();
    out.published = val(app, "weather.wetness");
    cvc::state::instance(app)("weather.friction").value(0.0);
    clock.drive(frame_dt);
    w->follow(app.world_clock());
    out.off = w->world().get_material(m).friction;
    return out;
  };
  cvc::app probe;
  const double quantum = probe.world_clock().fixed_dt();
  const run_result fine = run(quantum, 3.0);
  const run_result coarse = run(0.137, 3.0);
  ASSERT_FALSE(fine.samples.empty());
  ASSERT_FALSE(coarse.samples.empty());

  // The rain lowered the friction, with no renderer, to the wet ground's at the wetness it applied
  // (the storm, steered on, has left the point and the ground has begun to dry), and said so.
  EXPECT_GT(fine.wetness, 0.5);
  EXPECT_LE(fine.wetness, 1.0);
  EXPECT_EQ(fine.samples.back().friction,
            static_cast<float>(cvc::physics::wet_friction(asphalt, fine.wetness)));
  EXPECT_LT(fine.samples.back().friction, dry);
  EXPECT_GE(fine.samples.back().friction, soaked);
  EXPECT_EQ(std::stod(fine.published), fine.wetness);
  EXPECT_EQ(coarse.wetness, fine.wetness);
  // It changed on the clock: on the first step of a half second (none before it), never between.
  std::uint64_t first = 0;
  for (const sample &s : fine.samples)
    if (s.friction != dry) {
      first = s.tick;
      break;
    }
  ASSERT_GT(first, 0u);
  const double t_first = static_cast<double>(first) * quantum;
  EXPECT_NEAR(std::fmod(t_first, WeatherFriction::kWetPeriod), 0.0, 0.05)
      << "the friction first changed at t = " << t_first << " s";
  // The coarse frames saw the same friction at every tick they were looked at.
  std::map<std::uint64_t, float> by_tick;
  for (const sample &s : fine.samples)
    by_tick[s.tick] = s.friction;
  int compared = 0;
  for (const sample &s : coarse.samples) {
    const auto it = by_tick.find(s.tick);
    if (it == by_tick.end())
      continue;
    ++compared;
    EXPECT_EQ(s.friction, it->second) << "at tick " << s.tick;
  }
  EXPECT_GT(compared, 10);
  // Off: dry again at the next step.
  EXPECT_EQ(fine.off, dry);
  EXPECT_EQ(coarse.off, dry);
}

// O20 (F4, F6's gusts): the storms' gust fronts are in the scene's wind. A light ball (1 kg, 1 m
// across) floats with gravity off, 10 m up, in a 6 m/s wind toward +x, with a weather node whose
// one authored storm (400 m across, at its peak) is centred at (cx, cy) at t = 0 (the ball starts
// at the origin) and runs at `rate` weather seconds a world second. The scene's wind steers it
// (scene_weather_steering): toward +x at the wind's speed at the deck's base (300 m with no sky).
namespace {

const char *kStormAir = R"(
scene:
  physics: { gravity: [0, 0, 0] }
  wind: { speed: 6, dir: 0, gustiness: 0 }
  nodes:
    - node: ball
      source: { sphere: { radius: 0.5 } }
      transform: { position: [0, 0, 10] }
      body: { mass: 1 }
)";

// The weather node with that storm (or none), added to R's scene.
void add_storm(LoadResult &r, double cx, double cy, double rate, bool storm = true) {
  std::string events;
  if (storm) {
    // Born 1500 weather seconds before t = 0 (mature then), where the steering has carried it to
    // (cx, cy) by t = 0.
    const double steer = 6.0 * cvc::algo::wind_profile(kWeatherDeckBase);
    cvc::world::weather_event e;
    e.t = 0.0;
    e.tau = -1500.0;
    e.x = cx - steer * 1500.0;
    e.y = cy;
    e.radius = 400.0;
    e.peak = 1.0;
    e.life = 3000.0;
    events = cvc::world::format_weather_events({e});
  }
  SceneNode wn;
  wn.id = "weather";
  wn.type = "weather";
  wn.props.kind = Value::Kind::Map;
  for (const auto &[k, v] :
       std::vector<std::pair<const char *, std::string>>{{"chance", "0"},
                                                         {"area", "100"},
                                                         {"time_scale", std::to_string(rate)},
                                                         {"events", events}}) {
    Value sv;
    sv.kind = Value::Kind::Scalar;
    sv.scalar = v;
    wn.props.entries.emplace_back(k, sv);
  }
  r.scene.nodes.push_back(wn);
}

LoadResult storm_scene(double cx, double cy, double rate, bool storm = true,
                       const char *doc = kStormAir) {
  LoadResult r = fresh_load(doc);
  EXPECT_TRUE(r.ok) << r.error;
  add_storm(r, cx, cy, rate, storm);
  return r;
}

struct storm_run {
  std::vector<std::pair<std::uint64_t, cvc::physics::body_state>> frames; // the ball at each frame
  std::vector<std::uint64_t> hashes;                                      // the world's, each frame
  cvc::physics::body_state end;
  std::string front; // wind.front at the end
  bool storm_flow = false;
  double offset = -1.0; // the storm air's clock offset (StormWindFlow::clock_offset)
  // At the end, the front at (-300, 0): the air read at the world's field time (what a body
  // outside the world passes, mujoco_robot::set_wind), the weathers at the clock's time (the storms
  // drawn), and the air read at the clock's time (the doubled offset a caller must not pass).
  double front_field = 0.0, front_clock = 0.0, front_doubled = 0.0;
  double field_gap = 0.0;      // the world's field time less the clock's time, at the end
  std::uint64_t keyframes = 0; // the water's sea keyframes, when the scene has a water node
};

// Each frame drives the clock, then the world follows it. The world anchors on the clock at its
// first follow: at t = 0, as a drawn scene's first frame (its clock driven 0 s), unless `late`.
// With `own_clock` the world follows a clock of its own, as a holon runs it (holon::attach_world,
// arisrv): the app's clock is never driven.
storm_run run_storm(const LoadResult &r, double frame_dt, double seconds, bool late = false,
                    const char *body = "ball", bool own_clock = false) {
  storm_run out;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  if (!w) {
    ADD_FAILURE() << "no world";
    return out;
  }
  SceneClockDriver clock(app, resolved_clock(r.scene));
  cvc::world_clock::config hc;
  hc.fixed_dt = app.world_clock().fixed_dt();
  hc.max_steps_per_advance = 60;
  cvc::world_clock holon_clock(hc);
  const cvc::world_clock &followed = own_clock ? holon_clock : app.world_clock();
  if (!late)
    w->follow(followed);
  while (followed.t() < seconds) {
    if (own_clock)
      holon_clock.advance(frame_dt);
    else
      clock.drive(frame_dt);
    w->follow(followed);
    out.frames.emplace_back(followed.tick(), w->world().state(w->body(body)));
    out.hashes.push_back(w->world().state_hash());
  }
  out.end = w->world().state(w->body(body));
  out.field_gap = w->world().field_time() - app.world_clock().t();
  if (w->wind_field().valid())
    if (const auto *storm =
            dynamic_cast<const StormWindFlow *>(w->world().get_field(w->wind_field()).wind.get())) {
      out.storm_flow = true;
      out.offset = storm->clock_offset();
      double fx, fy;
      storm->front(-300.0, 0.0, w->world().field_time(), fx, fy);
      out.front_field = fx;
      storm->front(-300.0, 0.0, app.world_clock().t(), fx, fy);
      out.front_doubled = fx;
      for (const cvc::world::weather &m : storm->weathers()) {
        m.gust_front(m.at(app.world_clock().t()), -300.0, 0.0, fx, fy);
        out.front_clock += fx;
      }
    }
  if (const WaterRuntime *water = w->water("water"))
    if (water->keyframes())
      out.keyframes = water->keyframes()->keyframe;
  cvc::state *f = cvc::state::instance(app).findDescendant("wind.front");
  out.front = f ? f->value() : std::string(); // never written: no front
  return out;
}

} // namespace

// A light body is pushed by a storm's gust front (F6: gusts push light bodies): ahead of the storm,
// at its front's edge, the 6 m/s wind is 18 m/s and the ball goes with it; beside the storm the
// front blows across the wind, so the ball is carried off to the side. With the storm out of reach,
// or no storm, the ball rides the 6 m/s wind alone. The world's air is a StormWindFlow then.
TEST(AriadneSceneWeather, AStormsGustFrontPushesALightBody) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const double s = 3.0;
  const storm_run ahead = run_storm(storm_scene(-600.0, 0.0, 1.0), 1.0 / 60.0, s);
  const storm_run beside = run_storm(storm_scene(0.0, -600.0, 1.0), 1.0 / 60.0, s);
  const storm_run away = run_storm(storm_scene(-9000.0, 0.0, 1.0), 1.0 / 60.0, s);
  const storm_run none = run_storm(storm_scene(0.0, 0.0, 1.0, false), 1.0 / 60.0, s);
  std::printf("[storm] a 1 kg ball in a 6 m/s wind, %.0f s on: ahead of a storm (%.2f, %.2f) m at "
              "(%.2f, %.2f) m/s; beside it (%.2f, %.2f) m at (%.2f, %.2f) m/s; out of reach "
              "(%.2f, %.2f) m; no storm (%.2f, %.2f) m\n",
              s, ahead.end.position.x, ahead.end.position.y, ahead.end.linear_velocity.x,
              ahead.end.linear_velocity.y, beside.end.position.x, beside.end.position.y,
              beside.end.linear_velocity.x, beside.end.linear_velocity.y, away.end.position.x,
              away.end.position.y, none.end.position.x, none.end.position.y);
  EXPECT_TRUE(ahead.storm_flow);
  EXPECT_TRUE(none.storm_flow); // a weather node: the air can carry its storms
  // Ahead: the air is 18 m/s along the wind; the ball nearly at it.
  EXPECT_GT(ahead.end.linear_velocity.x, 15.0);
  EXPECT_LT(ahead.end.linear_velocity.x, 18.5);
  EXPECT_NEAR(ahead.end.linear_velocity.y, 0.0, 0.05);
  // Beside: across the wind, out of the storm (+y): the wind there veers.
  EXPECT_GT(beside.end.linear_velocity.y, 4.0);
  EXPECT_GT(std::atan2(beside.end.linear_velocity.y, beside.end.linear_velocity.x), 0.6);
  // Out of reach, and with no storm, the 6 m/s wind alone, the same to the bit.
  EXPECT_LT(away.end.linear_velocity.x, 6.01);
  EXPECT_GT(away.end.linear_velocity.x, 5.0);
  EXPECT_EQ(away.end.position.x, none.end.position.x);
  EXPECT_EQ(away.end.position.y, none.end.position.y);
  EXPECT_GT(ahead.end.position.x, 2.0 * none.end.position.x);
  // The wind the water and the trees read is the front at the weather's centre (the ball's start):
  // published as wind.front, and none without a storm near.
  double fx = 0.0, fy = 0.0;
  ASSERT_EQ(std::sscanf(ahead.front.c_str(), "%lf %lf", &fx, &fy), 2) << ahead.front;
  EXPECT_GT(fx, 11.0);
  EXPECT_NEAR(fy, 0.0, 0.01);
  EXPECT_EQ(away.front, "");
  EXPECT_EQ(none.front, "");
}

// The gust front is in the physics step on the clock's time, not a frame's: with the storm walking
// at 146 m/s (a time-lapse of 15), its front sweeps up to the ball in a few seconds, and one run
// with a frame per clock quantum and one with uneven 0.137 s frames see the ball, and the whole
// world's state hash, the same at every tick both looked at.
TEST(AriadneSceneWeather, TheGustFrontIsInTheStepOnTheClocksTime) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const LoadResult r = storm_scene(-1200.0, 0.0, 15.0);
  cvc::app probe;
  const storm_run fine = run_storm(r, probe.world_clock().fixed_dt(), 6.0);
  const storm_run coarse = run_storm(r, 0.137, 6.0);
  ASSERT_FALSE(fine.frames.empty());
  ASSERT_FALSE(coarse.frames.empty());
  // The front reached the ball: the wind it rode rose from 6 m/s.
  double fastest = 0.0;
  for (const auto &[tick, b] : fine.frames)
    fastest = std::max(fastest, b.linear_velocity.x);
  std::printf("[storm] the ball's fastest as the front swept up: %.2f m/s; %zu and %zu frames\n",
              fastest, fine.frames.size(), coarse.frames.size());
  EXPECT_GT(fastest, 12.0);
  std::map<std::uint64_t, std::size_t> by_tick;
  for (std::size_t k = 0; k < fine.frames.size(); ++k)
    by_tick[fine.frames[k].first] = k;
  int compared = 0;
  for (std::size_t k = 0; k < coarse.frames.size(); ++k) {
    const auto it = by_tick.find(coarse.frames[k].first);
    if (it == by_tick.end())
      continue;
    ++compared;
    const cvc::physics::body_state &a = fine.frames[it->second].second;
    const cvc::physics::body_state &b = coarse.frames[k].second;
    EXPECT_EQ(a.position.x, b.position.x) << "at tick " << it->first;
    EXPECT_EQ(a.position.y, b.position.y) << "at tick " << it->first;
    EXPECT_EQ(a.linear_velocity.x, b.linear_velocity.x) << "at tick " << it->first;
    EXPECT_EQ(fine.hashes[it->second], coarse.hashes[k]) << "at tick " << it->first;
  }
  EXPECT_GT(compared, 10);
  // A world that anchored on the clock late (its first follow after a 0.137 s frame) reads the
  // storms at the clock's time all the same: its field time is the clock's from its first follow
  // (SceneWorld::follow, as world::follow; OW5l), so its air needs no offset.
  const storm_run late = run_storm(r, 0.137, 0.5, true);
  EXPECT_GT(late.frames.front().first, 0u) << "it anchored late";
  EXPECT_EQ(fine.offset, 0.0);
  EXPECT_EQ(late.offset, 0.0);
  EXPECT_NEAR(fine.field_gap, 0.0, 1e-9);
  EXPECT_NEAR(late.field_gap, 0.0, 1e-9) << "its field time is the clock's";
  // What a body outside the world reads (a MuJoCo robot: the air at the world's field time) is the
  // storms at the clock's time, and so is the air read at the clock's time.
  std::printf("[storm] a late world's front at (-300, 0): %.6f m/s read at its field time, %.6f at "
              "the clock's (the storms drawn), %.6f its air read at the clock's time\n",
              late.front_field, late.front_clock, late.front_doubled);
  EXPECT_GT(late.front_clock, 1.0);
  EXPECT_NEAR(late.front_field, late.front_clock, 1e-9 * std::fabs(late.front_clock));
  EXPECT_NEAR(late.front_doubled, late.front_clock, 1e-9 * std::fabs(late.front_clock));
}

// The water reads the storm's front through its sea's lag (E4, F4): its spec's wind is the scene's
// with the front at the weather's centre in it, while the gusts' pattern drifts with the wind as
// authored; the sea's lagged wind then builds toward it over sea_lag seconds. A scene without a
// weather node never writes wind.front, and its water reads the wind as authored.
TEST(AriadneSceneWeather, TheWaterReadsTheGustFrontThroughItsLag) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build"; // the scene's world, which writes the front
  cvc::app app;
  LoadResult r = storm_scene(-600.0, 0.0, 1.0);
  SceneNode water;
  water.id = "water";
  water.type = "water";
  water.props.kind = Value::Kind::Map;
  seed_scene_wind(app, r.scene, "");
  // Without the front: the wind as authored.
  const SceneWaterSpec calm = scene_water_spec(app, water, "");
  EXPECT_EQ(calm.wind_speed, 6.0);
  EXPECT_EQ(calm.wind_dir, 0.0);
  // The scene's world writes the front at the weather's centre (its area's: the origin).
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  const std::optional<SceneWind> now = scene_wind_now(app, "");
  ASSERT_TRUE(now.has_value());
  std::printf("[storm] wind.front '%s': the wind %.2f m/s toward %.2f deg, as authored %.2f m/s\n",
              val(app, "wind.front").c_str(), now->mean_speed(), now->mean_dir(), now->speed);
  EXPECT_GT(now->mean_speed(), 17.0); // 6 + the front's 12
  EXPECT_NEAR(now->mean_dir(), 0.0, 0.1);
  EXPECT_EQ(now->speed, 6.0);
  EXPECT_EQ(scene_wind_set(app, "")->front_x, 0.0); // the steering's and the clouds': as authored
  const SceneWaterSpec stormy = scene_water_spec(app, water, "");
  EXPECT_EQ(stormy.wind_speed, now->mean_speed());
  EXPECT_EQ(stormy.gust_speed, 6.0);
  EXPECT_EQ(stormy.gust_dir, 0.0);
  // The sea builds toward it over its lag (20 s): under half way after 6 s, most of the way by 60.
  SceneWaterSeaClock sea;
  SceneWaterSpec lagged = stormy; // its default lag (20 s) and crossfade (4 s)
  lagged.lee = false;
  lagged.wind_speed = 6.0;
  sea.advance(0.0, lagged, nullptr);
  lagged.wind_speed = stormy.wind_speed;
  double at6 = 0.0, build_ms = 0.0, most_ms = 0.0;
  const std::uint64_t first = sea.sea()->keyframe;
  for (int k = 1; k <= 120; ++k) {
    const std::uint64_t had = sea.sea()->keyframe;
    sea.advance(0.5 * k, lagged, nullptr);
    if (sea.sea()->keyframe != had) { // what the front costs the sea: a keyframe's h0
      build_ms += sea.sea()->build_ms;
      most_ms = std::max(most_ms, sea.sea()->build_ms);
    }
    if (k == 12)
      at6 = sea.sea()->to.speed_mps;
  }
  std::printf("[storm] the sea's wind: %.2f m/s at 6 s, %.2f m/s at 60 s; %llu keyframes, %.0f ms "
              "in all, %.0f ms at most\n",
              at6, sea.sea()->to.speed_mps,
              static_cast<unsigned long long>(sea.sea()->keyframe - first), build_ms, most_ms);
  EXPECT_GT(at6, 6.5);
  EXPECT_LT(at6, 0.5 * (6.0 + stormy.wind_speed));
  EXPECT_GT(sea.sea()->to.speed_mps, 0.85 * stormy.wind_speed);
  // No weather node: no wind.front, and the water reads the wind as authored.
  cvc::app plain;
  LoadResult pr = fresh_load(kStormAir);
  ASSERT_TRUE(pr.ok) << pr.error;
  std::unique_ptr<SceneWorld> pw = SceneWorld::from_scene(plain, pr.scene, "", "", &warnings);
  ASSERT_NE(pw, nullptr);
  pw->sync(&warnings);
  EXPECT_EQ(cvc::state::instance(plain).findDescendant("wind.front"), nullptr);
  EXPECT_EQ(scene_water_spec(plain, water, "").wind_speed, 6.0);
  ASSERT_TRUE(pw->wind_field().valid());
  EXPECT_EQ(dynamic_cast<const StormWindFlow *>(pw->world().get_field(pw->wind_field()).wind.get()),
            nullptr);
}

// What the storms cost the physics a step: the weather once (its cells at the step's time, cached),
// then O(cells) a body. Timed against the plain wind on 100 bodies, with 32 events in the weather
// (as WorldWeather.AFrameIsCheap times a frame), and where no front reaches the storm wind is the
// plain wind's velocity bit for bit.
TEST(AriadneSceneWeather, TheStormWindIsCheap) {
  cvc::world::weather_params p;
  p.chance = 0.0;
  cvc::world::weather model(p);
  std::vector<cvc::world::weather_event> ev;
  for (int k = 0; k < 32; ++k) {
    cvc::world::weather_event e;
    e.t = 30.0 * k;
    if (k % 4 == 0) {
      e.x = -600.0 + 10.0 * k;
      e.y = 0.0;
      e.radius = 400.0;
      e.peak = 1.0;
      e.life = 3000.0;
    } else {
      e.type = cvc::world::weather_event::kind::steer;
      e.speed = 3.0;
      e.az = 90.0 + k;
    }
    ev.push_back(e);
  }
  model.set_events(ev);
  const cvc::algo::wind_state w{6.0, 0.3, 0.25};
  const StormWindFlow storm(w, 0.0, {model});
  const cvc::physics::wind_flow plain(w, 0.0);
  const int bodies = 100, steps = 2000;
  const auto time = [&](const cvc::physics::flow_velocity &f) {
    double sum = 0.0;
    const auto t0 = std::chrono::steady_clock::now();
    for (int s = 0; s < steps; ++s) {
      const double t = 600.0 + s / 120.0;
      for (int b = 0; b < bodies; ++b)
        sum += f.reference({-500.0 + 10.0 * b, 3.0 * b, 2.0}, t).x;
    }
    const double us =
        std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
    EXPECT_TRUE(std::isfinite(sum));
    return us / steps;
  };
  const double us_plain = time(plain), us_storm = time(storm);
  std::printf("[storm] a step's wind on %d bodies: %.1f us plain, %.1f us with the storms (%zu "
              "cells live)\n",
              bodies, us_plain, us_storm, model.at(600.0).cells.size());
  EXPECT_LT(us_storm, 2000.0); // loose: a slow, shared machine
  // Far from every front: the plain wind's velocity to the bit.
  for (double t : {0.0, 600.0, 1234.5}) {
    const cvc::physics::vec3 p0{9.0e4, -7.0e4, 12.0};
    const cvc::physics::vec3 a = storm.velocity(p0, t), b = plain.velocity(p0, t);
    EXPECT_EQ(a.x, b.x);
    EXPECT_EQ(a.y, b.y);
    EXPECT_EQ(a.z, b.z);
  }
  // The digest names the weather: another event, another digest.
  std::vector<cvc::world::weather_event> more = ev;
  more.push_back(ev.front());
  more.back().t = 2000.0;
  cvc::world::weather other = model;
  other.set_events(more);
  EXPECT_NE(StormWindFlow(w, 0.0, {other}).digest(), storm.digest());
  EXPECT_EQ(StormWindFlow(w, 0.0, {model}).digest(), storm.digest());
  EXPECT_NE(storm.digest(), plain.digest());
}

// A crate floating on a lake (1 x 1 x 0.5 m at half the water's density) in a 6 m/s wind, with the
// storm of storm_scene time-lapsed by 15 so its front reaches the lake's centre in a few seconds.
const char *kStormLake = R"(
scene:
  physics: {}
  wind: { speed: 6, dir: 0, gustiness: 0 }
  nodes:
    - node: terrain
      source:
        heightfield:
          size: 400
          resolution: 81
          layers:
            - { kind: dome, amplitude: -30, radius: 150 }
      body: static
    - node: water
      type: water
      ground: terrain
      level: 0
      wave_amp: 0.3
      body: {}
    - node: ball
      source: { box: { size: [1, 1, 0.5] } }
      transform: { position: [0, 0, 0] }
      body: { density: 500 }
)";

// A 10 kg crate, 1 m a side (friction 0.3: 29 N), on a floor in a 6 m/s wind (9 N on it), so
// it comes to rest and sleeps; a storm's front reaches it 10 s in (18 m/s there: 84 N).
const char *kStormFloor = R"(
scene:
  physics: { materials: { slick: { friction: 0.3 } } }
  wind: { speed: 6, dir: 0, gustiness: 0 }
  nodes:
    - node: floor
      source: { box: { size: [600, 600, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
    - node: ball
      source: { box: { size: [1, 1, 1] } }
      transform: { position: [0, 0, 0.5] }
      body: { mass: 10, material: slick }
)";

// In a scene with water, weather and wind, a passing front moves the water's wind on its own, and
// the physics sea's keyframes, and the field the bodies float in, are timed on the clock: the sea
// steps once a clock period and each keyframe's field goes in at a step the clock names. So a run
// with a frame per clock quantum and one with 0.137 s frames float the crate alike, and the whole
// world's state hash agrees, at every tick both looked at, across the front's arrival.
TEST(AriadneSceneWeather, TheFrontsSeaFloatsBodiesAlikeAtEveryFrameRate) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const LoadResult r = storm_scene(-1200.0, 0.0, 15.0, true, kStormLake);
  cvc::app probe;
  const storm_run fine = run_storm(r, probe.world_clock().fixed_dt(), 9.0);
  const storm_run coarse = run_storm(r, 0.137, 9.0);
  ASSERT_FALSE(fine.frames.empty());
  ASSERT_FALSE(coarse.frames.empty());
  std::printf("[storm] the lake: %zu sea keyframes (%zu at 0.137 s frames); the crate ends at "
              "(%.3f, %.3f, %.3f); %zu and %zu frames\n",
              fine.keyframes, coarse.keyframes, fine.end.position.x, fine.end.position.y,
              fine.end.position.z, fine.frames.size(), coarse.frames.size());
  EXPECT_GE(fine.keyframes, 2u) << "the front grew the sea";
  EXPECT_EQ(fine.keyframes, coarse.keyframes);
  std::map<std::uint64_t, std::size_t> by_tick;
  for (std::size_t k = 0; k < fine.frames.size(); ++k)
    by_tick[fine.frames[k].first] = k;
  int compared = 0, differ = 0;
  for (std::size_t k = 0; k < coarse.frames.size(); ++k) {
    const auto it = by_tick.find(coarse.frames[k].first);
    if (it == by_tick.end())
      continue;
    ++compared;
    const cvc::physics::body_state &a = fine.frames[it->second].second;
    const cvc::physics::body_state &b = coarse.frames[k].second;
    if (a.position.x != b.position.x || a.position.z != b.position.z ||
        a.linear_velocity.z != b.linear_velocity.z || fine.hashes[it->second] != coarse.hashes[k])
      ++differ;
  }
  EXPECT_GT(compared, 30);
  EXPECT_EQ(differ, 0) << "of " << compared << " ticks both looked at";
}

// The same on the clock a holon runs the world on (OW5q): the relay's holon steps its document's
// world on its own clock (holon::attach_world), and the app's clock is not driven. The sea's
// keyframes, the storms' front and the gust are timed on the clock the world follows, so the
// front grows the relay's sea as it grows a drawn scene's, and the crate floats alike to the bit.
TEST(AriadneSceneWeather, TheFrontsSeaGrowsOnTheClockAHolonRunsTheWorldOn) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const LoadResult r = storm_scene(-1200.0, 0.0, 15.0, true, kStormLake);
  cvc::app probe;
  const double dt = probe.world_clock().fixed_dt();
  const storm_run app_clock = run_storm(r, dt, 9.0);
  const storm_run holons = run_storm(r, dt, 9.0, false, "ball", true);
  std::printf("[storm] the lake on the holon's clock: %zu sea keyframes (%zu on the app's); the "
              "front %s (%s)\n",
              holons.keyframes, app_clock.keyframes, holons.front.c_str(), app_clock.front.c_str());
  EXPECT_GE(holons.keyframes, 2u) << "the front grew the sea";
  EXPECT_EQ(holons.keyframes, app_clock.keyframes);
  EXPECT_EQ(holons.front, app_clock.front) << "wind.front, timed on the world's clock";
  ASSERT_EQ(holons.frames.size(), app_clock.frames.size());
  int differ = 0;
  for (std::size_t k = 0; k < holons.frames.size(); ++k)
    if (holons.frames[k].first != app_clock.frames[k].first ||
        holons.hashes[k] != app_clock.hashes[k])
      ++differ;
  EXPECT_EQ(differ, 0) << "of " << holons.frames.size() << " frames";
}

// A body asleep where a front arrives is woken, so the front pushes it (F6): the crate rests and
// sleeps in the 6 m/s wind, then the storm's front (time-lapsed by 15) reaches it.
TEST(AriadneSceneWeather, AFrontWakesASleepingBody) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const LoadResult r = storm_scene(-2400.0, 0.0, 15.0, true, kStormFloor);
  const storm_run run = run_storm(r, 1.0 / 60.0, 14.0);
  ASSERT_FALSE(run.frames.empty());
  // Where it rested, asleep, before the front came (by 9 s).
  cvc::app probe;
  const double dt = probe.world_clock().fixed_dt();
  double rest_x = 0.0;
  bool asleep = false;
  for (const auto &[tick, b] : run.frames)
    if (static_cast<double>(tick) * dt < 9.0) {
      rest_x = b.position.x;
      asleep = !b.active;
    }
  std::printf("[storm] a 10 kg crate: asleep at 9 s %s, at x %.3f; after the front, x %.3f\n",
              asleep ? "yes" : "no", rest_x, run.end.position.x);
  EXPECT_TRUE(asleep) << "the crate came to rest and slept in the 6 m/s wind";
  EXPECT_GT(run.end.position.x - rest_x, 0.5) << "the front woke it and pushed it downwind";
}

namespace {

// storm_scene's lake with a short crossfade (sea_fade 0.2 s, under the clock's 0.5 s period) and a
// short lag (sea_lag 1 s), so the front's wind would keyframe the sea in periods running.
const char *kStormLakeShortFade = R"(
scene:
  physics: {}
  wind: { speed: 6, dir: 0, gustiness: 0 }
  nodes:
    - node: terrain
      source:
        heightfield:
          size: 400
          resolution: 81
          layers:
            - { kind: dome, amplitude: -30, radius: 150 }
      body: static
    - node: water
      type: water
      ground: terrain
      level: 0
      wave_amp: 0.3
      sea_fade: 0.2
      sea_lag: 1
      body: {}
    - node: ball
      source: { box: { size: [1, 1, 0.5] } }
      transform: { position: [0, 0, 0] }
      body: { density: 500 }
)";

// The renderer's order: the world built from the bodies a host holds (SceneWorld::build), the
// water's runtime its own, ticked after the world follows each frame (cvcGL's water node ticks it
// after tick_scene's follow), against from_scene's, ticked in the world's sync before the steps.
storm_run run_drawn_order(const LoadResult &r, double frame_dt, double seconds) {
  storm_run out;
  cvc::app app;
  std::vector<std::string> warnings;
  seed_scene_wind(app, r.scene, "");
  std::map<const SceneNode *, std::array<double, 16>> matrices;
  scene_world_matrices(r.scene, matrices);
  std::vector<SceneBodyInput> inputs;
  std::map<std::string, std::shared_ptr<const cvc::height_field>> fields;
  std::unique_ptr<WaterRuntime> water;
  for (const SceneNode &n : r.scene.nodes) {
    if (!n.body.present)
      continue;
    SceneBodyInput in;
    in.spec = &n;
    in.world = matrices[&n];
    if (n.type == "water") {
      std::shared_ptr<const cvc::height_field> hf = fields.at(n.props.str("ground"));
      water = std::make_unique<WaterRuntime>(app, n, "", [hf] { return hf; });
      in.colliders = water->colliders();
    } else {
      cvc::geometry g;
      std::shared_ptr<const cvc::height_field> field;
      if (!read_scene_node_geometry(app, n, g, field, &warnings)) {
        ADD_FAILURE() << "no geometry for " << n.id;
        return out;
      }
      in.geometry = std::make_shared<const cvc::geometry>(std::move(g));
      if (field)
        fields[n.id] = field;
    }
    inputs.push_back(std::move(in));
  }
  std::unique_ptr<SceneWorld> w =
      SceneWorld::build(app, r.scene.physics, inputs, fields, "physics", &warnings);
  if (!w || !water) {
    ADD_FAILURE() << "no world or no water";
    return out;
  }
  w->bind_wind(r.scene, "");
  w->bind_weather(r.scene, "");
  SceneClockDriver clock(app, resolved_clock(r.scene));
  w->follow(app.world_clock());
  water->tick();
  while (app.world_clock().t() < seconds) {
    clock.drive(frame_dt);
    w->follow(app.world_clock());
    water->tick(); // after the steps, as a renderer's water node does
    out.frames.emplace_back(app.world_clock().tick(), w->world().state(w->body("ball")));
    out.hashes.push_back(w->world().state_hash());
  }
  out.end = w->world().state(w->body("ball"));
  if (water->keyframes())
    out.keyframes = water->keyframes()->keyframe;
  return out;
}

// How many of the ticks both runs looked at have a different body (position, vertical velocity).
int differing(const storm_run &a, const storm_run &b, int *compared) {
  std::map<std::uint64_t, std::size_t> by_tick;
  for (std::size_t k = 0; k < a.frames.size(); ++k)
    by_tick[a.frames[k].first] = k;
  int differ = 0;
  *compared = 0;
  for (std::size_t k = 0; k < b.frames.size(); ++k) {
    const auto it = by_tick.find(b.frames[k].first);
    if (it == by_tick.end())
      continue;
    ++*compared;
    const cvc::physics::body_state &x = a.frames[it->second].second, &y = b.frames[k].second;
    if (x.position.x != y.position.x || x.position.z != y.position.z ||
        x.linear_velocity.z != y.linear_velocity.z)
      ++differ;
  }
  return differ;
}

} // namespace

// A short crossfade (0.2 s) would let the sea keyframe in two periods running. The world's own
// water runtime ticks before the steps and a renderer's after them, so one would replace a
// keyframe's field before its step and the other put it in first. While the scene has storms the
// crossfade is at least two periods, so the renderer's order and the headless world float the
// crate alike, and their state hashes agree.
TEST(AriadneSceneWeather, ARendersSeaAndAHeadlessOneFloatAlikeWithAShortCrossfade) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const LoadResult r = storm_scene(-1200.0, 0.0, 15.0, true, kStormLakeShortFade);
  // Frames of 0.137 s (8 clock quanta, as the clock caps a frame), so a frame passes a period's
  // start with steps to spare past it: where the two orders part.
  const storm_run headless = run_storm(r, 0.137, 9.0);
  const storm_run drawn = run_drawn_order(r, 0.137, 9.0);
  int compared = 0;
  const int differ = differing(headless, drawn, &compared);
  int hashes_differ = 0;
  for (std::size_t k = 0; k < headless.frames.size() && k < drawn.frames.size(); ++k)
    if (headless.frames[k].first == drawn.frames[k].first && headless.hashes[k] != drawn.hashes[k])
      ++hashes_differ;
  std::printf("[storm] a 0.2 s crossfade: %llu sea keyframes headless, %llu in a renderer's order; "
              "the crate differs at %d of %d ticks, the state hash at %d\n",
              static_cast<unsigned long long>(headless.keyframes),
              static_cast<unsigned long long>(drawn.keyframes), differ, compared, hashes_differ);
  EXPECT_GE(headless.keyframes, 3u);
  EXPECT_EQ(headless.keyframes, drawn.keyframes);
  EXPECT_GT(compared, 100);
  EXPECT_EQ(differ, 0);
  EXPECT_EQ(hashes_differ, 0);
}

// F4: a front passing over the lake keyframes its sea, and each keyframe's h0 and fetch maps (100
// to 250 ms of work) are built off the frame: a sliced job on the app's scheduler, run here on its
// background pool while the frames go on at 60 a second (each frame's wall time padded to 1/60 s,
// the scheduler pumped once a frame, as a live host does). The keyframe goes in at the tick it
// went in at when it was built in the frame (`sea_threading: frame`), so the two runs float the
// crate alike and agree on the world's state hash at every frame; and the time the frame's thread
// spent building keyframes is gone. The frames' wall times are printed (the measurement; this
// machine is shared, so they are not asserted on).
TEST(AriadneSceneWeather, TheSeasKeyframesAreBuiltOffTheFrameAndGoInAtTheSameTick) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  std::string inFrame = kStormLake;
  const std::string at = "      wave_amp: 0.3\n";
  ASSERT_NE(inFrame.find(at), std::string::npos);
  inFrame.insert(inFrame.find(at) + at.size(), "      sea_threading: frame\n");
  struct paced {
    std::vector<std::uint64_t> ticks, hashes;
    std::vector<double> ms;         // each frame's follow(), wall time
    int built_off = 0, settled = 0; // keyframes adopted done before their tick; made at it
    // The keyframes' build, and its part on the frame's thread.
    double build_ms = 0.0, frame_ms = 0.0;
    std::uint64_t keyframes = 0;
    cvc::physics::body_state end;
  };
  const auto run = [](const LoadResult &r) {
    paced out;
    cvc::app app;
    std::vector<std::string> warnings;
    std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
    if (!w || !w->water("water")) {
      ADD_FAILURE() << "no world or no water";
      return out;
    }
    const WaterRuntime &water = *w->water("water");
    SceneClockDriver clock(app, resolved_clock(r.scene));
    w->follow(app.world_clock());
    std::shared_ptr<const SceneWaterSea> sea = water.keyframes(); // the first, built at once
    const double frame = 1.0 / 60.0;
    auto next = std::chrono::steady_clock::now();
    while (app.world_clock().t() < 9.0) {
      next += std::chrono::duration_cast<std::chrono::steady_clock::duration>(
          std::chrono::duration<double>(frame));
      std::this_thread::sleep_until(next);
      cvc::pump_exec_frame(app.exec_scheduler());
      const std::shared_ptr<cvc::sliced_job> job = water.sea_job();
      const std::uint64_t due = water.sea_job_tick();
      clock.drive(frame);
      const auto t0 = std::chrono::steady_clock::now();
      w->follow(app.world_clock());
      out.ms.push_back(
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
      if (job && water.sea_job() != job) // it went in at this sync: done already, or made now
        ++(app.world_clock().tick() < due ? out.built_off : out.settled);
      if (water.keyframes() != sea) {
        sea = water.keyframes();
        out.build_ms += sea->build_ms;
        out.frame_ms += sea->frame_ms;
      }
      out.ticks.push_back(app.world_clock().tick());
      out.hashes.push_back(w->world().state_hash());
    }
    out.end = w->world().state(w->body("ball"));
    if (water.keyframes())
      out.keyframes = water.keyframes()->keyframe;
    return out;
  };
  const paced off = run(storm_scene(-1200.0, 0.0, 15.0, true, kStormLake));
  const paced in = run(storm_scene(-1200.0, 0.0, 15.0, true, inFrame.c_str()));
  ASSERT_EQ(off.ticks, in.ticks);
  int differ = 0;
  for (std::size_t k = 0; k < off.hashes.size(); ++k)
    differ += off.hashes[k] != in.hashes[k];
  const auto frames = [](const paced &p, int *over, double *median) {
    std::vector<double> v(p.ms.begin() + (p.ms.empty() ? 0 : 1), p.ms.end());
    *over = 0;
    for (double m : v)
      *over += m > 50.0;
    std::sort(v.begin(), v.end());
    *median = v.empty() ? 0.0 : v[v.size() / 2];
    return v.empty() ? 0.0 : v.back();
  };
  int overOff = 0, overIn = 0;
  double medOff = 0.0, medIn = 0.0;
  const double mostOff = frames(off, &overOff, &medOff), mostIn = frames(in, &overIn, &medIn);
  if (std::getenv("CVC_STORM_FRAMES"))
    for (std::size_t k = 0; k < off.ms.size(); ++k)
      if (off.ms[k] > 20.0 || in.ms[k] > 20.0)
        std::printf("  tick %llu: off %.1f ms, in %.1f ms\n",
                    static_cast<unsigned long long>(off.ticks[k]), off.ms[k], in.ms[k]);
  std::printf("[storm] the lake's sea at 60 frames a second, %llu keyframes after the first: built "
              "off the frame, %.0f ms of building, %.1f ms of it on the frame's thread (%d done "
              "before their tick, %d made at it), the frames' median %.1f ms and slowest %.1f ms "
              "(%d over 50 ms); built in the frame, %.0f ms, %.1f ms on the frame's thread, the "
              "frames' median %.1f ms and slowest %.1f ms (%d over 50 ms); the crate at (%.3f, "
              "%.3f, %.3f), %d of %zu frames' state hashes differ\n",
              static_cast<unsigned long long>(off.keyframes - 1), off.build_ms, off.frame_ms,
              off.built_off, off.settled, medOff, mostOff, overOff, in.build_ms, in.frame_ms, medIn,
              mostIn, overIn, off.end.position.x, off.end.position.y, off.end.position.z, differ,
              off.hashes.size());
  EXPECT_GE(in.keyframes, 2u) << "the front grew the sea";
  EXPECT_EQ(off.keyframes, in.keyframes);
  EXPECT_EQ(differ, 0);
  EXPECT_EQ(off.end.position.x, in.end.position.x);
  EXPECT_EQ(off.end.position.z, in.end.position.z);
  EXPECT_EQ(off.built_off + off.settled, static_cast<int>(off.keyframes) - 1)
      << "every keyframe after the first was built off the frame";
  EXPECT_GE(off.built_off, 1) << "the pool built one before its tick came";
  EXPECT_GT(in.frame_ms, 0.0);
  EXPECT_DOUBLE_EQ(in.frame_ms, in.build_ms) << "in the frame: all on the frame's thread";
  // Off the frame: only what a keyframe made at its tick finished there (none built before it).
  if (off.settled == 0)
    EXPECT_EQ(off.frame_ms, 0.0);
  EXPECT_LT(off.frame_ms, 0.5 * in.frame_ms);
}

// F4: the fronts where each thing is. A storm walks in from the west, time-lapsed by 15, over a
// 2 km world with a lake: its gust front reaches the world's west end first, there raising the
// waves the bodies float on (the physics sea's ripples, through the fronts the water reads) and
// pushing a light body (the air, read at each body), and the east end some 12 s later, as the
// storm walks the 1800 m between them. Before, the water read the front at the weather's centre
// only, so both ends' waves rose together.
const char *kStormWideLake = R"(
scene:
  physics: { gravity: [0, 0, 0] }
  wind: { speed: 6, dir: 0, gustiness: 0 }
  nodes:
    - node: terrain
      source:
        heightfield:
          size: 2000
          resolution: 101
          layers:
            - { kind: dome, amplitude: -30, radius: 1100 }
      body: static
    - node: water
      type: water
      ground: terrain
      level: 0
      wave_amp: 0.3
      body: {}
    - node: west
      source: { sphere: { radius: 0.5 } }
      transform: { position: [-900, 0, 40] }
      body: { mass: 1 }
    - node: east
      source: { sphere: { radius: 0.5 } }
      transform: { position: [900, 0, 40] }
      body: { mass: 1 }
)";

TEST(AriadneSceneWeather, AFrontAtOneEndOfTheWorldReachesTheWavesAndBodiesThereFirst) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const LoadResult r = storm_scene(-2400.0, 0.0, 15.0, true, kStormWideLake);
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_TRUE(w && w->water("water"));
  const WaterRuntime &water = *w->water("water");
  SceneClockDriver clock(app, resolved_clock(r.scene));
  w->follow(app.world_clock());
  // When each end's waves first rise a fifth over the wind the sea grows toward (the ripples'
  // ratio), and when each end's ball first goes faster than 9 m/s (the plain wind carries it at
  // up to 6).
  double waves[2] = {-1.0, -1.0}, bodies[2] = {-1.0, -1.0};
  double ratioAtFirst[2] = {0.0, 0.0}; // both ends' ratios when the west's waves first rose
  const double xs[2] = {-900.0, 900.0};
  const char *names[2] = {"west", "east"};
  while (app.world_clock().t() < 24.0) {
    clock.drive(0.137);
    w->follow(app.world_clock());
    const double t = app.world_clock().t();
    const std::shared_ptr<const cvc::ocean::sea_surface> sea = water.sea();
    ASSERT_TRUE(sea && sea->forcing() && sea->forcing()->fronts) << "the sea reads the fronts";
    const std::shared_ptr<const cvc::ocean::sea_fronts> fr =
        sea->forcing()->fronts->at(w->world().field_time());
    for (int e = 0; e < 2; ++e) {
      const double ratio =
          fr ? cvc::algo::front_wind_ratio(fr->cells, fr->ux, fr->uy, fr->ref, xs[e], 0.0) : 1.0;
      if (waves[e] < 0.0 && ratio > 1.2) {
        waves[e] = t;
        if (e == 0)
          for (int k = 0; k < 2; ++k)
            ratioAtFirst[k] =
                fr ? cvc::algo::front_wind_ratio(fr->cells, fr->ux, fr->uy, fr->ref, xs[k], 0.0)
                   : 1.0;
      }
      const cvc::physics::body_state b = w->world().state(w->body(names[e]));
      if (bodies[e] < 0.0 && b.linear_velocity.x > 9.0)
        bodies[e] = t;
    }
  }
  std::printf("[storm] a front walking east over a 2 km world: the waves rise at the west end at "
              "%.2f s (ratio %.2f there, %.2f at the east end), at the east end at %.2f s; a light "
              "body passes 9 m/s at the west end at %.2f s, at the east end at %.2f s\n",
              waves[0], ratioAtFirst[0], ratioAtFirst[1], waves[1], bodies[0], bodies[1]);
  ASSERT_GT(waves[0], 0.0) << "the front reached the west end's waves";
  ASSERT_GT(waves[1], 0.0) << "and then the east end's";
  EXPECT_GT(waves[1] - waves[0], 8.0) << "1800 m at the storm's 146 m/s";
  EXPECT_EQ(ratioAtFirst[1], 1.0) << "the east end's waves untouched while the west's rose";
  ASSERT_GT(bodies[0], 0.0);
  ASSERT_GT(bodies[1], 0.0);
  EXPECT_GT(bodies[1] - bodies[0], 8.0);
  // The waves and the bodies feel the same front: they rise within a few seconds of each other.
  EXPECT_LT(std::fabs(bodies[0] - waves[0]), 4.0);
}

// The storm wind's peak is a live key, weather.gust_front (the Weather panel's Storm wind). A
// change reaches the physics at the start of the clock's next period after the scene's world reads
// it: so a run with a frame per clock quantum and one with 0.137 s frames switch at the same step
// and agree on the ball and the whole world's state hash at every tick both looked at; and 0 turns
// the fronts off, the air where a front blew the plain wind again.
TEST(AriadneSceneWeather, TheStormWindsPeakIsALiveKeySwitchedOnTheClock) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const LoadResult r = storm_scene(-600.0, 0.0, 1.0);
  cvc::app probe;
  const double q = probe.world_clock().fixed_dt();
  struct gust_run {
    storm_run run;
    std::vector<double> gust; // the weather's applied peak at each frame
    std::uint64_t read_tick = 0;
    bool storm_air_end = true;
    cvc::physics::vec3 air_end, plain_end;
  };
  const auto run = [&](double frame_dt, double to) {
    gust_run out;
    cvc::app app;
    std::vector<std::string> warnings;
    std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
    if (!w || w->weathers().size() != 1) {
      ADD_FAILURE() << "no world, or not one weather";
      return out;
    }
    EXPECT_EQ(val(app, "weather.gust_front"), "12"); // seeded from the prop's default
    SceneClockDriver clock(app, resolved_clock(r.scene));
    w->follow(app.world_clock());
    bool set = false;
    while (app.world_clock().t() < 4.0) {
      clock.drive(frame_dt);
      if (set && out.read_tick == 0)
        out.read_tick = app.world_clock().tick(); // the sync about to read it
      w->follow(app.world_clock());
      out.run.frames.emplace_back(app.world_clock().tick(), w->world().state(w->body("ball")));
      out.run.hashes.push_back(w->world().state_hash());
      out.gust.push_back(w->weathers()[0]->gust_front());
      if (!set && app.world_clock().t() >= 2.21) { // mid-frame for the 0.137 s run
        cvc::state::instance(app)("weather.gust_front").value(to);
        set = true;
      }
    }
    const cvc::physics::body_state b = w->world().state(w->body("ball"));
    out.storm_air_end = dynamic_cast<const StormWindFlow *>(w->wind().get()) != nullptr;
    out.air_end = w->wind()->velocity(b.position, w->world().field_time());
    out.plain_end = cvc::physics::wind_flow(cvc::algo::wind_state{6.0, 0.0, 0.0}, 0.0)
                        .velocity(b.position, w->world().field_time());
    return out;
  };
  const gust_run fine = run(q, 24.0), coarse = run(0.137, 24.0);
  ASSERT_FALSE(fine.gust.empty());
  ASSERT_FALSE(coarse.gust.empty());
  // Where it switched: the first step past the start of the period after the read.
  const std::uint64_t ticks = scene_clock_period_ticks(kSceneWindFrontPeriod, q);
  const std::uint64_t boundary = (fine.read_tick / ticks + 1) * ticks;
  std::uint64_t switched = 0;
  for (std::size_t k = 0; k < fine.gust.size(); ++k)
    if (fine.gust[k] == 24.0) {
      switched = fine.run.frames[k].first;
      break;
    }
  int compared = 0;
  const int differ = differing(fine.run, coarse.run, &compared);
  std::map<std::uint64_t, std::uint64_t> fine_hash;
  for (std::size_t k = 0; k < fine.run.frames.size(); ++k)
    fine_hash[fine.run.frames[k].first] = fine.run.hashes[k];
  int hashes_differ = 0;
  for (std::size_t k = 0; k < coarse.run.frames.size(); ++k)
    if (const auto it = fine_hash.find(coarse.run.frames[k].first);
        it != fine_hash.end() && it->second != coarse.run.hashes[k])
      ++hashes_differ;
  std::printf("[storm] weather.gust_front 12 -> 24 read at tick %llu (%llu at 0.137 s frames): in "
              "at tick %llu (the period's start %llu); the ball ends at %.2f m/s; %d of %d ticks "
              "differ, %d hashes\n",
              static_cast<unsigned long long>(fine.read_tick),
              static_cast<unsigned long long>(coarse.read_tick),
              static_cast<unsigned long long>(switched), static_cast<unsigned long long>(boundary),
              fine.run.frames.back().second.linear_velocity.x, differ, compared, hashes_differ);
  EXPECT_GT(switched, boundary);
  EXPECT_LE(switched, boundary + 2);
  EXPECT_GT(compared, 30);
  EXPECT_EQ(differ, 0);
  EXPECT_EQ(hashes_differ, 0);
  EXPECT_GT(fine.run.frames.back().second.linear_velocity.x, 22.0); // 6 + 24 where it is
  // 0: no fronts; the air where one blew is the plain wind.
  const gust_run off = run(q, 0.0);
  std::printf("[storm] weather.gust_front 0: the air at the ball %.4f m/s, the plain wind %.4f\n",
              off.air_end.x, off.plain_end.x);
  EXPECT_FALSE(off.storm_air_end);
  EXPECT_EQ(off.air_end.x, off.plain_end.x);
  EXPECT_EQ(off.air_end.y, off.plain_end.y);
  EXPECT_LT(off.run.frames.back().second.linear_velocity.x, 8.0); // slowing to the 6 m/s wind
}

// The water steps on the clock's periods only with storms that can blow: a scene wind and a weather
// node. Without a wind (no fronts) it steps each frame, as before. And the storms steer at the
// sky's base as the drawn node reads it: its <sky>.base key first (a --set or a kept key), else the
// document's cloud_sky base (none here: 300 m).
TEST(AriadneSceneWeather, TheSeaStepsOnTheClockOnlyWithAWindAndSteersAtTheSkysKey) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  for (const bool wind : {true, false}) {
    std::string doc = kStormLake;
    if (!wind) {
      const std::string line = "  wind: { speed: 6, dir: 0, gustiness: 0 }\n";
      ASSERT_NE(doc.find(line), std::string::npos);
      doc.erase(doc.find(line), line.size());
    }
    const LoadResult r = storm_scene(-1200.0, 0.0, 15.0, true, doc.c_str());
    cvc::app app;
    std::vector<std::string> warnings;
    std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
    ASSERT_NE(w, nullptr);
    w->sync(&warnings);
    ASSERT_NE(w->water("water"), nullptr);
    EXPECT_EQ(w->water("water")->colliders()->clock_period, wind ? kSceneWindFrontPeriod : 0.0)
        << (wind ? "with" : "without") << " a scene wind";
  }
  // The sky's key, set before the scene loads, steers the headless storms.
  cvc::app app;
  cvc::state::instance(app)("sky.base").value(600.0);
  const LoadResult r = storm_scene(-1200.0, 0.0, 1.0);
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  ASSERT_EQ(w->weathers().size(), 1u);
  const double steer = w->weathers()[0]->model().params().steer_speed;
  std::printf("[storm] steered at sky.base 600: %.4f m/s (at 300: %.4f)\n", steer,
              6.0 * cvc::algo::wind_profile(300.0));
  EXPECT_DOUBLE_EQ(steer, 6.0 * cvc::algo::wind_profile(600.0));
}

// ----------------
// One world (ARIADNE_WORLDS.md section 18.2): a server holon runs a scene's world
// ----------------
namespace {

holon_config one_world_holon() {
  holon_config c;
  c.physics = true;
  return c;
}

// A car driven at 2 m/s^2 from (-40, 0) along +x for `seconds`, the world run by a server holon,
// with an avatar standing at (-25, 0) or none. Its final state, and the avatar's.
struct shove_run {
  entity_info car;
  cvc::physics::body_state avatar;
};
shove_run shove(bool with_avatar, double seconds) {
  LoadResult r = load_intents();
  EXPECT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  EXPECT_NE(w, nullptr);
  WorldVehicles &v = *w->vehicles();
  w->sync(&warnings);
  const std::uint64_t id = spawn_at(v, "external", -40.0, 0.0);
  entity_intent go;
  go.command = entity_intent::mode::replace;
  go.accel = 2.0;
  EXPECT_TRUE(v.set_intent(id, go));
  holon h(holon_role::server, one_world_holon());
  std::string why;
  EXPECT_TRUE(h.attach_world(w.get(), &why)) << why;
  cvc::physics::body_state feet;
  feet.position = {-25.0, 0.0, 0.0};
  if (with_avatar)
    h.add_participant("walker", false, feet);
  const int frames = static_cast<int>(std::lround(seconds * 60.0));
  for (int i = 0; i < frames; ++i)
    h.advance(1.0 / 60.0);
  shove_run out;
  out.car = entity(v, id);
  if (with_avatar)
    out.avatar = h.state("walker");
  return out;
}

} // namespace

// FLEETS_AND_NIGHT_ROADMAP.md FL0: what a fleet of world vehicles costs, headless, before fleets
// exist: N agents spawned by the gym and stepped one navigator tick at a time (nav@1 drives every
// one), on an open 400 m square, and on a city bundle when CVC_FLEET_BENCH_BUNDLE names one. Prints
// the spawn time and the mean tick, the map known and under fog. A benchmark, not a check: it runs
// only with CVC_FLEET_BENCH=1.
namespace {

std::string fleet_bench_doc(const std::string &bundle) {
  std::string doc = std::string("requires: [scene.physics]\n") + kGymVehicles;
  if (bundle.empty())
    return doc + R"(
scene:
  physics: {}
  world: { source: square, cell: 4 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [400, 400, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";
  return doc + "data:\n  city: { uri: \"" + bundle + R"(", as: city_bundle }
scene:
  physics: {}
  world: { source: city, cell: 31.25 }
  nodes:
    - { node: city, source: { data: city }, world: city, body: {} }
)";
}

void fleet_bench(const std::string &doc, const std::string &plant, int n, const std::string &sense,
                 int ticks, bool avoid = true) {
  gym_options o;
  o.count = n;
  o.rays = 1;
  o.max_steps = 0;
  o.wander = true;
  o.drive_telemetry = false;
  o.set["vehicles.sense"] = sense;
  for (int i = 0; i < n; ++i) {
    entity_spec s;
    s.plant = plant;
    o.agents.push_back(s);
  }
  using clk = std::chrono::steady_clock;
  const auto t0 = clk::now();
  WorldGym gym(doc, o);
  gym.reset(1);
  const double spawn_ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
  gym.vehicles().set_avoid(avoid);
  const std::vector<double> none(gym.agents(), kNaN);
  for (int i = 0; i < 10; ++i)
    gym.step(none, none);
  const auto t1 = clk::now();
  for (int i = 0; i < ticks; ++i)
    gym.step(none, none);
  const double tick_ms = std::chrono::duration<double, std::milli>(clk::now() - t1).count() / ticks;
  // Where a tick goes: the physics world's steps (the last 120 steps' wall time, a tick's
  // cvc::kSimTickQuanta of them), and one publish of the entities' keys (timed here alone).
  double phys = 0.0;
  int nphys = 0;
  {
    std::stringstream in(
        cvc::ariadne::read_or<std::string>(gym.app(), "physics.stats.step_ms_history", ""));
    std::string v;
    while (std::getline(in, v, ','))
      if (!v.empty()) {
        phys += std::atof(v.c_str());
        ++nphys;
      }
  }
  const double phys_tick = nphys ? cvc::kSimTickQuanta * phys / nphys : 0.0;
  const auto t2 = clk::now();
  gym.vehicles().publish();
  const double pub_ms = std::chrono::duration<double, std::milli>(clk::now() - t2).count();
  // A tick is cvc::kSimTick of world time (7/120 s): at 1x a tick under 58.3 ms keeps up, at the
  // demos' 3.6x under 16.2 ms.
  std::printf("[fleet] %-9s n=%4d sense=%-5s avoid=%d spawn %7.1f ms  tick %7.2f ms (%5.1fx)  "
              "physics %6.2f  publish %6.2f  rest %6.2f ms\n",
              plant.c_str(), n, sense.c_str(), avoid ? 1 : 0, spawn_ms, tick_ms,
              tick_ms > 0.0 ? 1000.0 * cvc::kSimTick / tick_ms : 0.0, phys_tick, pub_ms,
              tick_ms - phys_tick - pub_ms);
}

// A fleet declared in the document (start: fleet:) on a paused clock: the load (spawn and layout),
// a tick's steps (cvc::kSimTickQuanta), one publish, with its per-entity keys (keys: all) or its
// summary alone, and a reseed (its vehicles out and laid out again) with the tick after it. On the
// built-in net, so it runs the same offline as with the weights.
void fleet_doc_bench(const std::string &bundle, int n, const std::string &keys, int ticks) {
  std::string doc = fleet_bench_doc(bundle);
  const std::string arch = "      humvee: { vehicle: humvee, controllers: [nav@1, none] }\n";
  doc.insert(doc.find(arch) + arch.size(),
             "    start:\n      - { fleet: city, archetype: humvee, plant: kinematic, count: " +
                 std::to_string(n) +
                 ", spawn: opposed, seed: 7, rally: { count: 16 }, policy: builtin, keys: " + keys +
                 " }\n");
  doc.insert(doc.find("scene:\n") + 7, "  clock: { paused: true }\n");
  const fs::path path = write_doc("fleet_doc_bench", doc);
  using clk = std::chrono::steady_clock;
  cvc::app app;
  AppRuntime art(app, "");
  const auto t0 = clk::now();
  art.load(path.string());
  art.drain();
  const double load_ms = std::chrono::duration<double, std::milli>(clk::now() - t0).count();
  if (!art.scene_world() || !art.scene_world()->vehicles()) {
    std::printf("[fleet doc] no world\n");
    return;
  }
  WorldVehicles &v = *art.scene_world()->vehicles();
  for (int i = 0; i < 10; ++i) {
    art.step_world(cvc::kSimTickQuanta);
    art.drain();
  }
  const auto t1 = clk::now();
  for (int i = 0; i < ticks; ++i) {
    art.step_world(cvc::kSimTickQuanta);
    art.drain();
  }
  const double tick_ms = std::chrono::duration<double, std::milli>(clk::now() - t1).count() / ticks;
  const auto t2 = clk::now();
  v.publish();
  const double pub_ms = std::chrono::duration<double, std::milli>(clk::now() - t2).count();
  const auto t3 = clk::now();
  const bool reseeded = v.restart_fleet("city", true);
  art.step_world(cvc::kSimTickQuanta);
  art.drain();
  const double reseed_ms = std::chrono::duration<double, std::milli>(clk::now() - t3).count();
  std::printf("[fleet doc] kinematic n=%4d keys=%-7s load %7.1f ms  tick %7.2f ms (%5.1fx)  "
              "publish %6.2f ms  reseed %7.1f ms  (%zu entities, %s; drives %s, plans %s)\n",
              n, keys.c_str(), load_ms, tick_ms,
              tick_ms > 0.0 ? 1000.0 * cvc::kSimTick / tick_ms : 0.0, pub_ms,
              reseeded ? reseed_ms : -1.0, v.size(),
              cvc::ariadne::read_or<std::string>(app, "vehicles.fleets.city.status", "").c_str(),
              cvc::ariadne::read_or<std::string>(app, "vehicles.fleets.city.drives", "").c_str(),
              cvc::ariadne::read_or<std::string>(app, "vehicles.fleets.city.plans", "").c_str());
}

} // namespace

// A car and an avatar in one world: the car, driven into a standing avatar, shoves it down the
// road (the walker can't hold a 70 kg body against a Humvee), and the avatar takes some of the
// car's momentum, so the car ends a little behind the same run without it. Both bodies are in the
// scene's physics world, stepped on the holon's clock; the scene's square is what the avatar
// stands on (no room statics were given).
TEST(AriadneOneWorld, ACarShovesAnAvatarAndTheAvatarSlowsTheCar) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  // Before the car arrives (about 3.6 s): the avatar stands on the scene's square, where it was.
  const shove_run early = shove(true, 2.0);
  EXPECT_NEAR(early.avatar.position.z, 0.0, 0.05) << "on the square";
  EXPECT_LT(std::hypot(early.avatar.position.x + 25.0, early.avatar.position.y), 0.05);
  const shove_run hit = shove(true, 6.0);
  const shove_run clear = shove(false, 6.0);
  std::printf("  car at 6 s: x %.3f, %.3f m/s with the avatar in its way, x %.3f, %.3f m/s "
              "without; the avatar ends at (%.2f, %.2f), %.2f m/s\n",
              hit.car.x, hit.car.speed, clear.car.x, clear.car.speed, hit.avatar.position.x,
              hit.avatar.position.y,
              std::hypot(hit.avatar.linear_velocity.x, hit.avatar.linear_velocity.y));
  EXPECT_GT(hit.avatar.position.x, -25.0 + 2.0) << "shoved down the road";
  EXPECT_GT(clear.car.x, -10.0) << "the car drove past where the avatar stood";
  EXPECT_LT(hit.car.x, clear.car.x) << "the avatar took some of the car's momentum";
}

// What attach_world takes: a server holon with physics and a world on its quantum. A client, a
// holon without physics, or a world on another step is refused and the holon is as it was;
// detaching puts the avatars back in a world of the holon's own, where they stood.
TEST(AriadneOneWorld, AttachTakesAServerWorldOnTheHolonsQuantum) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_intents();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  std::string why;
  holon client(holon_role::client, one_world_holon());
  EXPECT_FALSE(client.attach_world(w.get(), &why));
  EXPECT_NE(why.find("client"), std::string::npos) << why;
  holon kinematic(holon_role::server, holon_config{});
  EXPECT_FALSE(kinematic.attach_world(w.get(), &why));
  EXPECT_NE(why.find("physics"), std::string::npos) << why;
  holon_config slow = one_world_holon();
  slow.clock.fixed_dt = 1.0 / 60.0;
  holon other(holon_role::server, slow);
  EXPECT_FALSE(other.attach_world(w.get(), &why));
  EXPECT_NE(why.find("quantum"), std::string::npos) << why;
  EXPECT_EQ(other.attached_world(), nullptr);

  holon h(holon_role::server, one_world_holon());
  cvc::physics::body_state feet;
  feet.position = {3.0, 4.0, 0.0};
  h.add_participant("a", false, feet);
  const std::size_t before = w->world().body_count();
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  EXPECT_EQ(h.attached_world(), w.get());
  EXPECT_EQ(w->world().body_count(), before + 1) << "the avatar is a body in the scene's world";
  // An arena (ARIADNE_CANVAS_CV10.md 6.3) and a world: a holon runs one or the other.
  const std::unique_ptr<cvc::ariadne::arena_world> arena =
      cvc::ariadne::arena_world::make({}, &why);
  ASSERT_NE(arena, nullptr) << why;
  EXPECT_FALSE(h.attach_arena(arena.get(), &why));
  EXPECT_NE(why.find("a world is attached"), std::string::npos) << why;
  EXPECT_EQ(h.attached_arena(), nullptr);
  holon games(holon_role::server, one_world_holon());
  ASSERT_TRUE(games.attach_arena(arena.get(), &why)) << why;
  EXPECT_FALSE(games.attach_world(w.get(), &why));
  EXPECT_NE(why.find("an arena is attached"), std::string::npos) << why;
  EXPECT_EQ(games.attached_world(), nullptr);
  for (int i = 0; i < 60; ++i)
    h.advance(1.0 / 60.0);
  const cvc::physics::body_state there = h.state("a");
  EXPECT_NEAR(there.position.z, 0.0, 0.05) << "standing on the scene's square";
  ASSERT_TRUE(h.attach_world(nullptr, &why)) << why;
  EXPECT_EQ(h.attached_world(), nullptr);
  EXPECT_EQ(w->world().body_count(), before) << "out of the scene's world again";
  EXPECT_LT(std::hypot(h.state("a").position.x - there.position.x,
                       h.state("a").position.y - there.position.y),
            1e-9)
      << "back in its own world where it stood";
}

// A world at 60 Hz (ARIADNE_WORLDS.md section 18.9): a scene: clock: hz of 60 (as arisrv's --sim-hz
// sets it) puts the app's clock, the physics world's step and the vehicles' tick on 1/60 s quanta,
// the navigator every 4 of them (the whole quanta nearest the policies' 0.06 s). A server holon at
// the same rate runs it with the avatars in it; one at 120 Hz is refused.
TEST(AriadneOneWorld, AWorldAt60HzRunsOnAHolonAt60Hz) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_intents();
  ASSERT_TRUE(r.ok) << r.error;
  r.scene.clock.hz = 60.0;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  EXPECT_EQ(app.world_clock().fixed_dt(), 1.0 / 60.0);
  EXPECT_EQ(app.world_clock().current_config().max_steps_per_advance, 15);
  EXPECT_NEAR(w->world().config().fixed_dt, 1.0 / 60.0, 1e-15);
  w->sync(&warnings);
  ASSERT_NE(w->vehicles(), nullptr);
  WorldVehicles &v = *w->vehicles();
  spawn_at(v, "external", -40.0, 0.0);
  EXPECT_EQ(v.steps_per_tick(), 4);
  EXPECT_NEAR(v.tick_seconds(), 4.0 / 60.0, 1e-12);
  EXPECT_NEAR(v.tick(), 4.0 / 60.0, 1e-12);
  for (const std::string &m : warnings)
    EXPECT_EQ(m.find("whole number"), std::string::npos) << m;

  std::string why;
  holon fast(holon_role::server, one_world_holon());
  EXPECT_FALSE(fast.attach_world(w.get(), &why)) << "a 120 Hz holon";
  EXPECT_NE(why.find("quantum"), std::string::npos) << why;
  holon h(holon_role::server, holon_config_at(one_world_holon(), 60.0));
  cvc::physics::body_state feet;
  feet.position = {3.0, 4.0, 0.0};
  h.add_participant("a", false, feet);
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  for (int i = 0; i < 60; ++i)
    h.advance(1.0 / 60.0);
  EXPECT_EQ(h.tick(), 60u) << "one quantum a frame";
  EXPECT_NEAR(h.state("a").position.z, 0.0, 0.05) << "standing on the scene's square";

  // The rate is the scene's only while the clock has not run: a ticked clock keeps its own.
  LoadResult again = load_intents();
  again.scene.clock.hz = 30.0;
  cvc::app running;
  running.world_clock().advance(0.1);
  ASSERT_GT(running.world_clock().tick(), 0u);
  std::vector<std::string> late;
  std::unique_ptr<SceneWorld> w2 =
      SceneWorld::from_scene(running, again.scene, "", "physics", &late);
  ASSERT_NE(w2, nullptr);
  EXPECT_NEAR(w2->world().config().fixed_dt, 1.0 / 120.0, 1e-15);
  bool said = false;
  for (const std::string &m : late)
    said = said || m.find("clock: hz") != std::string::npos;
  EXPECT_TRUE(said) << "a rate it could not take is said";
}

namespace {
// A navigated car driving west past an avatar standing in its lane, the world run by a server
// holon: the closest the car's centre came to the avatar, where the car ended, and how far the
// avatar was moved.
struct mover_pass {
  double closest = 1e9, car_x = 0.0, avatar_moved = 0.0;
};
mover_pass pass_avatar(bool avoid, bool brake = true) {
  LoadResult r = load_vehicles(kAvoid);
  EXPECT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  mover_pass out;
  if (!w)
    return out;
  WorldVehicles *v = w->vehicles();
  v->set_avoid(avoid);
  v->set_brake_for_people(brake);
  v->set_wander(false);
  w->sync(&warnings);
  entity_spec a;
  a.archetype = "car";
  a.placed = true;
  a.x = 25.0;
  a.y = 0.5;
  a.yaw = 3.14159265358979323846;
  const std::uint64_t id = v->spawn(a);
  EXPECT_NE(id, 0u);
  v->set_goal(id, -30.0, 0.5);
  holon h(holon_role::server, one_world_holon());
  std::string why;
  EXPECT_TRUE(h.attach_world(w.get(), &why)) << why;
  cvc::physics::body_state feet;
  feet.position = {0.0, 0.5, 0.0};
  h.add_participant("walker", false, feet);
  for (int i = 0; i < 900; ++i) {
    h.advance(1.0 / 60.0);
    const entity_info e = entity(*v, id);
    const cvc::physics::body_state s = h.state("walker");
    if (e.placed) {
      out.closest = std::min(out.closest, std::hypot(e.x - s.position.x, e.y - s.position.y));
      out.car_x = e.x;
    }
  }
  const cvc::physics::body_state end = h.state("walker");
  out.avatar_moved = std::hypot(end.position.x, end.position.y - 0.5);
  return out;
}
} // namespace

// The navigators steer around the avatars (section 18.4): a car on nav@1 swings past a person
// standing in its lane and drives on to its goal. Not steering around them, it brakes for them
// (OW7c) and stops short; doing neither, it drives into them.
TEST(AriadneOneWorld, ANavigatedCarSteersAroundAnAvatar) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const mover_pass on = pass_avatar(true), braking = pass_avatar(false),
                   off = pass_avatar(false, false);
  std::printf("  past an avatar: avoiding, closest %.2f m, the car ends at x %.1f, the avatar "
              "moved %.2f m; braking alone, %.2f m, x %.1f, moved %.2f m; neither, %.2f m, x "
              "%.1f, moved %.2f m\n",
              on.closest, on.car_x, on.avatar_moved, braking.closest, braking.car_x,
              braking.avatar_moved, off.closest, off.car_x, off.avatar_moved);
  EXPECT_LT(on.car_x, -20.0) << "the car got past";
  EXPECT_GT(on.closest, 2.0) << "with room to spare";
  EXPECT_LT(on.avatar_moved, 0.1) << "and never touched the avatar";
  EXPECT_GT(braking.car_x, 0.0) << "braking alone, it stopped short of them";
  EXPECT_LT(braking.avatar_moved, 0.1) << "and never touched them";
  EXPECT_GT(off.avatar_moved, on.avatar_moved + 0.5) << "doing neither, it drove into them";
}

// Generic entities (section 18.4): a participant gets into a vehicle and drives it with its
// intent's drive axes; its person leaves the world and it is where the vehicle is; the entity
// table and the room's entities say who drives what; getting out puts the person beside the
// vehicle and gives the vehicle back to its controller. Refused: a client, an unknown entity,
// one someone else drives.
TEST(AriadneOneWorld, AParticipantGetsIntoAVehicleAndDrivesIt) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_intents();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles &v = *w->vehicles();
  w->sync(&warnings);
  const std::uint64_t id = spawn_at(v, "external", -40.0, 0.0);
  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  cvc::physics::body_state feet;
  feet.position = {-38.0, 6.0, 0.0};
  h.add_participant("ann", false, feet);
  h.add_participant("bob", false, cvc::physics::body_state{});
  for (int i = 0; i < 30; ++i)
    h.advance(1.0 / 60.0);
  const std::size_t bodies = w->world().body_count();
  const entity_info parked = entity(v, id);

  holon client(holon_role::client, one_world_holon());
  EXPECT_FALSE(client.set_driver("ann", id, &why));
  EXPECT_FALSE(h.set_driver("ann", 99, &why));
  EXPECT_FALSE(h.set_driver("nobody", id, &why));
  ASSERT_TRUE(h.set_driver("ann", id, &why)) << why;
  EXPECT_EQ(h.drives("ann"), id);
  EXPECT_EQ(v.driver(id), "ann");
  EXPECT_FALSE(h.set_driver("bob", id, &why)) << "someone else drives it";
  EXPECT_NE(why.find("ann"), std::string::npos) << why;
  EXPECT_EQ(w->world().body_count(), bodies - 1) << "ann's person left the world";
  const std::vector<conference::room_entity> wire = conference::room_entities_of(v);
  ASSERT_EQ(wire.size(), 1u);
  EXPECT_EQ(wire[0].driver, "ann") << "the room's entities say who drives it";

  // Ann's drive axes drive it: full throttle straight ahead for 3 s.
  avatar_intent go;
  go.steer = 0.0;
  go.throttle = 1.0;
  h.set_intent("ann", go);
  for (int i = 0; i < 180; ++i)
    h.advance(1.0 / 60.0);
  const entity_info driven = entity(v, id);
  EXPECT_GT(driven.x - parked.x, 4.0) << "it drove";
  EXPECT_GT(driven.speed, 2.0);
  const cvc::physics::body_state ann = h.state("ann");
  EXPECT_LT(std::hypot(ann.position.x - driven.x, ann.position.y - driven.y), 0.5)
      << "ann is where the vehicle is";

  bool saw_person = false, saw_vehicle = false;
  for (const holon::entity &e : h.entities()) {
    if (e.id == "p:ann") {
      saw_person = true;
      EXPECT_EQ(e.kind, "person");
      EXPECT_FALSE(e.in_world);
    }
    if (e.id == "e" + std::to_string(id)) {
      saw_vehicle = true;
      EXPECT_EQ(e.kind, "humvee");
      EXPECT_EQ(e.driver, "participant:ann");
      EXPECT_EQ(e.owner, "ann");
    }
  }
  EXPECT_TRUE(saw_person && saw_vehicle);

  // Out: beside the vehicle, standing, and the vehicle back to its controller (external: with no
  // intent it brakes to a stop).
  ASSERT_TRUE(h.set_driver("ann", 0, &why)) << why;
  EXPECT_EQ(h.drives("ann"), 0u);
  EXPECT_EQ(v.driver(id), "");
  EXPECT_EQ(w->world().body_count(), bodies);
  for (int i = 0; i < 120; ++i)
    h.advance(1.0 / 60.0);
  const entity_info after = entity(v, id);
  const cvc::physics::body_state out = h.state("ann");
  const double d = std::hypot(out.position.x - after.x, out.position.y - after.y);
  std::printf("  drove %.1f m to %.2f m/s; out at %.2f m from the vehicle, which went on to %.1f m "
              "at %.2f m/s\n",
              driven.x - parked.x, driven.speed, d, after.x - parked.x, after.speed);
  EXPECT_GT(d, 1.0) << "beside it, not in it";
  EXPECT_LT(d, 6.0);
  EXPECT_NEAR(out.position.z, 0.0, 0.1) << "standing on the square";
  EXPECT_LT(after.speed, 0.5) << "its controller (external) brought it to rest";
}

// The drive axes are shares of what the vehicle can do (section 18.6), so one scheme drives any
// vehicle: steer of its lock; throttle of its acceleration; a brake toward a stop and never past
// it; reverse, a car braking while it still rolls forward and backing up from there, a boat's
// propeller astern; a boat has no brake.
TEST(AriadneOneWorld, TheDriveAxesAreSharesOfTheVehiclesEnvelope) {
  holon::drive_envelope car;
  car.max_steer = 0.5;
  car.max_accel = 3.0;
  car.max_decel = 7.0;
  holon::drive_envelope boat = car;
  boat.floats = true;
  boat.max_decel = 1.5; // its propeller astern
  const double dt = 7.0 / 120.0;
  const auto cmd = [&](const holon::drive_envelope &e, double steer, double throttle, double brake,
                       double speed) {
    avatar_intent in;
    in.steer = steer;
    in.throttle = throttle;
    in.brake = brake;
    return holon::drive_command(in, e, speed, dt);
  };
  EXPECT_DOUBLE_EQ(cmd(car, 1.0, 0.0, 0.0, 0.0).steer, 0.5);
  EXPECT_DOUBLE_EQ(cmd(car, -0.5, 0.0, 0.0, 0.0).steer, -0.25);
  EXPECT_DOUBLE_EQ(cmd(car, 0.0, 1.0, 0.0, 5.0).accel, 3.0);
  EXPECT_DOUBLE_EQ(cmd(car, 0.0, 0.5, 0.0, 5.0).accel, 1.5);
  // The brake: its share of max_decel at speed, only what stops it near a stop, nothing at rest.
  EXPECT_DOUBLE_EQ(cmd(car, 0.0, 0.0, 1.0, 10.0).accel, -7.0);
  EXPECT_DOUBLE_EQ(cmd(car, 0.0, 0.0, 0.5, 10.0).accel, -3.5);
  EXPECT_NEAR(cmd(car, 0.0, 0.0, 1.0, 0.1).accel, -0.1 / dt, 1e-12);
  EXPECT_DOUBLE_EQ(cmd(car, 0.0, 0.0, 1.0, 0.0).accel, 0.0) << "never past a stop";
  EXPECT_NEAR(cmd(car, 0.0, 0.0, 1.0, -0.2).accel, 0.2 / dt, 1e-12) << "rolling back, it stops too";
  EXPECT_DOUBLE_EQ(cmd(car, 0.0, 1.0, 1.0, 10.0).accel, -7.0) << "the brake wins";
  // Reverse: braking while it rolls forward, then backing up.
  EXPECT_DOUBLE_EQ(cmd(car, 0.0, -1.0, 0.0, 5.0).accel, -7.0);
  EXPECT_DOUBLE_EQ(cmd(car, 0.0, -1.0, 0.0, 0.2).accel, -3.0);
  EXPECT_DOUBLE_EQ(cmd(car, 0.0, -1.0, 0.0, -2.0).accel, -3.0);
  // A boat: no brake; reverse is the propeller astern, whatever its speed.
  EXPECT_DOUBLE_EQ(cmd(boat, 0.0, 0.0, 1.0, 5.0).accel, 0.0);
  EXPECT_DOUBLE_EQ(cmd(boat, 0.0, -1.0, 0.0, 5.0).accel, -1.5);
  EXPECT_DOUBLE_EQ(cmd(boat, 0.0, -1.0, 0.0, 0.0).accel, -1.5);
  // None is none: 0.
  const holon::drive_cmd none = holon::drive_command(avatar_intent{}, car, 3.0, dt);
  EXPECT_DOUBLE_EQ(none.steer, 0.0);
  EXPECT_DOUBLE_EQ(none.accel, 0.0);
}

namespace {
// kIntents' square, with a drivable humvee (reach 3 m) and a truck no one may drive.
const char *kDrivable = R"(
world:
  vehicles:
    archetypes:
      humvee:
        vehicle: humvee
        controllers: [nav@1, none, external]
        drivable: true
      truck:
        vehicle: humvee
        controllers: [external]
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [160, 160, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";

LoadResult load_drivable(const std::string &text = kDrivable) {
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, text);
  if (r.ok)
    if (const Value *world = find_world_block(r)) {
      world_rules rules = default_world_rules();
      EXPECT_EQ(parse_world_block(*world, rules), "");
      r.scene.vehicles = rules.vehicles;
    }
  return r;
}

std::uint64_t spawn_kind(WorldVehicles &v, const std::string &archetype, double x, double y) {
  entity_spec s;
  s.archetype = archetype;
  s.controller = "external";
  s.placed = true;
  s.x = x;
  s.y = y;
  s.yaw = 0.0;
  std::string why;
  const std::uint64_t id = v.spawn(s, &why);
  EXPECT_NE(id, 0u) << why;
  return id;
}
} // namespace

// A driven car (section 18.6): full throttle, then the brake brings it to a stop and holds it
// there (the brake never reverses); reverse backs it up.
TEST(AriadneOneWorld, ACarBrakesToAStopAndOnlyReverseBacksItUp) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_drivable();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles &v = *w->vehicles();
  w->sync(&warnings);
  const std::uint64_t id = spawn_kind(v, "humvee", -40.0, 0.0);
  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  cvc::physics::body_state feet;
  feet.position = {-40.0, 3.0, 0.0};
  h.add_participant("ann", false, feet);
  for (int i = 0; i < 30; ++i)
    h.advance(1.0 / 60.0);
  ASSERT_TRUE(h.get_in("ann", id, &why)) << why;
  const auto drive = [&](double throttle, double brake, double seconds) {
    avatar_intent in;
    in.steer = 0.0;
    in.throttle = throttle;
    in.brake = brake;
    h.set_intent("ann", in);
    for (int i = 0; i < static_cast<int>(seconds * 60.0); ++i)
      h.advance(1.0 / 60.0);
    return entity(v, id);
  };
  const entity_info going = drive(1.0, 0.0, 3.0);
  EXPECT_GT(going.speed, 3.0);
  const entity_info braked = drive(0.0, 1.0, 3.0);
  EXPECT_LT(std::fabs(braked.speed), 0.2) << "the brake stopped it";
  const entity_info held = drive(0.0, 1.0, 2.0);
  EXPECT_GT(held.x, braked.x - 0.1) << "and held it: the brake never backs up";
  const entity_info backed = drive(-1.0, 0.0, 3.0);
  std::printf("  braked from %.2f m/s to %.2f; held %.2f m; reverse: %.2f m/s, %.1f m back\n",
              going.speed, braked.speed, held.x - braked.x, backed.speed, held.x - backed.x);
  EXPECT_LT(backed.speed, -0.5) << "reverse backs it up";
  EXPECT_LT(backed.x, held.x - 1.0);
}

// Getting in is the world's to rule on (section 18.6): a participant asks in the room tree
// (request_drive) and the relay's server_pump answers. A vehicle too far away, or one whose
// archetype is not drivable, is refused with why; a drivable one within reach lets them in, and
// the room's entities say which may be driven.
TEST(AriadneOneWorld, GettingInIsAskedForInTheRoomAndRuledOn) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_drivable();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles &v = *w->vehicles();
  w->sync(&warnings);
  const std::uint64_t far_off = spawn_kind(v, "humvee", -40.0, 0.0);
  const std::uint64_t truck = spawn_kind(v, "truck", 4.0, 8.0);
  const std::uint64_t close =
      spawn_kind(v, "humvee", 6.5, 0.0); // its rear axle: the box from ~6.1 m
  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  const std::string room = "garage";
  spawn_rules at_four; // where the joiner starts: beside the close humvee
  at_four.points.push_back({4.0, 0.0, 0.0, -1, "avatar", ""});
  h.set_avatar_spawns(at_four);
  conference::room_join(app, room, "ann"); // so the first joiner stands at (4, 0)
  const auto pump = [&](int frames) {
    for (int i = 0; i < frames; ++i)
      server_pump(h, app, room, 1.0 / 60.0);
  };
  pump(30);
  const auto ask = [&](std::uint64_t entity) {
    const std::uint64_t seq = request_drive(app, room, "ann", entity);
    pump(1);
    const drive_status st = read_drive_status(app, room, "ann");
    EXPECT_EQ(st.seq, seq);
    return st;
  };
  drive_status st = ask(far_off);
  EXPECT_FALSE(st.ok);
  EXPECT_NE(st.why.find("m away"), std::string::npos) << st.why;
  st = ask(truck);
  EXPECT_FALSE(st.ok);
  EXPECT_NE(st.why.find("not drivable"), std::string::npos) << st.why;
  EXPECT_EQ(read_driving(app, room, "ann"), 0u);
  st = ask(close);
  EXPECT_TRUE(st.ok) << st.why;
  EXPECT_EQ(h.drives("ann"), close);
  EXPECT_EQ(read_driving(app, room, "ann"), close);
  st = ask(0);
  EXPECT_TRUE(st.ok);
  EXPECT_EQ(read_driving(app, room, "ann"), 0u);

  bool saw_humvee = false, saw_truck = false;
  for (const conference::room_entity &e : conference::room_entities_of(v)) {
    if (e.id == close) {
      saw_humvee = true;
      EXPECT_TRUE(e.drivable);
      EXPECT_DOUBLE_EQ(e.reach, 3.0);
      EXPECT_EQ(e.controls, "car");
    }
    if (e.id == truck) {
      saw_truck = true;
      EXPECT_FALSE(e.drivable);
    }
  }
  EXPECT_TRUE(saw_humvee && saw_truck);
}

// An avatar that is a vehicle (section 18.6, OW6c): a participant asks for an archetype that is
// one, and the server spawns that vehicle where its person stands and seats it there for good; it
// drives it, can't get out or into another, and asking for a person puts it back on its feet
// beside it while the vehicle goes. Where the first archetype is a vehicle, a newcomer is one
// without asking, and its vehicle goes when it leaves.
TEST(AriadneOneWorld, AnAvatarCanBeAVehicle) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = load_drivable();
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles &v = *w->vehicles();
  w->sync(&warnings);
  const std::uint64_t other = spawn_kind(v, "humvee", -40.0, 0.0);
  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  avatar_archetype person, racer;
  person.id = "person";
  racer.id = "racer";
  racer.vehicle = "humvee";
  h.set_archetypes({person, racer});
  const std::string room = "garage";
  spawn_rules at_four; // where the joiner starts: beside the close humvee
  at_four.points.push_back({4.0, 0.0, 0.0, -1, "avatar", ""});
  h.set_avatar_spawns(at_four);
  conference::room_join(app, room, "ann"); // so the first joiner stands at (4, 0)
  const auto pump = [&](int frames) {
    for (int i = 0; i < frames; ++i)
      server_pump(h, app, room, 1.0 / 60.0);
  };
  const auto entity = [&](std::uint64_t id, entity_info &out) {
    for (const entity_info &e : v.entities())
      if (e.id == id) {
        out = e;
        return true;
      }
    return false;
  };
  pump(30);
  EXPECT_EQ(h.embodies("ann"), 0u) << "a person until it asks";
  EXPECT_FALSE(read_archetype_status(app, room, "ann").answered) << "and nothing is said";
  const cvc::physics::vec3 stood = h.state("ann").position;

  request_archetype(app, room, "ann", "racer");
  pump(1);
  archetype_status st = read_archetype_status(app, room, "ann");
  EXPECT_TRUE(st.answered && st.ok) << st.why;
  EXPECT_EQ(st.archetype, "racer");
  const std::uint64_t body = h.embodies("ann");
  ASSERT_NE(body, 0u);
  EXPECT_EQ(h.drives("ann"), body);
  EXPECT_EQ(read_driving(app, room, "ann"), body);
  EXPECT_EQ(h.archetype_of("ann"), "racer");
  entity_info e;
  ASSERT_TRUE(entity(body, e));
  EXPECT_EQ(e.spec.archetype, "humvee");
  EXPECT_LT(std::hypot(e.x - stood.x, e.y - stood.y), 3.0) << "spawned where it stood";
  bool tagged = false;
  for (const conference::room_entity &re : conference::room_entities_of(v))
    tagged = tagged || (re.id == body && re.avatar == "ann");
  EXPECT_TRUE(tagged) << "the room's entities say whose body it is";

  // It drives it.
  avatar_intent go;
  go.throttle = 1.0;
  write_intent(app, room, "ann", go);
  pump(90);
  ASSERT_TRUE(entity(body, e));
  EXPECT_GT(std::hypot(e.x - stood.x, e.y - stood.y), 2.0) << "under way";
  go.throttle = 0.0;
  go.brake = 1.0;
  write_intent(app, room, "ann", go);

  // No getting out, or into another.
  std::uint64_t seq = request_drive(app, room, "ann", 0);
  pump(1);
  drive_status ds = read_drive_status(app, room, "ann");
  EXPECT_EQ(ds.seq, seq);
  EXPECT_FALSE(ds.ok);
  EXPECT_NE(ds.why.find("you are your vehicle"), std::string::npos) << ds.why;
  seq = request_drive(app, room, "ann", other);
  pump(1);
  ds = read_drive_status(app, room, "ann");
  EXPECT_FALSE(ds.ok);
  EXPECT_EQ(h.drives("ann"), body);

  // An archetype the world has not: refused, and it stays as it is.
  request_archetype(app, room, "ann", "dragon");
  pump(1);
  st = read_archetype_status(app, room, "ann");
  EXPECT_FALSE(st.ok);
  EXPECT_NE(st.why.find("no avatar archetype 'dragon'"), std::string::npos) << st.why;
  EXPECT_EQ(h.embodies("ann"), body);

  // A person again: on its feet beside the vehicle, which goes.
  ASSERT_TRUE(entity(body, e));
  request_archetype(app, room, "ann", "person");
  pump(1);
  st = read_archetype_status(app, room, "ann");
  EXPECT_TRUE(st.ok) << st.why;
  EXPECT_EQ(h.embodies("ann"), 0u);
  EXPECT_EQ(h.drives("ann"), 0u);
  EXPECT_EQ(read_driving(app, room, "ann"), 0u);
  EXPECT_FALSE(entity(body, e)) << "its vehicle went";
  const cvc::physics::vec3 feet = h.state("ann").position;
  EXPECT_LT(std::hypot(feet.x - e.x, feet.y - e.y), 4.0) << "beside where it was";

  // A world whose first archetype is a vehicle: a newcomer is one without asking.
  h.set_archetypes({racer, person});
  conference::room_join(app, room, "bob");
  pump(2);
  const std::uint64_t bobs = h.embodies("bob");
  ASSERT_NE(bobs, 0u);
  EXPECT_EQ(read_driving(app, room, "bob"), bobs);
  st = read_archetype_status(app, room, "bob");
  EXPECT_TRUE(st.answered && st.ok) << st.why;
  EXPECT_EQ(h.embodies("ann"), 0u) << "ann asked to be a person";
  seq = request_drive(app, room, "ann", bobs);
  pump(1);
  EXPECT_FALSE(read_drive_status(app, room, "ann").ok) << "no one gets into bob";
  conference::room_leave(app, room, "bob");
  pump(2);
  EXPECT_FALSE(entity(bobs, e)) << "bob's vehicle goes with bob";
}

TEST(AriadneWorldGym, FleetBench) {
  REQUIRE_YAML();
  if (!std::getenv("CVC_FLEET_BENCH"))
    GTEST_SKIP() << "a benchmark: set CVC_FLEET_BENCH=1";
  const char *bundle = std::getenv("CVC_FLEET_BENCH_BUNDLE");
  const std::string doc = write_doc("fleet_bench", fleet_bench_doc(bundle ? bundle : "")).string();
  for (const char *sense : {"known", "fog"})
    for (const int n : {100, 400, 800})
      fleet_bench(doc, "kinematic", n, sense, 100);
  fleet_bench(doc, "kinematic", 800, "known", 100, /*avoid=*/false);
  if (jolt())
    for (const int n : {60, 120, 240})
      fleet_bench(doc, "jolt", n, "known", 100);
  for (const int n : {800, 2000})
    for (const char *keys : {"all", "summary"})
      fleet_doc_bench(bundle ? bundle : "", n, keys, 50);
}

// D3 (FLEETS_AND_NIGHT_ROADMAP.md) as OW7's first part: a world_worker steps the scene's world in a
// local server-role holon on a thread of its own, its clock tick for tick behind the host's. It
// runs the steps the host's own follow() would: the same vehicles at the same poses, bit for bit,
// through a restart (the clock back to tick 0); what they publish, the host's thread writes.
// OW7e: the same holon on the frame's thread (options::threaded false, catch_up where follow()
// would be) runs them too, bit for bit, in every build.
TEST(AriadneWorldWorker, StepsTheWorldAsTheHostsFollowWould) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "a holon's world needs Jolt";
  std::string doc = fleet_bench_doc("");
  const std::string arch = "      humvee: { vehicle: humvee, controllers: [nav@1, none] }\n";
  doc.insert(
      doc.find(arch) + arch.size(),
      "    start:\n"
      "      - { fleet: kin, archetype: humvee, plant: kinematic, count: 24, spawn: opposed, "
      "seed: 3, rally: { count: 4 }, policy: builtin, keys: all }\n"
      "      - { fleet: rig, archetype: humvee, plant: jolt, count: 4, seed: 5, "
      "policy: builtin, keys: summary }\n");
  doc.insert(doc.find("scene:\n") + 7, "  clock: { paused: true }\n");
  const fs::path path = write_doc("world_worker", doc);
  struct result {
    std::vector<entity_info> ents;
    std::string stats, x0;
    std::uint64_t steps = 0;
    int captures = 0;
  };
  enum class mode { plain, frame, thread };
  const auto go = [&](mode m) {
    const bool threaded = m == mode::thread;
    result r;
    cvc::app app;
    AppRuntime art(app, "");
    art.load(path.string());
    art.drain(); // anchors the world on the clock
    SceneWorld *w = art.scene_world();
    if (!w || !w->vehicles()) {
      ADD_FAILURE() << "no world";
      return r;
    }
    art.set_world_external(true); // this test steps it: here, or on the worker
    cvc::world_clock &wc = app.world_clock();
    std::atomic<int> captures{0};
    std::unique_ptr<world_worker> ww;
    if (m != mode::plain) {
      world_worker::options o;
      o.capture = [&captures] { ++captures; };
      o.threaded = threaded;
      ww = std::make_unique<world_worker>(*w, wc, o);
      EXPECT_EQ(ww->threaded(), threaded);
      EXPECT_TRUE(w->deferred());
      EXPECT_EQ(ww->local_holon().tick(), wc.tick());
    }
    const auto tick = [&] {
      wc.advance_ticks(cvc::kSimTickQuanta);
      if (ww) {
        if (threaded)
          EXPECT_TRUE(ww->wait_caught_up(60.0)) << ww->error();
        world_worker::frame_lock held = ww->lock();
        if (!threaded)
          EXPECT_EQ(ww->catch_up(), static_cast<std::uint64_t>(cvc::kSimTickQuanta));
        w->publish_due();
        art.drain();
      } else {
        w->follow(wc);
        art.drain();
      }
    };
    for (int i = 0; i < 20; ++i)
      tick();
    const std::string key = "entities." + std::to_string(w->vehicles()->entities().at(0).id);
    r.x0 = read_or<std::string>(app, key + ".x", "");
    if (ww) { // the restart, as sim.restart makes it: the clock back to 0, the world rebuilt and
      world_worker::frame_lock held = ww->lock(); // anchored at once on the holon's clock
      art.restart_world();
    } else {
      art.restart_world();
      w->follow(wc); // anchored at once, as the worker anchors it
    }
    for (int i = 0; i < 20; ++i)
      tick();
    r.ents = w->vehicles()->entities();
    r.stats = read_or<std::string>(app, "physics.stats.vehicles", "");
    if (ww) {
      EXPECT_EQ(ww->error(), "");
      r.steps = ww->steps();
      r.captures = captures.load();
      ww.reset();
      EXPECT_FALSE(w->deferred()); // handed back synchronous
    }
    return r;
  };
  const result plain = go(mode::plain);
  ASSERT_EQ(plain.ents.size(), 28u);
  EXPECT_NE(plain.x0, "");
  std::vector<std::pair<const char *, mode>> holons = {{"frame", mode::frame}};
  if (world_worker::available())
    holons.push_back({"thread", mode::thread});
  for (const auto &[name, m] : holons) {
    const result got = go(m);
    ASSERT_EQ(got.ents.size(), plain.ents.size()) << name;
    for (std::size_t i = 0; i < plain.ents.size(); ++i) {
      const entity_info &a = plain.ents[i], &b = got.ents[i];
      EXPECT_EQ(a.id, b.id) << name;
      EXPECT_TRUE(a.placed && b.placed) << name << " " << a.id;
      EXPECT_EQ(a.x, b.x) << name << " " << a.id; // bit for bit
      EXPECT_EQ(a.y, b.y) << name << " " << a.id;
      EXPECT_EQ(a.yaw, b.yaw) << name << " " << a.id;
      EXPECT_EQ(a.speed, b.speed) << name << " " << a.id;
    }
    EXPECT_EQ(got.x0, plain.x0) << name; // keys: all, written on this thread by publish_due
    EXPECT_EQ(got.stats, plain.stats) << name;
    EXPECT_EQ(got.steps, 40u * cvc::kSimTickQuanta) << name;
    EXPECT_GE(got.captures, static_cast<int>(got.steps)) << name;
  }
}

// OW7h (ARIADNE_WORLDS.md §18.11): a headless runtime's own world in a local holon of its own
// (AppRuntime::set_world_holon, as pycvc's AriApp asks), stepped in drain() where follow() was, or
// on a thread of its own between drains. The same 28 vehicles through a restart as the plain
// follow, bit for bit, and the same keys, with the runtime's own calls: step_world, a drain,
// restart_world (which holds the world itself). A holon anchors a restarted world at once, so the
// plain run follows it right after its restart, as StepsTheWorldAsTheHostsFollowWould's does.
TEST(AriadneWorldWorker, AHeadlessRuntimeStepsItsWorldInAHolonOfItsOwn) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "a holon's world needs Jolt";
  std::string doc = fleet_bench_doc("");
  const std::string arch = "      humvee: { vehicle: humvee, controllers: [nav@1, none] }\n";
  doc.insert(
      doc.find(arch) + arch.size(),
      "    start:\n"
      "      - { fleet: kin, archetype: humvee, plant: kinematic, count: 24, spawn: opposed, "
      "seed: 3, rally: { count: 4 }, policy: builtin, keys: all }\n"
      "      - { fleet: rig, archetype: humvee, plant: jolt, count: 4, seed: 5, "
      "policy: builtin, keys: summary }\n");
  doc.insert(doc.find("scene:\n") + 7, "  clock: { paused: true }\n");
  const fs::path path = write_doc("headless_holon", doc);
  using wh = AppRuntime::world_holon;
  struct result {
    std::vector<entity_info> ents;
    std::string stats, x0, x1;
    std::uint64_t steps = 0, tick = 0;
  };
  const auto go = [&](wh m) {
    result r;
    cvc::app app;
    AppRuntime art(app, "");
    art.set_world_holon(m);
    EXPECT_EQ(art.world_holon_mode(), m);
    art.load(path.string());
    art.drain(); // the holon is made here, or the world anchored
    SceneWorld *w = art.scene_world();
    if (!w || !w->vehicles()) {
      ADD_FAILURE() << "no world";
      return r;
    }
    world_worker *ww = art.running_worker();
    EXPECT_EQ(ww != nullptr, m != wh::none);
    if (ww) {
      EXPECT_EQ(ww->threaded(), m == wh::thread);
      EXPECT_TRUE(w->deferred());
    }
    const std::string key = "entities." + std::to_string(w->vehicles()->entities().at(0).id);
    const auto tick = [&] {
      art.step_world(cvc::kSimTickQuanta); // the paused clock's quanta, run by the next drain
      art.drain();
      if (ww && ww->threaded())
        EXPECT_TRUE(ww->wait_caught_up(60.0)) << ww->error();
    };
    for (int i = 0; i < 20; ++i)
      tick();
    art.drain(); // what a holon's thread ran is published by the next drain
    r.x0 = read_or<std::string>(app, key + ".x", "");
    EXPECT_TRUE(art.restart_world());
    if (!ww)
      w->follow(app.world_clock()); // anchored at once, as its holon anchors it
    for (int i = 0; i < 20; ++i)
      tick();
    art.drain();
    r.x1 = read_or<std::string>(app, key + ".x", "");
    {
      const world_worker::frame_lock held = art.lock_world();
      r.ents = w->vehicles()->entities();
      if (ww) {
        EXPECT_EQ(ww->error(), "");
        r.steps = ww->steps();
        r.tick = ww->local_holon().tick();
        EXPECT_EQ(r.tick, app.world_clock().tick());
      }
    }
    r.stats = read_or<std::string>(app, "physics.stats.vehicles", "");
    if (ww) {
      art.set_world_holon(wh::none); // the holon goes; the world back on the drain
      EXPECT_EQ(art.running_worker(), nullptr);
      EXPECT_FALSE(w->deferred());
    }
    return r;
  };
  const result plain = go(wh::none);
  ASSERT_EQ(plain.ents.size(), 28u);
  EXPECT_NE(plain.x0, "");
  EXPECT_NE(plain.x1, "");
  std::vector<std::pair<const char *, wh>> holons = {{"frame", wh::frame}};
  if (world_worker::available())
    holons.push_back({"thread", wh::thread});
  for (const auto &[name, m] : holons) {
    const result got = go(m);
    ASSERT_EQ(got.ents.size(), plain.ents.size()) << name;
    for (std::size_t i = 0; i < plain.ents.size(); ++i) {
      const entity_info &a = plain.ents[i], &b = got.ents[i];
      EXPECT_EQ(a.id, b.id) << name;
      EXPECT_EQ(a.x, b.x) << name << " " << a.id; // bit for bit
      EXPECT_EQ(a.y, b.y) << name << " " << a.id;
      EXPECT_EQ(a.yaw, b.yaw) << name << " " << a.id;
      EXPECT_EQ(a.speed, b.speed) << name << " " << a.id;
    }
    EXPECT_EQ(got.x0, plain.x0) << name;
    EXPECT_EQ(got.x1, plain.x1) << name;
    EXPECT_EQ(got.stats, plain.stats) << name;
    EXPECT_EQ(got.steps, 40u * cvc::kSimTickQuanta) << name;
  }
}

// OW7h: a host thread that holds the world may take it again (a Python call inside a frame that
// holds it) and holds it until its last lock goes; the worker steps none of it meanwhile, and
// another thread waits for it.
TEST(AriadneWorldWorker, AHostThreadMayHoldTheWorldTwice) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "a holon's world needs Jolt";
  if (!world_worker::available())
    GTEST_SKIP() << "no threads in this build";
  std::string doc = fleet_bench_doc("");
  doc.insert(doc.find("scene:\n") + 7, "  clock: { paused: true }\n");
  cvc::app app;
  AppRuntime art(app, "");
  art.set_world_holon(AppRuntime::world_holon::thread);
  art.load(write_doc("hold_twice", doc).string());
  art.drain();
  world_worker *ww = art.running_worker();
  ASSERT_NE(ww, nullptr);
  ASSERT_TRUE(ww->threaded());
  const std::uint64_t before = ww->steps();
  std::atomic<bool> other{false};
  std::thread t;
  {
    world_worker::frame_lock outer = art.lock_world();
    {
      world_worker::frame_lock inner = art.lock_world(); // at once: this thread holds it
      app.world_clock().advance_ticks(cvc::kSimTickQuanta);
      t = std::thread([&] {
        world_worker::frame_lock theirs = art.lock_world();
        other = true;
      });
      std::this_thread::sleep_for(std::chrono::milliseconds(60));
      EXPECT_EQ(ww->steps(), before) << "held: the worker steps none";
      EXPECT_FALSE(other.load()) << "held: another thread waits";
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    EXPECT_EQ(ww->steps(), before) << "the outer lock still holds it";
    EXPECT_FALSE(other.load());
  }
  t.join();
  EXPECT_TRUE(other.load());
  EXPECT_TRUE(ww->wait_caught_up(60.0)) << ww->error();
  EXPECT_EQ(ww->steps(), before + cvc::kSimTickQuanta);
}

// A host that steps a world itself (arisrv, whose holon steps its server document's world) gives
// the runtime a hold of its own (world_worker::make_hold, AppRuntime::set_world_hold): lock_world()
// takes it with no worker behind it, again at once on a thread that holds it, and another thread
// waits until the last of them goes. Without a hold or a worker, lock_world() holds nothing.
TEST(AriadneWorldWorker, AHostsOwnHoldIsTheWorldsLock) {
  if (!world_worker::available())
    GTEST_SKIP() << "no threads in this build";
  cvc::app app;
  AppRuntime art(app, "");
  EXPECT_FALSE(art.world_held());
  {
    world_worker::frame_lock none = art.lock_world(); // nothing to hold: no worker, no hold
    std::atomic<bool> other{false};
    std::thread t([&] {
      world_worker::frame_lock theirs = art.lock_world();
      other = true;
    });
    t.join();
    EXPECT_TRUE(other.load()) << "an empty lock holds nothing";
  }
  const std::shared_ptr<world_worker::hold_state> hold = world_worker::make_hold();
  art.set_world_hold(hold);
  EXPECT_TRUE(art.world_held());
  std::atomic<bool> other{false};
  std::thread t;
  {
    world_worker::frame_lock outer(hold); // the host's step
    {
      world_worker::frame_lock inner = art.lock_world(); // at once: this thread holds it
      t = std::thread([&] {
        world_worker::frame_lock theirs = art.lock_world(); // another thread's call
        other = true;
      });
      std::this_thread::sleep_for(std::chrono::milliseconds(60));
      EXPECT_FALSE(other.load()) << "held: another thread waits";
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    EXPECT_FALSE(other.load()) << "the outer lock still holds it";
  }
  t.join();
  EXPECT_TRUE(other.load()) << "let go: the other thread takes it";
  art.set_world_hold(nullptr);
  EXPECT_FALSE(art.world_held());
}

// OW7e (ARIADNE_WORLDS.md §18.11): the host's local holon has participants. One joins a local room
// (no relay: the room tree on the host's own app) and proposes a walk; server_pump with advance
// false takes it into the holon and writes its pose back each frame, while the worker alone steps
// the holon, on the frame's thread or its own. The participant walks across the scene's terrain at
// its pace, and the room tree has its pose at the holon's tick.
TEST(AriadneWorldWorker, AParticipantWalksInTheHostsLocalHolon) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "a holon's world needs Jolt";
  LoadResult loaded = fresh_load(kScene);
  ASSERT_TRUE(loaded.ok) << loaded.error;
  std::vector<bool> modes = {false};
  if (world_worker::available())
    modes.push_back(true);
  for (const bool threaded : modes) {
    SCOPED_TRACE(threaded ? "on its own thread" : "on the frame's thread");
    cvc::app app;
    std::unique_ptr<SceneWorld> w =
        SceneWorld::from_scene(app, loaded.scene, "", "physics", nullptr);
    ASSERT_NE(w, nullptr);
    cvc::world_clock &wc = app.world_clock();
    world_worker::options o;
    o.threaded = threaded;
    world_worker ww(*w, wc, o);
    holon &h = ww.local_holon();
    const std::string room = "local";
    conference::room_join(app, room, "me");
    avatar_intent walk;
    walk.move = cvc::physics::vec3{1.0, 0.0, 0.0};
    write_intent(app, room, "me", walk);
    cvc::physics::vec3 first{};
    bool placed = false;
    for (int frame = 0; frame < 40; ++frame) { // 2.3 s, a navigator's tick a frame
      wc.advance_ticks(cvc::kSimTickQuanta);
      if (threaded)
        ASSERT_TRUE(ww.wait_caught_up(60.0)) << ww.error();
      world_worker::frame_lock held = ww.lock();
      if (!threaded)
        ww.catch_up();
      const std::uint64_t before = h.tick();
      server_pump(h, app, room, -1.0, true, 1.0, /*advance=*/false);
      ASSERT_EQ(h.tick(), before) << "the pump steps nothing: the worker does";
      ASSERT_EQ(h.tick(), wc.tick());
      w->publish_due();
      if (!placed && h.has_participant("me")) {
        first = h.state("me").position;
        placed = true;
      }
    }
    ASSERT_TRUE(placed);
    world_worker::frame_lock held = ww.lock();
    const cvc::physics::body_state now = h.state("me");
    const double walked = now.position.x - first.x;
    const double seconds = 39.0 * cvc::kSimTickQuanta * wc.fixed_dt(); // placed after frame 1
    EXPECT_GT(walked, 0.6 * seconds) << "it walks +x at about 1 m/s";
    EXPECT_LT(walked, 1.2 * seconds);
    EXPECT_LT(std::fabs(now.position.y - first.y), 0.2);
    cvc::physics::body_state tree;
    std::uint64_t at = 0;
    ASSERT_TRUE(read_pose(app, room, "me", tree, at));
    EXPECT_EQ(at, h.tick()) << "the room tree has the holon's pose, at its tick";
    EXPECT_NEAR(tree.position.x, now.position.x, 1e-6);
    EXPECT_EQ(ww.error(), "");
  }
}

// humanoid@1 in the host's local holon (OW7e/OW7f, ARIADNE_WORLDS.md section 18.12): with no
// relay, a world whose rules make the person a G1 walks its user as the robot, in MuJoCo, on the
// worker's holon, driven through server_pump as a local user is; the room tree has the robot's
// joint block. The scene's ground is a plane at z = 0, as the robot's own floor is.
TEST(AriadneWorldWorker, AG1WalksInTheHostsLocalHolon) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "a holon's world needs Jolt";
  if (!cvc::physics::g1_walker::available() || std::string(CVC_MUJOCO_MENAGERIE_DIR).empty())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  // The local holon's config is the worker's own; the robot's model is found through the
  // environment, as a host without a setting finds it. Put back as it was once the worker (made
  // after this, so gone before it) has handed its world back.
  struct menagerie_env {
    std::string was;
    bool had = false;
    menagerie_env() {
      if (const char *e = std::getenv("CVC_MUJOCO_MENAGERIE")) {
        was = e;
        had = true;
      }
      set(CVC_MUJOCO_MENAGERIE_DIR);
    }
    ~menagerie_env() { set(had ? was.c_str() : nullptr); }
    static void set(const char *v) {
#ifdef _WIN32
      _putenv_s("CVC_MUJOCO_MENAGERIE", v ? v : "");
#else
      if (v)
        setenv("CVC_MUJOCO_MENAGERIE", v, 1);
      else
        unsetenv("CVC_MUJOCO_MENAGERIE");
#endif
    }
  } menagerie;
  LoadResult loaded = fresh_load(R"(
scene:
  physics: {}
  nodes:
    - node: ground
      source: { plane: { size: 60 } }
      body: static
)");
  ASSERT_TRUE(loaded.ok) << loaded.error;
  cvc::app app;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, loaded.scene, "", "physics", nullptr);
  ASSERT_NE(w, nullptr);
  cvc::world_clock &wc = app.world_clock();
  world_worker::options o;
  o.threaded = false;
  world_worker ww(*w, wc, o);
  holon &h = ww.local_holon();
  const std::string room = "local";
  world_rules rules = default_world_rules();
  rules.controllers.push_back(
      avatar_controller{"humanoid@1", "humanoid", 1, {{"max_vx", 1.0}, {"walk_speed", 0.8}}});
  rules.archetypes[0].controllers = {"humanoid@1"};
  rules.archetypes[0].body = avatar_body{35.0, 0.45, 1.32};
  conference::write_room_rules(app, room, rules);
  conference::room_join(app, room, "me");
  avatar_intent walk;
  walk.move = cvc::physics::vec3{0.6, 0.0, 0.0};
  write_intent(app, room, "me", walk);
  cvc::physics::vec3 first{};
  bool placed = false;
  const int frames = 90; // 5.25 s, a navigator's tick a frame
  for (int frame = 0; frame < frames; ++frame) {
    wc.advance_ticks(cvc::kSimTickQuanta);
    world_worker::frame_lock held = ww.lock();
    ww.catch_up();
    server_pump(h, app, room, -1.0, true, 1.0, /*advance=*/false);
    w->publish_due();
    if (!placed && h.has_participant("me")) {
      first = h.state("me").position;
      placed = true;
    }
  }
  ASSERT_TRUE(placed);
  world_worker::frame_lock held = ww.lock();
  const cvc::physics::g1_walker *g = h.walker("me");
  ASSERT_NE(g, nullptr) << "the user is a robot";
  const cvc::physics::body_state now = h.state("me");
  const double walked = now.position.x - first.x;
  const double seconds = (frames - 1) * cvc::kSimTickQuanta * wc.fixed_dt();
  std::printf("humanoid in a local holon: %.3f m in %.2f s at 0.6 m/s asked, %.3f m across, the "
              "robot at %.3f s\n",
              walked, seconds, now.position.y - first.y, g->time());
  EXPECT_GT(walked, 0.75 * 0.6 * seconds);
  EXPECT_LT(walked, 1.15 * 0.6 * seconds);
  EXPECT_LT(std::fabs(now.position.y - first.y), 0.3);
  EXPECT_FALSE(g->fallen());
  // No relay: its joints are the local holon's own robot's, which the host's view draws from
  // (holon::humanoid_pose); nothing goes into the local room's tree for them.
  humanoid_pose joints;
  ASSERT_TRUE(h.humanoid_pose("me", joints));
  EXPECT_EQ(joints.tick, h.tick());
  EXPECT_EQ(joints.joints.size(), 29u);
  EXPECT_EQ(app.root().findDescendant(conference::room_participant_path(room, "me") + ".joints"),
            nullptr);
  EXPECT_EQ(ww.error(), "");
}

// OW7e's cost: a fleet's world followed by its host, against the same world in a holon on the
// frame's thread (catch_up and publish_due where follow() was), alternating runs. Prints the mean
// per frame of each; runs only with CVC_FLEET_BENCH=1 (CVC_FLEET_BENCH_N: the fleet, 200).
TEST(AriadneWorldWorker, TheFrameThreadHolonCostsWhatFollowDoes) {
  REQUIRE_YAML();
  if (!std::getenv("CVC_FLEET_BENCH"))
    GTEST_SKIP() << "a benchmark: set CVC_FLEET_BENCH=1";
  if (!jolt())
    GTEST_SKIP() << "a holon's world needs Jolt";
  const char *nenv = std::getenv("CVC_FLEET_BENCH_N");
  const int n = nenv ? std::atoi(nenv) : 200;
  std::string doc = fleet_bench_doc("");
  const std::string arch = "      humvee: { vehicle: humvee, controllers: [nav@1, none] }\n";
  doc.insert(doc.find(arch) + arch.size(),
             "    start:\n      - { fleet: city, archetype: humvee, plant: kinematic, count: " +
                 std::to_string(n) +
                 ", spawn: opposed, seed: 7, rally: { count: 16 }, policy: builtin, keys: "
                 "summary }\n");
  doc.insert(doc.find("scene:\n") + 7, "  clock: { paused: true }\n");
  const fs::path path = write_doc("frame_holon_bench", doc);
  using clk = std::chrono::steady_clock;
  const auto run = [&](bool holon_on_frame) {
    cvc::app app;
    AppRuntime art(app, "");
    art.load(path.string());
    art.drain();
    SceneWorld *w = art.scene_world();
    if (!w || !w->vehicles())
      return -1.0;
    art.set_world_external(true);
    cvc::world_clock &wc = app.world_clock();
    std::unique_ptr<world_worker> ww;
    if (holon_on_frame) {
      world_worker::options o;
      o.threaded = false;
      ww = std::make_unique<world_worker>(*w, wc, o);
    }
    const auto frame = [&] {
      wc.advance_ticks(cvc::kSimTickQuanta);
      if (ww) {
        ww->catch_up();
        w->publish_due();
      } else {
        w->follow(wc);
      }
      art.drain();
    };
    for (int i = 0; i < 20; ++i)
      frame();
    const int frames = 300;
    const auto t0 = clk::now();
    for (int i = 0; i < frames; ++i)
      frame();
    return std::chrono::duration<double, std::milli>(clk::now() - t0).count() / frames;
  };
  double plain = 0.0, holon = 0.0;
  for (int pass = 0; pass < 2; ++pass) {
    plain += run(false) / 2.0;
    holon += run(true) / 2.0;
  }
  std::printf("[frame holon] kinematic n=%d: follow %.3f ms a frame, the holon on the frame's "
              "thread %.3f ms (%+.1f%%)\n",
              n, plain, holon, plain > 0.0 ? 100.0 * (holon - plain) / plain : 0.0);
  EXPECT_GT(plain, 0.0);
  EXPECT_GT(holon, 0.0);
}

// A scene's clock: { max_lag } on the frame's thread (every single-threaded host, native or
// browser): the catch-up one frame may run, at 1x and growing with the speed, the rest of a
// stall dropped and said. Unset, the clock keeps the catch-up its host gave it.
TEST(AriadneSceneWorld, TheScenesMaxLagIsTheCatchUpAFrameMayRun) {
  const auto stall = [](double max_lag, double scale) {
    cvc::app app;
    SceneClock c;
    c.present = true;
    c.scale = scale;
    c.max_lag = max_lag;
    SceneClockDriver clock(app, c);
    clock.drive(0.0);        // binds the clock
    return clock.drive(1.0); // a frame a second late
  };
  const cvc::world_clock::step_result at1 = stall(0.1, 1.0);
  EXPECT_EQ(at1.steps, 12) << "0.1 s at 120 Hz";
  EXPECT_EQ(at1.steps + at1.dropped_steps, 120u);
  const cvc::world_clock::step_result fast = stall(0.1, 3.6);
  EXPECT_EQ(fast.steps, 48) << "four times as many at 3.6x";
  EXPECT_GT(fast.dropped_steps, 0u);
  EXPECT_EQ(stall(0.0, 1.0).steps, cvc::world_clock::config{}.max_steps_per_advance)
      << "unset: the clock's own";
}

// The same max_lag on a worker: how far the world may trail its clock before behind() tells the
// host to hold its clock, growing with the speed. A lag that is no catch-up is refused, and the
// world stays on its host's thread; so does every world in a build without threads.
TEST(AriadneWorldWorker, TheWorldMayTrailItsClockByMaxLag) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "a holon's world needs Jolt";
  LoadResult r = fresh_load(kScene);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", nullptr);
  ASSERT_NE(w, nullptr);
  cvc::world_clock &wc = app.world_clock();
  if (!world_worker::available()) {
    EXPECT_THROW({ world_worker none(*w, wc); }, std::runtime_error);
    EXPECT_FALSE(w->deferred());
    GTEST_SKIP() << "no threads: the world steps on its host's frame";
  }
  for (const double bad : {0.0, -1.0, cvc::kSimCatchupMax + 1.0, std::nan("")}) {
    world_worker::options o;
    o.max_lag = bad;
    EXPECT_THROW({ world_worker refused(*w, wc, o); }, std::runtime_error) << bad;
    EXPECT_FALSE(w->deferred()) << "a refused worker leaves the world on its host";
  }
  world_worker::options o;
  o.max_lag = 0.05;
  world_worker ww(*w, wc, o);
  EXPECT_EQ(ww.max_lag_quanta(), 6u) << "0.05 s at 120 Hz";
  {
    const world_worker::frame_lock held = ww.lock(); // the worker steps nothing while it is held
    wc.advance_ticks(5);
    EXPECT_EQ(ww.lag(), 5u);
    EXPECT_FALSE(ww.behind());
    wc.advance_ticks(1);
    EXPECT_TRUE(ww.behind()) << "6 quanta behind: the host holds its clock";
    wc.set_scale(3.6);
    EXPECT_EQ(ww.max_lag_quanta(), 24u) << "four times as many at 3.6x";
    EXPECT_FALSE(ww.behind());
  }
  EXPECT_TRUE(ww.wait_caught_up(60.0)) << ww.error();
  EXPECT_EQ(ww.lag(), 0u);
  EXPECT_EQ(ww.steps(), 6u);
}

TEST(AriadneWorldGym, KinematicBoxesTouchWhenTheyOverlap) {
  REQUIRE_YAML();
  // Two kinematic boxes make no contact in the physics world: entities() finds their overlaps
  // (in a grid as wide as the largest box). Two placed nose to tail overlapping, a third alone, and
  // a pair side by side across a cell's edge.
  gym_options o;
  o.max_steps = 0;
  const auto at = [](double x, double y, double yaw) {
    entity_spec s;
    s.plant = "kinematic";
    s.controller = "none";
    s.placed = true;
    s.x = x;
    s.y = y;
    s.yaw = yaw;
    return s;
  };
  o.agents = {at(0.0, 0.0, 0.0), at(3.0, 0.5, 0.3), at(40.0, 40.0, 0.0), at(-20.0, 9.9, 0.0),
              at(-20.0, 11.6, 0.0)};
  WorldGym gym(write_doc("kinematic_touch", gym_doc(false, false)).string(), o);
  gym.reset(1);
  const std::vector<entity_info> es = gym.vehicles().entities();
  ASSERT_EQ(es.size(), 5u);
  EXPECT_TRUE(es[0].vehicle_contact);
  EXPECT_TRUE(es[1].vehicle_contact);
  EXPECT_FALSE(es[2].vehicle_contact);
  EXPECT_TRUE(es[3].vehicle_contact); // 1.7 m apart, side by side: a Humvee is 2.2 m wide
  EXPECT_TRUE(es[4].vehicle_contact);
}

namespace {
// kDrivable's square with the humvee on the kinematic plant, as traffic.ari's trucks are.
const char *kKinematicDrivable = R"(
world:
  vehicles:
    archetypes:
      humvee:
        vehicle: humvee
        plant: kinematic
        controllers: [nav@1, none, external]
        drivable: true
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [160, 160, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";

// The command the relay sets after a step for a driver's next navigator tick (holon's drive).
void command_after(cvc::ariadne::kinematic_vehicle &m, const cvc::ariadne::kinematic_drive &k,
                   const avatar_intent &in, double dt) {
  holon::drive_envelope env;
  env.max_steer = k.max_steer;
  env.max_accel = k.max_accel;
  env.max_decel = k.max_decel;
  const double speed = m.vx * std::cos(m.box[3]) + m.vy * std::sin(m.box[3]);
  const holon::drive_cmd c =
      holon::drive_command(in, env, speed, static_cast<double>(k.tick_steps) * dt);
  m.steer_cmd = c.steer;
  m.accel_cmd = c.accel;
}
} // namespace

// The vehicle a client drives, run as the relay's world runs it (ARIADNE_WORLDS.md section 18.5,
// OW5b): on the kinematic plant, the room's entities carry its numbers and the clock ticks its
// navigator ticks on (WorldVehicles::kinematics), and a model stepped on the same drive axes at
// the same ticks (kinematic_vehicle_step, the command after each step) stays on the relay's
// vehicle through throttle, a turn, the brake and reverse.
TEST(AriadneOneWorld, AClientRunsTheVehicleItDrivesAsTheWorldDoes) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, kKinematicDrivable);
  ASSERT_TRUE(r.ok) << r.error;
  {
    const Value *world = find_world_block(r);
    ASSERT_NE(world, nullptr);
    world_rules rules = default_world_rules();
    ASSERT_EQ(parse_world_block(*world, rules), "");
    r.scene.vehicles = rules.vehicles;
  }
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles &v = *w->vehicles();
  w->sync(&warnings);
  const std::uint64_t id = spawn_kind(v, "humvee", -40.0, 0.0);
  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  cvc::physics::body_state feet;
  feet.position = {-40.0, 3.0, 0.0};
  h.add_participant("ann", false, feet);
  for (int i = 0; i < 30; ++i)
    h.advance(1.0 / 60.0);
  ASSERT_TRUE(h.get_in("ann", id, &why)) << why;
  const double dt = h.clock().fixed_dt();
  for (int i = 0; i < 20; ++i) // the driver's command set, the navigator ticked on a clock tick
    h.advance(dt);

  cvc::ariadne::kinematic_drive k;
  ASSERT_TRUE(v.kinematics(id, k));
  EXPECT_TRUE(k.valid());
  EXPECT_EQ(k.tick_steps, v.steps_per_tick());
  bool carried = false;
  for (const conference::room_entity &e : conference::room_entities_of(v))
    if (e.id == id) {
      carried = true;
      EXPECT_EQ(e.drive, k) << "the room's entities carry it";
    }
  EXPECT_TRUE(carried);

  // From where the relay has it (at rest: exact), on the same drive axes at each tick.
  cvc::ariadne::kinematic_vehicle m =
      cvc::ariadne::kinematic_vehicle_at(k, h.state("ann"), h.tick(), dt);
  const auto axes = [](int step) {
    avatar_intent in;
    in.steer = 0.0;
    in.throttle = 0.0;
    in.brake = 0.0;
    if (step < 240) {
      in.throttle = 1.0;
    } else if (step < 480) {
      in.throttle = 1.0;
      in.steer = 0.5;
    } else if (step < 600) {
      in.throttle = 0.5;
      in.steer = -1.0;
    } else if (step < 840) {
      in.brake = 1.0;
    } else {
      in.throttle = -1.0;
    }
    return in;
  };
  double worst = 0.0, top = 0.0;
  const cvc::physics::vec3 start = h.state("ann").position;
  for (int step = 0; step < 1080; ++step) {
    const avatar_intent in = axes(step);
    h.set_intent("ann", in);
    const std::uint64_t before = h.tick();
    h.advance(dt);
    for (std::uint64_t t = before + 1; t <= h.tick(); ++t) {
      cvc::ariadne::kinematic_vehicle_step(m, k, t, dt);
      command_after(m, k, in, dt);
    }
    const cvc::physics::body_state relay = h.state("ann");
    worst = std::max(worst, std::hypot(m.box[0] - relay.position.x, m.box[1] - relay.position.y));
    top = std::max(top, std::hypot(relay.linear_velocity.x, relay.linear_velocity.y));
  }
  const cvc::physics::body_state end = h.state("ann");
  std::printf("  the model on the relay's vehicle: %.6f m at worst over 9 s (top %.2f m/s, "
              "%.1f m from the start, speed at the end %.2f m/s)\n",
              worst, top, std::hypot(end.position.x - start.x, end.position.y - start.y), m.speed);
  EXPECT_GT(top, 5.0) << "it drove";
  EXPECT_LT(m.speed, -0.5) << "and backed up at the end";
  EXPECT_LT(worst, 0.01) << "step for step";
}

// A kinematic vehicle placed from the relay's samples mid-turn (OW5r): every 4 ticks, as the holon
// places it, mostly part-way through a navigator tick (12 steps). The relay's box goes on a line
// between the bicycle's boxes at the tick's ends, its yaw too, so the sample's yaw rate gives the
// whole tick; a model placed from it turns through the rest of the tick, and its bicycle starts
// the next tick at the relay's heading. Placed without it (a relay before OW5n), its box goes
// straight to the tick's end and its next tick starts at the heading the sample had, off by the
// rest of the tick's turn. The gap a sample finds is measured, through the turns.
TEST(AriadneOneWorld, AClientPlacesAKinematicVehicleFromSamplesMidTurn) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, kKinematicDrivable);
  ASSERT_TRUE(r.ok) << r.error;
  {
    const Value *world = find_world_block(r);
    ASSERT_NE(world, nullptr);
    world_rules rules = default_world_rules();
    ASSERT_EQ(parse_world_block(*world, rules), "");
    r.scene.vehicles = rules.vehicles;
  }
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles &v = *w->vehicles();
  w->sync(&warnings);
  const std::uint64_t id = spawn_kind(v, "humvee", -40.0, 0.0);
  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  cvc::physics::body_state feet;
  feet.position = {-40.0, 3.0, 0.0};
  h.add_participant("ann", false, feet);
  for (int i = 0; i < 30; ++i)
    h.advance(1.0 / 60.0);
  ASSERT_TRUE(h.get_in("ann", id, &why)) << why;
  const double dt = h.clock().fixed_dt();
  for (int i = 0; i < 20; ++i)
    h.advance(dt);
  cvc::ariadne::kinematic_drive k;
  ASSERT_TRUE(v.kinematics(id, k));
  // Through the pose stream, as a client gets it (its angular velocity since OW5n).
  pose_stream_encoder enc;
  pose_stream_decoder dec;
  const auto sample = [&]() {
    pose_subject s;
    s.pid = "ann";
    s.state = h.state("ann");
    const cvc::pose_snapshot snap = enc.encode(h.tick(), {s}, 0);
    enc.commit();
    std::vector<pose_sample> got;
    EXPECT_TRUE(dec.decode(snap, got));
    return got.empty() ? cvc::physics::body_state{} : got.front().state;
  };
  const auto spinless = [](cvc::physics::body_state s) {
    s.angular_velocity = {};
    return s;
  };
  cvc::physics::body_state now = sample();
  cvc::ariadne::kinematic_vehicle spun = cvc::ariadne::kinematic_vehicle_at(k, now, h.tick(), dt);
  cvc::ariadne::kinematic_vehicle straight =
      cvc::ariadne::kinematic_vehicle_at(k, spinless(now), h.tick(), dt);
  double worst_spun = 0.0, worst_straight = 0.0, fastest_turn = 0.0;
  int mid_tick = 0, samples = 0;
  for (int step = 0; step < 720; ++step) {
    avatar_intent in;
    in.steer = step < 120 ? 0.0 : step < 360 ? 0.6 : step < 480 ? -1.0 : 0.3;
    in.throttle = 1.0;
    in.brake = 0.0;
    h.set_intent("ann", in);
    const std::uint64_t before = h.tick();
    h.advance(dt);
    for (std::uint64_t t = before + 1; t <= h.tick(); ++t) {
      cvc::ariadne::kinematic_vehicle_step(spun, k, t, dt);
      command_after(spun, k, in, dt);
      cvc::ariadne::kinematic_vehicle_step(straight, k, t, dt);
      command_after(straight, k, in, dt);
    }
    if (h.tick() % 4 != 0)
      continue;
    // The gap the sample finds, then the model placed from it with the command for the next tick.
    const cvc::physics::body_state relay = h.state("ann");
    fastest_turn = std::max(fastest_turn, std::fabs(relay.angular_velocity.z));
    worst_spun = std::max(
        worst_spun, std::hypot(spun.box[0] - relay.position.x, spun.box[1] - relay.position.y));
    worst_straight = std::max(worst_straight, std::hypot(straight.box[0] - relay.position.x,
                                                         straight.box[1] - relay.position.y));
    ++samples;
    now = sample();
    spun = cvc::ariadne::kinematic_vehicle_at(k, now, h.tick(), dt);
    straight = cvc::ariadne::kinematic_vehicle_at(k, spinless(now), h.tick(), dt);
    if (spun.sub != k.tick_steps)
      ++mid_tick;
    command_after(spun, k, in, dt);
    command_after(straight, k, in, dt);
  }
  std::printf("  OW5R a kinematic Humvee placed from %d samples (%d mid-tick), turning at up to "
              "%.2f rad/s: %.4f m off at a sample with the sample's yaw rate, %.4f m without\n",
              samples, mid_tick, fastest_turn, worst_spun, worst_straight);
  EXPECT_GT(fastest_turn, 0.3) << "it turned";
  EXPECT_GT(mid_tick, samples / 2) << "most samples fall part-way through a tick";
  EXPECT_LT(worst_spun, 0.6 * worst_straight) << "the rest of the tick's turn";
  EXPECT_LT(worst_spun, 0.01);
}

namespace {
// A world whose ground the room scene cannot carry: a 1 m dome of terrain (a heightfield) over a
// flat slab, which it can.
const char *kDomeWorld = R"(meta: { name: dome, min_libcvc: "0.0.0" }
scene:
  physics: {}
  nodes:
    - node: slab
      source: { box: { size: [40, 40, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
    - node: dome
      source:
        heightfield:
          size: 20
          resolution: 41
          layers:
            - { kind: dome, amplitude: 1.0, radius: 6 }
      body: static
)";

// Where a client standing at the dome's top settles after 3 s, with a world_replica or without.
struct dome_stand {
  bool ready = false;
  std::string status;
  double z = 0.0;
};
dome_stand stand_on_dome(const std::string &doc, const conference::room_world_source &source,
                         bool replica) {
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_file(app, doc);
  EXPECT_TRUE(r.ok) << r.error;
  const std::string room = "dome";
  conference::write_room_world(app, room, conference::room_world_from_scene(r.scene));
  conference::write_room_world_source(app, room, source);
  conference::room_join(app, room, "ann");
  cvc::physics::body_state feet;
  feet.position = {0.0, 0.0, 2.5};
  write_pose(app, room, "ann", feet, 100);
  holon client(holon_role::client, room_holon_config());
  world_replica world;
  for (int i = 0; i < 180; ++i)
    client_pump(client, app, room, "ann", 1.0 / 60.0, nullptr, replica ? &world : nullptr);
  dome_stand out;
  out.ready = world.ready();
  out.status = world.status();
  out.z = client.state("ann").position.z;
  return out;
}
} // namespace

// The same world on a client (ARIADNE_WORLDS.md section 18.5, OW5c): the room names the document
// the relay runs (room_world_source), and a client holding the same document (the same SHA-256)
// builds its statics from it (world_replica): it stands on the terrain the room scene could not
// carry, as the relay's avatar does. Without it, or with another document under that name, the
// statics are the room scene's, and the walk stands on the slab under it.
TEST(AriadneOneWorld, AClientBuildsTheWorldFromTheRelaysDocument) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  namespace fs = std::filesystem;
  const TempPath dir("cvc_ow5c_world_replica");
  fs::create_directories(dir);
  const fs::path doc = dir / "dome.ari";
  {
    std::ofstream out(doc, std::ios::binary);
    out << kDomeWorld;
  }
  const conference::room_world_source source{doc.string(), conference::file_sha256(doc.string())};
  ASSERT_EQ(source.sha256.size(), 64u);
  {
    cvc::app app;
    conference::write_room_world_source(app, "dome", source);
    conference::room_world_source back;
    ASSERT_TRUE(conference::read_room_world_source(app, "dome", back));
    EXPECT_EQ(back, source) << "round-trips";
  }

  const dome_stand built = stand_on_dome(doc.string(), source, true);
  const dome_stand scene = stand_on_dome(doc.string(), source, false);
  conference::room_world_source other = source;
  other.sha256[0] = other.sha256[0] == '0' ? '1' : '0';
  const dome_stand differs = stand_on_dome(doc.string(), other, true);
  std::printf("  on the dome's top: from the document z %.2f (%s); from the room scene z %.2f; "
              "another document z %.2f (%s)\n",
              built.z, built.status.c_str(), scene.z, differs.z, differs.status.c_str());
  EXPECT_TRUE(built.ready);
  EXPECT_NEAR(built.z, 1.0, 0.1) << "on the terrain, as the relay's avatar stands";
  EXPECT_NEAR(scene.z, 0.0, 0.1) << "the room scene has the slab alone";
  EXPECT_FALSE(differs.ready);
  EXPECT_NE(differs.status.find("SHA-256"), std::string::npos) << differs.status;
  EXPECT_NEAR(differs.z, 0.0, 0.1) << "not the relay's document: the room scene's statics";
  std::error_code ec;
  fs::remove_all(dir, ec);
}

// A world pack (OW5k, section 12): a directory with an index of its files' SHA-256 and sizes. A
// client that does not ship the relay's document finds it there by the hash the room names, and
// builds the same world from it. A pack whose files do not match its index is refused, whatever
// it holds.
TEST(AriadneOneWorld, AClientFindsTheRelaysDocumentInAWorldPack) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  namespace fs = std::filesystem;
  const TempPath dir("cvc_ow5k_world_pack");
  std::error_code ec;
  fs::remove_all(dir, ec);
  const fs::path pack = dir / "pack";
  fs::create_directories(pack / "worlds");
  {
    std::ofstream out(pack / "worlds" / "dome.ari", std::ios::binary);
    out << kDomeWorld;
  }
  {
    std::ofstream out(pack / "README.txt", std::ios::binary);
    out << "the dome, as the relay runs it\n";
  }
  const std::string sha = conference::file_sha256((pack / "worlds" / "dome.ari").string());
  ASSERT_EQ(write_world_pack_index(pack.string()), 2u);
  {
    const world_pack p(pack.string());
    ASSERT_EQ(p.entries().size(), 2u);
    EXPECT_EQ(p.entries()[0].path, "README.txt") << "sorted by path";
    EXPECT_EQ(p.entries()[1].path, "worlds/dome.ari");
    EXPECT_EQ(p.entries()[1].sha256, sha);
    EXPECT_EQ(p.entries()[1].size, std::string(kDomeWorld).size());
    const std::string found = p.find(sha);
    EXPECT_TRUE(fs::equivalent(found, pack / "worlds" / "dome.ari"));
    std::string upper = sha;
    for (char &c : upper)
      c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    EXPECT_EQ(p.find(upper), found) << "either case";
    EXPECT_EQ(p.find(std::string(64, '0')), "");
    std::string why;
    EXPECT_TRUE(p.verify(&why)) << why;
  }

  // The room names a document this client does not ship (no such stock world here).
  cvc::app app;
  register_world_block(app);
  const std::string room = "dome";
  conference::write_room_world_source(app, room, {"cvc://worlds/ow5k-unshipped-dome.ari", sha});
  const auto pump = [&](world_replica &w) {
    for (int i = 0; i < 5 && !w.ready(); ++i)
      w.pump(app, room);
  };
  {
    world_replica none;
    pump(none);
    EXPECT_FALSE(none.ready()) << none.status();
    EXPECT_NE(none.status().find("not here"), std::string::npos) << none.status();
  }
  world_replica packed;
  packed.add_pack((dir / "elsewhere").string()); // not a pack: passed over
  packed.add_pack(pack.string());
  pump(packed);
  std::printf("  from a world pack: %s (%zu statics)\n", packed.status().c_str(),
              packed.statics().size());
  ASSERT_TRUE(packed.ready()) << packed.status();
  EXPECT_NE(packed.status().find("from a world pack"), std::string::npos) << packed.status();
  EXPECT_FALSE(packed.statics().empty()) << "the dome's terrain";

  // A file that is not what the index says: the pack is refused, and the replica says why.
  {
    std::ofstream out(pack / "README.txt", std::ios::binary | std::ios::app);
    out << "edited\n";
  }
  {
    std::string why;
    EXPECT_FALSE(world_pack(pack.string()).verify(&why));
    EXPECT_NE(why.find("README.txt"), std::string::npos) << why;
  }
  world_replica tampered;
  tampered.add_pack(pack.string());
  pump(tampered);
  EXPECT_FALSE(tampered.ready());
  EXPECT_NE(tampered.status().find("README.txt"), std::string::npos) << tampered.status();

  // Indexes it refuses: a path out of the pack, a bad hash, no index at all.
  const fs::path bad = dir / "bad";
  fs::create_directories(bad);
  const auto index = [&](const std::string &text) {
    std::ofstream out(bad / world_pack::kIndex, std::ios::binary | std::ios::trunc);
    out << text;
  };
  index(sha + " 10 ../outside.ari\n");
  EXPECT_THROW(world_pack(bad.string()), std::runtime_error) << "a path out of the pack";
  index("abc 10 a.ari\n");
  EXPECT_THROW(world_pack(bad.string()), std::runtime_error) << "not a SHA-256";
  index("# only a comment\n\n");
  EXPECT_TRUE(world_pack(bad.string()).entries().empty());
  EXPECT_THROW(world_pack((dir / "elsewhere").string()), std::runtime_error) << "no pack there";

  // CVC_WORLD_PACKS names packs as PATH names directories.
#ifdef _WIN32
  _putenv_s("CVC_WORLD_PACKS", "C:/packs/a;;C:/packs/b");
  const std::vector<std::string> want{"C:/packs/a", "C:/packs/b"};
#else
  setenv("CVC_WORLD_PACKS", "/packs/a::/packs/b", 1);
  const std::vector<std::string> want{"/packs/a", "/packs/b"};
#endif
  EXPECT_EQ(world_pack_dirs_from_env(), want);
  {
    world_replica from_env;
    EXPECT_EQ(from_env.packs(), want);
  }
#ifdef _WIN32
  _putenv_s("CVC_WORLD_PACKS", "");
#else
  unsetenv("CVC_WORLD_PACKS");
#endif
  EXPECT_TRUE(world_pack_dirs_from_env().empty());
  fs::remove_all(dir, ec);
}

// A generated world's ground and buildings (OW5c): the colliders its node makes at run time come
// to the client's statics through the replica (avatar_static::geometry), so a client standing on
// it stands where the relay's world has its ground, not in the air or under it.
TEST(AriadneOneWorld, AClientStandsOnTheRelaysGeneratedWorld) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  namespace fs = std::filesystem;
  const TempPath dir("cvc_ow5c_generated");
  fs::create_directories(dir);
  const fs::path doc = dir / "land.ari";
  {
    std::ofstream out(doc, std::ios::binary);
    out << R"(meta: { name: land, min_libcvc: "0.0.0" }
scene:
  physics: {}
  nodes:
    - node: land
      type: generated_world
      seed: 5
      half: 150
      trees: 6
      rocks: 3
      buildings: 6
      body: {}
)";
  }
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  const std::string room = "land";
  conference::write_room_world(app, room, conference::room_world_from_scene(r.scene));
  conference::write_room_world_source(app, room,
                                      {doc.string(), conference::file_sha256(doc.string())});
  // The relay's world, as a server builds it: its ground under the spawn point.
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> relay = SceneWorld::from_scene(app, r.scene, "relay", "", &warnings);
  ASSERT_NE(relay, nullptr);
  relay->sync(&warnings);
  const std::optional<cvc::physics::ray_hit> hit =
      relay->world().raycast({3.0, -4.0, 200.0}, {3.0, -4.0, -200.0});
  ASSERT_TRUE(hit.has_value());
  const double ground = hit->point.z;

  conference::room_join(app, room, "ann");
  cvc::physics::body_state feet;
  feet.position = {3.0, -4.0, ground + 1.5};
  write_pose(app, room, "ann", feet, 100);
  holon client(holon_role::client, room_holon_config());
  world_replica world;
  for (int i = 0; i < 180; ++i)
    client_pump(client, app, room, "ann", 1.0 / 60.0, nullptr, &world);
  std::size_t geometries = 0;
  for (const cvc::ariadne::avatar_static &s : world.statics())
    geometries += s.type == cvc::ariadne::avatar_static::kind::geometry;
  std::printf("  on the generated world: the relay's ground at z %.2f, the client stands at "
              "z %.2f (%zu statics, %zu of them a node's colliders; %s)\n",
              ground, client.state("ann").position.z, world.statics().size(), geometries,
              world.status().c_str());
  EXPECT_TRUE(world.ready());
  EXPECT_EQ(geometries, 1u) << "the land's colliders";
  EXPECT_NEAR(client.state("ann").position.z, ground, 0.15) << "on the relay's ground";
  std::error_code ec;
  fs::remove_all(dir, ec);
}

// The relay's surfaces on the client (ARIADNE_WORLDS.md section 18.5, OW5h): a static body's
// material is the document's, and the replica's statics carry it by value
// (avatar_static::material), so the client's world has the relay's ice where the relay has it, and
// its default surface where the relay has that, not the default everywhere.
TEST(AriadneOneWorld, AClientsStaticsHaveTheRelaysSurfaces) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  namespace fs = std::filesystem;
  const TempPath dir("cvc_ow5h_materials");
  fs::create_directories(dir);
  const fs::path doc = dir / "rink.ari";
  {
    std::ofstream out(doc, std::ios::binary);
    out << R"(meta: { name: rink, min_libcvc: "0.0.0" }
scene:
  physics: { materials: { ice: { friction: 0.05, restitution: 0.1 }, rubber: { friction: 1.6 } } }
  nodes:
    - node: rink
      source: { box: { size: [10, 10, 1] } }
      transform: { position: [-6, 0, -0.5] }
      body: { motion: static, material: ice }
    - node: track
      source: { box: { size: [10, 10, 1] } }
      transform: { position: [6, 0, -0.5] }
      body: { motion: static, material: rubber }
    - node: path
      source: { box: { size: [2, 10, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";
  }
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  const std::string room = "rink";
  conference::write_room_world_source(app, room,
                                      {doc.string(), conference::file_sha256(doc.string())});
  world_replica world;
  for (int i = 0; i < 3; ++i)
    world.pump(app, room);
  ASSERT_TRUE(world.ready()) << world.status();
  std::size_t carried = 0;
  for (const cvc::ariadne::avatar_static &st : world.statics())
    carried += st.type == cvc::ariadne::avatar_static::kind::body && st.material != nullptr;
  EXPECT_EQ(carried, 3u) << "each body's surface, the default's included";

  // The client's world from those statics, as the holon makes it.
  cvc::ariadne::avatar_world client(1.0 / 120.0, cvc::ariadne::avatar_body{});
  client.set_statics(world.statics());
  client.set_statics(world.statics()); // again: each surface added once
  const auto surface = [&client](double x) {
    const std::optional<cvc::physics::ray_hit> h =
        client.world().raycast({x, 0.0, 5.0}, {x, 0.0, -5.0});
    EXPECT_TRUE(h.has_value()) << x;
    return h ? client.world().get_material(h->material) : cvc::physics::material{};
  };
  const cvc::physics::material ice = surface(-6.0), rubber = surface(6.0), plain = surface(0.0);
  std::printf("  the client's surfaces: the rink '%s' friction %.2f restitution %.2f, the track "
              "'%s' friction %.2f, the path friction %.2f (%zu materials in its world)\n",
              ice.name.c_str(), ice.friction, ice.restitution, rubber.name.c_str(), rubber.friction,
              plain.friction, client.world().material_count());
  EXPECT_EQ(ice.name, "ice");
  EXPECT_FLOAT_EQ(ice.friction, 0.05f);
  EXPECT_FLOAT_EQ(ice.restitution, 0.1f);
  EXPECT_EQ(rubber.name, "rubber");
  EXPECT_FLOAT_EQ(rubber.friction, 1.6f);
  EXPECT_FLOAT_EQ(plain.friction, cvc::physics::material{}.friction) << "the default where it is";
  const std::size_t materials = client.world().material_count();
  client.set_statics(world.statics());
  EXPECT_EQ(client.world().material_count(), materials) << "not added again";
  std::error_code ec;
  fs::remove_all(dir, ec);
}

namespace {
// Two worlds in one document: a flat slab, and a 1 m dome of terrain on its own.
const char *kTwoWorlds = R"(meta: { name: two, min_libcvc: "0.0.0" }
scene:
  physics: {}
  world: { source: flat }
  nodes:
    - node: slab
      world: flat
      source: { box: { size: [40, 40, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
    - node: dome
      world: dome
      source:
        heightfield:
          size: 20
          resolution: 41
          layers:
            - { kind: dome, amplitude: 1.0, radius: 6 }
      body: static
)";
} // namespace

// What the relay has on (ARIADNE_WORLDS.md section 18.5, OW5f): the relay publishes its document's
// world on (room_world_on, publish_world_on), and a client's replica of the document turns on the
// same one, so after the relay switches from the slab to the dome the client stands on the dome,
// as the relay's avatar does, not on the slab that is gone from the relay's world.
TEST(AriadneOneWorld, AClientFollowsTheRelaysWorldSwitch) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  namespace fs = std::filesystem;
  const TempPath dir("cvc_ow5f_switch");
  fs::create_directories(dir);
  const fs::path doc = dir / "two.ari";
  {
    std::ofstream out(doc, std::ios::binary);
    out << kTwoWorlds;
  }
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  const std::string room = "two";
  conference::write_room_world(app, room, conference::room_world_from_scene(r.scene));
  conference::write_room_world_source(app, room,
                                      {doc.string(), conference::file_sha256(doc.string())});
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> relay = SceneWorld::from_scene(app, r.scene, "relay", "", &warnings);
  ASSERT_NE(relay, nullptr);
  ASSERT_EQ(relay->world_on(), "flat");
  EXPECT_EQ(relay->world_nodes("dome"), std::vector<std::string>{"dome"});
  EXPECT_TRUE(relay->world_nodes("moon").empty());
  EXPECT_TRUE(publish_world_on(app, room, *relay)) << "the first call writes";
  EXPECT_FALSE(publish_world_on(app, room, *relay)) << "and nothing changed since";

  conference::room_join(app, room, "ann");
  cvc::physics::body_state feet;
  feet.position = {0.0, 0.0, 2.5};
  write_pose(app, room, "ann", feet, 100);
  holon client(holon_role::client, room_holon_config());
  world_replica world;
  for (int i = 0; i < 180; ++i)
    client_pump(client, app, room, "ann", 1.0 / 60.0, nullptr, &world);
  ASSERT_TRUE(world.ready()) << world.status();
  const double on_slab = client.state("ann").position.z;

  ASSERT_TRUE(relay->set_world("dome", &warnings));
  EXPECT_TRUE(publish_world_on(app, room, *relay)) << "the switch";
  conference::room_world_on on;
  ASSERT_TRUE(conference::read_room_world_on(app, room, on));
  EXPECT_EQ(on.world, "dome");
  EXPECT_TRUE(on.generated.empty()) << "no generated world in it";
  write_pose(app, room, "ann", feet, 200); // the relay put ann back above the top
  for (int i = 0; i < 180; ++i)
    client_pump(client, app, room, "ann", 1.0 / 60.0, nullptr, &world);
  ASSERT_NE(world.world(), nullptr);
  const double on_dome = client.state("ann").position.z;
  std::printf("  the relay's world on: the slab, the client stands at z %.2f; switched to the "
              "dome, z %.2f (the replica has '%s' on)\n",
              on_slab, on_dome, world.world()->world_on().c_str());
  EXPECT_NEAR(on_slab, 0.0, 0.1) << "on the slab";
  EXPECT_EQ(world.world()->world_on(), "dome") << "the replica followed";
  EXPECT_NEAR(on_dome, 1.0, 0.1) << "on the dome, as the relay's avatar stands";
  // The ground the relay's vehicles would drive on, handed to the holon (OW5g).
  EXPECT_GT(world.ground_revision(), 0u);
  EXPECT_EQ(client.vehicle_ground_revision(), world.ground_revision()) << "client_pump gave it";
  ASSERT_TRUE(static_cast<bool>(world.ground()));
  EXPECT_NEAR(world.ground()(0.0, 0.0), 1.0, 0.05) << "the dome's top";
  std::error_code ec;
  fs::remove_all(dir, ec);
}

// A joiner on a generated world (ARISRV_SCENES SC1): the server holon runs the document's world
// (attach_world), and an avatar spawn point puts the joiner's feet on the terrain there, where the
// old ring put every joiner at z = 0 whatever the ground's height. Two seconds later it still
// stands there: not fallen through, not stuck inside.
TEST(AriadneOneWorld, AJoinerStandsOnAGeneratedWorldsGround) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = fresh_load(kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  // A place whose ground is well away from z = 0 (and from the ball at (3, -4)).
  const auto first_static = [&](double x, double y) {
    const std::optional<cvc::physics::ray_hit> h =
        w->world().raycast({x, y, 400.0}, {x, y, -400.0});
    return h ? h->point.z : std::nan("");
  };
  double px = 0.0, py = 0.0, ground = 0.0;
  for (int k = 0; k < 81 && std::fabs(ground) < 1.0; ++k) {
    px = -80.0 + 20.0 * (k % 9);
    py = -80.0 + 20.0 * (k / 9);
    ground = first_static(px, py);
    if (!std::isfinite(ground))
      ground = 0.0;
  }
  ASSERT_GT(std::fabs(ground), 1.0) << "a world whose ground is not all at z = 0";

  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  spawn_rules spawns;
  spawns.points.push_back({px, py, 0.0, -1, "avatar", ""});
  h.set_avatar_spawns(spawns);
  const cvc::physics::body_state s = h.spawn_for("walker");
  EXPECT_NEAR(s.position.z, ground + 0.05, 1e-3) << "its feet on the ground";
  h.add_participant("walker", false, s);
  for (int i = 0; i < 120; ++i)
    h.advance(1.0 / 60.0);
  const cvc::physics::vec3 at = h.state("walker").position;
  std::printf("  spawned at (%.0f, %.0f): the ground is at z %.2f, and the walker stands at z %.2f "
              "after 2 s (the old ring put every joiner at z 0)\n",
              px, py, ground, at.z);
  EXPECT_NEAR(at.z, ground, 0.3) << "standing on it";
  EXPECT_NEAR(at.x, px, 0.5);
  EXPECT_NEAR(at.y, py, 0.5);
}

// The hand-over (ARIADNE_WORLDS.md section 18.11): a user who walked in the document's world
// alone and then joins a relay running the same document starts where they walked (spawn_near),
// facing the same way, and stands there. A hint from another document, one with no document, or
// a relay whose spawns say near: false gets a spawn point as anyone does.
TEST(AriadneOneWorld, AJoinerFromTheSameWorldStartsWhereItWalked) {
  cvc::app app;
  holon h(holon_role::server, one_world_holon());
  spawn_rules spawns;
  spawns.policy = "fixed";
  spawns.points.push_back({30.0, -20.0, 0.0, -1, "", ""});
  h.set_avatar_spawns(spawns);
  const std::string room = "handover";
  const std::string sha(64, 'a');
  conference::write_room_world_source(app, room, {"worlds/park.ari", sha});
  const auto heading_of = [](const cvc::physics::body_state &s) {
    return 2.0 * std::atan2(s.rotation.z, s.rotation.w) * 180.0 / 3.14159265358979323846;
  };

  write_spawn_near(app, room, "same", {5.0, 7.0, 90.0, sha});
  write_spawn_near(app, room, "other", {5.0, 7.0, 90.0, std::string(64, 'b')});
  conference::room_join(app, room, "same");
  conference::room_join(app, room, "other");
  conference::room_join(app, room, "plain");
  server_pump(h, app, room, 1.0 / 60.0);
  ASSERT_TRUE(h.has_participant("same"));
  const cvc::physics::body_state same = h.state("same");
  std::printf("  the same document's walker joins at (%.2f, %.2f) facing %.0f; another document's "
              "at (%.0f, %.0f); a plain joiner at (%.0f, %.0f)\n",
              same.position.x, same.position.y, heading_of(same), h.state("other").position.x,
              h.state("other").position.y, h.state("plain").position.x,
              h.state("plain").position.y);
  EXPECT_NEAR(same.position.x, 5.0, 0.05);
  EXPECT_NEAR(same.position.y, 7.0, 0.05);
  EXPECT_NEAR(heading_of(same), 90.0, 1.0);
  for (const char *pid : {"other", "plain"}) {
    EXPECT_NEAR(h.state(pid).position.x, 30.0, 0.05) << pid << " takes the spawn point";
    EXPECT_NEAR(h.state(pid).position.y, -20.0, 0.05) << pid;
  }

  spawn_hint read;
  ASSERT_TRUE(read_spawn_near(app, room, "same", read));
  EXPECT_EQ(read.sha256, sha);
  EXPECT_FALSE(read_spawn_near(app, room, "plain", read));

  // near: false: the relay places everyone.
  spawns.near_ok = false;
  h.set_avatar_spawns(spawns);
  EXPECT_NEAR(join_spawn(h, app, room, "same").position.x, 30.0, 0.05);
  // No world_source (a relay with no document): the hint can't be matched.
  cvc::app bare;
  write_spawn_near(bare, room, "same", {5.0, 7.0, 90.0, sha});
  spawns.near_ok = true;
  h.set_avatar_spawns(spawns);
  EXPECT_NEAR(join_spawn(h, bare, room, "same").position.x, 30.0, 0.05);
}

// The spawns: near: flag parses, and anything but a yes or a no is refused.
TEST(AriadneOneWorld, SpawnsNearParses) {
  REQUIRE_YAML();
  const auto parse = [](const std::string &block, world_rules &out) {
    cvc::app app;
    register_world_block(app);
    LoadResult lr = load_string(app, block + "\nscene:\n  nodes: []\n");
    const Value *b = find_world_block(lr);
    out = default_world_rules();
    return b ? parse_world_block(*b, out) : std::string("no world: block");
  };
  world_rules rules;
  EXPECT_TRUE(rules.spawns.near_ok) << "on by default";
  EXPECT_EQ(parse("world:\n  spawns: { near: false }", rules), "");
  EXPECT_FALSE(rules.spawns.near_ok);
  EXPECT_NE(parse("world:\n  spawns: { near: maybe }", rules).find("near:"), std::string::npos);
}

// Everyone respawns on a world change (ARISRV_SCENES SC1): a Regenerate under a walker who has
// walked away from the spawn point puts it back there, on the new world's ground, at the next
// step. Without it the walker would stay where it was (or fall onto the new ground there).
TEST(AriadneOneWorld, ARegenerateRespawnsEveryoneOnTheNewGround) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = fresh_load(kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  const auto first_static = [&](double x, double y) {
    const std::optional<cvc::physics::ray_hit> h =
        w->world().raycast({x, y, 400.0}, {x, y, -400.0});
    return h ? h->point.z : std::nan("");
  };
  const double px = 40.0, py = -40.0; // the spawn point
  const double qx = -40.0, qy = 40.0; // where the walker is when the world changes
  const double ground_q = first_static(qx, qy);
  ASSERT_TRUE(std::isfinite(ground_q));

  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  spawn_rules spawns;
  spawns.points.push_back({px, py, 0.0, -1, "avatar", ""});
  h.set_avatar_spawns(spawns);
  cvc::physics::body_state there;
  there.position = {qx, qy, ground_q + 0.05};
  h.add_participant("walker", false, there);
  for (int i = 0; i < 30; ++i)
    h.advance(1.0 / 60.0);
  const cvc::physics::vec3 before = h.state("walker").position;
  ASSERT_NEAR(before.x, qx, 0.5) << "it stays where it was put while the world doesn't change";
  ASSERT_NEAR(before.y, qy, 0.5);

  const double ground_old = first_static(px, py); // nobody stands there yet
  ASSERT_TRUE(std::isfinite(ground_old));
  const std::uint64_t ground_was = w->ground_rev();
  cvc::world::generated_world_params p;
  ASSERT_TRUE(w->generated_params("world", p));
  p.seed = 9;
  ASSERT_TRUE(w->follow_generated("world", p, &warnings)) << "a new world from seed 9";
  for (int i = 0; i < 6; ++i)
    h.advance(1.0 / 60.0);
  EXPECT_GT(w->ground_rev(), ground_was) << "the new world's ground went in";
  // The ground under the spawn point now, past the walker standing on it (a ray from above hits
  // its head first).
  double ground_p = 0.0;
  ASSERT_TRUE(h.ground_at(px, py, 400.0, ground_p));
  EXPECT_GT(std::fabs(ground_p - ground_old), 0.5) << "seed 9's ground differs there";
  const cvc::physics::vec3 at = h.state("walker").position;
  std::printf("  the walker was at (%.0f, %.0f, %.2f); after the Regenerate it is at "
              "(%.1f, %.1f, %.2f), the spawn point, whose ground went from z %.2f to %.2f\n",
              before.x, before.y, before.z, at.x, at.y, at.z, ground_old, ground_p);
  EXPECT_NEAR(at.x, px, 0.5) << "back at the spawn point";
  EXPECT_NEAR(at.y, py, 0.5);
  EXPECT_NEAR(at.z, ground_p, 0.3) << "on the new ground there";
}

// ... and a switch to another of the scene's worlds: the walker on the slab respawns at the spawn
// point on the dome's top, where the slab's ground has gone from the world.
TEST(AriadneOneWorld, AWorldSwitchRespawnsEveryoneOnItsGround) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  namespace fs = std::filesystem;
  const TempPath dir("cvc_sc1_switch_respawn");
  fs::create_directories(dir);
  const fs::path doc = dir / "two.ari";
  {
    std::ofstream out(doc, std::ios::binary);
    out << kTwoWorlds;
  }
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "relay", "", &warnings);
  ASSERT_NE(w, nullptr);
  ASSERT_EQ(w->world_on(), "flat");
  w->sync(&warnings);

  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  spawn_rules spawns;
  spawns.points.push_back({0.0, 0.0, 0.0, -1, "avatar", ""});
  h.set_avatar_spawns(spawns);
  cvc::physics::body_state there;
  there.position = {12.0, 12.0, 0.05}; // on the slab, off the dome's 20 m square
  h.add_participant("walker", false, there);
  for (int i = 0; i < 30; ++i)
    h.advance(1.0 / 60.0);
  const cvc::physics::vec3 before = h.state("walker").position;
  ASSERT_NEAR(before.z, 0.0, 0.1) << "standing on the slab";
  ASSERT_NEAR(before.x, 12.0, 0.5);

  ASSERT_TRUE(w->set_world("dome", &warnings));
  for (int i = 0; i < 3; ++i)
    h.advance(1.0 / 60.0);
  const cvc::physics::vec3 at = h.state("walker").position;
  std::printf("  on the slab at (%.1f, %.1f, %.2f); switched to the dome: (%.1f, %.1f, %.2f)\n",
              before.x, before.y, before.z, at.x, at.y, at.z);
  EXPECT_NEAR(at.x, 0.0, 0.5) << "at the spawn point";
  EXPECT_NEAR(at.y, 0.0, 0.5);
  EXPECT_NEAR(at.z, 1.0, 0.15) << "on the dome's top, not falling from where the slab was";
  std::error_code ec;
  fs::remove_all(dir, ec);
}

// ... and a driver's drive ends with the world: out of the humvee, it respawns at the spawn point
// on the new world's deck like everyone else (ARISRV_SCENES 3.1: "seats and drives end").
TEST(AriadneOneWorld, AWorldSwitchEndsADriveAndRespawnsTheDriver) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  // The square, and a second world: a deck 2 m up.
  LoadResult r = load_drivable(std::string(kDrivable) + R"(    - node: deck
      world: deck
      source: { box: { size: [160, 160, 1] } }
      transform: { position: [0, 0, 1.5] }
      body: static
)");
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  ASSERT_EQ(w->world_on(), "square");
  WorldVehicles &v = *w->vehicles();
  w->sync(&warnings);
  const std::uint64_t id = spawn_kind(v, "humvee", -40.0, 0.0);
  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  spawn_rules spawns;
  spawns.points.push_back({10.0, 20.0, 0.0, -1, "avatar", ""});
  h.set_avatar_spawns(spawns);
  cvc::physics::body_state feet;
  feet.position = {-40.0, 3.0, 0.0};
  h.add_participant("ann", false, feet);
  for (int i = 0; i < 30; ++i)
    h.advance(1.0 / 60.0);
  ASSERT_TRUE(h.get_in("ann", id, &why)) << why;
  for (int i = 0; i < 10; ++i)
    h.advance(1.0 / 60.0);
  ASSERT_EQ(h.drives("ann"), id);

  ASSERT_TRUE(w->set_world("deck", &warnings));
  for (int i = 0; i < 3; ++i)
    h.advance(1.0 / 60.0);
  const cvc::physics::vec3 at = h.state("ann").position;
  std::printf("  driving the humvee at (-40, 0) on the square; switched to the deck: drives %llu, "
              "at (%.1f, %.1f, %.2f)\n",
              static_cast<unsigned long long>(h.drives("ann")), at.x, at.y, at.z);
  EXPECT_EQ(h.drives("ann"), 0u) << "the drive ended";
  EXPECT_NEAR(at.x, 10.0, 0.5) << "at the spawn point";
  EXPECT_NEAR(at.y, 20.0, 0.5);
  EXPECT_NEAR(at.z, 2.0, 0.2) << "on the deck";
}

// A world that names no avatar spawns (ARISRV_SCENES SC1): the server reads them off its ground.
// Three joiners on a generated world with buildings, trees and rocks each stand on the terrain on
// a spot of their own near the middle, not on a building or a tree.
TEST(AriadneOneWorld, JoinersWithNoSpawnPointsStandOnOpenGround) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  LoadResult r = fresh_load(kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  const std::shared_ptr<const cvc::world::generated_world> gw = w->generated_world("world");
  ASSERT_NE(gw, nullptr);
  const std::shared_ptr<const cvc::height_field> terrain = gw->geometry().terrain();
  ASSERT_NE(terrain, nullptr);
  const std::shared_ptr<const cvc::nav::world_grid> grid = w->grid("world", 2.0);
  ASSERT_NE(grid, nullptr);

  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  const std::vector<std::string> pids{"ann", "bob", "cy"};
  for (const std::string &pid : pids)
    h.add_participant(pid, false, h.spawn_for(pid));
  for (int i = 0; i < 120; ++i)
    h.advance(1.0 / 60.0);
  std::vector<cvc::physics::vec3> at;
  for (const std::string &pid : pids) {
    at.push_back(h.state(pid).position);
    const cvc::physics::vec3 &p = at.back();
    const double ground = terrain->height(p.x, p.y);
    std::printf("  %s: (%.1f, %.1f, %.2f), the terrain there at z %.2f\n", pid.c_str(), p.x, p.y,
                p.z, ground);
    SCOPED_TRACE(pid);
    EXPECT_NEAR(p.z, ground, 0.3) << "standing on the terrain";
    EXPECT_FALSE(grid->occupied(p.x, p.y)) << "not on anything the grid blocks";
    EXPECT_LT(std::hypot(p.x, p.y), 60.0) << "near the middle";
  }
  for (std::size_t i = 0; i < at.size(); ++i)
    for (std::size_t j = 0; j < i; ++j)
      EXPECT_GT(std::hypot(at[i].x - at[j].x, at[i].y - at[j].y), 3.0)
          << pids[i] << " and " << pids[j] << " on spots of their own";
}

// Austin (ARISRV_SCENES SC1), on the real bundle when one is at hand:
// CVC_CITY_BUNDLE=<.../share/cvc-scenes/austin_south>. Someone joins while the city is still
// loading, as on a relay that decodes it in the background; when it is in, they respawn on its
// open ground, and a second joiner starts there too. Both stand on the terrain near the middle,
// off every building. The old ring's spots round the origin are printed for comparison.
TEST(AriadneOneWorld, AustinJoinersStandOnOpenGround) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const char *dir = std::getenv("CVC_CITY_BUNDLE");
  if (!dir || !*dir)
    GTEST_SKIP() << "set CVC_CITY_BUNDLE to a city bundle directory to run this";
  cvc::app app;
  LoadResult r = load_string(app, R"(
scene:
  physics: {}
  nodes:
    - node: city
      source: { data: city }
      body: {}
)");
  ASSERT_TRUE(r.ok) << r.error;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  w->sync(&warnings);
  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;

  // Before the city: nothing to stand on, so the ring.
  const cvc::physics::body_state early = h.spawn_for("early");
  h.add_participant("early", false, early);
  for (int i = 0; i < 10; ++i)
    h.advance(1.0 / 60.0);

  using clk = std::chrono::steady_clock;
  const auto t0 = clk::now();
  const cvc::world::city_bundle city = cvc::world::load_city_bundle(app, dir);
  ASSERT_TRUE(city.buildings_loaded) << city.buildings_error;
  const std::shared_ptr<const cvc::height_field> terrain = city.geometry.terrain();
  ASSERT_NE(terrain, nullptr);
  cvc::state &root = cvc::state::instance(app);
  root("data.city.world")
      .data(std::shared_ptr<const cvc::world::world_geometry>(
          std::make_shared<cvc::world::world_geometry>(city.geometry)));
  root("data.city.rev").value("1");
  root("data.city.status").value("ready");
  const auto t1 = clk::now();
  const std::uint64_t rev = w->ground_rev();
  for (int i = 0; i < 3; ++i)
    h.advance(1.0 / 60.0); // the city's bodies go in; everyone respawns on them
  const auto t2 = clk::now();
  ASSERT_FALSE(w->bodies_of("city").empty());
  EXPECT_GT(w->ground_rev(), rev) << "the city's ground went in";

  const cvc::physics::body_state late = h.spawn_for("late");
  h.add_participant("late", false, late);
  for (int i = 0; i < 120; ++i)
    h.advance(1.0 / 60.0);
  const auto ms = [](clk::duration d) {
    return std::chrono::duration<double, std::milli>(d).count();
  };
  std::printf("  the bundle loaded in %.0f ms; its bodies and everyone's respawn took %.0f ms\n",
              ms(t1 - t0), ms(t2 - t1));

  const std::shared_ptr<const cvc::nav::world_grid> grid = w->grid("city", 2.0);
  ASSERT_NE(grid, nullptr);
  std::vector<cvc::physics::vec3> at;
  for (const char *pid : {"early", "late"}) {
    at.push_back(h.state(pid).position);
    const cvc::physics::vec3 &p = at.back();
    const double ground = terrain->height(p.x, p.y);
    std::printf("  %s stands at (%.1f, %.1f, %.2f); Austin's terrain there is at z %.2f\n", pid,
                p.x, p.y, p.z, ground);
    SCOPED_TRACE(pid);
    ASSERT_TRUE(std::isfinite(ground));
    EXPECT_NEAR(p.z, ground, 0.3) << "standing on Austin's ground";
    EXPECT_FALSE(grid->occupied(p.x, p.y)) << "off every building";
    EXPECT_LT(std::hypot(p.x, p.y), 300.0) << "near the middle";
  }
  EXPECT_GT(std::hypot(at[0].x - at[1].x, at[0].y - at[1].y), 3.0) << "spots of their own";

  // The old ring: 4 m round the origin, dropped on the first static surface there.
  for (int k = 0; k < 4; ++k) {
    const double a = 2.39996322972865332 * k;
    const double x = 4.0 * std::cos(a), y = 4.0 * std::sin(a);
    const std::optional<cvc::physics::ray_hit> hit =
        w->world().raycast({x, y, 1.0e4}, {x, y, -1.0e5});
    const double ground = terrain->height(x, y);
    std::printf("  the old ring's spot %d at (%.1f, %.1f): first surface down z %.2f, terrain "
                "z %.2f%s\n",
                k, x, y, hit ? hit->point.z : std::nan(""), ground,
                hit && hit->point.z > ground + 1.0 ? " (something over the ground)" : "");
  }
}

// A lab joined to a relay that runs the same generated_world node (ARIADNE_WORLDS section 18.8,
// GB5): it makes the world the relay's world_on names, its Regenerate goes to the relay (here none
// answers: the call ends unavailable when the client fails its calls, and the panel says so) and
// makes nothing itself, and the
// world the relay then makes comes back through world_on. A follow is never sent on. Joined to no
// relay, or to one that runs no such node, the lab makes its worlds itself.
TEST(AriadneOneWorld, AJoinedLabShowsTheRelaysWorldAndSendsItsRegenerate) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> lab = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(lab, nullptr);
  ASSERT_NE(lab->generated_world("world"), nullptr);
  ASSERT_EQ(lab->generated_world("world")->params.seed, 5u);
  const auto seed_shown = [&] { return lab->generated_world("world")->params.seed; };

  // The relay's world_on: the same node, from seed 9. Not joined yet, so the lab ignores it.
  const std::string room = "lab";
  cvc::world::generated_world_params relay_params;
  ASSERT_TRUE(lab->generated_params("world", relay_params));
  relay_params.seed = 9;
  conference::room_world_on on;
  on.generated.push_back({"world", relay_params});
  conference::write_room_world_on(app, room, on);
  lab->sync(&warnings);
  EXPECT_EQ(seed_shown(), 5u) << "not joined: its own world";

  // Joined (a room_call_client with no transport: its calls wait until fail_all ends them, as a
  // lost relay does).
  cvc::app host;
  cvc::state_cluster_shard shard(host, "conf", "node");
  const auto calls = std::make_shared<conference::room_call_client>(shard, room, "ann");
  conference::room_call_client::install(app, calls);
  lab->sync(&warnings);
  EXPECT_EQ(seed_shown(), 9u) << "the relay's world";
  EXPECT_EQ(val(app, "world.seed"), "9") << "the panel shows it";
  EXPECT_EQ(val(app, "world.server.status"), "the server's world (seed 9)");
  EXPECT_EQ(val(app, "world.pending"), "0");

  // Regenerate from seed 11: sent to the relay, not made here.
  cvc::state::instance(app)("world.seed").value("11");
  cvc::state::instance(app)("world.request").value("regenerate");
  lab->sync(&warnings);
  EXPECT_EQ(seed_shown(), 9u) << "the relay makes it, not the lab";
  EXPECT_EQ(val(app, "world.server.status"), "asking the server for a new world");
  calls->fail_all("no relay here");
  lab->sync(&warnings); // the reply lands
  EXPECT_EQ(val(app, "world.server.status"), "error: unavailable: no relay here")
      << val(app, "world.server.status");
  EXPECT_EQ(val(app, "world.pending"), "1") << "the settings are not the world shown";
  EXPECT_EQ(seed_shown(), 9u);

  // The relay made it: world_on brings it, and the lab shows it.
  relay_params.seed = 11;
  on.generated[0].params = relay_params;
  conference::write_room_world_on(app, room, on);
  lab->sync(&warnings);
  EXPECT_EQ(seed_shown(), 11u);
  EXPECT_EQ(val(app, "world.pending"), "0");
  EXPECT_EQ(val(app, "world.server.status"), "the server's world (seed 11)");

  // A follow (SceneWorld::follow_generated, as a client's replica follows) is made here, never
  // sent on.
  cvc::world::generated_world_params mine = relay_params;
  mine.seed = 12;
  ASSERT_TRUE(lab->follow_generated("world", mine, &warnings));
  lab->sync(&warnings);
  EXPECT_EQ(seed_shown(), 12u);

  // Log in as an admin: the password goes and its key is cleared; here the call ends unavailable.
  cvc::state::instance(app)("world.server.password").value("secret");
  cvc::state::instance(app)("world.request").value("rcon");
  lab->sync(&warnings);
  EXPECT_EQ(val(app, "world.server.password"), "");
  EXPECT_EQ(val(app, "world.server.status"), "logging in");
  calls->fail_all("no relay here");
  lab->sync(&warnings);
  EXPECT_EQ(val(app, "world.server.status"), "refused: no relay here");

  // A relay that runs no such node: the lab makes its own.
  on.generated[0].node = "elsewhere";
  conference::write_room_world_on(app, room, on);
  cvc::state::instance(app)("world.seed").value("13");
  cvc::state::instance(app)("world.request").value("regenerate");
  lab->sync(&warnings);
  EXPECT_EQ(seed_shown(), 13u);

  // Joined to none: the same.
  conference::room_call_client::install(app, nullptr);
  cvc::state::instance(app)("world.request").value("rcon");
  lab->sync(&warnings);
  EXPECT_EQ(val(app, "world.server.status"), "not joined to a server");
  cvc::state::instance(app)("world.seed").value("14");
  cvc::state::instance(app)("world.request").value("regenerate");
  lab->sync(&warnings);
  EXPECT_EQ(seed_shown(), 14u);
}

// A themed generated world crosses world_on with its theme (WORLD_IDENTITY.md F1): the relay's
// params come back with it, a theme alone is a change, a relay that writes no theme reads as none,
// and a joined lab makes the relay's world with the theme, its model buildings and trees included,
// not the plain world of the same params.
TEST(AriadneOneWorld, TheRelaysThemeComesWithItsWorld) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  // The theme's models as catalog entries without files (placement reads only their extents), so
  // the theme places some wherever the test runs.
  struct model {
    const char *name;
    cvc::world::model_kind kind;
    double half_x, half_y, height;
  };
  for (const model &m : {model{"BrickCornerShop", cvc::world::model_kind::building, 4.5, 6.4, 8.0},
                         model{"Brownstone", cvc::world::model_kind::building, 6.1, 7.8, 16.0},
                         model{"ModernOffice", cvc::world::model_kind::building, 14.5, 8.3, 18.0},
                         model{"OakTree", cvc::world::model_kind::tree, 5.2, 4.4, 10.0},
                         model{"YoungOakTree", cvc::world::model_kind::tree, 4.6, 2.9, 10.0},
                         model{"PalmTree", cvc::world::model_kind::tree, 3.0, 3.0, 8.0}}) {
    cvc::world::model_asset a;
    a.name = m.name;
    a.kind = m.kind;
    a.half_x = m.half_x;
    a.half_y = m.half_y;
    a.height = m.height;
    a.lods.push_back({std::string(m.name) + ".glb", 1000, 0.0, 0});
    cvc::world::model_catalog_of(app).add(a);
  }
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> lab = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(lab, nullptr);
  ASSERT_NE(lab->generated_world("world"), nullptr);
  ASSERT_TRUE(lab->generated_world("world")->params.theme.empty());

  const std::string room = "lab";
  cvc::world::generated_world_params relay_params;
  ASSERT_TRUE(lab->generated_params("world", relay_params));
  // A town by the sea, where the theme has lots for its model buildings and a coast for its palms.
  relay_params.seed = 11;
  relay_params.half_m = 300.0;
  relay_params.trees = 220;
  relay_params.rocks = 0;
  relay_params.buildings = 60;
  relay_params.tree_gen = 3;
  relay_params.amp_m = 30.0;
  relay_params.preset = int(cvc::world::world_preset::urban);
  relay_params.edge = int(cvc::world::world_edge::shore);
  relay_params.theme = "coastal_town";
  conference::room_world_on on;
  on.generated.push_back({"world", relay_params});
  conference::write_room_world_on(app, room, on);
  conference::room_world_on back;
  ASSERT_TRUE(conference::read_room_world_on(app, room, back));
  ASSERT_EQ(back.generated.size(), 1u);
  EXPECT_EQ(back.generated[0].params.theme, "coastal_town");
  EXPECT_TRUE(back == on) << "the params come back, theme and all";
  conference::room_world_on plain = on;
  plain.generated[0].params.theme.clear();
  EXPECT_FALSE(plain == on) << "a theme alone is another world";

  // A relay from before the theme was carried writes no theme leaf: it reads as no theme.
  {
    const std::string old_room = "old";
    conference::write_room_world_on(app, old_room, on);
    section_writer w(app, conference::room_world_on_path(old_room));
    ASSERT_TRUE(w.remove({"g0", "theme"}));
    w.commit();
    conference::room_world_on old;
    ASSERT_TRUE(conference::read_room_world_on(app, old_room, old));
    ASSERT_EQ(old.generated.size(), 1u);
    EXPECT_TRUE(old.generated[0].params.theme.empty());
    EXPECT_TRUE(old == plain) << "the plain world of the same params";
  }

  // The relay's world, made from its params: what a joined lab must make.
  const cvc::world::generated_world relay = cvc::world::generate_world(app, relay_params);
  ASSERT_GT(relay.model_buildings, 0u) << "the theme placed model buildings";
  ASSERT_GT(relay.model_trees, 0u) << "and trees";

  // Joined: the lab makes the relay's world, its theme included.
  cvc::app host;
  cvc::state_cluster_shard shard(host, "conf", "node");
  const auto calls = std::make_shared<conference::room_call_client>(shard, room, "ann");
  conference::room_call_client::install(app, calls);
  lab->sync(&warnings);
  const auto mine = lab->generated_world("world");
  ASSERT_NE(mine, nullptr);
  EXPECT_EQ(mine->params.seed, 11u);
  EXPECT_EQ(mine->params.theme, "coastal_town") << "the relay's theme";
  EXPECT_EQ(val(app, "world.theme"), "coastal_town") << "the panel shows it";
  EXPECT_EQ(mine->model_buildings, relay.model_buildings) << "the relay's model buildings";
  EXPECT_EQ(mine->model_trees, relay.model_trees);
  EXPECT_EQ(mine->model_props, relay.model_props);
  EXPECT_EQ(mine->building_count, relay.building_count);
  EXPECT_EQ(collide_items(*mine), collide_items(relay)) << "the themed buildings collide here too";
  conference::room_call_client::install(app, nullptr);
}

// A Regenerate on the relay (OW5f): the params each generated world of the world on was made from
// go with what it has on, and the client's replica makes the same world from them, a new preset
// included, so its ground is the relay's new ground to the millimetre where the old one was not.
TEST(AriadneOneWorld, AClientFollowsTheRelaysRegeneratedWorld) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  namespace fs = std::filesystem;
  const TempPath dir("cvc_ow5f_regenerate");
  fs::create_directories(dir);
  const fs::path doc = dir / "land.ari";
  {
    std::ofstream out(doc, std::ios::binary);
    out << R"(meta: { name: land, min_libcvc: "0.0.0" }
scene:
  physics: {}
  nodes:
    - node: land
      type: generated_world
      seed: 5
      half: 150
      trees: 6
      rocks: 3
      buildings: 6
      body: {}
)";
  }
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  const std::string room = "land";
  conference::write_room_world(app, room, conference::room_world_from_scene(r.scene));
  conference::write_room_world_source(app, room,
                                      {doc.string(), conference::file_sha256(doc.string())});
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> relay = SceneWorld::from_scene(app, r.scene, "relay", "", &warnings);
  ASSERT_NE(relay, nullptr);
  relay->sync(&warnings);
  publish_world_on(app, room, *relay);
  world_replica world;
  for (int i = 0; i < 3; ++i)
    world.pump(app, room);
  ASSERT_TRUE(world.ready()) << world.status();

  // The relay's world made again, from another seed and preset (as its panel would ask).
  cvc::world::generated_world_params was;
  ASSERT_TRUE(relay->generated_params("land", was));
  cvc::world::generated_world_params want = was;
  want.seed = 9;
  want.preset = was.preset == 1 ? 2 : 1;
  cvc::world::apply_world_preset(want);
  want.trees = 6;
  want.rocks = 3;
  want.buildings = 6;
  ASSERT_TRUE(relay->follow_generated("land", want, &warnings));
  EXPECT_FALSE(relay->follow_generated("nowhere", want, &warnings)) << "no such node";
  relay->sync(&warnings);
  cvc::world::generated_world_params made;
  ASSERT_TRUE(relay->generated_params("land", made));
  ASSERT_EQ(generated_world_signature(made), generated_world_signature(want))
      << "the relay made it";
  EXPECT_FALSE(relay->follow_generated("land", want, &warnings)) << "already its world";

  // Where the ground moved most, of a few points.
  const auto ground = [](const SceneWorld &w, double x, double y) {
    const std::optional<cvc::physics::ray_hit> h = w.world().raycast({x, y, 400.0}, {x, y, -400.0});
    return h ? h->point.z : std::nan("");
  };
  double x = 0.0, y = 0.0, moved = -1.0, before = 0.0;
  for (int k = 0; k < 25; ++k) {
    const double px = -80.0 + 40.0 * (k % 5), py = -80.0 + 40.0 * (k / 5);
    const double a = ground(*world.world(), px, py), b = ground(*relay, px, py);
    if (std::isfinite(a) && std::isfinite(b) && std::fabs(a - b) > moved) {
      moved = std::fabs(a - b);
      x = px;
      y = py;
      before = a;
    }
  }
  ASSERT_GT(moved, 0.5) << "the new world's ground is elsewhere";

  EXPECT_TRUE(publish_world_on(app, room, *relay));
  conference::room_world_on on;
  ASSERT_TRUE(conference::read_room_world_on(app, room, on));
  ASSERT_EQ(on.generated.size(), 1u);
  EXPECT_EQ(on.generated[0].node, "land");
  EXPECT_EQ(generated_world_signature(on.generated[0].params), generated_world_signature(want))
      << "the params round-trip";
  for (int i = 0; i < 3; ++i)
    world.pump(app, room);
  cvc::world::generated_world_params followed;
  ASSERT_TRUE(world.world()->generated_params("land", followed));
  const double after = ground(*world.world(), x, y), relay_ground = ground(*relay, x, y);
  std::printf("  regenerated (seed 9, preset %d): at (%.0f, %.0f) the relay's ground is at z %.3f; "
              "the client's was at z %.3f, now z %.3f\n",
              want.preset, x, y, relay_ground, before, after);
  EXPECT_EQ(generated_world_signature(followed), generated_world_signature(want));
  EXPECT_NEAR(after, relay_ground, 1e-3) << "the same world";
  std::size_t geometries = 0;
  for (const cvc::ariadne::avatar_static &st : world.statics())
    geometries += st.type == cvc::ariadne::avatar_static::kind::geometry;
  EXPECT_EQ(geometries, 1u) << "the statics are the new world's colliders";
  std::error_code ec;
  fs::remove_all(dir, ec);
}

namespace {
// kKinematicDrivable's square, its Humvee on the dynamic plant.
const char *kDynamicDrivable = R"(
world:
  vehicles:
    archetypes:
      humvee:
        vehicle: humvee
        plant: dynamic
        controllers: [nav@1, none, external]
        drivable: true
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [160, 160, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";

// A 3 m dome of terrain 28 m east of where the Humvee starts (level there), on PLANT.
std::string hill_drivable(const std::string &plant) {
  return R"(
world:
  vehicles:
    archetypes:
      humvee:
        vehicle: humvee
        plant: )" +
         plant + R"(
        controllers: [nav@1, none, external]
        drivable: true
scene:
  physics: {}
  world: { source: hill, cell: 2 }
  nodes:
    - node: hill
      world: hill
      source:
        heightfield:
          size: 160
          resolution: 161
          layers:
            - { kind: dome, amplitude: 3.0, radius: 7 }
      transform: { position: [-16, 0, 0] }
      body: static
)";
}

// The same on the dynamic4w plant.
const char *kDynamic4wDrivable = R"(
world:
  vehicles:
    archetypes:
      humvee:
        vehicle: humvee
        plant: dynamic4w
        controllers: [nav@1, none, external]
        drivable: true
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [160, 160, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";

// The same on the jolt plant (OW5i): a Jolt vehicle in the world, its wheels, suspension and
// powertrain the engine's.
const char *kJoltDrivable = R"(
world:
  vehicles:
    archetypes:
      humvee:
        vehicle: humvee
        plant: jolt
        controllers: [nav@1, none, external]
        drivable: true
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [160, 160, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";

// A launch on the dynamicboat plant (OW5j), drivable, on a calm lake: the terrain's 6 m bowl and
// the water node's water at -1 m over it (about 107 m across, 5 m deep in the middle), no wind and
// no waves, so the water is still.
const char *kBoatDrivable = R"(
world:
  vehicles:
    archetypes:
      launch:
        plant: dynamicboat:launch
        controllers: [nav@1, none, external]
        drivable: true
scene:
  physics: {}
  world: { source: lakeside, cell: 2 }
  nodes:
    - node: terrain
      world: lakeside
      source:
        heightfield:
          size: 300
          resolution: 151
          layers:
            - { kind: dome, amplitude: -6, radius: 40 }
      body: static
    - node: water
      type: water
      ground: terrain
      level: -1
      wind_speed: 0
      wave_amp: 0
      body: {}
)";

// The command the relay sets after a step for a driver's next navigator tick (holon's drive).
void command_after(cvc::ariadne::dynamic_vehicle &m, const cvc::ariadne::dynamic_drive &k,
                   const avatar_intent &in, double dt) {
  holon::drive_envelope env;
  env.max_steer = k.max_steer;
  env.max_accel = k.max_accel;
  env.max_decel = k.max_decel;
  const double speed = m.vx * std::cos(m.box[3]) + m.vy * std::sin(m.box[3]);
  const holon::drive_cmd c =
      holon::drive_command(in, env, speed, static_cast<double>(k.tick_steps) * dt);
  m.steer_cmd = c.steer;
  m.accel_cmd = c.accel;
}

// On the dynamic plant (ARIADNE_WORLDS.md section 18.5, OW5d): the room's entities carry
// the vehicle (its preset and numbers), the navigator's hold and its ticks
// (WorldVehicles::dynamics), and the client's model of it (dynamic_vehicle_model: the relay's
// dyn_bike_plant alone, without a world) stepped on the same drive axes stays on the relay's
// vehicle, tires, actuator lag and driver and all, through throttle, a turn, the brake and reverse.
// What drive_as_the_world_does found, for a plant's own checks.
struct client_run {
  double worst = 0.0, worst_yaw = 0.0, worst_z = 0.0, worst_tilt = 0.0, climb = 0.0;
  double end_speed = 0.0; // the model's, at the end
  double heave = 0.0;     // the relay's vehicle's highest less its lowest over the run (m)
  double phase_z = 0.0;   // the worst height gap of a model given samples SKEW ticks off (m)
  // worst_yaw and worst_tilt from the second second on: once a model that started at rest (level,
  // where the relay's hull may be riding a wave) has settled on the vehicle's attitude.
  double settled_yaw = 0.0, settled_tilt = 0.0;
  // The worst angle between the driver's pose (the relay's ride) and its vehicle's chassis body:
  // the pose carries the chassis's attitude (OW5m).
  double ride_gap = 0.0;
  // The same for the vehicle's own entry in the relay's stream of the room's entities
  // (conference::entity_pose_subjects), which every client draws it by.
  double entity_gap = 0.0;
  cvc::ariadne::dynamic_drive drive;
};

// A drivable Humvee on PLANT in DOC's world, driven through throttle, a turn, the brake and
// reverse, against the client's model of it on the same drive axes. ON_GROUND: the model drives on
// the world's ground as a client building the same document has it (SceneWorld::vehicle_ground),
// else flat; CHECK: the model must keep to the relay's vehicle. ARCHETYPE: the vehicle (its preset
// the same name), spawned at (X, 0) heading +x; TOP: the speed it reaches at least (m/s).
// RELAY_RAN: the seconds the relay's holon ran before its world was attached (its clock that far
// on, the world's own field time not). SKEW: also run a second model whose samples name a tick
// SKEW ticks later (its water read that far off), for client_run::phase_z. SAMPLED: correct the
// model by the relay's samples every 4 ticks on any plant (a jolt or boat model always is). JOIN:
// the step at which the client starts its model, from the relay's vehicle as it is then (the
// relay driving it alone before); the gaps are measured from there, the settled ones a second on.
void drive_as_the_world_does(const char *doc, const std::string &plant, client_run &result,
                             bool on_ground = false, bool check = true,
                             const std::string &archetype = "humvee", double x = -40.0,
                             double top_at_least = 5.0, double relay_ran = 0.0, int skew = 0,
                             bool sampled_too = false, int join = 0) {
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, doc);
  ASSERT_TRUE(r.ok) << r.error;
  {
    const Value *world = find_world_block(r);
    ASSERT_NE(world, nullptr);
    world_rules rules = default_world_rules();
    ASSERT_EQ(parse_world_block(*world, rules), "");
    r.scene.vehicles = rules.vehicles;
  }
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles &v = *w->vehicles();
  w->sync(&warnings);
  const std::uint64_t id = spawn_kind(v, archetype, x, 0.0);
  holon h(holon_role::server, one_world_holon());
  for (int i = 0; i < static_cast<int>(std::lround(relay_ran * 60.0)); ++i)
    h.advance(1.0 / 60.0);
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  cvc::physics::body_state feet;
  feet.position = {x, 3.0, 0.0};
  h.add_participant("ann", false, feet);
  for (int i = 0; i < 30; ++i)
    h.advance(1.0 / 60.0);
  ASSERT_TRUE(h.get_in("ann", id, &why)) << why;
  const double dt = h.clock().fixed_dt();
  for (int i = 0; i < 20; ++i) // the driver's command set, the navigator ticked on a clock tick
    h.advance(dt);
  // The world's field time follows the holon's clock from the first step (SceneWorld::follow), so
  // its water is read at the tick's time however long the holon ran before (OW5l).
  EXPECT_NEAR(w->world().field_time(), static_cast<double>(h.tick()) * dt, 1e-9);

  cvc::ariadne::kinematic_drive not_kinematic;
  EXPECT_FALSE(v.kinematics(id, not_kinematic)) << "not the kinematic plant";
  cvc::ariadne::dynamic_drive k;
  ASSERT_TRUE(v.dynamics(id, k));
  EXPECT_TRUE(k.valid());
  EXPECT_EQ(k.preset, archetype);
  EXPECT_EQ(k.plant, plant);
  EXPECT_EQ(k.tick_steps, v.steps_per_tick());
  bool carried = false;
  for (const conference::room_entity &e : conference::room_entities_of(v))
    if (e.id == id) {
      carried = true;
      EXPECT_EQ(e.dynamics, k) << "the room's entities carry it";
      EXPECT_FALSE(e.drive.valid());
    }
  EXPECT_TRUE(carried);

  // From where the relay has it, at rest, on the same drive axes at each tick.
  cvc::ariadne::dynamic_vehicle_model::ground_fn ground;
  std::unique_ptr<SceneWorld> mine; // the client's world from the same document
  if (on_ground) {
    Scene copy = r.scene;
    copy.vehicles.clear();
    mine = SceneWorld::from_scene(app, copy, "client", "", &warnings);
    EXPECT_NE(mine, nullptr);
    if (mine) {
      mine->sync(&warnings);
      std::shared_ptr<const cvc::nav::world_grid> g;
      std::shared_ptr<const cvc::height_field> t;
      mine->vehicle_ground(g, t);
      EXPECT_TRUE(g || t) << "the world's ground";
      ground = [g, t](double x, double y) {
        return cvc::ariadne::vehicle_ground_height(g.get(), t.get(), x, y);
      };
      EXPECT_NEAR(ground(-12.0, 3.0), v.ground_height(-12.0, 3.0), 1e-9) << "the relay's ground";
    }
  }
  // A jolt vehicle's model runs in a world of the client's own with the client's statics: each
  // static body of the same document's world, on its surface (world_replica's statics); a boat's
  // with its water too (world_replica's water: the world's fluid fields, else the still water the
  // relay adds for its boats).
  cvc::ariadne::jolt_vehicle_world jw;
  const bool own_world = plant == "jolt" || plant == "dynamicboat";
  if (own_world) {
    Scene copy = r.scene;
    copy.vehicles.clear();
    mine = SceneWorld::from_scene(app, copy, "client", "", &warnings);
    ASSERT_NE(mine, nullptr);
    mine->sync(&warnings);
    for (const SceneWorldBody &b : mine->bodies())
      if (!b.moves && b.desc) {
        cvc::ariadne::avatar_static s;
        s.type = cvc::ariadne::avatar_static::kind::body;
        s.body = b.desc;
        s.material = std::make_shared<const cvc::physics::material>(
            mine->world().get_material(b.desc->material));
        jw.statics.push_back(std::move(s));
      }
    jw.gravity = mine->world().config().gravity;
    EXPECT_FALSE(jw.statics.empty()) << "the document's ground";
    if (plant == "dynamicboat") {
      for (const cvc::physics::field_snapshot &f : mine->world().snapshot().fields)
        if (f.desc.kind == cvc::physics::field_kind::fluid)
          jw.water.push_back(f.desc);
      std::shared_ptr<const cvc::nav::world_grid> g;
      std::shared_ptr<const cvc::height_field> t;
      mine->vehicle_ground(g, t);
      if (g)
        if (const auto still = cvc::ariadne::boat_still_water(app, *g, mine->world()))
          jw.water.push_back(*still);
      EXPECT_FALSE(jw.water.empty()) << "the document's water";
    }
  }
  cvc::ariadne::dynamic_vehicle_model model(k, dt, ground, own_world ? &jw : nullptr);
  EXPECT_EQ(model.on_ground(), on_ground || own_world);
  // The relay's sample of its driver as the client gets it: through the pose stream (quantized),
  // with its vehicle's angular velocity and steering angle (OW5n).
  pose_stream_encoder enc;
  pose_stream_decoder dec;
  const auto sample = [&]() {
    pose_subject s;
    s.pid = "ann";
    s.state = h.state("ann");
    s.steer = h.steer("ann");
    const cvc::pose_snapshot snap = enc.encode(h.tick(), {s}, 0); // an entry even when still
    enc.commit();
    std::vector<pose_sample> got;
    EXPECT_TRUE(dec.decode(snap, got));
    EXPECT_EQ(got.size(), 1u);
    return got.empty() ? pose_sample{} : got.front();
  };
  pose_sample now = sample();
  EXPECT_TRUE(now.steer.has_value()) << "the stream carries the steering";
  cvc::ariadne::dynamic_vehicle m = model.at(now.state, h.tick(), nullptr, now.steer);
  std::unique_ptr<cvc::ariadne::dynamic_vehicle_model> off;
  cvc::ariadne::dynamic_vehicle mo;
  if (skew != 0) {
    off = std::make_unique<cvc::ariadne::dynamic_vehicle_model>(k, dt, ground,
                                                                own_world ? &jw : nullptr);
    mo = off->at(now.state, h.tick() + skew, nullptr, now.steer);
  }
  double phase_z = 0.0;
  const auto axes = [](int step) {
    avatar_intent in;
    in.steer = 0.0;
    in.throttle = 0.0;
    in.brake = 0.0;
    if (step < 240) {
      in.throttle = 1.0;
    } else if (step < 480) {
      in.throttle = 1.0;
      in.steer = 0.5;
    } else if (step < 600) {
      in.throttle = 0.5;
      in.steer = -1.0;
    } else if (step < 840) {
      in.brake = 1.0;
    } else {
      in.throttle = -1.0;
    }
    return in;
  };
  double worst = 0.0, top = 0.0, worst_yaw = 0.0, worst_z = 0.0, worst_tilt = 0.0;
  double settled_yaw = 0.0, settled_tilt = 0.0, ride_gap = 0.0, entity_gap = 0.0;
  const cvc::physics::vec3 start = h.state("ann").position;
  const bool sampled = own_world || sampled_too;
  double climb = 0.0, lowest = start.z, highest = start.z;
  for (int step = 0; step < 1080; ++step) {
    const avatar_intent in = axes(step);
    h.set_intent("ann", in);
    const std::uint64_t before = h.tick();
    h.advance(dt);
    if (step < join)
      continue;
    if (step == join && join > 0) { // the client starts here, from the vehicle as the relay has it
      now = sample();
      m = model.at(now.state, h.tick(), nullptr, now.steer);
      if (off)
        mo = off->at(now.state, h.tick() + skew, nullptr, now.steer);
      continue;
    }
    for (std::uint64_t t = before + 1; t <= h.tick(); ++t) {
      model.step(m, t);
      command_after(m, k, in, dt);
      if (off) {
        off->step(mo, t);
        command_after(mo, k, in, dt);
      }
    }
    const cvc::physics::body_state relay = h.state("ann");
    worst = std::max(worst, std::hypot(m.box[0] - relay.position.x, m.box[1] - relay.position.y));
    const cvc::physics::quat &rq = relay.rotation;
    const double yaw =
        std::atan2(2.0 * (rq.w * rq.z + rq.x * rq.y), 1.0 - 2.0 * (rq.y * rq.y + rq.z * rq.z));
    worst_yaw = std::max(worst_yaw, std::fabs(std::remainder(m.box[3] - yaw, 6.283185307179586)));
    top = std::max(top, std::hypot(relay.linear_velocity.x, relay.linear_velocity.y));
    // The box's height and attitude, which on dynamic4w are the suspension's. The driver's pose
    // carries the heading alone (holon's ride), so the attitude is the chassis body's.
    const cvc::physics::body_state mine = cvc::ariadne::dynamic_vehicle_state(m);
    worst_z = std::max(worst_z, std::fabs(mine.position.z - relay.position.z));
    cvc::physics::quat body = relay.rotation;
    for (const entity_info &e : v.entities())
      if (e.id == id && e.chassis.valid())
        body = w->world().state(e.chassis).rotation;
    // An angle from the chassis's, the dot product over both norms (a float quaternion's norm is 1
    // only to 1e-7, which acos would read as 1 mrad).
    const auto from_body = [&body](const cvc::physics::quat &a) {
      const double na = std::sqrt(a.w * a.w + a.x * a.x + a.y * a.y + a.z * a.z);
      const double nb =
          std::sqrt(body.w * body.w + body.x * body.x + body.y * body.y + body.z * body.z);
      const double d =
          std::fabs(a.w * body.w + a.x * body.x + a.y * body.y + a.z * body.z) / (na * nb);
      return 2.0 * std::acos(std::min(1.0, d));
    };
    ride_gap = std::max(ride_gap, from_body(rq));
    bool listed = false;
    for (const pose_subject &e : conference::entity_pose_subjects(v))
      if (e.pid == conference::entity_pid(id)) {
        listed = true;
        entity_gap = std::max(entity_gap, from_body(e.state.rotation));
      }
    if (!listed)
      entity_gap = 10.0; // not in the stream at all
    const double q = std::fabs(mine.rotation.w * body.w + mine.rotation.x * body.x +
                               mine.rotation.y * body.y + mine.rotation.z * body.z);
    worst_tilt = std::max(worst_tilt, 2.0 * std::acos(std::min(1.0, q)));
    if (step >= join + 120) {
      settled_yaw =
          std::max(settled_yaw, std::fabs(std::remainder(m.box[3] - yaw, 6.283185307179586)));
      settled_tilt = std::max(settled_tilt, 2.0 * std::acos(std::min(1.0, q)));
    }
    climb = std::max(climb, relay.position.z - start.z);
    lowest = std::min(lowest, relay.position.z);
    highest = std::max(highest, relay.position.z);
    // A jolt vehicle's gear, clutch and engine are not in the pose stream, nor a boat's driver, so
    // its model is corrected by the relay's samples as the holon corrects it: every 4 ticks the
    // sample, the rest of its world as predicted for that tick. What is measured is the gap a
    // sample finds.
    if (off)
      phase_z = std::max(phase_z, std::fabs(cvc::ariadne::dynamic_vehicle_state(mo).position.z -
                                            relay.position.z));
    if (sampled && h.tick() % 4 == 0) {
      now = sample();
      m = model.at(now.state, h.tick(), &m, now.steer);
      if (off)
        mo = off->at(now.state, h.tick() + skew, &mo, now.steer);
    }
  }
  const cvc::physics::body_state end = h.state("ann");
  std::printf("  the %s model on the relay's vehicle: %.6f m and %.6f rad at worst over 9 s; "
              "height %.6f m, attitude %.6f rad (top %.2f m/s, %.1f m from the start, speed at "
              "the end %.2f m/s; climbed %.2f m, %s)\n",
              plant.c_str(), worst, worst_yaw, worst_z, worst_tilt, top,
              std::hypot(end.position.x - start.x, end.position.y - start.y),
              cvc::ariadne::dynamic_vehicle_model::speed(m), climb,
              sampled     ? "on the client's statics, the relay's sample every 4 ticks"
              : on_ground ? "on the world's ground"
                          : "on flat ground");
  result.worst = worst;
  result.worst_yaw = worst_yaw;
  result.worst_z = worst_z;
  result.worst_tilt = worst_tilt;
  result.climb = climb;
  result.heave = highest - lowest;
  result.phase_z = phase_z;
  result.settled_yaw = settled_yaw;
  result.settled_tilt = settled_tilt;
  result.ride_gap = ride_gap;
  result.entity_gap = entity_gap;
  result.end_speed = cvc::ariadne::dynamic_vehicle_model::speed(m);
  result.drive = k;
  EXPECT_GT(top, top_at_least) << "it drove";
  if (!check)
    return;
  EXPECT_LT(cvc::ariadne::dynamic_vehicle_model::speed(m), -0.5) << "and backed up at the end";
  EXPECT_LT(worst, 0.01) << "step for step";
  EXPECT_LT(worst_yaw, 0.002);
  result.worst_z = worst_z;
  result.worst_tilt = worst_tilt;
}
} // namespace

namespace {
// A drivable Humvee on DRIVES (jolt, or a dynamic plant: OW5p) and a parked vehicle of PLANT in
// its way (OW5o), on the square.
std::string ram_drivable(const std::string &plant, const std::string &drives = "jolt") {
  return std::string(R"(
world:
  vehicles:
    archetypes:
      humvee:
        vehicle: humvee
        plant: )") +
         drives + R"(
        controllers: [nav@1, none, external]
        drivable: true
      parked:
        vehicle: humvee
        plant: )" +
         plant + R"(
        controllers: [external]
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [160, 160, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";
}

// What ram_parked found.
struct ram_run {
  double worst = 0.0;        // the model's worst gap from the relay's vehicle at a sample (m)
  double stopped_at = -1e9;  // the furthest the relay's vehicle got along x (m)
  double parked_moved = 0.0; // how far the relay pushed the parked vehicle (m)
  std::size_t held = 0;      // the boxes the model held at the end
  double mass = 0.0;         // the parked vehicle's, as the room carries it (0: kinematic)
  double box_off = 0.0;      // the worst the model's box got from the relay's body (m, in plan)
};

// The relay's driver at full throttle straight at a parked vehicle of PLANT 30 m ahead, and the
// client's jolt model of the car, corrected by the relay's samples every 4 ticks through the pose
// stream. HOLD: the model holds the parked vehicle's box where the relay has it (OW5o); else it
// meets only the statics. PLANT "avatar": in its place a participant standing there, held as
// holon::held_obstacles holds a peer (OW5p). DELAY: the box is where the relay had it that many
// ticks before (a playout's delay; 0, where it is).
// WALK: an avatar's box gets its walker when knocked loose (vehicle_obstacle::walk_force).
// BRAKE: the driver brakes once its car is 3 m short of where the parked one stood, so what it hit
// flies on alone. DRIVES: the driven car's plant (OW5p: a dynamic plant's model meets the room in
// a world of its own).
void ram_parked(const std::string &plant, bool hold, ram_run &out, int delay = 0, bool walk = true,
                bool brake = false, const std::string &drives = "jolt") {
  const bool avatar = plant == "avatar";
  cvc::app app;
  register_world_block(app);
  const std::string doc = ram_drivable(avatar ? "kinematic" : plant, drives);
  LoadResult r = load_string(app, doc);
  ASSERT_TRUE(r.ok) << r.error;
  {
    const Value *world = find_world_block(r);
    ASSERT_NE(world, nullptr);
    world_rules rules = default_world_rules();
    ASSERT_EQ(parse_world_block(*world, rules), "");
    r.scene.vehicles = rules.vehicles;
  }
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles &v = *w->vehicles();
  w->sync(&warnings);
  const std::uint64_t id = spawn_kind(v, "humvee", -40.0, 0.0);
  const std::uint64_t parked = avatar ? 0 : spawn_kind(v, "parked", -10.0, 0.0);
  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  cvc::physics::body_state feet;
  feet.position = {-40.0, 3.0, 0.0};
  h.add_participant("ann", false, feet);
  if (avatar) {
    cvc::physics::body_state stands;
    stands.position = {-10.0, 0.0, 0.0};
    h.add_participant("bob", false, stands);
  }
  for (int i = 0; i < 30; ++i)
    h.advance(1.0 / 60.0);
  ASSERT_TRUE(h.get_in("ann", id, &why)) << why;
  const double dt = h.clock().fixed_dt();
  for (int i = 0; i < 20; ++i)
    h.advance(dt);
  cvc::ariadne::dynamic_drive k;
  ASSERT_TRUE(v.dynamics(id, k));

  // The parked vehicle as the room carries it: its box's size, and its pose in the relay's stream.
  std::array<double, 3> size{};
  double mass = 0.0; // as holon_sync holds it: its model's mass when the relay can push it
  for (const conference::room_entity &e : conference::room_entities_of(v))
    if (e.id == parked) {
      size = e.size;
      mass = e.dynamics.valid() ? e.dynamics.mass : 0.0;
    }
  const cvc::ariadne::avatar_body body = h.rules().avatar().body;
  if (avatar) { // as holon::held_obstacles holds a peer
    size = {body.width, body.width, body.height};
    mass = body.mass;
  }
  ASSERT_GT(size[0], 0.0);
  const cvc::physics::vec3 half{0.5 * size[0], 0.5 * size[1], 0.5 * size[2]};
  const auto parked_now = [&]() {
    if (avatar) { // its box's centre, over its feet
      cvc::physics::body_state s = h.state("bob");
      s.position.z += 0.5 * body.height;
      return s;
    }
    for (const pose_subject &e : conference::entity_pose_subjects(v))
      if (e.pid == conference::entity_pid(parked))
        return e.state;
    ADD_FAILURE() << "the parked vehicle is in the stream";
    return cvc::physics::body_state{};
  };
  std::deque<cvc::physics::body_state> seen; // the relay's, the newest last
  const auto shown_now = [&]() {
    seen.push_back(parked_now());
    while (seen.size() > static_cast<std::size_t>(delay) + 1)
      seen.pop_front();
    return seen.front();
  };
  const cvc::physics::vec3 parked_start = parked_now().position;

  // The client's model on the client's statics, with room for the parked vehicle's box.
  Scene copy = r.scene;
  copy.vehicles.clear();
  std::unique_ptr<SceneWorld> mine = SceneWorld::from_scene(app, copy, "client", "", &warnings);
  ASSERT_NE(mine, nullptr);
  mine->sync(&warnings);
  cvc::ariadne::jolt_vehicle_world jw;
  const std::vector<cvc::physics::body_id> ground = mine->ground_bodies();
  for (const SceneWorldBody &b : mine->bodies())
    if (!b.moves && b.desc) {
      cvc::ariadne::avatar_static s;
      s.type = cvc::ariadne::avatar_static::kind::body;
      s.body = b.desc;
      s.material = std::make_shared<const cvc::physics::material>(
          mine->world().get_material(b.desc->material));
      for (const cvc::physics::body_id g : ground) // as world_replica marks it (OW5p)
        s.ground = s.ground || g.value == b.id.value;
      jw.statics.push_back(std::move(s));
    }
  jw.gravity = mine->world().config().gravity;
  cvc::ariadne::vehicle_obstacle room;
  room.half_extents = half;
  room.mass = mass;
  jw.obstacle_room = {room, room};
  cvc::ariadne::dynamic_vehicle_model model(k, dt, {}, &jw);
  EXPECT_EQ(model.obstacle_room(), 2u);
  pose_stream_encoder enc;
  pose_stream_decoder dec;
  const auto sample = [&]() {
    pose_subject s;
    s.pid = "ann";
    s.state = h.state("ann");
    s.steer = h.steer("ann");
    const cvc::pose_snapshot snap = enc.encode(h.tick(), {s}, 0);
    enc.commit();
    std::vector<pose_sample> got;
    EXPECT_TRUE(dec.decode(snap, got));
    return got.empty() ? pose_sample{} : got.front();
  };
  pose_sample now = sample();
  cvc::ariadne::dynamic_vehicle m = model.at(now.state, h.tick(), nullptr, now.steer);
  avatar_intent in;
  in.throttle = 1.0;
  in.steer = 0.0;
  in.brake = 0.0;
  for (int step = 0; step < 720; ++step) {
    if (brake && h.state("ann").position.x > -10.0 - 3.0 - 2.25) {
      in.throttle = 0.0;
      in.brake = 1.0;
    }
    h.set_intent("ann", in);
    const std::uint64_t before = h.tick();
    // Where the client shows the parked vehicle: where the relay has it now (or DELAY ticks
    // before), at its velocity.
    const cvc::physics::body_state shown = shown_now();
    h.advance(dt);
    for (std::uint64_t t = before + 1; t <= h.tick(); ++t) {
      if (hold) {
        cvc::ariadne::vehicle_obstacle o;
        o.key = avatar ? 1 : parked;
        o.half_extents = half;
        o.mass = mass;
        o.walk_force = avatar && walk ? h.rules().policy.energy.force_max : 0.0;
        o.at = shown;
        o.at.position =
            shown.position + shown.linear_velocity * (static_cast<double>(t - before) * dt);
        EXPECT_TRUE(model.hold_obstacles(m, {o}));
      }
      model.step(m, t);
      command_after(m, k, in, dt);
    }
    const cvc::physics::body_state relay = h.state("ann");
    out.stopped_at = std::max(out.stopped_at, relay.position.x);
    cvc::physics::body_state box;
    if (hold && model.obstacle_state(avatar ? 1 : parked, box)) {
      const cvc::physics::vec3 there = parked_now().position;
      out.box_off =
          std::max(out.box_off, std::hypot(box.position.x - there.x, box.position.y - there.y));
    }
    if (h.tick() % 4 == 0) {
      out.worst =
          std::max(out.worst, std::hypot(m.box[0] - relay.position.x, m.box[1] - relay.position.y));
      now = sample();
      m = model.at(now.state, h.tick(), &m, now.steer);
    }
  }
  const cvc::physics::vec3 d = parked_now().position - parked_start;
  out.parked_moved = std::sqrt(cvc::physics::dot(d, d));
  out.held = model.obstacles_held();
  out.mass = mass;
}
} // namespace

// The room's vehicles in a client's jolt model (OW5o): the relay's driver rams a parked vehicle.
// The client shows it, and its model holds its box where it is shown, so the client's car meets it
// as the relay's does; without the box it drives on into it between samples, each sample pulling
// it back. A kinematic-plant vehicle is a kinematic box on the relay too, so the client's box is
// what the relay's car meets. A parked jolt vehicle is a body of its own mass there, shoved by the
// car; the client's box does not move but as the samples of its pose move it.
TEST(AriadneOneWorld, AClientsCarMeetsTheRoomsVehicles) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  for (const char *plant : {"kinematic", "jolt"}) {
    SCOPED_TRACE(plant);
    ram_run held, through;
    ram_parked(plant, true, held);
    ram_parked(plant, false, through);
    std::printf("  OW5O %s: relay's car got to x %.2f, pushed the parked one %.3f m; the model "
                "%.4f m off at a sample holding its box (mass %.0f kg), %.4f m without\n",
                plant, held.stopped_at, held.parked_moved, held.worst, held.mass, through.worst);
    EXPECT_EQ(held.held, 1u);
    EXPECT_EQ(through.held, 0u);
    // A parked jolt Humvee is shoved about 6 m: the car launches at full throttle from its first
    // tick, and the parked one holds on its brakes (it once launched a gearbox's shift late, from
    // reverse, which its park brake's stops at rest had left it in, and met the car in it).
    EXPECT_LT(held.stopped_at, -10.0 + 4.0) << "the relay's car met the parked vehicle";
    EXPECT_LT(held.worst, 0.01) << "holding its box, the model meets it as the relay's car does";
    EXPECT_GT(through.worst, 3.0 * held.worst) << "without, it drives into it between samples";
  }
}

// The room's avatars in a client's jolt model (OW5p): the relay's driver runs down a participant
// standing in its way. The model holds the avatar as holon::held_obstacles holds a peer, a
// frictionless box of the avatar body's mass where it is shown, so the client's car is slowed by
// it as the relay's is; without it, the car drives through the avatar between samples. Shown a
// playout's delay (12 ticks) behind the relay, the avatar it knocks is left where the knock sent
// it rather than put back where it stood; so is the parked jolt Humvee OW5o's test shoves.
TEST(AriadneOneWorld, AClientsCarMeetsTheRoomsAvatars) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  struct ram_case {
    const char *what;
    int delay;
    double within; // m: the most the model may be off at a sample, holding it
    bool pays;     // holding it keeps the model closer than not holding it
  };
  // The jolt Humvee, shoved about 6 m and shown 12 ticks late: its held box stands where it was
  // 0.1 s before, up to 0.6 m behind the relay's, so the model's car meets it late and is off by
  // up to about 0.16 m at a sample, more than without the box (about 0.06 m). Holding a vehicle
  // shoved that hard, shown that late, does not pay; an avatar's box does.
  for (const ram_case c : {ram_case{"avatar", 0, 0.005, true}, ram_case{"avatar", 12, 0.005, true},
                           ram_case{"jolt", 12, 0.2, false}}) {
    SCOPED_TRACE(std::string(c.what) + " " + std::to_string(c.delay));
    ram_run held, through;
    ram_parked(c.what, true, held, c.delay);
    ram_parked(c.what, false, through, c.delay);
    std::printf("  OW5P %s, shown %d ticks behind: relay's car got to x %.2f, moved it %.3f m; the "
                "model %.4f m off at a sample holding its box (%.0f kg), %.4f m without\n",
                c.what, c.delay, held.stopped_at, held.parked_moved, held.worst, held.mass,
                through.worst);
    EXPECT_EQ(held.held, 1u);
    EXPECT_GT(held.parked_moved, 1.0) << "the relay's car knocked it";
    EXPECT_LT(held.worst, c.within) << "the model meets it as the relay's car does";
    if (c.pays)
      EXPECT_LT(held.worst, through.worst);
  }
  // Its walker, knocked loose: the relay's walker brings the avatar it knocks back to rest. The
  // model's box, without one, slides on where the knock sent it until where it is shown catches
  // up with it; with one it stops as the relay's avatar does.
  ram_run walks, slides;
  ram_parked("avatar", true, walks, 12, true, true);
  ram_parked("avatar", true, slides, 12, false, true);
  std::printf(
      "  OW5P the avatar knocked by a braking car (knocked %.2f m): its box at worst %.3f m "
      "from the relay's with its walker, %.3f m without\n",
      walks.parked_moved, walks.box_off, slides.box_off);
  EXPECT_LT(walks.box_off, 0.5 * slides.box_off) << "its walker stops it as the relay's does";
}

// The room in a dynamic plant's model (OW5p): on the relay a dynamic or dynamic4w vehicle's
// chassis box is in the world, and what it hits goes back into its plant; the client's model has
// its box in a world of its own with the statics and the room's boxes, so it meets the parked
// vehicle and the avatar as the relay's does. Without them it drives on into them between
// samples. The square it drives on is ground: touching it is not a hit.
TEST(AriadneOneWorld, AClientsDynamicCarMeetsTheRoom) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  for (const char *drives : {"dynamic", "dynamic4w"})
    for (const char *what : {"kinematic", "avatar"}) {
      SCOPED_TRACE(std::string(drives) + " into " + what);
      ram_run held, through;
      ram_parked(what, true, held, 0, true, false, drives);
      ram_parked(what, false, through, 0, true, false, drives);
      std::printf("  OW5Q %s into a parked %s: relay's car got to x %.2f, moved it %.3f m; the "
                  "model %.4f m off at a sample holding its box, %.4f m without\n",
                  drives, what, held.stopped_at, held.parked_moved, held.worst, through.worst);
      EXPECT_EQ(held.held, 1u);
      EXPECT_LT(held.worst, 0.002) << "holding its box, the model meets it as the relay's does";
      EXPECT_LT(held.worst, through.worst);
      if (std::string(what) == "kinematic") {
        EXPECT_LT(held.stopped_at, -10.0 + 2.0) << "the relay's car met the parked vehicle";
        EXPECT_GT(through.worst, 0.1) << "without, it drives into it between samples";
      }
    }
}

TEST(AriadneOneWorld, AClientRunsTheDynamicVehicleItDrivesAsTheWorldDoes) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  client_run run;
  drive_as_the_world_does(kDynamicDrivable, "dynamic", run);
  EXPECT_EQ(run.drive.ground, 0.0) << "the box sits on the ground under it";
}

// The same on the dynamic4w plant (OW5e): the client's model is the relay's dyn_4w_plant alone,
// four wheels on their suspension, its flat ground at the plant's reference height, so the box's
// height and attitude follow the relay's too.
// Over a hill (OW5g): the client's model drives on the world's ground as the relay's vehicles do
// (SceneWorld::vehicle_ground of the same document: the terrain node's grid), on either dynamic
// plant, so it climbs the dome with the relay's vehicle. On flat ground it would not.
TEST(AriadneOneWorld, AClientDrivesOverTheRelaysHill) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  for (const char *plant : {"dynamic", "dynamic4w"}) {
    const std::string doc = hill_drivable(plant);
    client_run ground, flat;
    drive_as_the_world_does(doc.c_str(), plant, ground, true);
    drive_as_the_world_does(doc.c_str(), plant, flat, false, false);
    EXPECT_GT(ground.climb, 0.5) << plant << ": up the hill";
    EXPECT_LT(ground.worst_z, 0.01) << plant << ": the ride height on the slope";
    EXPECT_LT(ground.worst_tilt, 0.01) << plant << ": leaning with it";
    EXPECT_GT(flat.worst, 10.0 * ground.worst + 0.01) << plant << ": flat ground strays";
  }
}

// The same on the jolt plant (OW5i): the client's model is a Jolt vehicle in a world of its own
// made as the relay's is, on the same document's statics, so it keeps to the relay's vehicle,
// its height and attitude on its suspension included, on the square and over the hill.
TEST(AriadneOneWorld, AClientRunsTheJoltVehicleItDrivesAsTheWorldDoes) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  // Its gear, clutch and engine are not in the pose stream (the relay's vehicle pulls away half a
  // second after its model would, the navigator's hold before the driver got in left in its
  // powertrain), so the model takes the relay's sample every 4 ticks as the holon does, and what
  // is checked is the gap a sample finds: millimetres, where the plant's own drift between samples
  // is what is left. The attitude is the chassis's on its suspension, which a sample does not
  // carry.
  client_run run, over;
  drive_as_the_world_does(kJoltDrivable, "jolt", run, false, false);
  const std::string hill = hill_drivable("jolt");
  drive_as_the_world_does(hill.c_str(), "jolt", over, false, false);
  EXPECT_EQ(run.drive.plant, "jolt");
  EXPECT_GT(over.climb, 0.5) << "up the hill, on the client's statics";
  for (const client_run *c : {&run, &over}) {
    EXPECT_LT(c->ride_gap, 1e-6) << "the driver's pose is the chassis's attitude";
    EXPECT_LT(c->entity_gap, 1e-6) << "and so is the room's entity's, which clients draw";
    EXPECT_LT(c->end_speed, -0.5) << "and backed up at the end";
    EXPECT_LT(c->worst, 0.02) << "within a sample's 4 ticks";
    EXPECT_LT(c->worst_yaw, 0.005);
    EXPECT_LT(c->worst_z, 0.02) << "the ride height";
    EXPECT_LT(c->worst_tilt, 0.05) << "the body's pitch and roll";
  }
}

// The same on the dynamicboat plant (OW5j): the client's model is the relay's boat plant in a
// world of its own made as the relay's is, on the same document's statics and water, so it keeps
// to the relay's launch, its height and attitude afloat included, through throttle, a turn,
// astern and reverse on the lake.
TEST(AriadneOneWorld, AClientRunsTheBoatItDrivesAsTheWorldDoes) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  client_run run;
  drive_as_the_world_does(kBoatDrivable, "dynamicboat", run, false, false, "launch", -25.0, 2.0);
  EXPECT_EQ(run.drive.plant, "dynamicboat");
  // A launch's propeller astern is slow to stop it: 2 s astern and 2 s reversing take it from
  // 3.1 m/s to under 1 (a car would be backing up by then).
  EXPECT_LT(run.end_speed, 1.5) << "astern slowed it";
  EXPECT_LT(run.worst, 0.02) << "within a sample's 4 ticks";
  EXPECT_LT(run.worst_yaw, 0.005);
  EXPECT_LT(run.worst_z, 0.02) << "afloat at the relay's height";
  EXPECT_LT(run.worst_tilt, 0.05) << "the hull's pitch and roll";
}

// A boat's model, as a relay sends it to its clients (conference::room_entities_of): fitted to its
// length overall, its base its keel (its hull's bottom, hull-body z), where the boat node and a
// scene's own entity layer put it; not the lake's bed under it, which a car's base is the ground.
TEST(AriadneWorldBoats, ABoatsModelSitsOnItsKeelOnARelaysClients) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, kBoatDrivable);
  ASSERT_TRUE(r.ok) << r.error;
  {
    const Value *world = find_world_block(r);
    ASSERT_NE(world, nullptr);
    world_rules rules = default_world_rules();
    ASSERT_EQ(parse_world_block(*world, rules), "");
    r.scene.vehicles = rules.vehicles;
  }
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles &v = *w->vehicles();
  w->sync(&warnings);
  const std::uint64_t id = spawn_kind(v, "launch", -25.0, 0.0);
  for (int i = 0; i < 60; ++i) {
    v.before_step();
    w->world().step();
    v.after_step();
  }
  const entity_info e = entity(v, id);
  ASSERT_TRUE(e.placed);
  const cvc::physics::dyn_boat_desc b = boat_desc_of(r.scene.vehicles[0]);
  double keel = 1e30;
  for (const cvc::physics::vec3 &p : b.boat.hull.hull->vertices)
    keel = std::min(keel, p.z);
  const std::vector<conference::room_entity> wire = conference::room_entities_of(v);
  ASSERT_EQ(wire.size(), 1u);
  EXPECT_DOUBLE_EQ(wire[0].base_z, keel) << "its keel";
  EXPECT_LT(keel, 0.0);
  EXPECT_LT(e.ground_z - e.z, keel - 1.0) << "the lake's bed is well below its keel";
  if (b.length_overall > 0.0)
    EXPECT_DOUBLE_EQ(wire[0].fit_length, b.length_overall);
}

// A lake with a wind sea on it (OW5l): kBoatDrivable's made wider and deeper (12 m at its
// middle, so the waves do not fade over its shallows), the wind at 14 m/s over a long fetch, no
// lee.
const char *kBoatWaves = R"(
world:
  vehicles:
    archetypes:
      launch:
        plant: dynamicboat:launch
        controllers: [nav@1, none, external]
        drivable: true
scene:
  physics: {}
  world: { source: lakeside, cell: 2 }
  nodes:
    - node: terrain
      world: lakeside
      source:
        heightfield:
          size: 300
          resolution: 151
          layers:
            - { kind: dome, amplitude: -13, radius: 110 }
      body: static
    - node: water
      type: water
      ground: terrain
      level: -1
      wind_speed: 14
      fetch: 20000
      lee: 0
      body: {}
)";

// The same boat on a lake with waves (OW5l). The relay reads its water's waves at the clock's time
// (SceneWorld::follow anchors its world's field time there), and the client's model reads them at
// the sample's tick's time, so the client's boat rides the relay's waves, here with the relay's
// holon 7 s on before its world was attached. The driver's pose carries the hull's attitude and
// vertical speed (OW5m), so the model takes them from each sample, from the first.
TEST(AriadneOneWorld, AClientsBoatRidesTheRelaysWaves) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  client_run still, waves;
  drive_as_the_world_does(kBoatDrivable, "dynamicboat", still, false, false, "launch", -25.0, 2.0,
                          7.0);
  drive_as_the_world_does(kBoatWaves, "dynamicboat", waves, false, false, "launch", -25.0, 2.0, 7.0,
                          120);
  std::printf(
      "  the relay's launch heaved %.3f m on still water, %.3f m on the waves; a model "
      "reading the waves a second off is %.3f m off its height; from the second second, "
      "%.4f rad of heading and %.4f of attitude at worst (%.4f in the first); the driver's pose "
      "%.2g rad from the hull's attitude\n",
      still.heave, waves.heave, waves.phase_z, waves.settled_yaw, waves.settled_tilt,
      waves.worst_tilt, waves.ride_gap);
  EXPECT_GT(waves.heave, 2.0 * still.heave + 0.1) << "the waves move it";
  // Each sample puts the hull at the relay's height, attitude and spin (OW5m, OW5n), so a model
  // reading the waves a second off has only 4 ticks to drift from them; it still drifts 2.5 x as
  // far (half a second off drifts only 2.3 x: 8 mm).
  EXPECT_GT(waves.phase_z, 2.5 * waves.worst_z) << "on the relay's waves, not others";
  for (const client_run *c : {&still, &waves}) {
    EXPECT_LT(c->ride_gap, 1e-6) << "the driver's pose is the hull's attitude";
    EXPECT_LT(c->entity_gap, 1e-6) << "and so is the room's entity's, which clients draw";
    EXPECT_LT(c->worst, 0.02) << "within a sample's 4 ticks";
    EXPECT_LT(c->worst_z, 0.02) << "afloat at the relay's height";
    EXPECT_LT(c->worst_yaw, 0.01);
    EXPECT_LT(c->worst_tilt, 0.02) << "the hull's pitch and roll, from the first sample";
    EXPECT_LT(c->settled_tilt, 0.01) << "from the second second";
  }
}

// A launch on a lake in a 6 m/s wind (OW5q), the water's sea grown by the scene's wind, and a
// storm (add_storm, time-lapsed by 15) whose front reaches the lake a few seconds in.
const char *kStormBoat = R"(
world:
  vehicles:
    archetypes:
      launch:
        plant: dynamicboat:launch
        controllers: [nav@1, none, external]
        drivable: true
scene:
  physics: {}
  wind: { speed: 6, dir: 0, gustiness: 0 }
  world: { source: lakeside, cell: 2 }
  nodes:
    - node: terrain
      world: lakeside
      source:
        heightfield:
          size: 400
          resolution: 201
          layers:
            - { kind: dome, amplitude: -30, radius: 150 }
      body: static
    - node: water
      type: water
      ground: terrain
      level: 0
      wave_amp: 0.3
      lee: 0
      body: {}
)";

// The fluid fields WORLD has (a water node's), and with AIR its flow fields after them (the scene's
// wind with the storms' fronts), as world_replica takes them (OW5q).
std::vector<cvc::physics::field> water_of(const SceneWorld &world, bool air = false) {
  std::vector<cvc::physics::field> out;
  for (const cvc::physics::field_snapshot &f : world.world().snapshot().fields)
    if (f.desc.kind == cvc::physics::field_kind::fluid)
      out.push_back(f.desc);
  if (air)
    for (const cvc::physics::field_snapshot &f : world.world().snapshot().fields)
      if (f.desc.kind == cvc::physics::field_kind::flow)
        out.push_back(f.desc);
  return out;
}

// A sea the relay's storms grow (OW5q). The relay's holon runs its world on its own clock, so the
// sea's keyframes are timed on it, and the storm's front grows the sea under the relay's launch as
// it crosses the lake. The relay publishes each water node's last keyframe (world_on_of's seas),
// and a client's world from the same document makes the same sea from it (SceneWorld::follow_sea),
// which its boat's model floats on from the tick the relay's went in after (set_water). One that
// keeps its document's sea floats on another sea once the front is over the lake.
TEST(AriadneOneWorld, AClientsBoatRidesTheSeaTheRelaysStormsGrow) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, kStormBoat);
  ASSERT_TRUE(r.ok) << r.error;
  {
    const Value *world = find_world_block(r);
    ASSERT_NE(world, nullptr);
    world_rules rules = default_world_rules();
    ASSERT_EQ(parse_world_block(*world, rules), "");
    r.scene.vehicles = rules.vehicles;
  }
  add_storm(r, -1200.0, 0.0, 15.0);
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_NE(w, nullptr);
  WorldVehicles &v = *w->vehicles();
  w->sync(&warnings);
  const std::uint64_t id = spawn_kind(v, "launch", -40.0, 0.0);
  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  cvc::physics::body_state feet;
  feet.position = {-40.0, 3.0, 0.0};
  h.add_participant("ann", false, feet);
  for (int i = 0; i < 30; ++i)
    h.advance(1.0 / 60.0);
  ASSERT_TRUE(h.get_in("ann", id, &why)) << why;
  const double dt = h.clock().fixed_dt();
  for (int i = 0; i < 20; ++i)
    h.advance(dt);
  cvc::ariadne::dynamic_drive k;
  ASSERT_TRUE(v.dynamics(id, k));
  ASSERT_EQ(k.plant, "dynamicboat");

  // The client's world from the same document, on the relay's ticks (world_replica's), and two
  // models of the launch on its statics and water: one follows the relay's sea, one does not.
  Scene copy = r.scene;
  copy.vehicles.clear();
  std::unique_ptr<SceneWorld> mine = SceneWorld::from_scene(app, copy, "client", "", &warnings);
  ASSERT_NE(mine, nullptr);
  mine->sync(h.clock(), &warnings);
  cvc::ariadne::jolt_vehicle_world jw;
  for (const SceneWorldBody &b : mine->bodies())
    if (!b.moves && b.desc) {
      cvc::ariadne::avatar_static s;
      s.type = cvc::ariadne::avatar_static::kind::body;
      s.body = b.desc;
      s.material = std::make_shared<const cvc::physics::material>(
          mine->world().get_material(b.desc->material));
      jw.statics.push_back(std::move(s));
    }
  jw.gravity = mine->world().config().gravity;
  jw.water = water_of(*mine);
  ASSERT_EQ(jw.water.size(), 1u) << "the water node's field";
  cvc::ariadne::jolt_vehicle_world aired = jw;
  aired.water = water_of(*mine, true);
  ASSERT_EQ(aired.water.size(), 2u) << "and the air, the scene's wind with the storm's front";
  // FOLLOWS: the relay's sea and its air (world_replica's); STILL: the relay's sea, no air; KEEPS:
  // its document's sea, no air.
  cvc::ariadne::dynamic_vehicle_model follows(k, dt, {}, &aired), still(k, dt, {}, &jw),
      keeps(k, dt, {}, &jw);
  pose_stream_encoder enc;
  pose_stream_decoder dec;
  const auto sample = [&]() {
    pose_subject s;
    s.pid = "ann";
    s.state = h.state("ann");
    s.steer = h.steer("ann");
    const cvc::pose_snapshot snap = enc.encode(h.tick(), {s}, 0);
    enc.commit();
    std::vector<pose_sample> got;
    EXPECT_TRUE(dec.decode(snap, got));
    return got.empty() ? pose_sample{} : got.front();
  };
  pose_sample now = sample();
  cvc::ariadne::dynamic_vehicle mf = follows.at(now.state, h.tick(), nullptr, now.steer);
  cvc::ariadne::dynamic_vehicle mk = keeps.at(now.state, h.tick(), nullptr, now.steer);
  cvc::ariadne::dynamic_vehicle ms = still.at(now.state, h.tick(), nullptr, now.steer);
  double xy_s = 0.0, tilt_s = 0.0, z_s = 0.0;
  std::map<std::string, SceneWaterKeyframe> had;
  int taken = 0;
  double worst_f = 0.0, worst_k = 0.0, heave_lo = 1e9, heave_hi = -1e9;
  double tilt_f = 0.0, tilt_k = 0.0, xy_f = 0.0, xy_k = 0.0;
  // The angle between the model's hull and the relay's.
  const auto apart = [](const cvc::physics::quat &a, const cvc::physics::quat &b) {
    const double na = std::sqrt(a.w * a.w + a.x * a.x + a.y * a.y + a.z * a.z);
    const double nb = std::sqrt(b.w * b.w + b.x * b.x + b.y * b.y + b.z * b.z);
    const double d = std::fabs(a.w * b.w + a.x * b.x + a.y * b.y + a.z * b.z) / (na * nb);
    return 2.0 * std::acos(std::min(1.0, d));
  };
  avatar_intent in;
  in.throttle = 0.6;
  in.steer = 0.15;
  for (int step = 0; step < 1080; ++step) {
    h.set_intent("ann", in);
    const std::uint64_t before = h.tick();
    h.advance(dt);
    // The relay's seas as the room carries them, and the client's world after them.
    std::uint64_t from = 0;
    bool fresh = false;
    for (const conference::room_water_sea &s : world_on_of(*w).seas) {
      SceneWaterKeyframe kf;
      kf.from = {s.from_speed, s.from_dir, s.from_fetch};
      kf.to = {s.to_speed, s.to_dir, s.to_fetch};
      kf.t0 = s.t0;
      kf.t1 = s.t1;
      kf.keyframe = s.keyframe;
      kf.from_tick = s.from_tick;
      if (had[s.node] == kf)
        continue;
      had[s.node] = kf;
      EXPECT_TRUE(mine->follow_sea(s.node, kf));
      fresh = true;
      from = std::max(from, kf.from_tick);
    }
    mine->sync(h.clock(), &warnings);
    if (fresh) {
      follows.set_water(water_of(*mine, true), from);
      still.set_water(water_of(*mine), from);
      ++taken;
    }
    for (std::uint64_t t = before + 1; t <= h.tick(); ++t) {
      follows.step(mf, t);
      command_after(mf, k, in, dt);
      keeps.step(mk, t);
      command_after(mk, k, in, dt);
      still.step(ms, t);
      command_after(ms, k, in, dt);
    }
    const cvc::physics::body_state relay = h.state("ann");
    heave_lo = std::min(heave_lo, relay.position.z);
    heave_hi = std::max(heave_hi, relay.position.z);
    if (step >= 120) {
      const cvc::physics::body_state f = cvc::ariadne::dynamic_vehicle_state(mf);
      const cvc::physics::body_state g = cvc::ariadne::dynamic_vehicle_state(mk);
      worst_f = std::max(worst_f, std::fabs(f.position.z - relay.position.z));
      worst_k = std::max(worst_k, std::fabs(g.position.z - relay.position.z));
      tilt_f = std::max(tilt_f, apart(f.rotation, relay.rotation));
      tilt_k = std::max(tilt_k, apart(g.rotation, relay.rotation));
      xy_f = std::max(xy_f,
                      std::hypot(f.position.x - relay.position.x, f.position.y - relay.position.y));
      xy_k = std::max(xy_k,
                      std::hypot(g.position.x - relay.position.x, g.position.y - relay.position.y));
      const cvc::physics::body_state e = cvc::ariadne::dynamic_vehicle_state(ms);
      z_s = std::max(z_s, std::fabs(e.position.z - relay.position.z));
      tilt_s = std::max(tilt_s, apart(e.rotation, relay.rotation));
      xy_s = std::max(xy_s,
                      std::hypot(e.position.x - relay.position.x, e.position.y - relay.position.y));
    }
    if (h.tick() % 4 == 0) {
      now = sample();
      mf = follows.at(now.state, h.tick(), &mf, now.steer);
      mk = keeps.at(now.state, h.tick(), &mk, now.steer);
      ms = still.at(now.state, h.tick(), &ms, now.steer);
    }
  }
  const SceneWaterKeyframe relays = w->water("water")->keyframe();
  const SceneWaterKeyframe clients = mine->water("water")->keyframe();
  std::printf("  OW5Q the relay's sea: %llu keyframes (the last in after tick %llu), the client's "
              "%llu (%d taken); the launch heaved %.3f m; the model off its height, attitude and "
              "place by %.4f m, %.4f rad, %.4f m following the relay's sea, %.4f m, %.4f rad, "
              "%.4f m on its document's\n",
              static_cast<unsigned long long>(relays.keyframe),
              static_cast<unsigned long long>(relays.from_tick),
              static_cast<unsigned long long>(clients.keyframe), taken, heave_hi - heave_lo,
              worst_f, tilt_f, xy_f, worst_k, tilt_k, xy_k);
  std::printf("  OW5Q without the relay's air on the hull: %.4f m, %.4f rad, %.4f m\n", z_s, tilt_s,
              xy_s);
  // The client's air is the relay's to the bit, the storm's front in it, at the clock's time.
  ASSERT_TRUE(w->wind_field().valid());
  const cvc::physics::field relay_air = w->world().get_field(w->wind_field());
  const cvc::physics::field client_air = water_of(*mine, true).back();
  ASSERT_TRUE(relay_air.wind && client_air.wind);
  int air_off = 0;
  double strongest = 0.0;
  for (double t : {0.0, 3.0, 6.0, 9.0})
    for (double x : {-300.0, -100.0, -40.0, 0.0, 60.0}) {
      const cvc::physics::vec3 p{x, 5.0, 2.0};
      const cvc::physics::vec3 a = relay_air.wind->velocity(p, t),
                               b = client_air.wind->velocity(p, t);
      if (a.x != b.x || a.y != b.y || a.z != b.z)
        ++air_off;
      strongest = std::max(strongest, std::hypot(a.x, a.y));
    }
  EXPECT_EQ(air_off, 0) << "the client's air, the relay's";
  EXPECT_GT(strongest, 8.0) << "a front in it (the wind is 6 m/s)";
  EXPECT_LE(xy_f, xy_s + 1e-4) << "the air on the hull, as on the relay's";
  EXPECT_GE(relays.keyframe, 2u) << "the front grew the relay's sea";
  EXPECT_EQ(clients.keyframe, relays.keyframe);
  EXPECT_TRUE(clients == relays) << "the same keyframe, the same tick";
  EXPECT_GE(taken, 2);
  EXPECT_LT(worst_f, 0.5 * worst_k) << "on the relay's sea, not its document's";
}

// The water a client's boat floats on (OW5j): the replica of the relay's document carries its
// world's water (the water node's field) with the statics, and the holon has it from client_pump.
// A world without water of its own over the grid's lake gets the still water the relay adds for
// its boats (boat_still_water); one with it, none.
TEST(AriadneOneWorld, AClientsReplicaHasTheRelaysWater) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  namespace fs = std::filesystem;
  const TempPath dir("cvc_ow5j_water");
  fs::create_directories(dir);
  const fs::path doc = dir / "lake.ari";
  {
    std::ofstream out(doc, std::ios::binary);
    out << "meta: { name: lake, min_libcvc: \"0.0.0\" }" << kBoatDrivable;
  }
  cvc::app app;
  register_world_block(app);
  const std::string room = "lake";
  conference::write_room_world_source(app, room,
                                      {doc.string(), conference::file_sha256(doc.string())});
  world_replica world;
  for (int i = 0; i < 5 && !world.ready(); ++i)
    world.pump(app, room);
  ASSERT_TRUE(world.ready()) << world.status();
  ASSERT_EQ(world.water().size(), 1u) << "the water node's field";
  EXPECT_EQ(world.water()[0].kind, cvc::physics::field_kind::fluid);
  // The same document's world, as the replica builds it: its grid's lake under the water node.
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  r.scene.vehicles.clear();
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> mine = SceneWorld::from_scene(app, r.scene, "mine", "", &warnings);
  ASSERT_NE(mine, nullptr);
  mine->sync(&warnings);
  std::shared_ptr<const cvc::nav::world_grid> grid;
  std::shared_ptr<const cvc::height_field> terrain;
  mine->vehicle_ground(grid, terrain);
  ASSERT_NE(grid, nullptr);
  ASSERT_TRUE(grid->has_water());
  EXPECT_FALSE(cvc::ariadne::boat_still_water(app, *grid, mine->world()).has_value())
      << "the world has its own water there";
  cvc::physics::world dry;
  const std::optional<cvc::physics::field> still = cvc::ariadne::boat_still_water(app, *grid, dry);
  ASSERT_TRUE(still.has_value()) << "a world without water over the lake";
  dry.add_field(*still);
  EXPECT_DOUBLE_EQ(dry.water_at({0.0, 0.0, -2.0}).density, 1000.0) << "under the level";
  EXPECT_FALSE(dry.water_at({0.0, 0.0, -0.5}).wet) << "over it";

  // The holon has it with the statics.
  holon client(holon_role::client, room_holon_config());
  conference::room_join(app, room, "ann");
  cvc::physics::body_state feet;
  feet.position = {60.0, 0.0, 1.0};
  write_pose(app, room, "ann", feet, 100);
  client_pump(client, app, room, "ann", 1.0 / 60.0, nullptr, &world);
  EXPECT_TRUE(client.statics_stamp().same(world.stamp()));
  vehicle_archetype launch;
  launch.id = "launch";
  launch.plant = "dynamicboat";
  launch.preset = "launch";
  const cvc::physics::vehicle_desc d = vehicle_desc_of(launch);
  cvc::ariadne::dynamic_drive k;
  k.plant = "dynamicboat";
  k.preset = "launch";
  k.mass = d.mass;
  k.max_speed = d.max_speed;
  k.max_steer = d.max_steer;
  k.vmax = d.max_speed;
  k.tick_steps = 12;
  EXPECT_TRUE(client.predict_vehicle("ann", k)) << "a boat's model, on that water";
  std::error_code ec;
  fs::remove_all(dir, ec);
}

// ----------------
// The relay's wake on its clients (ARIADNE_WORLDS.md section 18.10, C6): the relay publishes a
// record of each wake (conference::room_wakes), and a client regenerates the waves from the same
// bodies' poses (cvc::physics::wake_replica), never making a wake of its own.
// ----------------
namespace {

// kBoatDrivable's lake with its wake on.
std::string boat_wake_doc() {
  std::string doc = kBoatDrivable;
  const std::string at = "      wave_amp: 0\n";
  doc.insert(doc.find(at) + at.size(), "      wake_push: 1\n");
  return doc;
}

// The lake's world as a relay runs it: two launches, one running east at full throttle past the
// other, moored, 6 m off its line; a server holon running the world on its clock.
struct wake_relay_run {
  cvc::app app;
  LoadResult r;
  std::unique_ptr<SceneWorld> w;
  std::unique_ptr<holon> h;
  std::uint64_t runner = 0, moored = 0;
  cvc::physics::field_id water;
  bool ok = false;
  explicit wake_relay_run(const std::string &doc) {
    r = load_vehicles(doc.c_str());
    if (!r.ok)
      return;
    std::vector<std::string> warnings;
    w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
    if (!w)
      return;
    w->sync(&warnings);
    WorldVehicles &v = *w->vehicles();
    runner = spawn_kind(v, "launch", -25.0, 0.0);
    moored = spawn_kind(v, "launch", -5.0, 6.0);
    entity_intent go;
    go.command = entity_intent::mode::replace;
    go.steer = 0.0;
    go.accel = 3.0;
    v.set_intent(runner, go);
    h = std::make_unique<holon>(holon_role::server, one_world_holon());
    std::string why;
    if (!h->attach_world(w.get(), &why))
      return;
    for (const auto &[node, id] : w->node_fields())
      if (node == "water")
        water = id;
    ok = water.valid();
  }
};

} // namespace

// The relay's record (room_wake_relay): its water's wake with the window where the boats are, the
// phase on the room's clock and the two launches by their entity pids. A mirror given the record
// and the relay's own poses of the launches at its wave ticks has the relay's waves to the bit:
// the record's phase, window and body ids, and a boat's hull from its preset at its streamed
// origin, are what the relay's wake heard.
TEST(AriadneOneWorld, TheRelaysWakeRecordMirrorsItsWavesToTheBit) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  wake_relay_run run(boat_wake_doc());
  ASSERT_TRUE(run.ok);
  conference::room_wake_relay relay;
  const std::string room = "lake";
  const double dt = run.h->clock().fixed_dt();
  const vehicle_archetype &launch = run.r.scene.vehicles[0];
  std::unique_ptr<cvc::physics::wake_replica> mirror;
  conference::room_wake pinned;
  pinned.cells = -1;
  std::map<std::uint32_t, cvc::physics::body_state> prev; // the launches at the step before
  std::vector<std::array<double, 2>> probes;
  for (double x = -30.0; x <= 20.0; x += 5.0)
    for (double y = -10.0; y <= 15.0; y += 5.0)
      probes.push_back({x, y});
  double worst = 0.0, peak = 0.0;
  int compared = 0;
  for (int i = 0; i < 120 * 8; ++i) {
    run.h->advance(dt);
    relay.step(run.app, room, run.w.get(), *run.h);
    const std::uint64_t tick = run.h->tick();
    ASSERT_EQ(relay.wakes().size(), 1u);
    const conference::room_wake &rec = relay.wakes()[0];
    if (!mirror) {
      const cvc::physics::field f = run.w->world().get_field(run.water);
      mirror = std::make_unique<cvc::physics::wake_replica>(rec.params(f.wake.shore), dt);
      mirror->set_phase(rec.phase);
    }
    if (!(rec == pinned)) { // the record's window, as a client takes it when the record moves
      mirror->pin(rec.placed, rec.ci, rec.cj, rec.moved_at);
      pinned = rec;
    }
    // The wave tick the relay's last step stepped at (its poses those at the tick before).
    if (tick >= 1 &&
        (tick - 1 + rec.period_steps - rec.phase % rec.period_steps) % rec.period_steps == 0 &&
        !prev.empty()) {
      std::vector<cvc::physics::wake_source> sources;
      for (const conference::room_wake_source &s : rec.sources) {
        const auto it = prev.find(s.body);
        if (it == prev.end())
          continue;
        cvc::physics::wake_source src;
        src.id = s.body;
        src.shape = cvc::physics::wake_shape::of(boat_desc_of(launch).boat.hull);
        src.position = it->second.position;
        src.rotation = it->second.rotation;
        sources.push_back(src);
      }
      mirror->step(tick - 1, static_cast<double>(tick - 1) * dt, sources,
                   run.w->world().get_field(run.water));
      for (const std::array<double, 2> &p : probes) {
        const double relay_h = run.w->world().field_wake_height(run.water, p[0], p[1]);
        peak = std::max(peak, std::fabs(relay_h));
        worst = std::max(worst, std::fabs(mirror->height(p[0], p[1]) - relay_h));
      }
      ++compared;
    }
    // The launches' hull bodies now, by body id (the record's).
    prev.clear();
    for (const entity_info &e : run.w->vehicles()->entities())
      if (e.placed)
        prev[e.chassis.value] = run.w->world().state(e.chassis);
  }
  const conference::room_wake &rec = relay.wakes()[0];
  std::printf("[wake record] %s window at (%lld, %lld), phase %llu of %llu, %zu sources (%s %s); "
              "%d wave steps compared, the mirror off the relay by %.3g m (waves up to %.4f m); "
              "%llu record writes\n",
              rec.placed ? "placed" : "no", static_cast<long long>(rec.ci),
              static_cast<long long>(rec.cj), static_cast<unsigned long long>(rec.phase),
              static_cast<unsigned long long>(rec.period_steps), rec.sources.size(),
              rec.sources.empty() ? "" : rec.sources[0].pid.c_str(),
              rec.sources.size() < 2 ? "" : rec.sources[1].pid.c_str(), compared, worst, peak,
              static_cast<unsigned long long>(relay.writes()));
  EXPECT_EQ(rec.node, "water");
  EXPECT_TRUE(rec.placed);
  ASSERT_EQ(rec.sources.size(), 2u) << "both launches make waves";
  EXPECT_EQ(rec.sources[0].pid, conference::entity_pid(run.runner));
  EXPECT_EQ(rec.sources[1].pid, conference::entity_pid(run.moored));
  EXPECT_GT(compared, 100);
  EXPECT_GT(peak, 0.01) << "the runner made waves";
  EXPECT_EQ(worst, 0.0) << "the mirror is the relay's wake to the bit";
  EXPECT_LT(relay.writes(), 20u) << "written when it changes, not every step";

  // The section round-trips.
  const std::vector<conference::room_wake> back = conference::read_room_wakes(run.app, room);
  ASSERT_EQ(back.size(), 1u);
  EXPECT_TRUE(back[0] == rec);
  // A world the holon does not run publishes none.
  conference::room_wake_relay other;
  holon lone(holon_role::server, one_world_holon());
  other.step(run.app, "elsewhere", run.w.get(), lone);
  EXPECT_TRUE(other.wakes().empty());
}

// A client's replica of the relay's document follows the relay's wake: its water has no wake of
// its own and reads the mirror (field::followed_wake), which steps on the relay's wave ticks from
// the launches as the client's playout shows them, near the relay's waves.
TEST(AriadneOneWorld, AClientsWaterFollowsTheRelaysWake) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  namespace fs = std::filesystem;
  const fs::path dir = fs::temp_directory_path() / "cvc_c6_wake";
  fs::create_directories(dir);
  const fs::path doc = dir / "lake.ari";
  {
    std::ofstream out(doc, std::ios::binary);
    out << "meta: { name: lake, min_libcvc: \"0.0.0\" }" << boat_wake_doc();
  }
  wake_relay_run run(boat_wake_doc());
  ASSERT_TRUE(run.ok);
  cvc::app &app = run.app;
  register_world_block(app);
  const std::string room = "lake";
  conference::write_room_world_source(app, room,
                                      {doc.string(), conference::file_sha256(doc.string())});
  world_replica world;
  for (int i = 0; i < 5 && !world.ready(); ++i)
    world.pump(app, room);
  ASSERT_TRUE(world.ready()) << world.status();
  ASSERT_EQ(world.water().size(), 1u);
  EXPECT_FALSE(world.water()[0].wake.on()) << "no wake of the client's own";
  EXPECT_FALSE(world.water()[0].followed_wake) << "none to follow yet";

  conference::room_wake_relay relay;
  conference::room_entity_relay entities; // the launches' identities, as the relay sends them
  entity_playout playout;
  holon client(holon_role::client, room_holon_config());
  conference::room_join(app, room, "ann");
  cvc::physics::body_state feet;
  feet.position = {60.0, 0.0, 1.0};
  write_pose(app, room, "ann", feet, 1);
  const double dt = run.h->clock().fixed_dt();
  std::map<std::uint64_t, std::vector<double>> relay_heights; // by tick, at the probes
  std::vector<std::array<double, 2>> probes;
  for (double x = -30.0; x <= 20.0; x += 5.0)
    for (double y = -10.0; y <= 15.0; y += 5.0)
      probes.push_back({x, y});
  for (int i = 0; i < 120 * 8; ++i) {
    run.h->advance(dt);
    relay.step(app, room, run.w.get(), *run.h);
    entities.step(app, room, run.w->vehicles());
    const std::uint64_t tick = run.h->tick();
    // The relay's waves at the tick its last wave step heard, and the launches' poses as the stream
    // sends them.
    std::vector<double> hs;
    for (const std::array<double, 2> &p : probes)
      hs.push_back(run.w->world().field_wake_height(run.water, p[0], p[1]));
    relay_heights[tick] = hs;
    for (const entity_info &e : run.w->vehicles()->entities())
      if (e.placed)
        playout.apply(conference::entity_pid(e.id), entity_ride(e, &run.w->world()), tick);
    if (i % 2 == 1) { // the client's frames at 60 Hz
      playout.pump(app, room, 2.0 * dt);
      client_pump(client, app, room, "ann", 2.0 * dt, &playout, &world);
    }
  }
  ASSERT_EQ(world.water().size(), 1u);
  EXPECT_FALSE(world.water()[0].wake.on());
  EXPECT_TRUE(world.water()[0].followed_wake) << "the relay's wake, mirrored";
  const cvc::physics::wake_replica *mirror = world.wake_mirror("water");
  ASSERT_NE(mirror, nullptr);
  EXPECT_GT(world.wake_steps(), 100u);
  ASSERT_TRUE(mirror->stepped());
  // The mirror at its last wave step against the relay's waves after that step.
  const std::uint64_t at = mirror->last_step() + 1;
  ASSERT_TRUE(relay_heights.count(at));
  double worst = 0.0, peak = 0.0;
  for (std::size_t k = 0; k < probes.size(); ++k) {
    const double relay_h = relay_heights[at][k];
    peak = std::max(peak, std::fabs(relay_h));
    worst = std::max(worst, std::fabs(mirror->height(probes[k][0], probes[k][1]) - relay_h));
  }
  std::printf("[wake follow] the client's mirror at tick %llu (the relay at %llu): off the relay's "
              "waves by %.4f m at most, the waves up to %.4f m; %llu wave steps\n",
              static_cast<unsigned long long>(mirror->last_step()),
              static_cast<unsigned long long>(run.h->tick()), worst, peak,
              static_cast<unsigned long long>(world.wake_steps()));
  EXPECT_GT(peak, 0.01);
  // Measured on x86_64 MSVC (2026-12-06): 3.3 mm off waves up to 8.8 cm; pinned at twice that
  // share.
  EXPECT_LT(worst, 0.075 * peak) << "the relay's waves, from the launches as the client shows them";
  // And the holon's water is that water.
  EXPECT_EQ(client.water_revision(), world.water_revision());
  std::error_code ec;
  fs::remove_all(dir, ec);
}

// The relay's sea through the room (OW5q): the relay publishes each water node's last keyframe with
// what it has on (room_world_on's seas), and a client's replica of its document makes the same sea
// (WaterRuntime::follow_sea) and hands the holon the new water with the tick it goes in after
// (world_replica::water_revision, water_from_tick; holon::set_water). The same keyframe again is
// the sea it has. The relay's storms the same way (room_world_on's weathers: a live
// weather.events, a new storm-wind peak): the replica's air is made again with them. And the
// document the client draws shows the relay's sea at the relay's time and its storms
// (show_relay_seas: the scene's shown_clock, the water node's water.sea, the weather node's keys,
// the sun), where it has those nodes.
TEST(AriadneOneWorld, AClientsReplicaFollowsTheRelaysSea) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  namespace fs = std::filesystem;
  const TempPath dir("cvc_ow5q_sea");
  fs::create_directories(dir);
  const fs::path doc = dir / "sea.ari";
  {
    std::ofstream out(doc, std::ios::binary);
    out << "meta: { name: sea, min_libcvc: \"0.0.0\" }" << kStormBoat
        << "    - node: weather\n      type: weather\n      chance: 0\n      area: 100\n";
  }
  cvc::app app;
  register_world_block(app);
  const std::string room = "sea";
  conference::write_room_world_source(app, room,
                                      {doc.string(), conference::file_sha256(doc.string())});
  world_replica world;
  for (int i = 0; i < 5 && !world.ready(); ++i)
    world.pump(app, room);
  ASSERT_TRUE(world.ready()) << world.status();
  ASSERT_EQ(world.water().size(), 2u) << "the water node's field, then the air";
  EXPECT_EQ(world.water()[0].kind, cvc::physics::field_kind::fluid);
  EXPECT_EQ(world.water()[1].kind, cvc::physics::field_kind::flow);
  const cvc::physics::field grown = world.water()[0];
  EXPECT_EQ(world.water_revision(), 0u);
  const section_stamp built = world.stamp();
  world.pump(app, room);
  EXPECT_TRUE(world.stamp().same(built)) << "a frame with nothing new builds nothing";
  const WaterRuntime *water = world.world()->water("water");
  ASSERT_NE(water, nullptr);
  EXPECT_FALSE(water->following()) << "its own sea until the relay's comes";
  const double fetch = water->keyframe().to.fetch_m;

  // The relay's sea: its third keyframe, 6 m/s grown to 9, its field in after tick 600.
  conference::room_world_on on;
  on.world = world.world()->world_on();
  conference::room_water_sea s;
  s.node = "water";
  s.keyframe = 3;
  s.from_tick = 600;
  s.from_speed = 6.0;
  s.from_dir = 0.0;
  s.from_fetch = fetch;
  s.to_speed = 9.0;
  s.to_dir = 0.2;
  s.to_fetch = fetch;
  s.t0 = 5.0;
  s.t1 = 9.0;
  on.seas.push_back(s);
  conference::write_room_world_on(app, room, on);
  conference::room_world_on back;
  ASSERT_TRUE(conference::read_room_world_on(app, room, back));
  EXPECT_TRUE(back == on) << "the seas come back to the bit";
  world.pump(app, room);
  EXPECT_TRUE(water->following());
  const SceneWaterKeyframe got = water->keyframe();
  EXPECT_EQ(got.keyframe, 3u);
  EXPECT_EQ(got.from_tick, 600u);
  EXPECT_EQ(got.to.speed_mps, 9.0);
  EXPECT_EQ(got.to.dir_rad, 0.2);
  EXPECT_EQ(got.t0, 5.0);
  EXPECT_EQ(got.t1, 9.0);
  EXPECT_EQ(world.water_revision(), 1u) << "the new sea";
  EXPECT_EQ(world.water_from_tick(), 600u);
  ASSERT_EQ(world.water().size(), 2u);
  EXPECT_NE(world.water()[0].surface.get(), grown.surface.get()) << "its field made again";
  world.pump(app, room);
  EXPECT_EQ(world.water_revision(), 1u) << "the sea it has";
  EXPECT_TRUE(world.stamp().same(built)) << "the statics are as they were";

  // The relay's storms: a storm its live weather.events put over the lake, and a storm-wind peak
  // of 24 m/s from tick 300.
  cvc::world::weather_event e;
  e.t = 0.0;
  e.tau = -1500.0;
  e.x = -1200.0;
  e.y = 0.0;
  e.radius = 400.0;
  e.peak = 1.0;
  e.life = 3000.0;
  const std::string events = cvc::world::format_weather_events({e});
  ASSERT_FALSE(world.world()->weathers().empty());
  const WeatherFriction &replica_weather = *world.world()->weathers().front();
  EXPECT_NE(replica_weather.events_text(), events);
  const void *calm_air = world.water()[1].wind.get();
  conference::room_weather x;
  x.node = "weather";
  x.events = events;
  x.gust = 24.0;
  x.gust_from = 300;
  on.weathers.push_back(x);
  conference::write_room_world_on(app, room, on);
  ASSERT_TRUE(conference::read_room_world_on(app, room, back));
  EXPECT_TRUE(back == on) << "the weathers come back";
  world.pump(app, room);
  EXPECT_EQ(replica_weather.events_text(), events) << "the relay's storms";
  EXPECT_EQ(replica_weather.gust_front(), 24.0);
  EXPECT_EQ(replica_weather.gust_from(), 300u);
  EXPECT_EQ(world.water_revision(), 2u) << "the air made again with them";
  EXPECT_EQ(world.water_from_tick(), 300u);
  ASSERT_EQ(world.water().size(), 2u);
  EXPECT_NE(world.water()[1].wind.get(), calm_air);
  world.pump(app, room);
  EXPECT_EQ(world.water_revision(), 2u) << "the storms it has";

  // The holon takes it from client_pump.
  holon client(holon_role::client, room_holon_config());
  conference::room_join(app, room, "ann");
  cvc::physics::body_state feet;
  feet.position = {0.0, 0.0, 1.0};
  write_pose(app, room, "ann", feet, 100);
  client_pump(client, app, room, "ann", 1.0 / 60.0, nullptr, &world);
  EXPECT_TRUE(client.statics_stamp().same(world.stamp()));
  EXPECT_EQ(client.water_revision(), 2u);

  // The document the client draws, the same one under its own prefix: its water node shows the
  // relay's sea at the relay's time, and its weather node the relay's storms.
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  r.scene.vehicles.clear();
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> drawn = SceneWorld::from_scene(app, r.scene, "drawn", "", &warnings);
  ASSERT_NE(drawn, nullptr);
  cvc::state &root = cvc::state::instance(app);
  // The relay's sun: its document's key light in the room's scene env; the drawn document's rig
  // keys, as its stage lighting has them.
  conference::room_scene_env env;
  SceneLight rig;
  rig.id = "sun";
  rig.rig = "three_point";
  rig.has_key = true;
  rig.key_azimuth = 30.0f;
  rig.key_elevation = 20.0f;
  env.lights.push_back(rig);
  conference::write_scene_env(app, room, env);
  root("drawn.lighting.key_azimuth").value("-52");
  root("drawn.lighting.key_elevation").value("34");
  EXPECT_EQ(show_relay_seas(app, room, client, world, "elsewhere"), 0u) << "no such nodes there";
  EXPECT_GE(show_relay_seas(app, room, client, world, "drawn"), 6u);
  EXPECT_EQ(show_relay_seas(app, room, client, world, "drawn"), 0u) << "as they are";
  SceneWaterKeyframe shown;
  ASSERT_TRUE(parse_sea_keyframe(root("drawn.water.sea").value(), shown));
  EXPECT_TRUE(shown == got) << "the relay's keyframe";
  EXPECT_EQ(std::strtod(root(std::string("drawn.") + kShownClockKey).value().c_str(), nullptr),
            client.clock().t())
      << "the scene drawn at the relay's time";
  EXPECT_EQ(root("drawn.weather.events").value(), events);
  EXPECT_EQ(std::strtod(root("drawn.lighting.key_azimuth").value().c_str(), nullptr), 30.0)
      << "the relay's sun";
  EXPECT_EQ(std::strtod(root("drawn.lighting.key_elevation").value().c_str(), nullptr), 20.0);
  drawn->sync(&warnings);
  const WaterRuntime *drawn_water = drawn->water("water");
  ASSERT_NE(drawn_water, nullptr);
  EXPECT_TRUE(drawn_water->following()) << "its water.sea key";
  EXPECT_TRUE(drawn_water->keyframe() == got);
  EXPECT_EQ(scene_water_time(app, "drawn", -1.0), client.clock().t()) << "the relay's time";
  EXPECT_EQ(shown_time(app, "drawn", -1.0), client.clock().t());
  EXPECT_EQ(scene_water_time(app, "elsewhere", -1.0), -1.0) << "else the app's";
  EXPECT_EQ(drawn->weathers().front()->events_text(), events);
  std::error_code ec;
  fs::remove_all(dir, ec);
}

// A boat's model floats on the water its tick has (OW5q): water from a tick on goes in at the step
// that ends past it, and a replay from before it floats on the water before it, so two models
// stepped from the same state across the tick agree with one stepped without the change up to it,
// and differ after. The water before is kept (kWaterKept).
TEST(AriadneOneWorld, ABoatsModelTakesTheWaterAtItsTick) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, kStormBoat);
  ASSERT_TRUE(r.ok) << r.error;
  r.scene.vehicles.clear();
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> mine = SceneWorld::from_scene(app, r.scene, "client", "", &warnings);
  ASSERT_NE(mine, nullptr);
  mine->sync(&warnings);
  cvc::ariadne::jolt_vehicle_world jw;
  for (const SceneWorldBody &b : mine->bodies())
    if (!b.moves && b.desc) {
      cvc::ariadne::avatar_static st;
      st.type = cvc::ariadne::avatar_static::kind::body;
      st.body = b.desc;
      jw.statics.push_back(std::move(st));
    }
  jw.water = water_of(*mine);
  ASSERT_EQ(jw.water.size(), 1u);
  // A rougher sea: the same node's after a 14 m/s keyframe.
  const double fetch = mine->water("water")->keyframe().to.fetch_m;
  SceneWaterKeyframe kf;
  kf.from = {6.0, 0.0, fetch};
  kf.to = {14.0, 0.0, fetch};
  kf.keyframe = 1;
  kf.from_tick = 130;
  ASSERT_TRUE(mine->follow_sea("water", kf));
  mine->sync(&warnings);
  const std::vector<cvc::physics::field> rough = water_of(*mine);
  ASSERT_EQ(rough.size(), 1u);
  vehicle_archetype launch;
  launch.id = "launch";
  launch.plant = "dynamicboat";
  launch.preset = "launch";
  const cvc::physics::vehicle_desc d = vehicle_desc_of(launch);
  cvc::ariadne::dynamic_drive k;
  k.plant = "dynamicboat";
  k.preset = "launch";
  k.mass = d.mass;
  k.max_speed = d.max_speed;
  k.max_steer = d.max_steer;
  k.vmax = d.max_speed;
  k.tick_steps = 12;
  const double dt = 1.0 / 120.0;
  cvc::ariadne::dynamic_vehicle_model calm(k, dt, {}, &jw), changes(k, dt, {}, &jw);
  changes.set_water(rough, 130);
  ASSERT_EQ(changes.waters().size(), 2u);
  // A model made with the change in its world has it too.
  cvc::ariadne::jolt_vehicle_world later = jw;
  later.water_after.push_back({130, rough});
  cvc::ariadne::dynamic_vehicle_model made(k, dt, {}, &later);
  EXPECT_EQ(made.waters().size(), 2u);
  cvc::physics::body_state at;
  at.position = {-40.0, 0.0, 0.0};
  at.rotation = {1.0, 0.0, 0.0, 0.0};
  cvc::ariadne::dynamic_vehicle a = calm.at(at, 100, nullptr);
  cvc::ariadne::dynamic_vehicle b = changes.at(at, 100, nullptr);
  cvc::ariadne::dynamic_vehicle c = made.at(at, 100, nullptr);
  std::vector<double> za, zb, zc;
  for (std::uint64_t t = 101; t <= 200; ++t) {
    calm.step(a, t);
    changes.step(b, t);
    made.step(c, t);
    za.push_back(cvc::ariadne::dynamic_vehicle_state(a).position.z);
    zb.push_back(cvc::ariadne::dynamic_vehicle_state(b).position.z);
    zc.push_back(cvc::ariadne::dynamic_vehicle_state(c).position.z);
  }
  // Up to tick 130 the same water; from 131 the rougher one.
  for (std::size_t i = 0; i < 30; ++i)
    EXPECT_EQ(za[i], zb[i]) << "tick " << 101 + i;
  double apart = 0.0;
  for (std::size_t i = 30; i < za.size(); ++i)
    apart = std::max(apart, std::fabs(za[i] - zb[i]));
  EXPECT_GT(apart, 1e-4) << "on the rougher sea from tick 131";
  for (std::size_t i = 0; i < za.size(); ++i)
    EXPECT_EQ(zb[i], zc[i]) << "a model made with it floats alike, tick " << 101 + i;
  // Replayed from tick 100 again after it has floated on the rough sea: the calm water first.
  cvc::ariadne::dynamic_vehicle again = changes.at(at, 100, nullptr);
  for (std::uint64_t t = 101; t <= 130; ++t) {
    changes.step(again, t);
    EXPECT_EQ(cvc::ariadne::dynamic_vehicle_state(again).position.z, za[t - 101])
        << "the water before it, tick " << t;
  }
  std::printf("  OW5Q a boat's model on a 14 m/s keyframe from tick 131: %.4f m off the one on its "
              "first water by tick 200\n",
              apart);
}

TEST(AriadneOneWorld, AClientRunsTheFourWheelVehicleItDrivesAsTheWorldDoes) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  client_run run;
  drive_as_the_world_does(kDynamic4wDrivable, "dynamic4w", run);
  EXPECT_NEAR(run.drive.ground, 0.0, 1e-6) << "the square's top";
  EXPECT_LT(run.worst_z, 0.01) << "the ride height";
  EXPECT_LT(run.worst_tilt, 0.01) << "the body's pitch and roll";
}

// A client that starts predicting a four-wheel vehicle the relay is already driving (OW5n): on
// flat ground and on the relay's dome, mid-turn (2.5 s in, steering at half lock) and while it
// accelerates (1 s in), with the relay's samples every 4 ticks through the pose stream. The pose
// carries the chassis's attitude (OW5m), its angular velocity and the plant's steering angle
// (OW5n), so the model starts from the relay's suspension, spin and front wheels and is put back
// on them at each sample, not settled at rest with its wheels straight. Before, it was 94 to
// 98 mrad of attitude, 10.5 mrad of heading and up to 10 mm of height off joining mid-turn; with
// the attitude alone (no spin or steering), 24 to 25 mrad and 10.4 mrad: its wheels started
// straight, and its roll rate strayed while they turned to the relay's.
// A client that starts predicting a jolt vehicle the relay is already driving, mid-turn (OW5r):
// the pose carries the relay's steering angle (OW5n), which the jolt model now puts on its
// steering actuator (world::set_vehicle_steer), so its wheels turn as the relay's from the first
// step; before, its spin was the relay's but its wheels straight, and slewed to the command at
// the actuator's rate: 2.75 mrad of heading and 4.7 of attitude off at worst, now 0.31 and 1.26.
// A sample places the actuator at its angle (clamped to the lock), and one without a steering
// angle leaves it as predicted.
TEST(AriadneOneWorld, AClientJoinsAJoltVehicleMidTurn) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  client_run run;
  drive_as_the_world_does(kJoltDrivable, "jolt", run, false, false, "humvee", -40.0, 5.0, 0.0, 0,
                          true, 300);
  std::printf("  OW5R joining the jolt Humvee mid-turn: %.4f m, %.5f rad of heading, %.5f rad of "
              "attitude at worst (%.5f a second on)\n",
              run.worst, run.worst_yaw, run.worst_tilt, run.settled_tilt);
  EXPECT_LT(run.worst, 0.02);
  EXPECT_LT(run.worst_yaw, 0.005);
  EXPECT_LT(run.worst_tilt, 0.02);

  // The actuator at a sample's angle; clamped to the lock; a sample without one keeps it.
  cvc::ariadne::jolt_vehicle_world jw;
  cvc::ariadne::dynamic_vehicle_model model(run.drive, 1.0 / 120.0, {}, &jw);
  ASSERT_NE(model.jolt(), nullptr);
  cvc::physics::body_state s;
  s.position = {0.0, 0.0, run.drive.ground + 1.0};
  s.rotation = {1.0, 0.0, 0.0, 0.0};
  s.linear_velocity = {5.0, 0.0, 0.0};
  const auto steer_of = [&](const cvc::ariadne::dynamic_vehicle &) {
    return const_cast<cvc::ariadne::avatar_world *>(model.jolt())
        ->world()
        .vehicle_state(model.jolt_vehicle())
        .steer;
  };
  cvc::ariadne::dynamic_vehicle a = model.at(s, 0, nullptr, 0.2);
  EXPECT_NEAR(steer_of(a), 0.2, 1e-12) << "the relay's angle";
  const double lock = const_cast<cvc::ariadne::avatar_world *>(model.jolt())
                          ->world()
                          .get_vehicle(model.jolt_vehicle())
                          .max_steer;
  cvc::ariadne::dynamic_vehicle b = model.at(s, 0, &a, 5.0);
  EXPECT_NEAR(steer_of(b), lock, 1e-12) << "clamped to the lock";
  cvc::ariadne::dynamic_vehicle c = model.at(s, 0, &a, std::nullopt);
  EXPECT_NEAR(steer_of(c), 0.2, 1e-12) << "an older relay's sample: as predicted";
}

TEST(AriadneOneWorld, AClientJoinsAFourWheelVehicleMidTurn) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const std::string hill = hill_drivable("dynamic4w");
  struct {
    const char *doc;
    bool on_ground;
    int join;
    double tilt, z; // the worst gaps allowed (rad, m)
  } runs[] = {{kDynamic4wDrivable, false, 300, 0.002, 0.002},
              {hill.c_str(), true, 300, 0.002, 0.003},
              {hill.c_str(), true, 120, 0.002, 0.002}};
  cvc::ariadne::dynamic_drive drive;
  for (const auto &c : runs) {
    SCOPED_TRACE(std::string(c.on_ground ? "on the dome" : "on flat ground") +
                 ", joining at step " + std::to_string(c.join));
    client_run run;
    drive_as_the_world_does(c.doc, "dynamic4w", run, c.on_ground, false, "humvee", -40.0, 5.0, 0.0,
                            0, true, c.join);
    EXPECT_LT(run.ride_gap, 1e-6) << "the pose is the chassis's attitude";
    EXPECT_LT(run.worst_tilt, c.tilt);
    EXPECT_LT(run.settled_tilt, 0.002) << "a second on";
    EXPECT_LT(run.worst_z, c.z) << "height, the pose stream's millimetres";
    EXPECT_LT(run.worst_yaw, 0.001) << "the heading, with the relay's yaw rate";
    EXPECT_LT(run.worst, 0.005);
    drive = run.drive;
  }

  // A rolled sample puts the model's suspension on its roll; a heading-only one (a relay before
  // OW5m) leaves the roll LIKE's.
  cvc::ariadne::dynamic_vehicle_model model(drive, 1.0 / 120.0);
  cvc::physics::body_state s;
  s.rotation = {std::cos(0.2), 0.0, 0.0, std::sin(0.2)}; // heading 0.4
  const cvc::ariadne::dynamic_vehicle level = model.at(s, 0);
  EXPECT_NEAR(level.roll, 0.0, 0.01) << "settled at rest";
  const double h = 0.05; // a roll of 0.1 about x, then the heading
  s.rotation = {std::cos(0.2) * std::cos(h), std::cos(0.2) * std::sin(h),
                std::sin(0.2) * std::sin(h), std::sin(0.2) * std::cos(h)};
  const cvc::ariadne::dynamic_vehicle rolled = model.at(s, 0, &level);
  EXPECT_NEAR(rolled.roll, 0.1, 1e-9);
  EXPECT_NEAR(rolled.box[3], 0.4, 1e-9);
  s.rotation = {std::cos(0.2), 0.0, 0.0, std::sin(0.2)};
  const cvc::ariadne::dynamic_vehicle kept = model.at(s, 0, &rolled);
  EXPECT_NEAR(kept.roll, 0.1, 1e-9) << "the model's roll";
  EXPECT_NEAR(kept.box[3], 0.4, 1e-9);

  // A sample that carries its angular velocity and steering angle (OW5n) puts the model's front
  // wheels and its yaw, roll and pitch rates on them: the box spins as the plant puts it,
  // (c phid - s thd, s phid + c thd, r) at heading psi. One that does not keeps LIKE's.
  const auto body_of = [](const cvc::ariadne::dynamic_vehicle &dv) {
    return std::get<cvc::physics::dyn_4w_saved>(dv.model).body;
  };
  const double c = std::cos(0.4), sn = std::sin(0.4), phid = 0.3, thd = -0.1;
  s.angular_velocity = {c * phid - sn * thd, sn * phid + c * thd, 0.25};
  const cvc::ariadne::dynamic_vehicle spun = model.at(s, 0, &kept, 0.2);
  EXPECT_NEAR(body_of(spun).delta, 0.2, 1e-12);
  EXPECT_NEAR(body_of(spun).r, 0.25, 1e-12);
  EXPECT_NEAR(spun.wz, 0.25, 1e-12);
  EXPECT_NEAR(body_of(spun).phid, phid, 1e-12);
  EXPECT_NEAR(body_of(spun).thd, thd, 1e-12);
  const cvc::ariadne::dynamic_vehicle unspun = model.at(s, 0, &spun);
  EXPECT_NEAR(body_of(unspun).delta, 0.2, 1e-12) << "LIKE's";
  EXPECT_NEAR(body_of(unspun).r, 0.25, 1e-12) << "LIKE's";
  const cvc::ariadne::dynamic_vehicle fresh = model.at(s, 0);
  EXPECT_EQ(body_of(fresh).delta, 0.0) << "none known: straight";
  EXPECT_EQ(body_of(fresh).r, 0.0);
}

// OW7i (ARIADNE_WORLDS.md §18.11): what the demo ports need from an entity. A nav@1 policy of its
// own after its spawn (set_policy, a .cvcnav checked against its sha256; "" its fleet's again)
// or at its spawn (entity_spec::policy); its navigator's drive on the last tick while the
// navigators keep it (drive_telemetry, as plants() reports it); and rays on the world's grid, as
// WorldGym's observation casts them.
TEST(AriadneWorldVehicles, AnEntityTakesAPolicyAndReportsItsDriveAndRays) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  TempFiles tmp;
  const std::string weights = tmp.add("entity_policy.cvcnav").generic_string();
  cvc::nav::coef_mlp::default_biased().save(weights, "an entity test's weights");
  const std::string key = cvc::nav::policy_library().get({weights, ""}).key; // sha256:<hex>
  const std::string doc = std::string("requires: [scene.physics]\n") + kGymVehicles +
                          "    start:\n"
                          "      - { fleet: f, archetype: humvee, plant: kinematic, count: 4, "
                          "seed: 3, policy: builtin }\n" +
                          kGymSquare;
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("entity_policy", doc).string());
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  ASSERT_NE(v, nullptr);
  const auto placed = [&] {
    int n = 0;
    for (const entity_info &e : v->entities())
      n += e.placed ? 1 : 0;
    return n;
  };
  const auto tick = [&] {
    art.step_world(cvc::kSimTickQuanta);
    art.drain();
  };
  for (int i = 0; i < 50 && placed() < 4; ++i)
    tick();
  ASSERT_EQ(placed(), 4);
  const std::uint64_t id = v->entities().at(0).id;

  // A policy of its own, and back.
  std::string policy, got_key, why;
  ASSERT_TRUE(v->policy_of(id, policy, got_key));
  EXPECT_EQ(policy, "");
  EXPECT_EQ(got_key, "") << "the built-in net";
  EXPECT_TRUE(v->set_policy(id, weights, key.substr(7), &why)) << why;
  ASSERT_TRUE(v->policy_of(id, policy, got_key));
  EXPECT_EQ(policy, weights);
  EXPECT_EQ(got_key, key);
  why.clear();
  EXPECT_FALSE(v->set_policy(id, weights, std::string(64, '0'), &why)) << "a sha256 it isn't";
  EXPECT_FALSE(why.empty());
  ASSERT_TRUE(v->policy_of(id, policy, got_key));
  EXPECT_EQ(got_key, key) << "it keeps the one it had";
  EXPECT_FALSE(v->set_policy(999999, weights, "", &why)) << "no such entity";
  EXPECT_TRUE(v->set_policy(id, "", "", &why)) << why;
  ASSERT_TRUE(v->policy_of(id, policy, got_key));
  EXPECT_EQ(policy, "");
  EXPECT_EQ(got_key, "") << "its fleet's: the built-in net";
  EXPECT_FALSE(v->policy_of(999999, policy, got_key));

  // At its spawn.
  entity_spec s;
  s.archetype = "humvee";
  s.controller = "nav@1";
  s.plant = "kinematic";
  s.policy = weights;
  s.policy_sha256 = key.substr(7);
  const std::uint64_t spawned = v->spawn(s, &why);
  ASSERT_NE(spawned, 0u) << why;
  for (int i = 0; i < 50 && placed() < 5; ++i)
    tick();
  ASSERT_TRUE(v->policy_of(spawned, policy, got_key));
  EXPECT_EQ(policy, weights);
  EXPECT_EQ(got_key, key);

  // Its drive, while the navigators keep it.
  cvc::nav::drive_telemetry t;
  EXPECT_FALSE(v->drive_telemetry(id, t)) << "not kept by default";
  v->set_drive_telemetry(true);
  tick();
  tick();
  const std::vector<entity_plant> plants = v->plants();
  const std::vector<entity_info> ents = v->entities();
  int driven = 0;
  for (std::size_t k = 0; k < ents.size(); ++k) {
    if (!v->drive_telemetry(ents[k].id, t))
      continue;
    ++driven;
    ASSERT_TRUE(plants[k].drive.known) << k;
    EXPECT_EQ(static_cast<double>(t.alpha), plants[k].drive.alpha) << k;
    EXPECT_EQ(static_cast<double>(t.beta), plants[k].drive.beta) << k;
    EXPECT_TRUE(std::isfinite(t.clearance) && std::isfinite(t.potential)) << k;
  }
  EXPECT_EQ(driven, 5);
  v->set_drive_telemetry(false);
  EXPECT_FALSE(v->drive_telemetry(id, t));

  // Rays, as WorldGym's observation casts them.
  const std::shared_ptr<const cvc::nav::world_grid> g = v->grid();
  ASSERT_NE(g, nullptr);
  const WorldVehicles::entity_rays r = v->rays(16, 60.0);
  ASSERT_EQ(r.id.size(), 5u);
  ASSERT_EQ(r.angles.size(), 16u);
  ASSERT_EQ(r.ranges.size(), 5u * 16u);
  EXPECT_EQ(r.range, 60.0);
  const double pi = 3.14159265358979323846;
  for (int k = 0; k < 16; ++k)
    EXPECT_EQ(r.angles[k], -pi + 2.0 * pi * k / 16) << k; // the gym's
  bool short_of = false;
  for (std::size_t i = 0; i < r.id.size(); ++i) {
    const entity_info &e = ents[i];
    ASSERT_EQ(r.id[i], e.id);
    for (int k = 0; k < 16; ++k) {
      const float d = r.ranges[i * 16 + k];
      EXPECT_EQ(d, grid_ray_range(*g, e.x, e.y, e.yaw + r.angles[k], 60.0));
      EXPECT_TRUE(d > 0.0f && d <= 60.0f) << d;
      short_of = short_of || d < 60.0f;
    }
  }
  EXPECT_TRUE(short_of) << "the square's edge is within 60 m of some";
  const WorldVehicles::entity_rays one = v->rays(3, 30.0, pi / 2.0, {id});
  ASSERT_EQ(one.id, (std::vector<std::uint64_t>{id}));
  ASSERT_EQ(one.angles.size(), 3u);
  EXPECT_DOUBLE_EQ(one.angles[0], -pi / 4.0);
  EXPECT_DOUBLE_EQ(one.angles[1], 0.0);
  EXPECT_DOUBLE_EQ(one.angles[2], pi / 4.0);
  EXPECT_EQ(one.ranges.size(), 3u);
}

// OW7i (ARIADNE_WORLDS.md §18.11): training arms share one world as entities in collision groups
// of their own. Two entities in different groups neither touch nor steer around each other; in
// one group (or in none) they do, as before. Jolt vehicles side by side, overlapping: in two
// groups each stays where it was put, on the ground; in one, they push apart. Kinematic boxes
// overlapping: in two groups no contact. nav@1 vehicles meeting head on: in two groups each drives
// straight through the other; in one they steer around each other.
TEST(AriadneWorldVehicles, EntitiesInOtherCollisionGroupsNeitherTouchNorSteerAround) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const std::string doc = std::string("requires: [scene.physics]\n") + kGymVehicles + kGymSquare;
  const fs::path path = write_doc("collision_groups", doc);
  struct run {
    cvc::app app;
    AppRuntime art{app, ""};
    WorldVehicles *v = nullptr;
    explicit run(const fs::path &p) {
      art.load(p.string());
      if (art.scene_world())
        v = art.scene_world()->vehicles();
      art.drain();
    }
    void tick(int n = 1) {
      for (int i = 0; i < n; ++i) {
        art.step_world(cvc::kSimTickQuanta);
        art.drain();
      }
    }
    entity_info of(std::uint64_t id) const {
      for (const entity_info &e : v->entities())
        if (e.id == id)
          return e;
      return {};
    }
    std::uint64_t spawn(const std::string &plant, const std::string &controller, double x, double y,
                        double yaw, std::uint32_t group) {
      entity_spec s;
      s.archetype = "humvee";
      s.plant = plant;
      s.controller = controller;
      s.placed = true;
      s.x = x;
      s.y = y;
      s.yaw = yaw;
      s.collision_group = group;
      std::string why;
      const std::uint64_t id = v->spawn(s, &why);
      EXPECT_NE(id, 0u) << why;
      return id;
    }
  };

  // Jolt vehicles overlapping side by side (a Humvee is 2.2 m wide), holding still.
  const auto jolt_pair = [&](std::uint32_t ga, std::uint32_t gb, entity_info &a, entity_info &b) {
    run r(path);
    if (!r.v) {
      ADD_FAILURE() << "no world";
      return;
    }
    const std::uint64_t ia = r.spawn("jolt", "none", 0.0, 0.0, 0.0, ga);
    const std::uint64_t ib = r.spawn("jolt", "none", 0.0, 1.0, 0.0, gb);
    r.tick(30); // about 1.75 s
    a = r.of(ia);
    b = r.of(ib);
  };
  entity_info a, b;
  jolt_pair(1, 2, a, b);
  ASSERT_TRUE(a.placed && b.placed);
  EXPECT_LT(std::abs(b.y - a.y - 1.0), 0.2) << "in two groups: where they were put";
  EXPECT_LT(std::abs(a.z - b.z), 0.1) << "both on the ground, not one on the other";
  EXPECT_FALSE(a.vehicle_contact || b.vehicle_contact);
  jolt_pair(1, 1, a, b);
  ASSERT_TRUE(a.placed && b.placed);
  EXPECT_TRUE(std::abs(b.y - a.y) > 1.5 || std::abs(a.z - b.z) > 0.3 || a.vehicle_contact ||
              b.vehicle_contact)
      << "in one group they meet: " << a.y << " " << b.y << " z " << a.z << " " << b.z;

  // Kinematic boxes overlapping.
  {
    run r(path);
    ASSERT_NE(r.v, nullptr);
    const std::uint64_t i1 = r.spawn("kinematic", "none", -20.0, 0.0, 0.0, 1);
    const std::uint64_t i2 = r.spawn("kinematic", "none", -20.0, 1.0, 0.0, 2);
    const std::uint64_t i3 = r.spawn("kinematic", "none", 20.0, 0.0, 0.0, 3);
    const std::uint64_t i4 = r.spawn("kinematic", "none", 20.0, 1.0, 0.0, 0);
    r.tick(5);
    EXPECT_FALSE(r.of(i1).vehicle_contact || r.of(i2).vehicle_contact) << "two groups";
    EXPECT_TRUE(r.of(i3).vehicle_contact && r.of(i4).vehicle_contact) << "a group and none meet";
    for (const entity_info &e : r.v->entities())
      EXPECT_EQ(e.spec.collision_group, e.id == i1 ? 1u : e.id == i2 ? 2u : e.id == i3 ? 3u : 0u);
  }

  // nav@1 head on: from x -20 and +20 toward each other's start along y = 0.
  const auto head_on = [&](std::uint32_t ga, std::uint32_t gb, double &swerve, double &passed) {
    run r(path);
    if (!r.v) {
      ADD_FAILURE() << "no world";
      return;
    }
    r.v->set_wander(false);
    const double pi = 3.14159265358979323846;
    const std::uint64_t ia = r.spawn("kinematic", "nav@1", -20.0, 0.0, 0.0, ga);
    const std::uint64_t ib = r.spawn("kinematic", "nav@1", 20.0, 0.0, pi, gb);
    r.tick(2);
    EXPECT_TRUE(r.v->set_goal(ia, 25.0, 0.0));
    EXPECT_TRUE(r.v->set_goal(ib, -25.0, 0.0));
    swerve = 0.0;
    for (int i = 0; i < 160; ++i) {
      r.tick();
      swerve = std::max({swerve, std::abs(r.of(ia).y), std::abs(r.of(ib).y)});
    }
    passed = r.of(ia).x - r.of(ib).x; // > 0 once each is past the other
  };
  double swerve = 0.0, passed = 0.0;
  head_on(1, 2, swerve, passed);
  EXPECT_LT(swerve, 0.1) << "in two groups each drives straight through the other";
  EXPECT_GT(passed, 10.0) << "and past it";
  head_on(1, 1, swerve, passed);
  EXPECT_GT(swerve, 0.3) << "in one group they steer around each other";
}

// ── A generated world's identity on its hosts (WORLD_IDENTITY.md section 6, WI3) ────────────────

namespace {

// The spec any host makes of kGenerated's settings with `seed` (no building library, no DEM): the
// preset's counts and relief first, then the document's, as pycvc and the terrain lab now make it.
cvc::world::world_spec generated_doc_spec(std::uint64_t seed) {
  cvc::world::generated_world_params p;
  p.preset = 0;
  cvc::world::apply_world_preset(p);
  p.seed = seed;
  p.half_m = 150.0;
  p.trees = 6;
  p.rocks = 3;
  p.buildings = 6;
  return cvc::world::world_spec_of(p);
}

} // namespace

TEST(AriadneWorldIdentity, TheNodePublishesItsWorldsSpecIdAndDigest) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  ASSERT_NE(w->generated_world("world"), nullptr);
  const cvc::world::world_spec want = generated_doc_spec(5);
  const std::string id = cvc::world::world_id(want);
  EXPECT_EQ(val(app, "world.id"), id) << "the spec every host makes of the same settings";
  EXPECT_EQ(w->world_id("world"), id);
  EXPECT_EQ(cvc::world::world_id(cvc::world::world_spec_from_json(val(app, "world.spec"))), id);
  EXPECT_EQ(cvc::world::world_id(w->world_spec("world")), id);
  // The digest is the world's: made again from its spec (elsewhere), the same, layer by layer.
  cvc::app elsewhere;
  const cvc::world::world_digest_result again =
      cvc::world::world_digest(cvc::world::generate_world(elsewhere, want));
  EXPECT_EQ(val(app, "world.digest"), again.digest);
  EXPECT_EQ(w->world_digest("world").digest, again.digest);
  EXPECT_EQ(w->world_digest("world").layers, again.layers);
  ASSERT_EQ(again.layers.size(), 8u);
  // The app knows it by its id, and its dataset records it.
  EXPECT_EQ(cvc::world::world_id(cvc::world::resolve_world(app, id.substr(0, 12))), id);
  std::string recorded;
  EXPECT_TRUE(dataset_world_identity(app, resolve_bind("", std::string(kDataRoot) + ".world"),
                                     nullptr, &recorded, nullptr));
  EXPECT_EQ(recorded, id);
  // An unknown node has none.
  EXPECT_EQ(w->world_id("ball"), "");
  EXPECT_TRUE(w->world_digest("ball").digest.empty());
}

TEST(AriadneWorldIdentity, TheSeedIsExactAndRandomizeIsTheOneStep) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  // A seed past 2^53, which a double does not hold (F2), as the panel's field writes it.
  const std::uint64_t big = (std::uint64_t(1) << 63) + 12345;
  cvc::state::instance(app)("world.seed").value(std::string("9223372036854788153"));
  cvc::state::instance(app)("world.request").value("regenerate");
  w->sync(&warnings);
  EXPECT_EQ(w->generated_world("world")->params.seed, big);
  EXPECT_EQ(val(app, "world.seed"), "9223372036854788153");
  EXPECT_EQ(w->world_id("world"), cvc::world::world_id(generated_doc_spec(big)));
  // Randomize: the one rule, the full 64-bit step (F6).
  cvc::state::instance(app)("world.request").value("randomize");
  w->sync(&warnings);
  EXPECT_EQ(w->generated_world("world")->params.seed, cvc::world::next_world_seed(big));
  EXPECT_EQ(w->world_id("world"),
            cvc::world::world_id(generated_doc_spec(cvc::world::next_world_seed(big))));
}

TEST(AriadneWorldIdentity, AWorldLoadsByItsId) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  const std::string five = w->world_id("world");
  cvc::state::instance(app)("world.seed").value(std::string("9"));
  cvc::state::instance(app)("world.request").value("regenerate");
  w->sync(&warnings);
  const std::string nine = w->world_id("world");
  ASSERT_NE(nine, five);
  EXPECT_EQ(val(app, "world.id"), nine);
  // Writing an id (here its first 12 characters, as the panel shows it) loads that world.
  cvc::state::instance(app)("world.id").value(five.substr(0, 12));
  w->sync(&warnings);
  EXPECT_EQ(w->world_id("world"), five);
  EXPECT_EQ(val(app, "world.id"), five);
  EXPECT_EQ(val(app, "world.seed"), "5") << "its params in the keys";
  EXPECT_EQ(w->generated_world("world")->params.seed, 5u);
  EXPECT_EQ(val(app, "world.pending"), "0");
  // One the app does not know: it says so, and the world stays.
  cvc::state::instance(app)("world.id").value("feedfacefeed");
  w->sync(&warnings);
  EXPECT_EQ(w->world_id("world"), five);
  EXPECT_EQ(val(app, "world.id"), five);
  EXPECT_NE(val(app, "world.status").find("no world 'feedfacefeed'"), std::string::npos)
      << val(app, "world.status");
}

TEST(AriadneWorldIdentity, TheRebuildCheckComparesIds) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  cvc::state::instance(app)("world.auto").value("1");
  const auto shown = w->generated_world("world");
  const double amp = std::stod(val(app, "world.amp"));
  // Below a millionth of a metre: the same spec, so the same world (F7).
  cvc::state::instance(app)("world.amp").value(amp + 1e-8);
  w->sync(&warnings);
  EXPECT_EQ(w->generated_world("world"), shown) << "no new world for the same id";
  EXPECT_EQ(val(app, "world.pending"), "0");
  cvc::state::instance(app)("world.amp").value(amp + 1.0);
  w->sync(&warnings);
  EXPECT_NE(w->generated_world("world"), shown);
  EXPECT_EQ(w->generated_world("world")->params.amp_m, amp + 1.0);
}

TEST(AriadneWorldIdentity, ADocumentNamesItsWorldByItsId) {
  REQUIRE_YAML();
  // A registry beside the document, holding a world of seed 23 that the document names by id.
  cvc::world::world_registry reg;
  const cvc::world::world_spec s23 = generated_doc_spec(23);
  const std::string id = reg.add(s23);
  const fs::path dir = write_doc("world_by_id", "").parent_path();
  reg.save_jsonl((dir / "worlds.jsonl").string());
  std::ofstream(dir / "world23.json") << cvc::world::world_spec_json(s23);
  for (const std::string &named : {"{ id: " + id.substr(0, 12) + ", registry: worlds.jsonl }",
                                   std::string("{ spec: world23.json }")}) {
    const fs::path doc = write_doc("world_by_id", R"(scene:
  physics: {}
  nodes:
    - node: world
      type: generated_world
      seed: 5
      world: )" + named + "\n");
    cvc::app app;
    LoadResult r = load_file(app, doc.string());
    ASSERT_TRUE(r.ok) << r.error;
    std::vector<std::string> warnings;
    std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
    ASSERT_NE(w, nullptr);
    EXPECT_TRUE(warnings.empty()) << named << ": " << warnings.front();
    EXPECT_EQ(w->world_id("world"), id) << named;
    EXPECT_EQ(w->generated_world("world")->params.seed, 23u) << "the named world, not seed: 5";
    EXPECT_EQ(val(app, "world.seed"), "23");
    EXPECT_EQ(val(app, "world.trees"), "6");
  }
  // One it cannot resolve warns, and the node makes its settings' world.
  const fs::path doc = write_doc("world_by_id", R"(scene:
  physics: {}
  nodes:
    - node: world
      type: generated_world
      seed: 5
      half: 150
      trees: 6
      rocks: 3
      buildings: 6
      world: { id: feedfacefeed }
)");
  cvc::app app;
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  EXPECT_TRUE(any_contains(warnings, "no world 'feedfacefeed'"));
  EXPECT_EQ(w->world_id("world"), cvc::world::world_id(generated_doc_spec(5)));
}

TEST(AriadneWorldIdentity, ATerrainFileIsAnInputByItsBytesNotItsPath) {
  REQUIRE_YAML();
  // The same DEM in two directories: one world, whichever host's path it is read from (F3).
  const fs::path base = fs::temp_directory_path() / "ariadne_world_identity_dem";
  std::string ids[2];
  for (int i = 0; i < 2; ++i) {
    const fs::path dir = base / std::to_string(i);
    fs::create_directories(dir);
    cvc::world::write_npy((dir / "dem.npy").string(),
                          std::vector<float>{0.f, 1.f, 2.f, 3.f, 4.f, 5.f, 6.f, 7.f, 8.f}, 3, 3);
    const fs::path doc = dir / "dem.ari";
    std::ofstream(doc) << R"(scene:
  physics: {}
  nodes:
    - node: world
      type: generated_world
      seed: 3
      half: 100
      trees: 2
      rocks: 1
      buildings: 0
      terrain: dem
      terrain_file: dem.npy
)";
    cvc::app app;
    LoadResult r = load_file(app, doc.string());
    ASSERT_TRUE(r.ok) << r.error;
    std::vector<std::string> warnings;
    std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
    ASSERT_NE(w, nullptr);
    EXPECT_EQ(w->generated_world("world")->params.terrain, "dem");
    const cvc::world::world_spec s = w->world_spec("world");
    ASSERT_EQ(s.inputs.count(cvc::world::world_input_terrain_file), 1u) << val(app, "world.status");
    EXPECT_EQ(s.inputs.at(cvc::world::world_input_terrain_file).uri, "dem.npy")
        << "the name the document gives it, not this host's path";
    EXPECT_TRUE(s.params.terrain_file.empty());
    EXPECT_EQ(val(app, "world.spec").find(dir.string()), std::string::npos);
    ids[i] = w->world_id("world");
  }
  EXPECT_EQ(ids[0], ids[1]);
  fs::remove_all(base);
}

// ---- SH17d-6f a generated world's files, parsed in its application's process ----

namespace {

// A document in `dir` whose generated_world node `world` has the `terrain` generator and a DEM,
// dem.npy, as its terrain_file, and `extra` lines of props after.
fs::path world_files_doc(const fs::path &dir, const std::string &terrain,
                         const std::string &extra = std::string()) {
  fs::create_directories(dir);
  std::vector<float> h;
  for (int r = 0; r < 9; ++r)
    for (int c = 0; c < 11; ++c)
      h.push_back(float(20.0 + 0.8 * c + 0.3 * r + std::sin(0.9 * r * c)));
  cvc::world::write_npy((dir / "dem.npy").string(), h, 9, 11);
  const fs::path doc = dir / "world.ari";
  std::ofstream(doc) << "scene:\n"
                        "  physics: {}\n"
                        "  nodes:\n"
                        "    - node: world\n"
                        "      type: generated_world\n"
                        "      seed: 3\n"
                        "      half: 100\n"
                        "      trees: 2\n"
                        "      rocks: 1\n"
                        "      buildings: 6\n"
                        "      terrain: "
                     << terrain << "\n      terrain_file: dem.npy\n"
                     << extra;
  return doc;
}

// A sandbox process's route as a test sees it: what it is asked, answered as the process answers,
// the bytes read with its readers (dem_from_bytes, scene_model_from_bytes).
struct RecordingRoute {
  std::vector<SceneSourceAsk> asks;
  SceneSourceRoute route() {
    return [this](cvc::app &a, const SceneSourceAsk &ask) {
      asks.push_back(ask);
      SceneSourceDecoded d;
      if (ask.as == "dem")
        d.volume = std::make_shared<const cvc::volume>(dem_from_bytes(a, ask.name, *ask.bytes));
      else if (ask.as == "model")
        d.model = std::make_shared<const cvc::model>(
            scene_model_from_bytes(a, ask.name, *ask.bytes, !ask.sandbox.empty()));
      else
        throw std::runtime_error("asked for as '" + ask.as + "'");
      return d;
    };
  }
};

} // namespace

// The DEM of a generated world in an application's process of its own is read there, asked as the
// node's terrain_file under the name its document gives it, and makes the world the file makes
// here: the same spec (the same bytes), the same ground.
TEST(AriadneWorldFiles, AWorldInItsOwnProcessHasItsDemReadThere) {
  REQUIRE_YAML();
  const fs::path dir = cvc_test::process_temp_path("ariadne_world_files_dem");
  const fs::path doc = world_files_doc(dir, "dem");
  std::string id_here;
  std::shared_ptr<const cvc::world::generated_world> here;
  {
    cvc::app app;
    LoadResult r = load_file(app, doc.string());
    ASSERT_TRUE(r.ok) << r.error;
    std::vector<std::string> warnings;
    std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
    ASSERT_NE(w, nullptr);
    here = w->generated_world("world");
    id_here = w->world_id("world");
  }
  cvc::app app;
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  stamp_scene_process(r.scene, "ui.p");
  RecordingRoute rec;
  set_scene_source_route(app, "ui.p", rec.route());
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  EXPECT_TRUE(warnings.empty()) << ::testing::PrintToString(warnings);
  ASSERT_EQ(rec.asks.size(), 1u) << val(app, "world.status");
  EXPECT_EQ(rec.asks[0].as, "dem");
  EXPECT_EQ(rec.asks[0].key, "terrain_file");
  EXPECT_EQ(rec.asks[0].uri, "dem.npy");
  EXPECT_EQ(rec.asks[0].node, "world");
  EXPECT_EQ(rec.asks[0].name, "dem.npy");
  ASSERT_TRUE(rec.asks[0].bytes);
  const std::shared_ptr<const cvc::world::generated_world> there = w->generated_world("world");
  ASSERT_TRUE(here && there);
  EXPECT_EQ(there->params.terrain, "dem");
  EXPECT_FALSE(id_here.empty());
  EXPECT_EQ(w->world_id("world"), id_here);
  for (const double x : {-90.0, -20.0, 0.0, 45.0, 95.0})
    for (const double y : {-80.0, 5.0, 85.0})
      EXPECT_EQ(there->height(x, y), here->height(x, y)) << x << "," << y;
  set_scene_source_route(app, "ui.p", {});
  w.reset();
  fs::remove_all(dir);
}

// With no process running, its world is not made from the DEM: it says why, as for any generator
// that fails, and starts from the default ground. Nothing is read here instead.
TEST(AriadneWorldFiles, WithNoProcessRunningItsWorldSaysSo) {
  REQUIRE_YAML();
  const fs::path dir = cvc_test::process_temp_path("ariadne_world_files_none");
  const fs::path doc = world_files_doc(dir, "dem");
  cvc::app app;
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  stamp_scene_process(r.scene, "ui.p");
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  EXPECT_TRUE(any_contains(warnings, "terrain_file 'dem.npy': its sandbox process is not running"))
      << ::testing::PrintToString(warnings);
  ASSERT_TRUE(w->generated_world("world"));
  EXPECT_EQ(w->generated_world("world")->params.terrain, "fbm");
  w.reset();
  fs::remove_all(dir);
}

// Another generator's terrain_file is not read in its process: a generator the host registered
// takes the path, and would parse it here. It is refused by name, and nothing is asked.
TEST(AriadneWorldFiles, AnotherGeneratorsTerrainFileIsRefusedInItsProcess) {
  REQUIRE_YAML();
  const fs::path dir = cvc_test::process_temp_path("ariadne_world_files_fbm");
  const fs::path doc = world_files_doc(dir, "fbm");
  cvc::app app;
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  stamp_scene_process(r.scene, "ui.p");
  RecordingRoute rec;
  set_scene_source_route(app, "ui.p", rec.route());
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  EXPECT_TRUE(
      any_contains(warnings, "its 'fbm' generator's file is not read in its sandbox process"))
      << ::testing::PrintToString(warnings);
  EXPECT_TRUE(rec.asks.empty());
  set_scene_source_route(app, "ui.p", {});
  w.reset();
  fs::remove_all(dir);
}

// Its building library is parsed in its process too, asked as the node's building_library. One
// the process cannot read is warned of by name, and the world is made with the libraries every
// host looks in (this host's own), here none: its spec names no library.
TEST(AriadneWorldFiles, ItsBuildingLibraryIsParsedInItsProcess) {
  REQUIRE_YAML();
  const fs::path dir = cvc_test::process_temp_path("ariadne_world_files_library");
  const fs::path doc = world_files_doc(dir, "dem", "      building_library: town.glb\n");
  std::ofstream(dir / "town.glb", std::ios::binary) << "no model at all";
  cvc::app app;
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  stamp_scene_process(r.scene, "ui.p");
  RecordingRoute rec;
  set_scene_source_route(app, "ui.p", rec.route());
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  ASSERT_EQ(rec.asks.size(), 2u) << ::testing::PrintToString(warnings);
  EXPECT_EQ(rec.asks[0].as, "model");
  EXPECT_EQ(rec.asks[0].key, "building_library");
  EXPECT_EQ(rec.asks[0].uri, "town.glb");
  EXPECT_EQ(rec.asks[0].node, "world");
  EXPECT_EQ(rec.asks[1].as, "dem");
  EXPECT_TRUE(any_contains(warnings, "generated_world 'world': building_library 'town.glb': "))
      << ::testing::PrintToString(warnings);
  EXPECT_EQ(w->world_spec("world").inputs.count(cvc::world::world_input_building_library), 0u);
  ASSERT_TRUE(w->generated_world("world"));
  EXPECT_EQ(w->generated_world("world")->params.terrain, "dem");
  set_scene_source_route(app, "ui.p", {});
  w.reset();
  fs::remove_all(dir);
}

// A world dataset (data: { generate: generated_world }) asked for by an application in a process
// of its own (DataSpec::process) has its DEM read there too, under its store node, and is the
// dataset made here. With no process running it fails saying so.
TEST(AriadneWorldFiles, AWorldDatasetOfAProcessHasItsDemReadThere) {
  const fs::path dir = cvc_test::process_temp_path("ariadne_world_files_dataset");
  world_files_doc(dir, "dem");
  DataSpec spec;
  spec.name = "w";
  spec.generate = "generated_world";
  spec.base = dir.generic_string();
  spec.params = R"({"seed": 3, "half": 100, "trees": 2, "rocks": 1, "buildings": 0,
                    "terrain": "dem", "terrain_file": "dem.npy"})";
  const std::vector<cvc::archive::file> none; // a generator reads no files of its own
  cvc::app a;
  DataDecode dh{a, spec, "data.w", none};
  const std::vector<cvc::archive::file> here = generated_world_dataset(dh);

  spec.process = "ui.p";
  cvc::app b;
  RecordingRoute rec;
  set_scene_source_route(b, "ui.p", rec.route());
  DataDecode dt{b, spec, "data.w", none};
  const std::vector<cvc::archive::file> there = generated_world_dataset(dt);
  ASSERT_EQ(rec.asks.size(), 1u);
  EXPECT_EQ(rec.asks[0].as, "dem");
  EXPECT_EQ(rec.asks[0].key, "terrain_file");
  EXPECT_EQ(rec.asks[0].node, "data.w");
  EXPECT_EQ(rec.asks[0].uri, "dem.npy");
  ASSERT_EQ(there.size(), here.size());
  for (std::size_t i = 0; i < here.size(); ++i) {
    EXPECT_EQ(there[i].path, here[i].path);
    ASSERT_TRUE(here[i].bytes && there[i].bytes) << here[i].path;
    EXPECT_TRUE(*there[i].bytes == *here[i].bytes) << here[i].path;
  }
  set_scene_source_route(b, "ui.p", {});

  cvc::app c;
  DataDecode dn{c, spec, "data.w", none};
  try {
    generated_world_dataset(dn);
    ADD_FAILURE() << "made with no process running";
  } catch (const std::exception &e) {
    EXPECT_NE(
        std::string(e.what()).find("terrain_file 'dem.npy': its sandbox process is not running"),
        std::string::npos)
        << e.what();
  }
  fs::remove_all(dir);
}

TEST(AriadneWorldGym, EachEpisodeNamesItsWorldById) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const std::string doc = std::string("requires: [scene.physics]\n") + kGymVehicles +
                          R"(scene:
  physics: {}
  world: { source: land, cell: 4 }
  nodes:
    - node: land
      type: generated_world
      world: land
      seed: 5
      half: 100
      trees: 6
      rocks: 3
      buildings: 8
      body: {}
)";
  gym_options o;
  o.regenerate = true;
  const fs::path path = write_doc("gym_world_ids", doc);
  WorldGym gym(path.string(), o);
  const std::uint64_t big = (std::uint64_t(1) << 62) + 7;
  const std::string a = gym.reset(11).world;
  EXPECT_EQ(a.size(), 64u);
  EXPECT_EQ(a, gym.world().world_id("land"));
  EXPECT_EQ(val(gym.app(), "gym.world"), a);
  EXPECT_EQ(val(gym.app(), "scene.world.id"), a) << "the world on's, as a document reads it";
  gym.step({kNaN}, {kNaN});
  EXPECT_EQ(gym.observe().world, a);
  const std::string b = gym.reset(big).world;
  EXPECT_NE(b, a);
  EXPECT_EQ(gym.world().generated_world("land")->params.seed, big) << "the seed, exactly";
  EXPECT_EQ(gym.reset(11).world, a) << "the same seed, the same world";
  const gym_log &log = gym.log();
  ASSERT_EQ(log.worlds.size(), 3u);
  EXPECT_EQ(log.worlds.at(1), a);
  EXPECT_EQ(log.worlds.at(2), b);
  const fs::path csv = path.parent_path() / "gym_world_ids.csv";
  ASSERT_TRUE(gym.save_log(csv.string()));
  std::ifstream in(csv);
  std::string header, row;
  std::getline(in, header);
  std::getline(in, row);
  EXPECT_EQ(header.substr(header.rfind(',') + 1), "world");
  EXPECT_EQ(row.substr(row.rfind(',') + 1), a);
}

// OW7i (ARIADNE_WORLDS.md §18.11): an archetype's own navigator settings (`nav:`, vehicle_nav), as
// the demos keep one per vehicle type: how near its goal nav@1 has arrived, and what its navigator
// senses. Its vehicles have navigators of their own, made with them; the others keep the world's.
TEST(AriadneWorldVehicles, AnArchetypeHasNavigatorSettingsOfItsOwn) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  // What is wrong is said.
  const auto error = [](const std::string &archetype) {
    cvc::app app;
    register_world_block(app);
    LoadResult bad =
        load_string(app, "world:\n  vehicles:\n    archetypes:\n      v: " + archetype +
                             "\nscene:\n  nodes: []\n");
    world_rules x = default_world_rules();
    const Value *block = find_world_block(bad);
    return block ? parse_world_block(*block, x) : std::string("no world: block");
  };
  EXPECT_EQ(error("{ nav: { goal_radius: 9, rays: 40, range: 30, fov: 180, sense_every: 2 } }"),
            "");
  EXPECT_NE(error("{ nav: { rays: 0 } }").find("nav: rays: expects a whole number"),
            std::string::npos);
  EXPECT_NE(error("{ nav: { sense_every: 1.5 } }").find("whole number"), std::string::npos);
  EXPECT_NE(error("{ nav: { fov: 400 } }").find("nav: fov:"), std::string::npos);
  EXPECT_NE(error("{ nav: { goal_radius: -1 } }").find("nav: goal_radius:"), std::string::npos);
  EXPECT_NE(error("{ nav: 3 }").find("nav: expects a map"), std::string::npos);

  const std::string doc =
      std::string("requires: [scene.physics]\n") +
      "world:\n"
      "  vehicles:\n"
      "    archetypes:\n"
      "      humvee: { plant: kinematic, vehicle: humvee, controllers: [nav@1] }\n"
      "      scout: { plant: kinematic, vehicle: humvee, controllers: [nav@1],\n"
      "               nav: { goal_radius: 12, rays: 40, range: 30, fov: 180,\n"
      "                      sense_every: 2 } }\n" +
      kGymSquare;
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("archetype_nav", doc).string());
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  ASSERT_NE(v, nullptr);
  bool parsed = false;
  for (const vehicle_archetype &a : v->archetypes())
    if (a.id == "scout") {
      parsed = true;
      EXPECT_EQ(a.nav.goal_radius, 12.0);
      EXPECT_EQ(a.nav.rays, 40);
      EXPECT_EQ(a.nav.range, 30.0);
      EXPECT_DOUBLE_EQ(a.nav.fov, 3.14159265358979323846);
      EXPECT_EQ(a.nav.sense_every, 2);
    } else {
      EXPECT_FALSE(a.nav.any()) << a.id;
    }
  ASSERT_TRUE(parsed);
  v->set_wander(false);
  const auto spawn = [&](const std::string &arch, double y) {
    entity_spec s;
    s.archetype = arch;
    s.placed = true;
    s.x = -30.0;
    s.y = y;
    s.yaw = 0.0;
    std::string why;
    const std::uint64_t id = v->spawn(s, &why);
    EXPECT_NE(id, 0u) << why;
    return id;
  };
  const std::uint64_t h = spawn("humvee", -20.0), s = spawn("scout", 20.0);
  const auto tick = [&] {
    art.step_world(cvc::kSimTickQuanta);
    art.drain();
  };
  tick();
  tick();
  const auto info = [&](std::uint64_t id) {
    for (const entity_info &e : v->entities())
      if (e.id == id)
        return e;
    return entity_info{};
  };
  const entity_info hi = info(h), si = info(s);
  ASSERT_TRUE(hi.placed && si.placed);
  EXPECT_NEAR(si.reach - hi.reach, 12.0 - 3.0, 1e-9) << "its goal radius, not the world's 3 m";
  std::vector<std::uint8_t> occ;
  int rows = 0, cols = 0;
  EXPECT_TRUE(v->belief("kinematic@scout", occ, rows, cols)) << "a navigator of its own";
  EXPECT_TRUE(v->belief("kinematic", occ, rows, cols)) << "the others' is the world's";

  // Arriving: each drives at a goal 40 m ahead; the scout is there 12 m out, the Humvee 3 m out.
  ASSERT_TRUE(v->set_goal(h, 10.0, -20.0));
  ASSERT_TRUE(v->set_goal(s, 10.0, 20.0));
  double h_at = -1.0, s_at = -1.0; // how far from its goal each was when it first arrived
  for (int i = 0; i < 400 && (h_at < 0.0 || s_at < 0.0); ++i) {
    tick();
    const entity_info a = info(h), b = info(s);
    if (h_at < 0.0 && a.reached)
      h_at = std::hypot(a.goal_x - a.x, a.goal_y - a.y);
    if (s_at < 0.0 && b.reached)
      s_at = std::hypot(b.goal_x - b.x, b.goal_y - b.y);
  }
  ASSERT_GE(h_at, 0.0) << "the Humvee arrived";
  ASSERT_GE(s_at, 0.0) << "the scout arrived";
  EXPECT_LE(h_at, hi.reach + 1e-9);
  EXPECT_LE(s_at, si.reach + 1e-9);
  EXPECT_GT(s_at, hi.reach) << "the scout arrived farther out than a Humvee may: " << s_at;
}

// OW7k (b): arms on the world (ARIADNE_WORLDS.md section 18.11, "Training arms share one world"):
// a collision group per arm, each a navigator of its own, recorded each tick the world's navigator
// ticks as cvc::nav::arms_run records sim_worlds; a retarget starts a leg in every arm on one tick;
// a despawn ends the run, its log kept.
TEST(AriadneWorldVehicles, ArmsOnTheWorldRecordEachArmsNavigator) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  std::string doc = std::string("requires: [scene.physics]\n") + kGymVehicles + kGymSquare;
  doc.insert(doc.find("scene:\n") + 7, "  clock: { paused: true }\n");
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("world_arms", doc).string());
  art.drain();
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  ASSERT_NE(v, nullptr);
  const auto tick = [&] {
    art.step_world(cvc::kSimTickQuanta);
    art.drain();
  };
  const auto spawn = [&](double x, std::uint32_t group) {
    entity_spec s;
    s.archetype = "humvee";
    s.plant = "kinematic";
    s.controller = "nav@1";
    s.placed = true;
    s.x = x;
    s.y = -40.0;
    s.yaw = 1.5707963267948966; // facing +y
    s.collision_group = group;
    std::string why;
    const std::uint64_t id = v->spawn(s, &why);
    EXPECT_NE(id, 0u) << why;
    return id;
  };
  // Two arms from the same starts (a collision group each), and a third vehicle alone.
  const std::uint64_t a0 = spawn(-20.0, 1), a1 = spawn(20.0, 1);
  const std::uint64_t b0 = spawn(-20.0, 2), b1 = spawn(20.0, 2);
  const std::uint64_t c0 = spawn(0.0, 3);
  v->set_wander(false);
  for (const std::uint64_t id : {a0, a1, b0, b1, c0})
    ASSERT_TRUE(v->set_goal(id, entity(*v, id).x, 40.0));
  for (int i = 0; i < 50 && !(entity(*v, a0).placed && entity(*v, b1).placed); ++i)
    tick();
  ASSERT_TRUE(entity(*v, a0).placed && entity(*v, a1).placed && entity(*v, b0).placed &&
              entity(*v, b1).placed);

  const std::vector<cvc::nav::arm> two = {{"a"}, {"b"}};
  std::string why;
  EXPECT_FALSE(v->begin_arms({{a0, a1}, {b0}}, two, {}, &why));
  EXPECT_NE(why.find("the same number"), std::string::npos) << why;
  EXPECT_FALSE(v->begin_arms({{a0}, {b0}}, two, {}, &why));
  EXPECT_NE(why.find("drives 2 vehicles"), std::string::npos) << why;
  EXPECT_FALSE(v->begin_arms({{a0, a1}, {a0, a1}}, two, {}, &why));
  EXPECT_NE(why.find("another arm's"), std::string::npos) << why;
  EXPECT_FALSE(v->begin_arms({{a1, a0}, {b0, b1}}, two, {}, &why));
  EXPECT_NE(why.find("is agent 1"), std::string::npos) << why;
  EXPECT_FALSE(v->begin_arms({{a0, a1}, {b0, b1}}, {{"a"}}, {}, &why));
  EXPECT_FALSE(v->begin_arms({{a0, a1}, {b0, 999999}}, two, {}, &why));
  EXPECT_NE(why.find("no entity"), std::string::npos) << why;
  EXPECT_FALSE(v->arms_on());
  EXPECT_EQ(v->arms_log(), nullptr) << "no run yet";

  cvc::nav::arms_options o;
  o.seed = 7;
  o.scene = "square";
  ASSERT_TRUE(v->begin_arms({{a0, a1}, {b0, b1}}, two, o, &why)) << why;
  EXPECT_TRUE(v->arms_on());
  EXPECT_FALSE(v->begin_arms({{a0, a1}, {b0, b1}}, two, o, &why));
  EXPECT_NE(why.find("a run is on"), std::string::npos) << why;
  const std::shared_ptr<const cvc::nav::run_log> log = v->arms_log();
  ASSERT_NE(log, nullptr);
  EXPECT_EQ(log->arms(), 2);
  EXPECT_EQ(log->agents(), 2);
  for (int k = 0; k < 10; ++k)
    tick();
  ASSERT_EQ(log->ticks(), 10) << "a tick recorded each time the navigator ticks";
  // The arms do not meet: from the same starts on the same policy they drive the same paths.
  for (int i = 0; i < 2; ++i)
    for (long k = 0; k < 10; ++k) {
      EXPECT_EQ(log->at(k, 0, i, "x"), log->at(k, 1, i, "x")) << "agent " << i << " tick " << k;
      EXPECT_EQ(log->at(k, 0, i, "y"), log->at(k, 1, i, "y")) << "agent " << i << " tick " << k;
    }
  EXPECT_GT(log->at(9, 0, 0, "y"), log->at(0, 0, 0, "y") + 0.1) << "they drove";
  EXPECT_NEAR(log->at(9, 0, 0, "y"), entity(*v, a0).y, 5.0) << "the run's poses are the world's";

  // A retarget: every arm's goals, one leg on one tick, each vehicle's goal as set_goal keeps it.
  EXPECT_FALSE(v->arms_retarget({{0.0, 60.0}})) << "a goal per agent";
  ASSERT_TRUE(v->arms_retarget({{-10.0, 60.0}, {10.0, 60.0}}));
  ASSERT_EQ(log->legs().size(), 2u);
  EXPECT_EQ(log->legs()[1].tick, 10);
  EXPECT_DOUBLE_EQ(entity(*v, b1).goal_x, 10.0);
  EXPECT_DOUBLE_EQ(entity(*v, a0).goal_y, 60.0);
  EXPECT_DOUBLE_EQ(entity(*v, c0).goal_y, 40.0) << "not an arm's: its goal stays";
  tick();
  EXPECT_EQ(log->ticks(), 11);

  // The third vehicle's navigator is no arm's: it comes and goes and the run goes on.
  EXPECT_TRUE(v->despawn(c0));
  tick();
  EXPECT_TRUE(v->arms_on());
  EXPECT_EQ(log->ticks(), 12);
  // An arm's vehicle leaves: the run ends before its navigator changes, its log kept.
  EXPECT_TRUE(v->despawn(b1));
  EXPECT_FALSE(v->arms_on());
  EXPECT_TRUE(log->finished());
  EXPECT_EQ(v->arms_log(), log);
  tick();
  EXPECT_EQ(log->ticks(), 12);
  EXPECT_FALSE(v->arms_retarget({{0.0, 0.0}, {1.0, 1.0}})) << "no run on";
  v->end_arms(); // a no-op
}

// A world's rate changed while it runs (ARIADNE_WORLDS.md section 18.9, server.sim-hz):
// restart_world_at puts the clock on the new quantum and rebuilds the world on it: each physics
// step the same whole number of quanta, and the navigators' tick the whole steps nearest 0.06 s
// (7 at 120 Hz, 4 at 60); the vehicles back at their starts. Back at 120 Hz it is as it was.
TEST(AriadneOneWorld, AWorldRestartsAtANewRate) {
  REQUIRE_YAML();
  const fs::path path = write_doc("rate_restart", R"(requires: [scene.physics]
world:
  vehicles:
    archetypes:
      v: { plant: kinematic, vehicle: humvee, controllers: [nav@1, none] }
    start:
      - { archetype: v, count: 4, name: v }
scene:
  physics: {}
  world: { source: square, cell: 2 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [80, 80, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)");
  cvc::app app;
  AppRuntime art(app, "");
  art.load(path.string());
  art.drain();
  SceneWorld *w = art.scene_world();
  ASSERT_NE(w, nullptr);
  ASSERT_NE(w->vehicles(), nullptr);
  art.set_world_external(true); // this test steps it
  // A navigator tick on the clock (QUANTA of it), after which kinematics() reports.
  const auto step = [&](int quanta) {
    app.world_clock().advance_ticks(static_cast<std::uint64_t>(quanta));
    w->follow(app.world_clock());
  };
  const auto tick_steps = [&]() -> int { // the first vehicle's navigator tick, in physics steps
    const std::vector<entity_info> es = w->vehicles()->entities();
    kinematic_drive k;
    return !es.empty() && w->vehicles()->kinematics(es[0].id, k) ? k.tick_steps : -1;
  };
  const double q120 = app.world_clock().fixed_dt();
  EXPECT_DOUBLE_EQ(q120, cvc::kSimQuantum);
  step(cvc::kSimTickQuanta);
  EXPECT_EQ(tick_steps(), cvc::kSimTickQuanta);
  ASSERT_TRUE(art.restart_world_at(60.0));
  EXPECT_DOUBLE_EQ(app.world_clock().fixed_dt(), 1.0 / 60.0);
  EXPECT_EQ(app.world_clock().tick(), 0u);
  EXPECT_DOUBLE_EQ(w->world().config().fixed_dt, 1.0 / 60.0);
  step(4);
  EXPECT_EQ(tick_steps(), 4) << "4/60 s, the policies' 0.06 s";
  EXPECT_EQ(w->vehicles()->size(), 4u) << "back at their starts";
  EXPECT_FALSE(art.restart_world_at(59.5)) << "not a world's rate";
  EXPECT_DOUBLE_EQ(app.world_clock().fixed_dt(), 1.0 / 60.0) << "left as it was";
  ASSERT_TRUE(art.restart_world_at(120.0));
  EXPECT_DOUBLE_EQ(w->world().config().fixed_dt, cvc::kSimQuantum);
  step(cvc::kSimTickQuanta);
  EXPECT_EQ(tick_steps(), cvc::kSimTickQuanta);
}

// ── The relay's world by its identity (WORLD_IDENTITY.md section 6, GB5 part 2) ─────────────────

TEST(AriadneWorldIdentity, WorldOnCarriesEachWorldsIdentity) {
  cvc::app app;
  const std::string room = "ids";
  conference::room_world_on on;
  conference::room_generated_world g;
  g.node = "land";
  g.params.seed = 9;
  g.spec = cvc::world::world_spec_json(cvc::world::world_spec_of(g.params));
  g.id = cvc::world::world_id(cvc::world::world_spec_of(g.params));
  g.digest = std::string(64, 'a');
  g.layers = {{"terrain", std::string(64, 'b')}, {"raster", std::string(64, 'c')}};
  on.generated.push_back(g);
  conference::write_room_world_on(app, room, on);
  conference::room_world_on back;
  ASSERT_TRUE(conference::read_room_world_on(app, room, back));
  ASSERT_EQ(back.generated.size(), 1u);
  EXPECT_EQ(back.generated[0].spec, g.spec);
  EXPECT_EQ(back.generated[0].id, g.id);
  EXPECT_EQ(back.generated[0].digest, g.digest);
  EXPECT_EQ(back.generated[0].layers, g.layers);
  EXPECT_TRUE(back == on);
  conference::room_world_on other = on;
  other.generated[0].digest = std::string(64, 'd');
  EXPECT_FALSE(other == on) << "a new digest is news";
  // A relay from before identities writes none of these leaves: all empty, the params as before.
  section_writer w(app, conference::room_world_on_path(room));
  for (const char *leaf : {"spec", "id", "digest", "layers"})
    ASSERT_TRUE(w.remove({"g0", leaf}));
  w.commit();
  conference::room_world_on old;
  ASSERT_TRUE(conference::read_room_world_on(app, room, old));
  ASSERT_EQ(old.generated.size(), 1u);
  EXPECT_TRUE(old.generated[0].spec.empty() && old.generated[0].id.empty() &&
              old.generated[0].digest.empty() && old.generated[0].layers.empty());
  EXPECT_EQ(old.generated[0].params.seed, 9u);
}

namespace {

// A world document with a generated world over a DEM beside it (dem.npy, `heights`), written to a
// directory of its own, for the relay and a client's replica to build.
fs::path write_dem_world(const std::string &name, const std::vector<float> &heights) {
  const fs::path dir = fs::temp_directory_path() / ("cvc_world_identity_" + name);
  fs::create_directories(dir);
  cvc::world::write_npy((dir / "dem.npy").string(), heights, 3, 3);
  const fs::path doc = dir / "land.ari";
  std::ofstream(doc, std::ios::binary) << R"(meta: { name: land, min_libcvc: "0.0.0" }
scene:
  physics: {}
  nodes:
    - node: land
      type: generated_world
      seed: 5
      half: 120
      trees: 6
      rocks: 3
      buildings: 6
      terrain: dem
      terrain_file: dem.npy
      body: {}
)";
  return doc;
}

} // namespace

// One world (GB5 part 2): the relay sends its world by its spec, id and digest; a client's replica
// makes the spec's world, and its digest is the relay's. A Regenerate on the relay: the same again.
// A relay from before identities: the client makes the params' world and cannot check it.
TEST(AriadneOneWorld, AClientsWorldIsTheRelaysByItsDigest) {
  REQUIRE_YAML();
  const fs::path doc = write_dem_world("same", {0.f, 2.f, 4.f, 1.f, 3.f, 5.f, 2.f, 4.f, 9.f});
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  const std::string room = "land";
  conference::write_room_world(app, room, conference::room_world_from_scene(r.scene));
  conference::write_room_world_source(app, room,
                                      {doc.string(), conference::file_sha256(doc.string())});
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> relay = SceneWorld::from_scene(app, r.scene, "relay", "", &warnings);
  ASSERT_NE(relay, nullptr);
  relay->sync(&warnings);
  ASSERT_TRUE(publish_world_on(app, room, *relay));
  conference::room_world_on on;
  ASSERT_TRUE(conference::read_room_world_on(app, room, on));
  ASSERT_EQ(on.generated.size(), 1u);
  EXPECT_EQ(on.generated[0].id, relay->world_id("land"));
  EXPECT_EQ(on.generated[0].digest, relay->world_digest("land").digest);
  EXPECT_EQ(on.generated[0].layers.size(), 8u);

  world_replica world;
  for (int i = 0; i < 3; ++i)
    world.pump(app, room);
  ASSERT_TRUE(world.ready()) << world.status();
  EXPECT_EQ(world.world()->world_id("land"), relay->world_id("land"));
  EXPECT_EQ(world.world()->world_digest("land").digest, relay->world_digest("land").digest);
  ASSERT_EQ(world.verify().count("land"), 1u);
  EXPECT_EQ(world.verify().at("land"), "same");
  EXPECT_EQ(val(app, "world_replica.world.verify"), "same");

  // A Regenerate on the relay: the reply's id (server.regenerate's) is the world it makes.
  cvc::world::generated_world_params want;
  ASSERT_TRUE(relay->generated_params("land", want));
  want.seed = 9;
  const std::string nine = relay->world_id_of("land", want);
  ASSERT_EQ(nine.size(), 64u);
  ASSERT_TRUE(relay->follow_generated("land", want, &warnings));
  relay->sync(&warnings);
  EXPECT_EQ(relay->world_id("land"), nine);
  EXPECT_TRUE(publish_world_on(app, room, *relay));
  for (int i = 0; i < 3; ++i)
    world.pump(app, room);
  EXPECT_EQ(world.world()->world_id("land"), nine);
  EXPECT_EQ(world.verify().at("land"), "same");

  // A relay from before identities: the params alone. The client makes their world, unchecked.
  ASSERT_TRUE(conference::read_room_world_on(app, room, on));
  for (conference::room_generated_world &g : on.generated) {
    g.params.seed = 11;
    g.spec.clear();
    g.id.clear();
    g.digest.clear();
    g.layers.clear();
  }
  conference::write_room_world_on(app, room, on);
  for (int i = 0; i < 3; ++i)
    world.pump(app, room);
  EXPECT_EQ(world.world()->generated_world("land")->params.seed, 11u);
  EXPECT_EQ(world.verify().at("land"), "unchecked: the relay sends no digest");
}

// A client whose input is not the relay's (its DEM's bytes differ) cannot make the relay's world
// exactly: it makes the nearest one, from the relay's params with its own DEM, keeps running, and
// says which layers differ and why (WORLD_IDENTITY.md Q5).
TEST(AriadneOneWorld, AClientsChangedInputIsReportedAsDiffers) {
  REQUIRE_YAML();
  const fs::path doc = write_dem_world("differs", {0.f, 2.f, 4.f, 1.f, 3.f, 5.f, 2.f, 4.f, 9.f});
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  const std::string room = "land";
  conference::write_room_world(app, room, conference::room_world_from_scene(r.scene));
  conference::write_room_world_source(app, room,
                                      {doc.string(), conference::file_sha256(doc.string())});
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> relay = SceneWorld::from_scene(app, r.scene, "relay", "", &warnings);
  ASSERT_NE(relay, nullptr);
  relay->sync(&warnings);
  ASSERT_TRUE(publish_world_on(app, room, *relay));
  // The client's DEM: other heights (and another size, so its bytes are new).
  cvc::world::write_npy(
      (doc.parent_path() / "dem.npy").string(),
      std::vector<float>{9.f, 7.f, 5.f, 3.f, 1.f, 0.f, 2.f, 4.f, 6.f, 8.f, 1.f, 1.f}, 3, 4);
  world_replica world;
  for (int i = 0; i < 3; ++i)
    world.pump(app, room);
  ASSERT_TRUE(world.ready()) << world.status();
  ASSERT_NE(world.world()->generated_world("land"), nullptr) << "it keeps running";
  EXPECT_NE(world.world()->world_id("land"), relay->world_id("land"));
  const std::string verify = world.verify().at("land");
  std::printf("  the client's world.verify: %s\n", verify.c_str());
  EXPECT_EQ(verify.rfind("differs: terrain", 0), 0u) << verify;
  EXPECT_NE(verify.find("raster"), std::string::npos) << verify;
  EXPECT_EQ(verify.find("models"), std::string::npos) << "only the layers that differ: " << verify;
  EXPECT_NE(verify.find("input 'terrain_file'"), std::string::npos) << "and why: " << verify;
  EXPECT_EQ(val(app, "world_replica.world.verify"), verify);
}

// A joined lab (GeneratedWorldRelay) makes the relay's world by its spec and says it is the same.
TEST(AriadneOneWorld, AJoinedLabChecksItsWorldAgainstTheRelays) {
  REQUIRE_YAML();
  LoadResult r = fresh_load(kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  // The relay: another app, whose world is seed 21's.
  cvc::app relay_app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> relay = SceneWorld::from_scene(relay_app, r.scene, "", "", &warnings);
  ASSERT_NE(relay, nullptr);
  cvc::world::generated_world_params p;
  ASSERT_TRUE(relay->generated_params("world", p));
  p.seed = 21;
  ASSERT_TRUE(relay->follow_generated("world", p, &warnings));
  relay->sync(&warnings);
  const conference::room_world_on on = world_on_of(*relay);
  ASSERT_EQ(on.generated.size(), 1u);
  ASSERT_FALSE(on.generated[0].digest.empty());

  cvc::app app;
  std::unique_ptr<SceneWorld> lab = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(lab, nullptr);
  EXPECT_EQ(val(app, "world.verify"), "") << "joined to none";
  const std::string room = "lab";
  conference::write_room_world_on(app, room, on);
  cvc::app host;
  cvc::state_cluster_shard shard(host, "conf", "node");
  const auto calls = std::make_shared<conference::room_call_client>(shard, room, "ann");
  conference::room_call_client::install(app, calls);
  lab->sync(&warnings);
  lab->sync(&warnings);
  EXPECT_EQ(lab->world_id("world"), relay->world_id("world"));
  EXPECT_EQ(val(app, "world.verify"), "same");
  EXPECT_NE(val(app, "world.server.status").find(cvc::world::world_short_id(on.generated[0].id)),
            std::string::npos)
      << val(app, "world.server.status");
  conference::room_call_client::install(app, nullptr);
  lab->sync(&warnings);
  EXPECT_EQ(val(app, "world.verify"), "") << "no longer joined";
}

// The node's dataset is its world's bundle, whose manifest names the world by its identity.
TEST(AriadneWorldIdentity, TheNodesBundleNamesItsWorld) {
  REQUIRE_YAML();
  if (!cvc::can_write_model_to_memory(".glb"))
    GTEST_SKIP() << "no glb writer in this build: the dataset is the world as made";
  LoadResult r = fresh_load(kGenerated);
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "", &warnings);
  ASSERT_NE(w, nullptr);
  // The dataset's generator, through its link (<prefix>.data.world) to the store.
  const auto gen = [&](const std::string &leaf) {
    cvc::state *s = cvc::state::instance(app).findThroughLinks(
        resolve_bind("", std::string(kDataRoot) + ".world.generator." + leaf));
    return s ? s->value() : std::string();
  };
  EXPECT_EQ(gen("version"), std::to_string(cvc::world::generated_world_version));
  EXPECT_EQ(gen("id"), w->world_id("world"));
  EXPECT_EQ(gen("digest"), val(app, "world.digest"));
  EXPECT_EQ(cvc::world::world_id(cvc::world::world_spec_from_json(gen("spec"))),
            w->world_id("world"));
}

// OW7j (ARIADNE_WORLDS.md §18.11): a document's world recorded as an input trace and replayed,
// in place of sim_world's nav_trace_*. A run whose host spawns entities (a Jolt Humvee among
// them when the build has Jolt), sends them to goals, pushes one and sets another's pose
// replays tick for tick in a fresh app: every hash it checked matches, through the trace's text
// too. A goal moved half a metre diverges, at the first check after it and not before. The
// header refuses a world it can't describe; the replay refuses a document that changed and a
// world a host changed before recording.
TEST(AriadneWorldTrace, AHostsRunReplaysTickForTickAndAChangeDiverges) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  std::string doc = std::string("requires: [scene.physics]\n"
                                "world:\n"
                                "  vehicles:\n"
                                "    archetypes:\n"
                                "      humvee: { plant: kinematic, vehicle: humvee, "
                                "controllers: [nav@1, none] }\n"
                                "    start:\n"
                                "      - { archetype: humvee, at: [-30, -20], heading: 0 }\n") +
                    kGymSquare;
  doc.replace(doc.find("  physics: {}"), 0, "  clock: { paused: true }\n");
  const fs::path path = write_doc("world_trace", doc);
  const auto tick = [](AppRuntime &art, int n = 1) {
    for (int i = 0; i < n; ++i) {
      art.step_world(cvc::kSimTickQuanta);
      art.drain();
    }
  };
  cvc::input_trace_recorder::options quiet;
  quiet.watch.clear(); // the verbs alone: the world's keys are its outputs
  quiet.ignore.clear();

  // The live run.
  cvc::input_trace trace;
  std::uint64_t pushed_at = 0, goal_at = 0;
  {
    cvc::app app;
    AppRuntime art(app, "");
    art.load(path.string());
    ASSERT_NE(art.scene_world(), nullptr);
    EXPECT_THROW(world_trace_header(art), std::invalid_argument) << "not anchored yet";
    art.drain(); // anchors the world at tick 0
    WorldVehicles *v = art.scene_world()->vehicles();
    ASSERT_NE(v, nullptr);
    cvc::input_trace_recorder rec(app, app.world_clock(), quiet);
    world_trace_options o;
    o.world_id = "square";
    o.seed = 7;
    o.meta = "{\"test\":true}";
    const cvc::input_trace_header h = world_trace_header(art, o);
    EXPECT_NE(h.world.find(kWorldTraceKind), std::string::npos);
    ASSERT_EQ(h.agents.size(), 1u) << "the document's own entity";
    rec.start(h);
    const auto check = [&] { rec.check(world_state_hash(*art.scene_world())); };

    entity_spec s;
    s.archetype = "humvee";
    s.controller = "nav@1";
    s.plant = "kinematic";
    s.placed = true;
    s.x = -30.0;
    s.y = 10.0;
    s.yaw = 0.0;
    std::string why;
    const std::uint64_t a = trace_spawn(*v, &rec, s, &why);
    ASSERT_NE(a, 0u) << why;
    s.plant = "jolt";
    s.y = 30.0;
    s.collision_group = 2; // OW7i (b): the spawn's record holds it
    const std::uint64_t j = trace_spawn(*v, &rec, s, &why);
    ASSERT_NE(j, 0u) << why;
    EXPECT_EQ(trace_spawn(*v, &rec, entity_spec{}, &why), 0u) << "refused: not recorded";
    tick(art, 3);
    const std::uint64_t first = h.agents[0].id;
    EXPECT_TRUE(trace_set_goal(*v, &rec, first, 30.0, -20.0));
    EXPECT_TRUE(trace_set_goal(*v, &rec, a, 30.0, 10.0));
    EXPECT_FALSE(trace_set_goal(*v, &rec, 999999, 0.0, 0.0)) << "no such entity: not recorded";
    entity_intent ahead;
    ahead.command = entity_intent::mode::replace;
    ahead.accel = 2.0;
    EXPECT_TRUE(trace_set_intent(*v, &rec, j, ahead));
    for (int i = 0; i < 12; ++i) {
      tick(art, 5);
      check();
    }
    entity_intent push;
    push.force_x = 0.0;
    push.force_y = 3.0;
    EXPECT_TRUE(trace_set_intent(*v, &rec, a, push));
    pushed_at = app.world_clock().tick();
    tick(art, 20);
    check();
    goal_at = app.world_clock().tick();
    EXPECT_TRUE(trace_set_goal(*v, &rec, first, 0.0, 20.0));
    EXPECT_TRUE(trace_clear_intent(*v, &rec, j));
    trace_set_wander(*v, &rec, false);
    for (int i = 0; i < 8; ++i) {
      tick(art, 5);
      check();
    }
    rec.finish(world_state_hash(*art.scene_world()));
    trace = rec.trace();
    EXPECT_THROW(world_trace_header(art), std::invalid_argument) << "the world has stepped";

    // The entities moved: the trace replays a run, not a world standing still.
    entity_info e{};
    for (const entity_info &x : v->entities())
      if (x.id == a)
        e = x;
    EXPECT_GT(e.x, -20.0) << "it drove toward its goal";
  }
  std::size_t events = 0;
  for (const cvc::input_trace_record &r : trace.records)
    events += r.type == cvc::input_trace_record::kind::event ? 1 : 0;
  EXPECT_EQ(events, 9u);
  ASSERT_TRUE(trace.end.present);
  EXPECT_NE(trace.str().find("\"collision_group\":2"), std::string::npos)
      << "the Jolt Humvee's spawn holds its collision group";

  // Replayed in a fresh app, from memory and from its text.
  {
    cvc::app app;
    world_replay_options ro;
    ro.keep_poses = true;
    const world_replay_result r = replay_world_trace(app, trace, ro);
    EXPECT_TRUE(r.matched) << describe(r);
    EXPECT_GE(r.compared, 21u) << describe(r); // 21 checks, and the end
    EXPECT_EQ(r.hash, trace.end.hash);
    EXPECT_EQ(r.ticks, trace.end.tick);
    ASSERT_EQ(r.poses.size(), r.pose_ticks.size());
    EXPECT_EQ(r.pose_ticks.back(), trace.end.tick);
  }
  {
    cvc::app app;
    const world_replay_result r = replay_world_trace(app, cvc::input_trace::parse(trace.str()));
    EXPECT_TRUE(r.matched) << "through its text: " << describe(r);
  }

  // The last goal moved half a metre: the replay departs at the first check after it.
  {
    cvc::input_trace moved = trace;
    bool found = false;
    for (cvc::input_trace_record &r : moved.records)
      if (r.type == cvc::input_trace_record::kind::event && r.name == "entity.goal" &&
          r.tick == goal_at) {
        const std::size_t at = r.args.find("[0,20]");
        ASSERT_NE(at, std::string::npos) << r.args;
        r.args.replace(at, 6, "[0.5,20]");
        found = true;
      }
    ASSERT_TRUE(found);
    cvc::app app;
    const world_replay_result r = replay_world_trace(app, moved);
    EXPECT_FALSE(r.matched);
    EXPECT_TRUE(r.diverged);
    EXPECT_GT(r.first_divergence, goal_at) << describe(r);
    EXPECT_LE(r.first_divergence, goal_at + 5 * cvc::kSimTickQuanta) << describe(r);
    EXPECT_GT(r.agreed, 0u) << "every check before it matched";
  }
  EXPECT_GT(goal_at, pushed_at);

  // Recorded where a drawn host's world runs, in a holon on the frame's thread (OW7e), and
  // replayed headless with none: the same steps, bit for bit.
  {
    cvc::input_trace held;
    {
      cvc::app app;
      AppRuntime art(app, "");
      art.set_world_holon(AppRuntime::world_holon::frame);
      art.load(path.string());
      art.drain();
      ASSERT_NE(art.running_worker(), nullptr) << "the world is in its holon";
      WorldVehicles *v = art.scene_world()->vehicles();
      cvc::input_trace_recorder rec(app, app.world_clock(), quiet);
      rec.start(world_trace_header(art));
      entity_spec s;
      s.archetype = "humvee";
      s.plant = "jolt";
      s.placed = true;
      s.x = -30.0;
      s.y = 10.0;
      s.yaw = 0.0;
      std::uint64_t a = 0;
      {
        const auto lock = art.lock_world();
        a = trace_spawn(*v, &rec, s);
      }
      ASSERT_NE(a, 0u);
      tick(art, 3);
      {
        const auto lock = art.lock_world();
        EXPECT_TRUE(trace_set_goal(*v, &rec, a, 30.0, 10.0));
      }
      for (int i = 0; i < 6; ++i) {
        tick(art, 5);
        const auto lock = art.lock_world();
        rec.check(world_state_hash(*art.scene_world()));
      }
      const auto lock = art.lock_world();
      rec.finish(world_state_hash(*art.scene_world()));
      held = rec.trace();
    }
    cvc::app app;
    const world_replay_result r = replay_world_trace(app, held);
    EXPECT_TRUE(r.matched) << "recorded in a holon: " << describe(r);
    EXPECT_GE(r.compared, 6u);
  }

  // Refusals.
  {
    cvc::app app;
    cvc::input_trace other = trace;
    other.header.world.replace(other.header.world.find("\"sha256\":\"") + 10, 4, "0000");
    EXPECT_THROW(replay_world_trace(app, other), std::runtime_error) << "a changed document";
  }
  {
    cvc::app app;
    cvc::input_trace nav = trace;
    nav.header.world = "{\"kind\":\"cvc.nav.sim_world/v1\"}";
    EXPECT_THROW(replay_world_trace(app, nav), std::runtime_error) << "not a world trace";
  }
  {
    // A host's entity made before the recording: the document's world starts without it.
    cvc::app app;
    AppRuntime art(app, "");
    art.load(path.string());
    art.drain();
    entity_spec s;
    s.archetype = "humvee";
    s.plant = "kinematic";
    s.placed = true;
    ASSERT_NE(art.scene_world()->vehicles()->spawn(s), 0u);
    cvc::input_trace_recorder rec(app, app.world_clock(), quiet);
    rec.start(world_trace_header(art));
    rec.finish(world_state_hash(*art.scene_world()));
    cvc::app fresh;
    EXPECT_THROW(replay_world_trace(fresh, rec.trace()), std::runtime_error);
  }
}

// ----------------
// The world's people (ARIADNE_WORLDS.md section 18.4, OW3): a person the server owns, whose driver
// is a navigator.
// ----------------
namespace {

// A 60 m square, walled at its edge, with a wall 2 m thick from (0, -12) to (0, 12) across the way
// from x -10 to x 10.
std::shared_ptr<const cvc::nav::world_grid> people_grid(bool wall = true) {
  auto g =
      std::make_shared<cvc::nav::world_grid>(cvc::nav::flat_grid(-30.0, -30.0, 30.0, 30.0, 1.0));
  const double cell = g->cell();
  if (wall)
    for (int r = 0; r < g->rows; ++r)
      for (int c = 0; c < g->cols; ++c) {
        const double x = g->min_x + c * cell, y = g->min_y + r * cell;
        if (std::fabs(x) <= 1.0 && std::fabs(y) <= 12.0) {
          const std::size_t i = static_cast<std::size_t>(r) * g->cols + c;
          g->occupancy[i] = 1;
          if (!g->solid.empty())
            g->solid[i] = 1;
        }
      }
  return g;
}

// People walked by their intents alone, their feet integrated as a body that does what it is asked
// would move: each one's path, its fastest pace, the closest two came, and whether any stood in a
// blocked sample.
struct people_walk {
  std::vector<std::vector<std::array<double, 2>>> paths;
  double max_pace = 0.0;
  double closest = 1e9;
  bool blocked = false;
};
people_walk walk_people(WorldPeople &wp, const cvc::nav::world_grid &g, int steps) {
  const double dt = 1.0 / 120.0;
  const std::vector<person_info> ppl = wp.people();
  std::vector<cvc::physics::body_state> feet(ppl.size());
  people_walk out;
  out.paths.resize(ppl.size());
  for (std::size_t k = 0; k < ppl.size(); ++k)
    feet[k].position = {ppl[k].x, ppl[k].y, 0.0};
  for (int s = 0; s < steps; ++s) {
    wp.before_step();
    for (std::size_t k = 0; k < ppl.size(); ++k) {
      avatar_intent in;
      EXPECT_TRUE(wp.intent(ppl[k].id, in));
      feet[k].position.x += in.move.x * dt;
      feet[k].position.y += in.move.y * dt;
      out.max_pace = std::max(out.max_pace, std::hypot(in.move.x, in.move.y));
      out.blocked = out.blocked || g.occupied(feet[k].position.x, feet[k].position.y);
      wp.set_feet(ppl[k].id, feet[k]);
      if (s % 12 == 0)
        out.paths[k].push_back({feet[k].position.x, feet[k].position.y});
    }
    for (std::size_t a = 0; a < ppl.size(); ++a)
      for (std::size_t b = a + 1; b < ppl.size(); ++b)
        out.closest = std::min(out.closest, std::hypot(feet[a].position.x - feet[b].position.x,
                                                       feet[a].position.y - feet[b].position.y));
  }
  for (std::size_t k = 0; k < ppl.size(); ++k)
    out.paths[k].push_back({feet[k].position.x, feet[k].position.y});
  return out;
}

person_start walker_from(double x, double y, double gx, double gy) {
  person_start s;
  s.placed = true;
  s.x = x;
  s.y = y;
  s.has_goal = true;
  s.gx = gx;
  s.gy = gy;
  return s;
}

LoadResult load_world_doc(const char *text) {
  cvc::app app;
  register_world_block(app);
  LoadResult r = load_string(app, text);
  if (r.ok)
    if (const Value *world = find_world_block(r)) {
      world_rules rules = default_world_rules();
      EXPECT_EQ(parse_world_block(*world, rules), "");
      r.scene.vehicles = rules.vehicles;
      r.scene.vehicle_starts = rules.vehicle_starts;
      r.scene.person_starts = rules.person_starts;
    }
  return r;
}

// A person who walks from (-20, 0) to (20, 0), with a wall in the way (2 m thick, 24 m long,
// across x = 0) or none; the document's other entries after it.
std::string person_doc(bool wall, const std::string &more_people = "",
                       const std::string &vehicles = "") {
  std::string doc = "world:\n";
  if (!vehicles.empty())
    doc += "  vehicles:\n" + vehicles;
  doc += "  avatars:\n    start:\n"
         "      - { name: walker, at: [-20, 0], heading: 0, goal: [20, 0], speed: 1.4 }\n" +
         more_people;
  doc += R"(scene:
  physics: {}
  world: { source: square, cell: 1 }
  nodes:
    - node: square
      world: square
      source: { box: { size: [80, 80, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";
  if (wall)
    doc += R"(    - node: wall
      world: square
      source: { box: { size: [2, 24, 3] } }
      transform: { position: [0, 0, 1.5] }
      body: static
)";
  return doc;
}

} // namespace

// A person on nav@1 walks to its goal round a wall, never into it, at no more than its pace. The
// same start, ground and goals walk the same way bit for bit.
TEST(AriadneWorldPeople, APersonWalksRoundAWallToItsGoal) {
  const auto g = people_grid();
  const auto run = [&g](people_walk &out) {
    WorldPeople wp(1.0 / 120.0);
    std::string why;
    const std::uint64_t id = wp.spawn(walker_from(-10.0, 0.0, 10.0, 0.0), &why);
    EXPECT_NE(id, 0u) << why;
    EXPECT_FALSE(wp.people().front().placed) << "no ground yet";
    avatar_intent in;
    EXPECT_FALSE(wp.intent(id, in));
    wp.set_ground(g);
    EXPECT_TRUE(wp.people().front().placed);
    EXPECT_EQ(wp.steps_per_tick(), 7) << "the navigator's tick at 120 Hz";
    out = walk_people(wp, *g, 120 * 60);
    return wp.people().front();
  };
  people_walk a, b;
  const person_info end = run(a);
  run(b);
  const std::array<double, 2> last = a.paths[0].back();
  std::printf("  round the wall: ends at (%.2f, %.2f), %zu samples, fastest %.2f m/s, %s\n",
              last[0], last[1], a.paths[0].size(), a.max_pace, end.arrived ? "arrived" : "walking");
  EXPECT_LT(std::hypot(last[0] - 10.0, last[1]), 1.5) << "at its goal";
  EXPECT_TRUE(end.arrived);
  EXPECT_FALSE(a.blocked) << "never in the wall";
  EXPECT_LE(a.max_pace, 1.4 + 1e-9) << "at its pace";
  double far_side = 0.0;
  for (const std::array<double, 2> &p : a.paths[0])
    far_side = std::max(far_side, std::fabs(p[1]));
  EXPECT_GT(far_side, 12.0) << "round the wall's end";
  ASSERT_EQ(a.paths[0].size(), b.paths[0].size());
  for (std::size_t i = 0; i < a.paths[0].size(); ++i) {
    EXPECT_EQ(a.paths[0][i][0], b.paths[0][i][0]) << "bit for bit at sample " << i;
    EXPECT_EQ(a.paths[0][i][1], b.paths[0][i][1]) << "bit for bit at sample " << i;
  }
}

// Two people walking at each other along one line pass, keeping apart; a person whose driver is
// none stands where it starts; one with a route walks it round and round.
TEST(AriadneWorldPeople, PeoplePassEachOtherAndKeepToTheirWays) {
  const auto g = people_grid(false);
  WorldPeople wp(1.0 / 120.0);
  const std::uint64_t east = wp.spawn(walker_from(-12.0, 0.0, 12.0, 0.0));
  const std::uint64_t west = wp.spawn(walker_from(12.0, 0.2, -12.0, 0.2));
  person_start still;
  still.placed = true;
  still.x = 0.0;
  still.y = 20.0;
  still.driver = "none";
  const std::uint64_t stands = wp.spawn(still);
  person_start loop;
  loop.placed = true;
  loop.x = -20.0;
  loop.y = -20.0;
  loop.route = {{-20.0, -20.0}, {-10.0, -20.0}};
  loop.loop = true;
  const std::uint64_t loops = wp.spawn(loop);
  ASSERT_NE(east * west * stands * loops, 0u);
  wp.set_ground(g);
  const people_walk w = walk_people(wp, *g, 120 * 40);
  const std::vector<person_info> ppl = wp.people();
  std::printf("  head on: closest %.2f m; east ends at (%.2f, %.2f), west at (%.2f, %.2f)\n",
              w.closest, w.paths[0].back()[0], w.paths[0].back()[1], w.paths[1].back()[0],
              w.paths[1].back()[1]);
  EXPECT_GT(w.closest, 0.6) << "they passed each other";
  EXPECT_LT(std::hypot(w.paths[0].back()[0] - 12.0, w.paths[0].back()[1]), 1.5);
  EXPECT_LT(std::hypot(w.paths[1].back()[0] + 12.0, w.paths[1].back()[1] - 0.2), 1.5);
  EXPECT_EQ(w.paths[2].back()[0], 0.0) << "driver none stands";
  EXPECT_EQ(w.paths[2].back()[1], 20.0);
  EXPECT_TRUE(ppl[2].arrived);
  int turns = 0;
  for (std::size_t i = 1; i < w.paths[3].size(); ++i)
    turns += (w.paths[3][i][0] > -11.5) != (w.paths[3][i - 1][0] > -11.5);
  EXPECT_GE(turns, 3) << "it walks its route round and round";
  EXPECT_FALSE(ppl[3].arrived);

  // A program's goal for one (people.<name or n<id>>.goal, "x, y"): it walks there and stays.
  cvc::app app;
  wp.set_keys(&app, "people");
  cvc::state::instance(app)("people.n1.goal").value("12, 8");
  wp.poll();
  EXPECT_EQ(wp.people()[0].gx, 12.0);
  EXPECT_EQ(wp.people()[0].gy, 8.0);
  EXPECT_FALSE(wp.people()[0].arrived);
  wp.poll();
  wp.set_goal(east, 0.0, 0.0);
  wp.poll();
  EXPECT_EQ(wp.people()[0].gx, 0.0) << "a key read once is not read again until it changes";

  EXPECT_TRUE(wp.despawn(stands));
  EXPECT_FALSE(wp.despawn(stands));
  EXPECT_EQ(wp.size(), 3u);
  EXPECT_TRUE(wp.set_goal(loops, 0.0, -20.0));
  EXPECT_FALSE(wp.set_route(loops, {}, false));
}

// The document's people (world: avatars: start:) are bodies in the server holon's world: each
// walks to its goal round a wall as a Jolt body, at its pace; it is no participant, and the entity
// table names it the world's, driven by nav@1. A restart puts it back at its start.
TEST(AriadneOneWorld, AWorldsPersonWalksRoundAWallAsABody) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const std::string doc = person_doc(true);
  LoadResult r = load_world_doc(doc.c_str());
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.scene.person_starts.size(), 1u);
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_TRUE(w);
  ASSERT_NE(w->people(), nullptr);
  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  cvc::physics::body_state watcher;
  watcher.position = {-25.0, 20.0, 0.05};
  h.add_participant("watcher", false, watcher);
  const std::string pid = world_person_pid(1);
  std::uint64_t parsed = 0;
  EXPECT_TRUE(world_person_id(pid, parsed));
  EXPECT_EQ(parsed, 1u);
  EXPECT_FALSE(world_person_id("~e1", parsed));
  double max_pace = 0.0, far_side = 0.0;
  bool in_wall = false;
  for (int i = 0; i < 60 * 60; ++i) {
    h.advance(1.0 / 60.0);
    if (!h.has_body(pid))
      continue;
    const cvc::physics::body_state s = h.state(pid);
    max_pace = std::max(max_pace, std::hypot(s.linear_velocity.x, s.linear_velocity.y));
    far_side = std::max(far_side, std::fabs(s.position.y));
    in_wall = in_wall || (std::fabs(s.position.x) < 1.0 && std::fabs(s.position.y) < 12.0);
  }
  ASSERT_TRUE(h.has_body(pid));
  EXPECT_EQ(h.participants(), std::vector<std::string>{"watcher"}) << "it is no participant";
  EXPECT_EQ(h.people(), std::vector<std::string>{pid});
  const cvc::physics::body_state end = h.state(pid);
  std::printf("  a world's person: ends at (%.2f, %.2f, %.2f), fastest %.2f m/s, %.1f m out from "
              "the line\n",
              end.position.x, end.position.y, end.position.z, max_pace, far_side);
  EXPECT_LT(std::hypot(end.position.x - 20.0, end.position.y), 1.5) << "at its goal";
  EXPECT_NEAR(end.position.z, 0.0, 0.2) << "standing on the square";
  EXPECT_FALSE(in_wall);
  EXPECT_GT(far_side, 12.0) << "round the wall's end";
  EXPECT_LE(max_pace, 1.4 + 0.1) << "at its pace";
  bool found = false;
  for (const holon::entity &e : h.entities())
    if (e.id == "n1") {
      found = true;
      EXPECT_EQ(e.kind, "person");
      EXPECT_EQ(e.controller, "walker@2");
      EXPECT_EQ(e.driver, "nav@1");
      EXPECT_EQ(e.owner, "server");
      EXPECT_TRUE(e.in_world);
    }
  EXPECT_TRUE(found) << "the entity table has it";

  // Detached, the world's people leave the holon with it; a restart (the world made again, as a
  // host makes it with the holon detached: world_gym) puts it back at its start when attached
  // again.
  ASSERT_TRUE(h.attach_world(nullptr, &why)) << why;
  EXPECT_TRUE(h.people().empty());
  EXPECT_EQ(h.participants(), std::vector<std::string>{"watcher"});
  w->restart(&warnings);
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  for (int i = 0; i < 6; ++i)
    h.advance(1.0 / 60.0);
  ASSERT_TRUE(h.has_body(pid));
  const cvc::physics::body_state back = h.state(pid);
  EXPECT_LT(std::hypot(back.position.x + 20.0, back.position.y), 0.5) << "back at its start";
}

// A world's person steps round a participant standing in its way and round a parked car, and
// pushes neither.
TEST(AriadneOneWorld, AWorldsPersonStepsRoundAParticipantAndAParkedCar) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  const std::string doc = person_doc(
      false, "      - { name: other, at: [-20, -8], heading: 0, goal: [20, -8], speed: 1.4 }\n",
      "    archetypes:\n"
      "      car: { plant: kinematic, vehicle: { preset: humvee }, controllers: [none] }\n"
      "    start:\n"
      "      - { archetype: car, controller: none, at: [-2.4, -8], heading: 90 }\n");
  LoadResult r = load_world_doc(doc.c_str());
  ASSERT_TRUE(r.ok) << r.error;
  cvc::app app;
  std::vector<std::string> warnings;
  std::unique_ptr<SceneWorld> w = SceneWorld::from_scene(app, r.scene, "", "physics", &warnings);
  ASSERT_TRUE(w);
  holon h(holon_role::server, one_world_holon());
  std::string why;
  ASSERT_TRUE(h.attach_world(w.get(), &why)) << why;
  cvc::physics::body_state stand;
  stand.position = {0.0, 0.0, 0.05};
  h.add_participant("stander", false, stand);
  double closest = 1e9;
  bool touched = false, car_placed = false;
  entity_info car0;
  for (int i = 0; i < 60 * 45; ++i) {
    h.advance(1.0 / 60.0);
    for (const entity_info &e : w->vehicles()->entities()) {
      touched = touched || e.person_contact;
      if (e.placed && !car_placed) {
        car0 = e;
        car_placed = true;
      }
    }
    if (h.has_body(world_person_pid(1))) {
      const cvc::physics::body_state s = h.state(world_person_pid(1));
      const cvc::physics::body_state p = h.state("stander");
      closest =
          std::min(closest, std::hypot(s.position.x - p.position.x, s.position.y - p.position.y));
    }
  }
  const cvc::physics::body_state a = h.state(world_person_pid(1));
  const cvc::physics::body_state b = h.state(world_person_pid(2));
  const cvc::physics::body_state p = h.state("stander");
  const entity_info car = w->vehicles()->entities().front();
  std::printf("  past a participant: closest %.2f m, it moved %.2f m; past a car: the person "
              "ends at (%.2f, %.2f), the car at (%.2f, %.2f)\n",
              closest, std::hypot(p.position.x, p.position.y), b.position.x, b.position.y, car.x,
              car.y);
  EXPECT_LT(std::hypot(a.position.x - 20.0, a.position.y), 1.5) << "it got past";
  EXPECT_GT(closest, 0.5) << "with room";
  EXPECT_LT(std::hypot(p.position.x, p.position.y), 0.1) << "and never pushed them";
  EXPECT_LT(std::hypot(b.position.x - 20.0, b.position.y + 8.0), 1.5) << "it got round the car";
  ASSERT_TRUE(car_placed);
  EXPECT_FALSE(touched) << "no one walked into the car";
  EXPECT_LT(std::hypot(car.x - car0.x, car.y - car0.y), 0.1) << "and never pushed it";
}

// OW7j (b): a world trace's replay that seeks. It keeps a keyframe every 10 navigator ticks as it
// plays. A seek back with nothing spawned or despawned since the keyframe puts the world back in
// place; one across a spawn loads the document again and makes the same bodies before putting the
// keyframe back. From either, the world steps on as the run did: the hashes the trace holds match
// again, through to the end, and the world at a check's tick has that check's hash. A world that
// is not anchored can't be kept, and vehicles saved with other entities are not put back.
TEST(AriadneWorldTrace, ASeekBackTakesUpAKeyframeAndPlaysOnAsTheRunDid) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  std::string doc = std::string("requires: [scene.physics]\n"
                                "world:\n"
                                "  vehicles:\n"
                                "    archetypes:\n"
                                "      humvee: { plant: kinematic, vehicle: humvee, "
                                "controllers: [nav@1, none] }\n"
                                "    start:\n"
                                "      - { archetype: humvee, at: [-30, -20], heading: 0 }\n") +
                    kGymSquare;
  doc.replace(doc.find("  physics: {}"), 0, "  clock: { paused: true }\n");
  const fs::path path = write_doc("world_seek", doc);
  const auto tick = [](AppRuntime &art, int n = 1) {
    for (int i = 0; i < n; ++i) {
      art.step_world(cvc::kSimTickQuanta);
      art.drain();
    }
  };
  cvc::input_trace_recorder::options quiet;
  quiet.watch.clear();
  quiet.ignore.clear();

  // The run: a kinematic and a Jolt Humvee spawned at the start, a third spawned at nav tick 30 and
  // the first of them despawned at nav tick 50; a check every 5 nav ticks.
  cvc::input_trace trace;
  std::uint64_t spawned_at = 0, despawned_at = 0;
  {
    cvc::app app;
    AppRuntime art(app, "");
    art.load(path.string());
    ASSERT_NE(art.scene_world(), nullptr);
    EXPECT_THROW(art.scene_world()->save_state(), std::runtime_error) << "not anchored yet";
    art.drain();
    WorldVehicles *v = art.scene_world()->vehicles();
    ASSERT_NE(v, nullptr);
    cvc::input_trace_recorder rec(app, app.world_clock(), quiet);
    const cvc::input_trace_header h = world_trace_header(art);
    rec.start(h);
    const auto check = [&] { rec.check(world_state_hash(*art.scene_world())); };
    entity_spec s;
    s.archetype = "humvee";
    s.controller = "nav@1";
    s.plant = "kinematic";
    s.placed = true;
    s.x = -30.0;
    s.y = 10.0;
    s.yaw = 0.0;
    std::string why;
    const std::uint64_t a = trace_spawn(*v, &rec, s, &why);
    ASSERT_NE(a, 0u) << why;
    s.plant = "jolt";
    s.y = 30.0;
    const std::uint64_t j = trace_spawn(*v, &rec, s, &why);
    ASSERT_NE(j, 0u) << why;
    EXPECT_TRUE(trace_set_goal(*v, &rec, h.agents[0].id, 30.0, -20.0));
    EXPECT_TRUE(trace_set_goal(*v, &rec, a, 30.0, 10.0));
    entity_intent ahead;
    ahead.command = entity_intent::mode::replace;
    ahead.accel = 2.0;
    EXPECT_TRUE(trace_set_intent(*v, &rec, j, ahead));
    for (int i = 0; i < 6; ++i) {
      tick(art, 5);
      check();
    }
    spawned_at = app.world_clock().tick();
    s.plant = "kinematic";
    s.x = 20.0;
    s.y = -10.0;
    s.yaw = 3.14159;
    const std::uint64_t late = trace_spawn(*v, &rec, s, &why);
    ASSERT_NE(late, 0u) << why;
    EXPECT_TRUE(trace_set_goal(*v, &rec, late, -30.0, -10.0));
    for (int i = 0; i < 4; ++i) {
      tick(art, 5);
      check();
    }
    despawned_at = app.world_clock().tick();
    EXPECT_TRUE(trace_despawn(*v, &rec, a));
    EXPECT_TRUE(trace_clear_intent(*v, &rec, j));
    for (int i = 0; i < 6; ++i) {
      tick(art, 5);
      check();
    }
    rec.finish(world_state_hash(*art.scene_world()));
    trace = rec.trace();
  }
  ASSERT_TRUE(trace.end.present);
  // The hash the trace holds for a tick, "" none.
  const auto held = [&](std::uint64_t at) {
    for (const cvc::input_trace_record &r : trace.records)
      if (r.type == cvc::input_trace_record::kind::check && r.tick == at)
        return r.hash;
    return std::string();
  };
  const std::uint64_t nav = cvc::kSimTickQuanta;

  cvc::app app;
  world_replay play(app, trace, {}, 10 * nav);
  EXPECT_EQ(play.tick(), play.start_tick());
  EXPECT_EQ(play.loads(), 1u);
  play.run();
  world_replay_result r = play.result();
  EXPECT_TRUE(r.matched) << describe(r);
  EXPECT_EQ(r.hash, trace.end.hash);
  EXPECT_EQ(play.quanta_played(), trace.end.tick);
  EXPECT_GE(play.keyframes(), 9u) << "one each 10 nav ticks, the start's among them";

  // Back past the despawn, after it: taken up in place, then played on to the end.
  const std::uint64_t after = despawned_at + 10 * nav; // a check's tick, after a keyframe's
  ASSERT_FALSE(held(after).empty());
  std::uint64_t before = play.quanta_played();
  play.seek(after);
  EXPECT_EQ(play.tick(), after);
  EXPECT_EQ(play.restored_in_place(), 1u);
  EXPECT_EQ(play.loads(), 1u);
  EXPECT_LT(play.quanta_played() - before, 10 * nav) << "from a keyframe, not from the start";
  EXPECT_EQ(world_state_hash(play.world()), held(after));
  play.run();
  r = play.result();
  EXPECT_TRUE(r.matched) << "on from a keyframe in place: " << describe(r);
  EXPECT_EQ(r.hash, trace.end.hash);

  // Back across the spawn and the despawn: the document again, the events before the keyframe, and
  // the keyframe put back on it.
  const std::uint64_t mid = spawned_at - 5 * nav; // a check's tick, before the spawn
  ASSERT_FALSE(held(mid).empty());
  before = play.quanta_played();
  play.seek(mid);
  EXPECT_EQ(play.tick(), mid);
  EXPECT_EQ(play.loads(), 2u) << "loaded again: the entities differ from the keyframe's on";
  EXPECT_EQ(play.restored_in_place(), 1u);
  EXPECT_LT(play.quanta_played() - before, 10 * nav);
  EXPECT_EQ(world_state_hash(play.world()), held(mid));
  play.run();
  r = play.result();
  EXPECT_TRUE(r.matched) << "on from a keyframe on the document loaded again: " << describe(r);
  EXPECT_EQ(r.hash, trace.end.hash);

  // To the start and forward again by seeks.
  play.seek(0);
  EXPECT_EQ(play.tick(), play.start_tick());
  play.seek(spawned_at + 5 * nav);
  EXPECT_EQ(world_state_hash(play.world()), held(spawned_at + 5 * nav));
  play.run();
  EXPECT_TRUE(play.result().matched) << describe(play.result());

  // Vehicles saved with other entities are not put back: the end's (two Humvees and the late
  // one) on the document as it loads (one).
  const WorldVehicles::saved_state at_end = play.world().vehicles()->save_state();
  EXPECT_EQ(at_end.size(), 3u);
  cvc::app other;
  AppRuntime fresh(other, "");
  fresh.load(path.string());
  fresh.drain();
  ASSERT_NE(fresh.scene_world(), nullptr);
  EXPECT_THROW(fresh.scene_world()->vehicles()->restore_state(at_end), std::runtime_error);
}

// OW7j (c): what a run log reads per entity per tick beyond its pose and drive: a leg of
// nav_stats on its navigator, as live's arms arm one on each arm's world.
TEST(AriadneWorldVehicles, AnEntityKeepsALegOfNavStatsOnItsNavigator) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  std::string doc = std::string("requires: [scene.physics]\n") + kGymVehicles + kGymSquare;
  const std::string allowed = "controllers: [nav@1, none]";
  ASSERT_NE(doc.find(allowed), std::string::npos);
  doc.replace(doc.find(allowed), allowed.size(), "controllers: [nav@1, none, pose]");
  // On a paused clock: the world runs the steps asked for and none on real time.
  doc.insert(doc.find("scene:\n") + 7, "  clock: { paused: true }\n");
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("entity_nav_stats", doc).string());
  art.drain();
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  ASSERT_NE(v, nullptr);
  const auto tick = [&] {
    art.step_world(cvc::kSimTickQuanta);
    art.drain();
  };
  const auto of = [&](std::uint64_t id) {
    for (const entity_info &e : v->entities())
      if (e.id == id)
        return e;
    return entity_info{};
  };
  const auto spawn = [&](const std::string &plant, const std::string &controller, double x,
                         double y, std::uint32_t group) {
    entity_spec s;
    s.archetype = "humvee";
    s.plant = plant;
    s.controller = controller;
    s.placed = true;
    s.x = x;
    s.y = y;
    s.yaw = 1.5707963267948966; // facing +y
    s.collision_group = group;
    std::string why;
    const std::uint64_t id = v->spawn(s, &why);
    EXPECT_NE(id, 0u) << why;
    return id;
  };
  // Two arms (a navigator each, by their collision groups), two entities sharing a navigator,
  // and a posed one, on no navigator.
  const std::uint64_t a = spawn("kinematic", "nav@1", -30.0, -40.0, 1);
  const std::uint64_t b = spawn("jolt", "nav@1", 0.0, -40.0, 2);
  const std::uint64_t c = spawn("kinematic", "nav@1", 30.0, -40.0, 3);
  const std::uint64_t d = spawn("kinematic", "nav@1", 40.0, -40.0, 3);
  const std::uint64_t posed = spawn("kinematic", "pose", -50.0, 40.0, 4);
  v->set_wander(false);
  for (const std::uint64_t id : {a, b, c, d}) {
    const entity_info e = of(id);
    ASSERT_TRUE(v->set_goal(id, e.x, 40.0));
  }
  for (int i = 0; i < 50 && !(of(a).placed && of(b).placed && of(c).placed && of(d).placed); ++i)
    tick();
  ASSERT_TRUE(of(a).placed && of(b).placed && of(c).placed && of(d).placed);

  cvc::nav::episode_nav_stats ep;
  std::string why;
  EXPECT_FALSE(v->nav_stats(a, ep)) << "not armed";
  EXPECT_FALSE(v->begin_nav_stats(999999, {}, {}, "", 0, "", &why));
  EXPECT_NE(why.find("no entity"), std::string::npos) << why;
  why.clear();
  EXPECT_FALSE(v->begin_nav_stats(posed, {}, {}, "", 0, "", &why));
  EXPECT_NE(why.find("no navigator"), std::string::npos) << why;

  ASSERT_TRUE(v->begin_nav_stats(a, {}, {}, "square", 7, "arm a", &why)) << why;
  ASSERT_TRUE(v->begin_nav_stats(b, {}, {}, "square", 7, "arm b", &why)) << why;
  ASSERT_TRUE(v->begin_nav_stats(c, {}, {}, "square", 7, "shared", &why)) << why;
  double walked = 0.0; // a's path, from its poses tick by tick
  entity_info last = of(a);
  for (int k = 0; k < 60; ++k) { // 3.5 s
    tick();
    const entity_info now = of(a);
    walked += std::hypot(now.x - last.x, now.y - last.y);
    last = now;
  }
  ASSERT_GT(walked, 5.0) << "a drove";

  // The navigator ticks on its own phase within a quantum, so 60 quanta hold 60 or 61 of its ticks.
  ASSERT_TRUE(v->nav_stats(a, ep));
  const long leg = ep.ticks;
  EXPECT_TRUE(leg == 60 || leg == 61) << leg;
  EXPECT_EQ(ep.n_vehicles, 1);
  EXPECT_EQ(ep.scene_id, "square");
  EXPECT_EQ(ep.seed, 7u);
  EXPECT_EQ(ep.checkpoint, "arm a");
  ASSERT_EQ(ep.per_vehicle.size(), 1u);
  EXPECT_NEAR(ep.per_vehicle[0].total_path_m, walked, 0.05 * walked + 0.5);
  EXPECT_GT(ep.per_vehicle[0].speed_max, 0.0);
  EXPECT_FALSE(ep.per_vehicle[0].arrived) << "80 m off, in 3.5 s";
  // The JSON a port reads (json.loads(...)["per_vehicle"][0]).
  const std::string json = ep.to_json();
  EXPECT_NE(json.find("\"per_vehicle\""), std::string::npos);
  EXPECT_NE(json.find("\"checkpoint\":\"arm a\""), std::string::npos) << json.substr(0, 200);

  ASSERT_TRUE(v->nav_stats(b, ep));
  EXPECT_EQ(ep.ticks, leg) << "armed with a";
  EXPECT_EQ(ep.checkpoint, "arm b") << "a navigator of its own";
  ASSERT_EQ(ep.per_vehicle.size(), 1u);
  EXPECT_GT(ep.per_vehicle[0].total_path_m, 1.0);

  // Two entities on one navigator: one leg, with each one's own record.
  cvc::nav::episode_nav_stats ec, ed;
  ASSERT_TRUE(v->nav_stats(c, ec));
  ASSERT_TRUE(v->nav_stats(d, ed)) << "armed with c: one navigator";
  EXPECT_EQ(ec.n_vehicles, 2);
  EXPECT_EQ(ed.checkpoint, "shared");
  ASSERT_EQ(ec.per_vehicle.size(), 1u);
  ASSERT_EQ(ed.per_vehicle.size(), 1u);
  EXPECT_NE(ec.per_vehicle[0].veh_index, ed.per_vehicle[0].veh_index);

  // A new leg on a's navigator leaves b's running.
  ASSERT_TRUE(v->begin_nav_stats(a, {}, {}, "square", 7, "arm a, leg 2", &why)) << why;
  for (int k = 0; k < 10; ++k)
    tick();
  ASSERT_TRUE(v->nav_stats(a, ep));
  const long leg2 = ep.ticks;
  EXPECT_TRUE(leg2 == 10 || leg2 == 11) << leg2;
  EXPECT_EQ(ep.checkpoint, "arm a, leg 2");
  ASSERT_TRUE(v->nav_stats(b, ep));
  EXPECT_EQ(ep.ticks, leg + leg2) << "b's leg ran on";

  // Armed, the vehicles can't be saved; a restart makes the navigators again and ends the legs.
  EXPECT_THROW(v->save_state(), std::logic_error);
  art.scene_world()->restart();
  art.drain();
  v = art.scene_world()->vehicles();
  ASSERT_NE(v, nullptr);
  for (int i = 0; i < 50 && !of(a).placed; ++i)
    tick();
  ASSERT_TRUE(of(a).placed) << "a host's entities outlive a restart";
  EXPECT_FALSE(v->nav_stats(a, ep)) << "the leg ended with its navigator";
  EXPECT_TRUE(v->save_state());
}

// A world trace keeps the navigators' nav scale (set_nav_scale), so a run at another frame than
// the default 0.05 replays at it: the header holds the scale the world starts at and a change on
// the way is a world.nav_scale event. A run at 1/300 that changes to 0.01 replays tick for tick,
// and seeks back across the change; the same trace with the scale taken out (as traces before it
// were) replays at 0.05 and diverges.
TEST(AriadneWorldTrace, ARunAtAnotherNavScaleReplaysAtIt) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  std::string doc = std::string("requires: [scene.physics]\n") + kGymVehicles + kGymSquare;
  doc.insert(doc.find("scene:\n") + 7, "  clock: { paused: true }\n");
  const fs::path path = write_doc("world_trace_nav_scale", doc);
  cvc::input_trace_recorder::options quiet;
  quiet.watch.clear();
  quiet.ignore.clear();

  cvc::input_trace trace;
  std::uint64_t changed_at = 0;
  {
    cvc::app app;
    AppRuntime art(app, "");
    art.load(path.string());
    art.drain();
    ASSERT_NE(art.scene_world(), nullptr);
    WorldVehicles *v = art.scene_world()->vehicles();
    ASSERT_NE(v, nullptr);
    const auto tick = [&](int n) {
      for (int i = 0; i < n; ++i) {
        art.step_world(cvc::kSimTickQuanta);
        art.drain();
      }
    };
    v->set_nav_scale(1.0 / 300.0); // before recording: the header's
    cvc::input_trace_recorder rec(app, app.world_clock(), quiet);
    const cvc::input_trace_header h = world_trace_header(art);
    EXPECT_NE(h.world.find("\"nav_scale\":"), std::string::npos) << h.world;
    rec.start(h);
    const auto check = [&] { rec.check(world_state_hash(*art.scene_world())); };
    trace_set_wander(*v, &rec, false);
    entity_spec s;
    s.archetype = "humvee";
    s.plant = "kinematic";
    s.controller = "nav@1";
    s.placed = true;
    s.x = 0.0;
    s.y = -50.0;
    s.yaw = 1.5707963267948966;
    std::string why;
    const std::uint64_t id = trace_spawn(*v, &rec, s, &why);
    ASSERT_NE(id, 0u) << why;
    tick(3);
    EXPECT_TRUE(trace_set_goal(*v, &rec, id, 0.0, 45.0));
    for (int i = 0; i < 8; ++i) {
      tick(5);
      check();
    }
    trace_set_nav_scale(*v, &rec, 1.0 / 300.0); // no change: nothing recorded
    EXPECT_THROW(trace_set_nav_scale(*v, &rec, 0.0), std::invalid_argument);
    changed_at = app.world_clock().tick();
    trace_set_nav_scale(*v, &rec, 0.01); // the navigators again, the vehicle back at its start
    EXPECT_DOUBLE_EQ(v->nav_scale(), 0.01);
    tick(3);
    EXPECT_TRUE(trace_set_goal(*v, &rec, id, 0.0, 45.0));
    for (int i = 0; i < 8; ++i) {
      tick(5);
      check();
    }
    rec.finish(world_state_hash(*art.scene_world()));
    trace = rec.trace();
  }
  std::size_t scales = 0;
  for (const cvc::input_trace_record &r : trace.records)
    if (r.type == cvc::input_trace_record::kind::event && r.name == "world.nav_scale") {
      ++scales;
      EXPECT_EQ(r.tick, changed_at);
    }
  EXPECT_EQ(scales, 1u) << "the change, and not the call that changed nothing or was refused";

  {
    cvc::app app;
    const world_replay_result r = replay_world_trace(app, cvc::input_trace::parse(trace.str()));
    EXPECT_TRUE(r.matched) << describe(r);
    EXPECT_GE(r.compared, 16u) << describe(r);
  }
  {
    cvc::app app;
    world_replay rp(app, trace, {}, 10 * cvc::kSimTickQuanta);
    EXPECT_DOUBLE_EQ(rp.world().vehicles()->nav_scale(), 1.0 / 300.0) << "the header's";
    rp.run();
    EXPECT_DOUBLE_EQ(rp.world().vehicles()->nav_scale(), 0.01) << "the event's";
    rp.seek(changed_at - 2 * cvc::kSimTickQuanta);
    EXPECT_DOUBLE_EQ(rp.world().vehicles()->nav_scale(), 1.0 / 300.0) << "back across it";
    rp.run();
    const world_replay_result r = rp.result();
    EXPECT_TRUE(r.matched) << describe(r);
    EXPECT_EQ(r.hash, trace.end.hash);
  }

  // Without the scale, as a trace from before it was recorded: the replay runs at 0.05.
  {
    cvc::input_trace bare = trace;
    const std::size_t at = bare.header.world.find(",\"nav_scale\":");
    ASSERT_NE(at, std::string::npos) << bare.header.world;
    bare.header.world.erase(at, bare.header.world.find_first_of(",}", at + 1) - at);
    bare.records.erase(std::remove_if(bare.records.begin(), bare.records.end(),
                                      [](const cvc::input_trace_record &r) {
                                        return r.name == "world.nav_scale";
                                      }),
                       bare.records.end());
    cvc::app app;
    const world_replay_result r = replay_world_trace(app, bare);
    EXPECT_FALSE(r.matched);
    EXPECT_TRUE(r.diverged) << describe(r);
  }
}

// The navigators plan in the world's nav scale (set_nav_scale; nav's normalized units per metre,
// 0.05 by default): the frame a nav@1 policy sees the world in, which must be the one it was
// trained in (GRL-SNAM's policy at 1/300; pycvc_gl.cars --nav-scale). A new scale makes the
// navigators again in it and every vehicle goes back to its start; in metres nothing changes: the
// navigator's reach, vehicle and settings (<prefix>.nav), and a car's drive to its goal.
TEST(AriadneWorldVehicles, TheNavigatorsPlanAtTheWorldsNavScale) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  std::string doc = std::string("requires: [scene.physics]\n") + kGymVehicles + kGymSquare;
  doc.insert(doc.find("scene:\n") + 7, "  clock: { paused: true }\n");
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("nav_scale", doc).string());
  art.drain();
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  ASSERT_NE(v, nullptr);
  v->set_wander(false);
  const auto tick = [&] {
    art.step_world(cvc::kSimTickQuanta);
    art.drain();
  };
  const auto of = [&](std::uint64_t id) {
    for (const entity_info &e : v->entities())
      if (e.id == id)
        return e;
    return entity_info{};
  };
  EXPECT_DOUBLE_EQ(v->nav_scale(), 0.05) << "libcvc's nav demos' frame by default";
  EXPECT_THROW(v->set_nav_scale(0.0), std::invalid_argument);
  EXPECT_THROW(v->set_nav_scale(-1.0), std::invalid_argument);
  EXPECT_THROW(v->set_nav_scale(std::numeric_limits<double>::quiet_NaN()), std::invalid_argument);
  EXPECT_DOUBLE_EQ(v->nav_scale(), 0.05) << "a refused scale changes nothing";

  entity_spec s;
  s.archetype = "humvee";
  s.plant = "kinematic";
  s.controller = "nav@1";
  s.placed = true;
  s.x = 0.0;
  s.y = -25.0;
  s.yaw = 1.5707963267948966; // facing +y, toward its goal
  std::string why;
  const std::uint64_t id = v->spawn(s, &why);
  ASSERT_NE(id, 0u) << why;
  // Drive it from its start to (0, 15), 40 m ahead: how long it took (s), its top speed (m/s).
  struct drive {
    double seconds = -1.0, top = 0.0, start_y = 0.0;
  };
  const auto drive_to_goal = [&] {
    drive out;
    for (int i = 0; i < 50 && !of(id).placed; ++i)
      tick();
    EXPECT_TRUE(of(id).placed);
    out.start_y = of(id).y;
    EXPECT_TRUE(v->set_goal(id, 0.0, 15.0));
    for (int k = 1; k <= 600; ++k) { // 35 s
      tick();
      const entity_info e = of(id);
      out.top = std::max(out.top, std::fabs(e.speed));
      if (e.reached) {
        out.seconds = k * cvc::kSimTick; // s: a tick() is one
        break;
      }
    }
    return out;
  };

  const drive at_05 = drive_to_goal();
  const navigator_params n05 = v->navigator();
  ASSERT_TRUE(n05.ready);
  EXPECT_DOUBLE_EQ(n05.scale, 0.05);
  const double reach05 = of(id).reach;

  // GRL-SNAM's policy's frame: the navigators are made again in it, at once.
  v->set_nav_scale(1.0 / 300.0);
  EXPECT_DOUBLE_EQ(v->nav_scale(), 1.0 / 300.0);
  const navigator_params n300 = v->navigator();
  ASSERT_TRUE(n300.ready);
  EXPECT_DOUBLE_EQ(n300.scale, 1.0 / 300.0);
  // The same navigator in metres: its reach, and its vehicle (normalized units over the scale).
  EXPECT_NEAR(n300.reach, n05.reach, 1e-4);
  EXPECT_NEAR(n300.vmax / n300.scale, n05.vmax / n05.scale, 1e-3);
  EXPECT_NEAR(n300.rr / n300.scale, n05.rr / n05.scale, 1e-4);
  EXPECT_NEAR(n300.L / n300.scale, n05.L / n05.scale, 1e-4);
  EXPECT_NEAR(n300.a_max / n300.scale, n05.a_max / n05.scale, 1e-3);
  EXPECT_NEAR(n300.vmax / n05.vmax, 1.0 / 15.0, 1e-5)
      << "in nav's own units the vehicle is 15 times smaller";
  // The navigator itself is in the frame: the settings it seeds under <prefix>.nav are in metres,
  // converted with its own config's scale (sim_world::pull), so they read as at 0.05.
  v->set_nav_keys(true, "probe");
  v->pull_nav_keys();
  EXPECT_NEAR(std::stod(val(app, "probe.nav.reach_tol")), n05.reach, 1e-3);
  EXPECT_NEAR(std::stod(val(app, "probe.nav.vehicle.vmax")), n05.vmax / n05.scale, 1e-2);
  EXPECT_NEAR(std::stod(val(app, "probe.nav.vehicle.wheelbase")), n05.L / n05.scale, 1e-3);
  v->set_nav_keys(false);

  const drive at_300 = drive_to_goal();
  EXPECT_NEAR(at_300.start_y, at_05.start_y, 0.5) << "it went back to its start";
  EXPECT_NEAR(of(id).reach, reach05, 1e-6);
  std::printf("  nav scale: 0.05 reached its goal 40 m off in %.2f s (top %.1f m/s); 1/300 in %.2f "
              "s (top %.1f m/s)\n",
              at_05.seconds, at_05.top, at_300.seconds, at_300.top);
  ASSERT_GT(at_05.seconds, 0.0) << "at 0.05 it got there";
  ASSERT_GT(at_300.seconds, 0.0) << "at 1/300 it got there too";
  const double vmax = n05.vmax / n05.scale + 0.5;
  EXPECT_LE(at_05.top, vmax);
  EXPECT_LE(at_300.top, vmax) << "no faster in metres: its envelope is the same";
  EXPECT_GT(at_300.top, 2.0) << "and it drove";
  // Made the same way, it would drive the same; a frame off by 15 would not (the drive's bicycle
  // integrates in nav's units, the plant places it in metres).
  EXPECT_NEAR(at_300.seconds, at_05.seconds, 0.5 * at_05.seconds);

  // A saved state is the navigators' in their frame: it restores only at that scale.
  const WorldVehicles::saved_state saved = v->save_state();
  ASSERT_TRUE(saved);
  v->set_nav_scale(0.05);
  try {
    v->restore_state(saved);
    ADD_FAILURE() << "restored at another scale";
  } catch (const std::runtime_error &ex) {
    EXPECT_NE(std::string(ex.what()).find("units per metre"), std::string::npos) << ex.what();
  }
}

// A vehicle far from its goal gets there and parks at any nav scale: the carrot FSM judges its
// progress in metres. At 1/300 a Humvee covers 0.08 normalized units a second, so the FSM's
// 0.15 units in 40 ticks (45 m there) took it for stalled about 110 ticks in; it followed a wall
// that was not there and circled its goal ~40 m out. set_goal tracks the vehicle
// (sim_world::retarget), the branch that test is in. A 40 m drive arrives before it trips.
TEST(AriadneWorldVehicles, AVehicleFarFromItsGoalParksThereAtAnyNavScale) {
  REQUIRE_YAML();
  if (!jolt())
    GTEST_SKIP() << "no Jolt in this build";
  std::string doc = std::string("requires: [scene.physics]\n") + kGymVehicles + kGymSquare;
  doc.insert(doc.find("scene:\n") + 7, "  clock: { paused: true }\n");
  cvc::app app;
  AppRuntime art(app, "");
  art.load(write_doc("nav_scale_far", doc).string());
  art.drain();
  ASSERT_NE(art.scene_world(), nullptr);
  WorldVehicles *v = art.scene_world()->vehicles();
  ASSERT_NE(v, nullptr);
  v->set_wander(false);
  const auto tick = [&] {
    art.step_world(cvc::kSimTickQuanta);
    art.drain();
  };
  const auto of = [&](std::uint64_t id) {
    for (const entity_info &e : v->entities())
      if (e.id == id)
        return e;
    return entity_info{};
  };
  entity_spec s;
  s.archetype = "humvee";
  s.plant = "kinematic";
  s.controller = "nav@1";
  s.placed = true;
  s.x = 0.0;
  s.y = -50.0;
  s.yaw = 1.5707963267948966; // facing +y, toward its goal
  std::string why;
  const std::uint64_t id = v->spawn(s, &why);
  ASSERT_NE(id, 0u) << why;
  const double gx = 0.0, gy = 45.0; // 95 m ahead
  std::vector<double> seconds;
  for (const double scale : {0.05, 0.01, 1.0 / 300.0}) {
    v->set_nav_scale(scale); // a new scale sends it back to its start
    for (int i = 0; i < 50 && !of(id).placed; ++i)
      tick();
    ASSERT_TRUE(of(id).placed);
    ASSERT_TRUE(v->set_goal(id, gx, gy));
    double closest = 1e9, t = -1.0;
    for (int k = 1; k <= 900; ++k) { // 52 s
      tick();
      const entity_info e = of(id);
      closest = std::min(closest, std::hypot(e.x - gx, e.y - gy));
      if (e.reached && t < 0.0)
        t = k * cvc::kSimTick;
    }
    const entity_info e = of(id);
    const double off = std::hypot(e.x - gx, e.y - gy);
    std::printf("  nav scale %.5f: 95 m in %.2f s, closest %.1f m, parked %.1f m off at %.2f m/s\n",
                scale, t, closest, off, e.speed);
    EXPECT_GT(t, 0.0) << "at nav scale " << scale << " it got there (closest " << closest << " m)";
    EXPECT_LT(off, 5.0) << "at nav scale " << scale << " it parked at its goal";
    EXPECT_LT(std::fabs(e.speed), 0.5) << "at nav scale " << scale;
    seconds.push_back(t);
  }
  // The same drive in metres, whatever frame it plans in.
  EXPECT_NEAR(seconds[2], seconds[0], 0.5 * seconds[0]);
}
