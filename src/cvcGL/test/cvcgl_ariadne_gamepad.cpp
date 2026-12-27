// cvcgl_ariadne_gamepad — a gamepad as state, from SDL to the document
// (docs/roadmap/ARIADNE_CANVAS_CV10.md 5.4), as arigl does it each frame: SdlGamepad::update(),
// AriRuntime::set_gamepad(), step(). SDL's virtual gamepad stands in for one in the hand. Checked:
//   - SdlGamepad::held() names what is not zero, a stick's axis as a whole;
//   - those readings are at <scene>.ariadne.input.pad and .pads.0 after the next step, {} once
//     they are let go;
//   - set_gamepad(nullptr) (no gamepad, a gamepad Change waiting, an unfocused window) gives {},
//     with the stick still held, and the readings come back with the gamepad;
//   - a gamepad unplugged while held gives {}.
// Exits 77 (skipped) without SDL, without ImGui, or where SDL makes no virtual gamepad.
#include "../../cvc/tests/temp_path.h"
#include "streaming_test_util.h"

#include <cstdio>
#include <cvc/ariadne/ariadne.h>
#include <cvc/core/app.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/SdlGamepad.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

#ifdef CVC_ENABLE_SDL
#include <SDL3/SDL.h>
#endif

using cvcgl_test::check;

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
    const cvc::state *s =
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
