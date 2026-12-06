// Walking without a relay (ARIADNE_WORLDS.md section 18.11, OW7f), offscreen through AriRuntime:
//
//   1. a document whose world: has avatars: gets a user at its first frames, a participant of the
//      world's local holon (the frame's thread here: a fixed clock), served through a room on the
//      host's app; nothing else (no avatars:) gets none unless asked (local_walk::always), and
//      local_walk::never takes the user away;
//   2. W held walks them, about as fast as the rules' walk speed, the room tree has their pose at
//      the holon's tick, room_view draws their marker there, and the camera's orbit centre follows;
//   3. in a lake (a water node over a hollow), the user spawned out of their depth swims, and W
//      swims them across, slower than they walk.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <algorithm> // DIAG
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/bind.h> // DIAG
#include <cvc/ariadne/avatar_sim.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/holon_sync.h> // read_pose
#include <cvc/ariadne/world_worker.h>
#include <cvc/core/app.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#include <cvc/gl/ariadne/local_user.h>
#include <cvc/gl/ariadne/room_view.h>
#include <cvc/physics/backend.h>
#include <filesystem>
#include <fstream>
#include <string>

namespace gla = cvc::gl::ariadne;
namespace ari = cvc::ariadne;

static int fails = 0;
static void chk(bool ok, const std::string &what) {
  std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok)
    ++fails;
}

// Seconds on the wall since `t0`, for the sections' times (a slow renderer shows where).
using wall_clock = std::chrono::steady_clock;
static double secs_since(wall_clock::time_point t0) {
  return std::chrono::duration<double>(wall_clock::now() - t0).count();
}

static std::string write_doc(const std::string &name, const std::string &text) {
  const std::filesystem::path p = std::filesystem::temp_directory_path() / name;
  std::ofstream(p, std::ios::binary) << text;
  return p.string();
}

static const char *kAvatars = R"(world:
  avatars:
    archetypes:
      person: { body: { mass: 70, width: 0.5, height: 1.7, density: 985 },
                controllers: [walker@2] }
)";

