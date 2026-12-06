// Every world a drawn host draws in a local holon of its own (ARIADNE_WORLDS.md section 18.11,
// OW7g), offscreen through AriRuntime. One crate falls in three worlds: the document's own scene,
// its scenes: entry, and a mounted document's scene, each with a world:
//
//   1. each world steps in a holon of its own (the frame's thread under the fixed clock), the
//      mounted one on its own clock; the document's two crates, at its clock's tick, fall bit for
//      bit alike, and the mount's holon is at its own clock's tick;
//   2. sim.restart rebuilds the document's worlds, the main scene's and its scenes: entry's (they
//      run on the clock it sends back to tick 0), each in its own holon; the mount's world runs on
//      its own clock and goes on falling;
//   3. on the holons' threads (a live clock), each world on its own thread, the document's two
//      at its clock's tick fall alike.
#include <chrono>
#include <cstdio>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/scene_world.h>
#include <cvc/ariadne/world_worker.h>
#include <cvc/core/app.h>
#include <cvc/core/scene_clocks.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#include <cvc/physics/backend.h>
#include <cvc/physics/world.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace gla = cvc::gl::ariadne;
namespace ari = cvc::ariadne;
namespace fs = std::filesystem;

static int fails = 0;
static void chk(bool ok, const std::string &what) {
  std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok)
    ++fails;
}

