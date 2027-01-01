// cvcgl_ariadne_gamepad — a gamepad as state, from SDL to the document
// (docs/roadmap/ARIADNE_CANVAS_CV10.md 5.4), as arigl does it each frame: SdlGamepad::update(),
// AriRuntime::set_gamepad(), step(). SDL's virtual gamepad stands in for one in the hand. Checked:
//   - SdlGamepad::held() names what is not zero, a stick's axis as a whole;
//   - those readings are at <scene>.ariadne.input.pad and .pads.0 after the next step, {} once
//     they are let go;
//   - set_gamepad(nullptr) (no gamepad, a gamepad Change waiting, an unfocused window) gives {},
//     with the stick still held, and the readings come back with the gamepad;
//   - a gamepad unplugged while held gives {};
//   - in a document with an arena and a world its user walks in (arigl --walk), the stick and A are
//     the paddle's and the ball's alone while the arena reads the user's input, and the user walks
//     and jumps on them once it does not and what was held is let go (with Jolt: else only
//     AriRuntime::walk_gamepad() is checked, what a room's controls are given). A game that was
//     there before anybody walked is in another room than theirs.
// Exits 77 (skipped) without SDL, without ImGui, or where SDL makes no virtual gamepad.
#include "../../cvc/tests/temp_path.h"
#include "streaming_test_util.h"

#include <cmath>
#include <cstdio>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/arena_host.h>
#include <cvc/ariadne/arena_world.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/avatar_sim.h>
#include <cvc/core/app.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/SdlGamepad.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#include <cvc/gl/ariadne/local_user.h>
#include <cvc/physics/backend.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

#ifdef CVC_ENABLE_SDL
#include <SDL3/SDL.h>
#endif

using cvcgl_test::check;