static const char *kFlat = R"(scene:
  physics: {}
  nodes:
    - node: ground
      source: { box: { size: [80, 80, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";

static const char *kLakeSpawn = R"(  spawns:
    points:
      - { at: [0, 0], heading: 0, archetype: avatar }
)";

static const char *kLake = R"(scene:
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
      wind_speed: 0
      wave_amp: 0
      body: {}
)";

struct host {
  cvc::app app;
  cvc::gl::SceneGraph sg{app, "walk"};
  cvc::gl::SceneRenderer view{sg, 160, 120, /*offscreen=*/true, "walk"};
  cvc::gl::CameraController cam{view};
  cvc::gl::ImGuiOverlay ui{view};
  gla::AriRuntime rt{view, cam, ui};
  host() { rt.set_fixed_clock(true); } // the frame's thread, 1/30 s a frame
  void frames(int n) {
    for (int i = 0; i < n; ++i)
      rt.step(1.0 / 30.0);
  }
  // DIAG: n frames, timing frame() and render() apart.
  void split(int n, const char *what) {
    double f = 0.0, r = 0.0, worst = 0.0;
    for (int i = 0; i < n; ++i) {
      auto t = std::chrono::steady_clock::now();
      rt.frame(1.0 / 30.0);
      const double a = std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
      t = std::chrono::steady_clock::now();
      rt.render();
      const double b = std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
      f += a;
      r += b;
      worst = std::max(worst, a + b);
    }
    std::printf("  DIAG %s: %d frames, frame() %.2f s, render() %.2f s, worst %.2f s\n", what, n,
                f, r, worst);
  }
  void stats() {
    const char *names[] = {"physics_follow", "coast",    "cascades",     "foam",
                           "swash",          "thresholds", "uniforms",   "spray",
                           "wake_place",     "wake_sources", "wake_finish", "wake_upload",
                           "wake_step"};
    std::printf("  DIAG water.stats (ms):");
    for (const char *n : names)
      std::printf(" %s %.1f", n,
                  ari::read_or<double>(app,
                                       ari::resolve_bind(rt.prefix(),
                                                         std::string("water.stats.") + n + "_ms"),
                                       -1.0));
    std::printf("\n");
  }
};

// The user's feet, as the holon has them.
static cvc::physics::body_state feet_of(const gla::local_user &u) {
  ari::world_worker &w = const_cast<ari::world_worker &>(u.worker());
  return w.local_holon().state(u.pid());
}

static void test_walks(const std::string &doc) {
  std::printf("== a world with avatars: gets a user, who walks ==\n");
  host h;
  h.rt.load(doc);
  h.frames(3); // the world realized, its holon made, the user joined
  const gla::local_user *u = h.rt.local_walker();
  chk(u != nullptr, "the document's world has a user");
  if (!u)
    return;
  ari::world_worker &w = const_cast<ari::world_worker &>(u->worker());
  chk(!w.threaded(), "in the holon on the frame's thread (a fixed clock)");
  h.frames(10); // spawned and settled on the ground
  chk(w.local_holon().has_participant(u->pid()), "a participant of the world's holon");
  const cvc::physics::body_state start = feet_of(*u);
  double shown[3] = {0, 0, 0};
  chk(const_cast<gla::local_user *>(u)->view().self_position(shown), "room_view draws the user");
  chk(h.sg.getGraphics(gla::room_view::avatar_node_id(u->pid())) != nullptr,
      "their marker is in the scene");
  chk(std::fabs(start.position.z) < 0.2, "standing on the ground");

  // W, held for two seconds: the camera's held keys are what the walk reads (in Orbit).
  h.cam.keyDown("w");
  const std::uint64_t t0 = w.local_holon().tick();
  h.frames(60);
  const std::uint64_t t1 = w.local_holon().tick();
  h.cam.keyUp("w");
  const cvc::physics::body_state now = feet_of(*u);
  const double walked =
      std::hypot(now.position.x - start.position.x, now.position.y - start.position.y);
  const double secs = static_cast<double>(t1 - t0) * w.local_holon().clock().fixed_dt();
  const double speed = w.local_holon().controller().param("walk_speed", 2.0);
  std::printf("  walked %.2f m in %.2f s (walk speed %.2f m/s)\n", walked, secs, speed);
  chk(secs > 1.5 && walked > 0.6 * speed * secs && walked < 1.2 * speed * secs,
      "W walks them at about the walk speed");
  chk(u->intent().move.x != 0.0 || u->intent().move.y != 0.0, "the intent written was a walk");
  cvc::physics::body_state tree;
  std::uint64_t tree_tick = 0;
  chk(ari::read_pose(h.app, gla::local_user::kRoom, u->pid(), tree, tree_tick) &&
          std::fabs(tree.position.x - now.position.x) < 1e-6 && tree_tick == t1,
      "the room tree has their pose at the holon's tick");
  chk(const_cast<gla::local_user *>(u)->view().self_position(shown) &&
          std::hypot(shown[0] - now.position.x, shown[1] - now.position.y) < 0.5,
      "the marker is drawn where they are");
  double eye[3], focal[3], up[3];
  h.cam.getPose(eye, focal, up);
  chk(std::hypot(focal[0] - now.position.x, focal[1] - now.position.y) < 1.0,
      "the camera follows them");
  // And standing again: the walk stops.
  h.frames(15);
  const cvc::physics::body_state stopped = feet_of(*u);
  h.frames(15);
  const cvc::physics::body_state later = feet_of(*u);
  chk(std::hypot(later.position.x - stopped.position.x, later.position.y - stopped.position.y) <
          0.05,
      "W up: they stand");

  h.rt.set_local_walk(gla::AriRuntime::local_walk::never);
  h.frames(2);
  chk(h.rt.local_walker() == nullptr, "local_walk::never: no user");
  chk(h.sg.getGraphics(gla::room_view::avatar_node_id("you")) == nullptr, "and no marker");
}
static void test_bare(const std::string &bare) {
  std::printf("== a world with no avatars: has none, unless asked ==\n");
  host b;
  b.rt.load(bare);
  b.frames(4);
  chk(b.rt.local_walker() == nullptr, "no avatars: no user");
  b.rt.set_local_walk(gla::AriRuntime::local_walk::always);
  b.frames(2);
  chk(b.rt.local_walker() != nullptr, "local_walk::always: a user under the default rules");
}

static void test_swims(const std::string &doc) {
  std::printf("== in the lake, out of their depth, they swim ==\n");
  wall_clock::time_point t = wall_clock::now();
  host h;
  h.rt.load(doc);
  std::printf("  (loaded: %.2f s)\n", secs_since(t));
  ari::write<double>(h.app, ari::resolve_bind(h.rt.prefix(), "water.profile"), 2.0); // DIAG
  for (int i = 1; i <= 3; ++i) { // the first frames realize the scene, its water and its user
    t = wall_clock::now();
    h.split(1, "first"); // DIAG (was h.frames(1))
    std::printf("  (frame %d: %.2f s)\n", i, secs_since(t));
  }
  h.split(5, "next five"); // DIAG
  h.stats();               // DIAG
  const gla::local_user *u = h.rt.local_walker();
  chk(u != nullptr, "the lake's world has a user");
  if (!u)
    return;
  ari::world_worker &w = const_cast<ari::world_worker &>(u->worker());
  t = wall_clock::now();
  h.split(25, "settling"); // DIAG (was h.frames(30), five of them above)
  std::printf("  (30 frames: %.2f s)\n", secs_since(t));
  h.stats(); // DIAG
  ari::avatar_motion m = ari::avatar_motion::walking;
  chk(w.local_holon().motion(u->pid(), m) && m == ari::avatar_motion::swimming,
      "spawned in the hollow under the water: swimming");
  // W swims them across, slower than they walk (walker@2's swim_speed).
  const cvc::physics::body_state start = feet_of(*u);
  h.cam.keyDown("w");
  const std::uint64_t t0 = w.local_holon().tick();
  t = wall_clock::now();
  h.frames(60);
  std::printf("  (60 frames: %.2f s)\n", secs_since(t));
  const std::uint64_t t1 = w.local_holon().tick();
  h.cam.keyUp("w");
  const cvc::physics::body_state now = feet_of(*u);
  const double swum =
      std::hypot(now.position.x - start.position.x, now.position.y - start.position.y);
  const double secs = static_cast<double>(t1 - t0) * w.local_holon().clock().fixed_dt();
  const double walk = w.local_holon().controller().param("walk_speed", 2.0);
  std::printf("  swam %.2f m in %.2f s (walking %.2f m/s)\n", swum, secs, walk);
  chk(swum > 0.2 * secs && swum < 0.9 * walk * secs, "W swims them across, slower than a walk");
  chk(w.local_holon().motion(u->pid(), m) && m == ari::avatar_motion::swimming,
      "still swimming out there");
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0); // each line out before a timeout's kill
  if (!gla::AriRuntime::have_yaml()) {
    std::printf("cvcgl_local_user: SKIP (libcvc built without yaml-cpp)\n");
    return 0;
  }
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt)) {
    std::printf("cvcgl_local_user: SKIP (no Jolt: no world in a holon)\n");
    return 0;
  }
  const std::string meta = "meta: { name: walk, min_libcvc: \"0.0.0\" }\n";
  wall_clock::time_point t = wall_clock::now();
  test_walks(write_doc("cvcgl_local_user_flat.ari", meta + kAvatars + kFlat));
  std::printf("  (section: %.2f s)\n", secs_since(t));
  t = wall_clock::now();
  test_bare(write_doc("cvcgl_local_user_bare.ari", meta + kFlat));
  std::printf("  (section: %.2f s)\n", secs_since(t));
  t = wall_clock::now();
  test_swims(write_doc("cvcgl_local_user_lake.ari", meta + kAvatars + kLakeSpawn + kLake));
  std::printf("  (section: %.2f s)\n", secs_since(t));
  std::printf("%s (%d failure%s)\n", fails ? "FAILED" : "PASSED", fails, fails == 1 ? "" : "s");
  return fails ? 1 : 0;
}
