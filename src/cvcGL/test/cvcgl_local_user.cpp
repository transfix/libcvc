// Walking without a relay (ARIADNE_WORLDS.md section 18.11, OW7f), offscreen through AriRuntime:
//
//   1. a document whose world: has avatars: gets a user at its first frames, a participant of the
//      world's local holon (the frame's thread here: a fixed clock), served through a room on the
//      host's app; nothing else (no avatars:) gets none unless asked (local_walk::always), and
//      local_walk::never takes the user away;
//   2. W held walks them, about as fast as the rules' walk speed, the room tree has their pose at
//      the holon's tick, room_view draws their marker there, and the camera's orbit centre follows;
//   3. in a lake (a water node over a hollow), the user spawned out of their depth swims, and W
//      swims them across, slower than they walk;
//   4. in a world of humanoids (humanoid@1, ARIADNE_WORLDS.md section 18.12) the user is a G1 in
//      the local holon, drawn as one, and W walks it (with MuJoCo and the Menagerie: the host's
//      setting, CVC_MUJOCO_MENAGERIE, or beside the program; skipped without).
#include "../../cvc/tests/temp_path.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/avatar_sim.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/holon_sync.h> // read_pose
#include <cvc/ariadne/world_worker.h>
#include <cvc/core/app.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/GraphicsNode.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#include <cvc/gl/ariadne/local_user.h>
#include <cvc/gl/ariadne/room_view.h>
#include <cvc/physics/backend.h>
#include <cvc/physics/g1_walker.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <vtkMatrix4x4.h>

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
  const std::filesystem::path p = cvc_test::process_temp_path(name);
  std::ofstream(p, std::ios::binary) << text;
  return p.string();
}

static const char *kAvatars = R"(world:
  avatars:
    archetypes:
      person: { body: { mass: 70, width: 0.5, height: 1.7, density: 985 },
                controllers: [walker@2] }
)";

static const char *kG1 = R"(world:
  avatars:
    archetypes:
      g1: { body: { mass: 35, width: 0.45, height: 1.32, density: 985 },
            controllers: [humanoid@1] }
  controllers:
    humanoid@1: { params: { max_vx: 1.0, walk_speed: 0.8 } }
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

  // Left Shift held with W: the run key asks the controller's run_speed, not its walk_speed.
  h.cam.keyDown("Shift_L");
  h.cam.keyDown("w");
  h.frames(3);
  const double asked = std::hypot(u->intent().move.x, u->intent().move.y);
  const double run_speed = ari::controller_run_speed(w.local_holon().controller());
  std::printf("  run held: asks %.2f m/s (run speed %.2f m/s)\n", asked, run_speed);
  chk(std::fabs(asked - run_speed) < 1e-9 && run_speed > speed, "Left Shift with W runs");
  h.cam.keyUp("w");
  h.cam.keyUp("Shift_L");
  h.frames(3);
  chk(std::hypot(u->intent().move.x, u->intent().move.y) == 0.0, "both up: no move asked");

  h.rt.set_local_walk(gla::AriRuntime::local_walk::never);
  h.frames(2);
  chk(h.rt.local_walker() == nullptr, "local_walk::never: no user");
  chk(h.sg.getGraphics(gla::room_view::avatar_node_id("you")) == nullptr, "and no marker");

  // Back from a relay (ARIADNE_WORLDS.md section 18.11): the user made again stands where the
  // relay had them, not where they left the local holon.
  cvc::physics::body_state there;
  there.position = {12.0, -7.0, 0.0};
  h.rt.set_local_walk_start(there);
  h.rt.set_local_walk(gla::AriRuntime::local_walk::document);
  h.frames(10);
  const gla::local_user *back = h.rt.local_walker();
  chk(back != nullptr, "walking again: a user");
  if (back) {
    const cvc::physics::body_state at = feet_of(*back);
    std::printf("  made again at (%.2f, %.2f), where the relay had them (12, -7)\n", at.position.x,
                at.position.y);
    chk(std::hypot(at.position.x - 12.0, at.position.y + 7.0) < 0.2,
        "set_local_walk_start: they stand where they were put");
  }

  // Back from another document's room: its poses mean nothing here, so the user made again stands
  // at one of the document's spawns (this one has none: the ring round the origin), not where
  // they left the local holon.
  h.rt.set_local_walk(gla::AriRuntime::local_walk::never);
  h.frames(2);
  h.rt.set_local_walk_respawn();
  h.rt.set_local_walk(gla::AriRuntime::local_walk::document);
  h.frames(10);
  const gla::local_user *spawned = h.rt.local_walker();
  chk(spawned != nullptr, "walking again after another document's room: a user");
  if (spawned) {
    const cvc::physics::body_state at = feet_of(*spawned);
    std::printf("  made again at (%.2f, %.2f), a spawn, not where they left (12, -7)\n",
                at.position.x, at.position.y);
    chk(std::hypot(at.position.x - 12.0, at.position.y + 7.0) > 2.0 &&
            std::hypot(at.position.x, at.position.y) < 6.0,
        "set_local_walk_respawn: they stand at a spawn");
  }
  // And once: made again with neither, they stand where they left.
  h.cam.keyDown("w");
  h.frames(20);
  h.cam.keyUp("w");
  h.frames(15);
  const gla::local_user *last = h.rt.local_walker();
  const cvc::physics::body_state left = last ? feet_of(*last) : cvc::physics::body_state{};
  h.rt.set_local_walk(gla::AriRuntime::local_walk::never);
  h.frames(2);
  h.rt.set_local_walk(gla::AriRuntime::local_walk::document);
  h.frames(10);
  if (const gla::local_user *again = h.rt.local_walker(); again && last) {
    const cvc::physics::body_state at = feet_of(*again);
    chk(std::hypot(at.position.x - left.position.x, at.position.y - left.position.y) < 0.3,
        "set_local_walk_respawn is once: the next user stands where this one left");
  } else {
    chk(false, "walking again: a user");
  }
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
  for (int i = 1; i <= 3; ++i) { // the first frames realize the scene, its water and its user
    t = wall_clock::now();
    h.frames(1);
    std::printf("  (frame %d: %.2f s)\n", i, secs_since(t));
  }
  const gla::local_user *u = h.rt.local_walker();
  chk(u != nullptr, "the lake's world has a user");
  if (!u)
    return;
  ari::world_worker &w = const_cast<ari::world_worker &>(u->worker());
  t = wall_clock::now();
  h.frames(30);
  std::printf("  (30 frames: %.2f s)\n", secs_since(t));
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