#if defined(CVC_ENABLE_SDL) && defined(CVC_ENABLE_IMGUI)
namespace {

// The gamepad JOY, at rest before and after, in a document with an arena whose user walks too.
void arena_and_walker(SDL_Joystick *joy) {
  const bool walks = cvc::physics::backend_available(cvc::physics::backend::jolt);
  const cvc_test::TempPath dir("cvcgl_ariadne_gamepad_walk");
  std::filesystem::create_directories(dir);
  // No ball leaves by itself (autolaunch_s: 0), and nobody walks by a world: block of its own.
  std::ofstream(dir / "walk.ari") << "meta: { name: Walk, min_libcvc: \"0.0.0\" }\n"
                                     "scene:\n  chrome: false\n"
                                  << (walks ? "  physics: {}\n" : "")
                                  << "  nodes:\n"
                                     "    - node: ground\n"
                                     "      source: { box: { size: [80, 80, 1] } }\n"
                                     "      transform: { position: [0, 0, -0.5] }\n"
                                  << (walks ? "      body: static\n" : "")
                                  << "arena:\n  kind: bricks@1\n"
                                     "  rules: { autolaunch_s: 0 }\n  draw: { bind: game }\n";
  cvc::app app;
  app.properties("system.log_verbosity", "0");
  cvc::gl::SceneGraph sg(app, "walk");
  sg.setDiagnosticChromeVisible(false);
  cvc::gl::SceneRenderer view(sg, 160, 120, true, "main");
  cvc::gl::CameraController cam(view);
  cvc::gl::ImGuiOverlay ui(view);
  if (!ui.enabled())
    return; // main() says so
  cvc::gl::ariadne::AriRuntime rt(view, cam, ui);
  rt.set_fixed_clock(true);
  rt.set_local_walk(cvc::gl::ariadne::AriRuntime::local_walk::always); // as arigl --walk
  for (const std::string &w : rt.load((dir / "walk.ari").string()))
    check(false, "the document with an arena loads without warnings", w);
  cvc::ariadne::Runtime &core = rt.app_runtime().runtime();

  cvc::gl::SdlGamepad pad;
  const auto frames = [&](int n) {
    for (int i = 0; i < n; ++i) {
      pad.update();
      rt.set_gamepad(&pad);
      rt.step(1.0 / 30.0);
    }
  };
  const auto stick = [joy](bool left) {
    SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_LEFTX, left ? SDL_JOYSTICK_AXIS_MIN : 0);
  };
  const auto button_a = [joy](bool down) {
    SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_SOUTH, down);
  };
  const auto asked = [&] { // of the user walking: nothing where nobody can walk
    const cvc::gl::ariadne::local_user *u = rt.local_walker();
    return u ? u->intent() : cvc::ariadne::avatar_intent{};
  };
  const auto walking = [&] { return std::hypot(asked().move.x, asked().move.y) > 0.1; };
  const auto game = [&]() -> const cvc::ariadne::arena_world * {
    const cvc::ariadne::arena_host *h = rt.app_runtime().arena("walk");
    return h ? h->game() : nullptr;
  };

  frames(1);
  // A trigger starts at its middle until it first reports (main()): let go of both.
  SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
  SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
  for (int i = 0; i < 20 && (i < 3 || (walks && !rt.local_walker())); ++i)
    frames(1);
  check(!walks || rt.local_walker() != nullptr, "a user walks in the document's world");
  check(game() != nullptr && core.outer_arena_reads(), "and its arena reads the user's input");
  if (!game() || (walks && !rt.local_walker()))
    return;

  // The game's: the paddle (seat 4's, from 12) goes left, the ball leaves it, and nobody walks.
  stick(true);
  button_a(true);
  bool walked = false, jumped = false;
  for (int i = 0; i < 15; ++i) {
    frames(1);
    walked = walked || walking();
    jumped = jumped || asked().jump;
  }
  if (const cvc::ariadne::arena_world *g = game()) {
    const cvc::ariadne::arena::state &s = g->state();
    check(s.seats[3].x < 11.0, "the stick moves the paddle", std::to_string(s.seats[3].x));
    check(s.ball_count == 1 && s.balls[0].held_by == 0, "A launches the ball");
  } else {
    check(false, "the game goes on");
  }
  check(rt.walk_gamepad() == nullptr, "no gamepad for whoever walks");
  check(!walked, "the stick does not walk the user");
  check(!jumped, "nor does A make them jump");

  // The arena stops reading with A still down: here as the host's window loses the focus. (arigl
  // gives no gamepad then; it does after a Change, or once another document runs.)
  stick(false);
  core.post_focus_lost();
  jumped = false;
  for (int i = 0; i < 4; ++i) {
    frames(1);
    jumped = jumped || asked().jump;
  }
  check(!core.outer_arena_reads(), "the arena reads no input behind another window");
  check(rt.walk_gamepad() == nullptr && !jumped, "the A held over from the game is not a jump");
  button_a(false);
  frames(1);
  check(rt.walk_gamepad() == &pad, "let go, the gamepad is the user's who walks");
  button_a(true);
  frames(1);
  check(!walks || asked().jump, "A pressed now makes them jump");
  button_a(false);
  stick(true);
  frames(1);
  check(!walks || (walking() && !asked().jump), "and the stick walks them");
  stick(false);
  frames(1);
  check(!walking(), "until it is let go");

  // At once, for a room's controls, which read it before the next frame's set_gamepad.
  core.post_focus_gained();
  frames(1);
  check(core.outer_arena_reads() && rt.walk_gamepad() == nullptr,
        "from the drain in which the arena reads again, it is the game's");

  // The document again, and nobody walks until its game has started (arigl does so around a link to
  // a relay): "you" in the game and "you" who walks are not in one room.
  if (!walks)
    return;
  using local_walk = cvc::gl::ariadne::AriRuntime::local_walk;
  rt.set_local_walk(local_walk::never);
  for (const std::string &w : rt.load((dir / "walk.ari").string()))
    check(false, "the document loads again without warnings", w);
  frames(3);
  check(game() != nullptr && !rt.local_walker(), "its game runs with nobody walking");
  rt.set_local_walk(local_walk::always);
  for (int i = 0; i < 20 && !rt.local_walker(); ++i)
    frames(1);
  const cvc::ariadne::arena_host *h = rt.app_runtime().arena("walk");
  check(h && rt.local_walker(), "then a user walks beside it");
  check(h && h->room() != cvc::gl::ariadne::local_user::kRoom, "in a room that is not the game's",
        h ? h->room() : std::string("no game"));
}

} // namespace
#endif