static const char *kFall = R"(  physics: {}
  nodes:
    - node: ground
      source: { box: { size: [10, 10, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
    - node: crate
      source: { box: { size: [1, 1, 1] } }
      transform: { position: [0, 0, 6] }
      body: { mass: 10 }
)";

static fs::path write_docs() {
  const fs::path dir = fs::temp_directory_path() / "cvcgl_scene_holons";
  fs::create_directories(dir);
  std::ofstream(dir / "fall.ari", std::ios::binary)
      << "meta: { name: Fall, min_libcvc: \"0.0.0\" }\nscene:\n"
      << kFall;
  std::ofstream(dir / "host.ari", std::ios::binary)
      << "meta: { name: Holons, min_libcvc: \"0.0.0\" }\n"
         "root:\n"
         "  - window: Main\n"
         "  - load: fall.ari\n"
         "    as: fall\n"
         "scene:\n"
      << kFall << "scenes:\n  - scene: side\n"
      << [] {
           std::string s = kFall; // indented under the entry
           std::string out;
           for (std::size_t i = 0; i < s.size();) {
             const std::size_t e = s.find('\n', i);
             out += "  " + s.substr(i, e - i + 1);
             i = e + 1;
           }
           return out;
         }();
  return dir / "host.ari";
}

struct host {
  cvc::app app;
  cvc::gl::SceneGraph sg{app, "h"};
  cvc::gl::SceneRenderer view{sg, 160, 120, /*offscreen=*/true, "h"};
  cvc::gl::CameraController cam{view};
  cvc::gl::ImGuiOverlay ui{view};
  gla::AriRuntime rt{view, cam, ui};
  void frames(int n, double dt = 1.0 / 30.0) {
    for (int i = 0; i < n; ++i)
      rt.step(dt);
  }
};

static const char *kMount = "h.includes.fall";

// The crate's height and the tick, read under the world's hold.
struct fall {
  double z = 0.0;
  std::uint64_t tick = 0;
  bool ok = false;
};
static fall crate_in(ari::world_worker *w) {
  fall f;
  if (!w)
    return f;
  const ari::world_worker::frame_lock held = w->lock();
  const ari::SceneWorld &sw = w->world();
  for (const ari::SceneWorldBody &b : sw.bodies())
    if (b.node == "crate") {
      f.z = sw.world().state(b.id).position.z;
      f.tick = w->local_holon().tick();
      f.ok = true;
    }
  return f;
}

static void test_frame_holons(const std::string &doc) {
  std::printf("test_frame_holons\n");
  host h;
  h.rt.set_fixed_clock(true); // the frame's thread, 1/30 s a frame
  h.rt.load(doc);
  for (int i = 0; i < 60 && !h.rt.scene_worker(kMount, ""); ++i)
    h.frames(1);
  ari::world_worker *main = h.rt.app_runtime().running_worker();
  ari::world_worker *side = h.rt.scene_worker("", "side");
  ari::world_worker *mount = h.rt.scene_worker(kMount, "");
  chk(main && side && mount, "a holon each: the main scene's, scenes: side's, the mount's");
  if (!main || !side || !mount)
    return;
  chk(main != side && side != mount && main != mount, "three holons");
  chk(!main->threaded() && !side->threaded() && !mount->threaded(), "on the frame's thread");
  chk(&main->world() != &side->world() && &side->world() != &mount->world(), "three worlds");
  h.frames(15);
  // Each world's frame takes it to the clock's tick as its scene ticks; a scene ticked after
  // another drove the clock leaves the earlier one behind until the next frame, so both are
  // taken there here before they are compared.
  main->catch_up();
  side->catch_up();
  const fall a = crate_in(main), b = crate_in(side), c = crate_in(mount);
  chk(a.ok && b.ok && c.ok, "a crate in each");
  std::printf("    crates at z %.6f %.6f %.6f, ticks %llu %llu %llu\n", a.z, b.z, c.z,
              static_cast<unsigned long long>(a.tick), static_cast<unsigned long long>(b.tick),
              static_cast<unsigned long long>(c.tick));
  chk(a.z < 5.9, "it falls");
  chk(a.z == b.z && a.tick == b.tick, "the document's two fall alike, bit for bit");
  chk(a.tick == h.app.world_clock().tick(), "at the document's clock's tick");
  chk(c.z < 5.9 && c.tick == cvc::scene_clock(h.app, kMount).tick(),
      "the mount's falls, at its own clock's tick");

  // sim.restart: the document's worlds again, each in its holon; the mount's falls on.
  chk(h.rt.app_runtime().restart_world(), "restarted");
  h.frames(3);
  main->catch_up();
  side->catch_up();
  ari::world_worker *main2 = h.rt.app_runtime().running_worker();
  ari::world_worker *side2 = h.rt.scene_worker("", "side");
  chk(main2 == main && side2 == side, "the same holons");
  const fall a2 = crate_in(main), b2 = crate_in(side), c2 = crate_in(mount);
  std::printf("    after the restart: z %.6f %.6f %.6f\n", a2.z, b2.z, c2.z);
  chk(a2.z > a.z && b2.z > b.z, "the document's crates back up");
  chk(a2.z == b2.z, "and falling alike");
  chk(c2.z < c.z, "the mount's falls on");
  chk(main->error().empty() && side->error().empty() && mount->error().empty(), "no errors");
}

static void test_thread_holons(const std::string &doc) {
  std::printf("test_thread_holons\n");
  if (!ari::world_worker::available()) {
    std::printf("  (no threads in this build)\n");
    return;
  }
  host h;
  h.rt.set_world_thread(true); // live clock: each world on a thread of its own
  h.rt.load(doc);
  for (int i = 0; i < 200 && !(h.rt.scene_worker(kMount, "") && h.rt.scene_worker("", "side") &&
                               h.rt.app_runtime().running_worker());
       ++i) {
    h.frames(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ari::world_worker *main = h.rt.app_runtime().running_worker();
  ari::world_worker *side = h.rt.scene_worker("", "side");
  ari::world_worker *mount = h.rt.scene_worker(kMount, "");
  chk(main && side && mount, "a holon each");
  if (!main || !side || !mount)
    return;
  chk(main->threaded() && side->threaded() && mount->threaded(), "each on a thread of its own");
  for (int i = 0; i < 20; ++i) {
    h.frames(1);
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  chk(main->wait_caught_up(30.0) && side->wait_caught_up(30.0) && mount->wait_caught_up(30.0),
      "they catch up");
  const fall a = crate_in(main), b = crate_in(side), c = crate_in(mount);
  std::printf("    crates at z %.6f %.6f %.6f, ticks %llu %llu %llu\n", a.z, b.z, c.z,
              static_cast<unsigned long long>(a.tick), static_cast<unsigned long long>(b.tick),
              static_cast<unsigned long long>(c.tick));
  chk(a.ok && b.ok && c.ok && a.z < 5.9, "they fall");
  chk(a.tick == b.tick && a.z == b.z, "the document's two at its tick, bit for bit");
  chk(main->error().empty() && side->error().empty() && mount->error().empty(), "no errors");
}

int main() {
  if (!gla::AriRuntime::have_yaml()) {
    std::printf("SKIP: no YAML\n");
    return 0;
  }
  if (!cvc::physics::backend_available(cvc::physics::backend::jolt)) {
    std::printf("SKIP: no Jolt\n");
    return 0;
  }
  const std::string doc = write_docs().string();
  test_frame_holons(doc);
  test_thread_holons(doc);
  std::printf("%s (%d failed)\n", fails ? "FAIL" : "PASS", fails);
  return fails ? 1 : 0;
}