static void test_g1(const std::string &doc) {
  std::printf("== a world of humanoids: the user is a G1, drawn as one ==\n");
  const std::string menagerie = ari::find_mujoco_menagerie();
  if (!cvc::physics::g1_walker::available() || menagerie.empty()) {
    std::printf("  SKIP (no MuJoCo in this build, or no Menagerie: set CVC_MUJOCO_MENAGERIE)\n");
    return;
  }
  host h;
  h.app.properties(ari::kMujocoMenagerieProperty, menagerie); // the host's own setting
  h.rt.load(doc);
  h.frames(3);
  const gla::local_user *u = h.rt.local_walker();
  chk(u != nullptr, "the humanoids' world has a user");
  if (!u)
    return;
  ari::world_worker &w = const_cast<ari::world_worker &>(u->worker());
  h.frames(10);
  chk(w.local_holon().walker(u->pid()) != nullptr, "a G1 in the world's local holon");
  gla::room_view &view = const_cast<gla::local_user *>(u)->view();
  chk(view.avatar_skeleton(u->pid()) == "g1", "room_view draws the user as a G1");
  chk(h.sg.getGraphics(gla::room_view::bone_node_id(u->pid(), 0)) != nullptr &&
          !h.sg.getGraphics(gla::room_view::avatar_node_id(u->pid()))->isVisible(),
      "its boxes in the scene, the marker's box hidden");
  const cvc::physics::body_state start = feet_of(*u);
  h.cam.keyDown("w");
  h.frames(60);
  h.cam.keyUp("w");
  const cvc::physics::body_state now = feet_of(*u);
  const double walked =
      std::hypot(now.position.x - start.position.x, now.position.y - start.position.y);
  std::printf("  the G1 walked %.2f m in 2 s (walk speed 0.8 m/s)\n", walked);
  chk(walked > 0.6, "W walks the G1");
  // The pelvis's block (the first of the seven after the 23 links) over where it stands.
  const std::shared_ptr<cvc::gl::GraphicsNode> pelvis =
      h.sg.getGraphics(gla::room_view::bone_node_id(u->pid(), 23));
  const vtkMatrix4x4 *m = pelvis ? pelvis->getTransform() : nullptr;
  chk(m &&
          std::hypot(m->GetElement(0, 3) - now.position.x, m->GetElement(1, 3) - now.position.y) <
              0.3 &&
          m->GetElement(2, 3) > now.position.z + 0.5,
      "its pelvis drawn over where it stands");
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
  t = wall_clock::now();
  test_g1(write_doc("cvcgl_local_user_g1.ari", meta + kG1 + kFlat));
  std::printf("  (section: %.2f s)\n", secs_since(t));
  std::printf("%s (%d failure%s)\n", fails ? "FAILED" : "PASSED", fails, fails == 1 ? "" : "s");
  return fails ? 1 : 0;
}