int main() {
#if !defined(CVC_ENABLE_SDL) || !defined(CVC_ENABLE_IMGUI)
  std::printf("SKIP: cvcGL built without SDL or ImGui\n");
  return 77;
#else
  // No window has the focus here, and SDL drops a gamepad's presses behind another program's.
  SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
  if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
    std::printf("SKIP: SDL has no gamepads here (%s)\n", SDL_GetError());
    return 77;
  }
  SDL_VirtualJoystickDesc desc;
  SDL_INIT_INTERFACE(&desc);
  desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
  desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
  desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
  desc.name = "a pad for a test";
  const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
  if (!id) {
    std::printf("SKIP: SDL makes no virtual gamepad here (%s)\n", SDL_GetError());
    return 77;
  }
  int count = 0;
  SDL_JoystickID *ids = SDL_GetGamepads(&count);
  const bool first = ids && count > 0 && ids[0] == id;
  SDL_free(ids);
  if (!first) { // SdlGamepad opens the first one, and its readings would be a person's
    std::printf("SKIP: a gamepad is plugged in, or the virtual one is no gamepad to SDL\n");
    SDL_DetachVirtualJoystick(id);
    return 77;
  }
  SDL_Joystick *joy = SDL_OpenJoystick(id);
  check(joy != nullptr, "the virtual gamepad opens");
  if (!joy)
    return cvcgl_test::finish("cvcgl_ariadne_gamepad");

  if (cvc::gl::ariadne::AriRuntime::have_yaml())
    arena_and_walker(joy);

  const cvc_test::TempPath dir("cvcgl_ariadne_gamepad");
  std::filesystem::create_directories(dir);
  std::ofstream(dir / "pad.ari") << "meta: { name: Pad, min_libcvc: \"0.0.0\" }\nroot:\n"
                                    "  - text: \"a game\"\n";
  cvc::app app;
  app.properties("system.log_verbosity", "0");
  cvc::gl::SceneGraph sg(app, "game");
  sg.setDiagnosticChromeVisible(false);
  cvc::gl::SceneRenderer view(sg, 320, 240, true, "main");
  cvc::gl::CameraController cam(view);
  cvc::gl::ImGuiOverlay ui(view);
  if (!ui.enabled()) {
    std::printf("SKIP: no ImGui overlay\n");
    SDL_CloseJoystick(joy);
    SDL_DetachVirtualJoystick(id);
    return 77;
  }
  cvc::gl::ariadne::AriRuntime rt(view, cam, ui);
  for (const std::string &w : rt.load((dir / "pad.ari").string()))
    check(false, "the document loads without warnings", w);

  cvc::gl::SdlGamepad pad;
  const auto frame = [&](bool focused = true) {
    pad.update();
    rt.set_gamepad(pad.connected() && focused ? &pad : nullptr);
    rt.step(1.0 / 60.0);
  };
  const auto at = [&](const char *leaf) {
    cvc::state *s =
        cvc::state::instance(app).findDescendant(std::string("game.ariadne.input.") + leaf);
    return s ? s->value() : std::string("(none)");
  };
  const auto both = [&](const std::string &want, const std::string &what) {
    check(at("pad") == want && at("pads.0") == want, what, at("pad") + " and " + at("pads.0"));
  };

  frame();
  check(pad.connected(), "SdlGamepad opens it");
  // SDL starts a gamepad's triggers at their middle until they first report: at rest is the least.
  SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
  SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, SDL_JOYSTICK_AXIS_MIN);
  frame();
  check(pad.held().empty(), "at rest nothing is held", std::to_string(pad.held().size()));
  check(at("pad") == "(none)" || at("pad") == "{}", "and the document sees nothing", at("pad"));

  SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_LEFTX, -16384);
  SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_SOUTH, true);
  frame();
  const std::map<std::string, double> held = pad.held();
  check(held.size() == 2 && held.count("A") == 1 && held.count("LeftX") == 1,
        "held() names the button and the stick's axis", std::to_string(held.size()));
  const std::string pushed = R"({"A":1,"LeftX":-0.5})";
  both(pushed, "the document sees them after the next step");

  frame(false);
  both("{}", "none while the window has not the focus, the stick still held");
  frame();
  both(pushed, "and again once it has");

  SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_LEFTX, 0);
  SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_SOUTH, false);
  frame();
  both("{}", "let go: {}");

  SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_DPAD_LEFT, true);
  frame();
  both(R"({"DPadLeft":1})", "the d-pad");
  SDL_CloseJoystick(joy);
  SDL_DetachVirtualJoystick(id);
  frame();
  check(!pad.connected(), "unplugged");
  both("{}", "a gamepad unplugged while held: {}");
  return cvcgl_test::finish("cvcgl_ariadne_gamepad");
#endif
}
