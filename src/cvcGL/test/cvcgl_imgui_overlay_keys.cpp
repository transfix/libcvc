// ImGuiOverlay's keys from VTK's own window: a field's undo and select all with the control flag,
// with ImGui's Mac behaviours (io.ConfigMacOSXBehaviors) forced on and off, so it runs on any
// platform. VTK's window has one control flag, and its Cocoa view sets it for Cmd or Ctrl. ImGui
// on a Mac swaps Cmd and Ctrl as keys come in, so there the flag must go in as Super to come out
// as ImGui's shortcut key. Sent as Ctrl, Cmd+Z did nothing and typed a "z". The keys go through
// the interactor as VTK's windows send them:
//  - Cocoa: Cmd's press is a Control_L with the flag set; Cmd+Z types "z" (a CharEvent, which
//    ImGui must drop); Ctrl+Z types ^Z, which the overlay drops itself;
//  - X11 and Win32: Ctrl+Z, with ^Z.
// A Mac sends no key-up for a key let go while Cmd is down (Chrome and Safari; Cocoa, unless the
// app asks for them): a press under Cmd must be a tap, or Z held down repeats the undo.
// The interactor is never initialized and the overlay never renders: the test runs ImGui's frames
// on the overlay's context itself, with no window and no GL.
// The key gate (ARIADNE_SHELL_SH20.md F7, arigl's "the main view has not the keyboard focus"):
// while it is shut the attached camera gets no key, and as it shuts the camera's held keys go.
#include <cstdio>
#include <cvc/core/app.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/ImGuiBackend.h> // setImGuiContext: cvcGL's imgui sees this context
#include <memory>
#include <string>
#include <vtkCommand.h>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkSmartPointer.h>
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#endif

namespace {

int failures = 0;

void chk(bool ok, const std::string &what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok)
    ++failures;
}

#ifdef CVC_ENABLE_IMGUI

// One overlay on an offscreen view, with an interactor of its own (an offscreen view has none),
// and a field that has the keyboard.
struct Keys {
  cvc::app app;
  cvc::gl::SceneGraph sg{app, "overlay_keys"};
  cvc::gl::SceneRenderer view{sg, 320, 240, /*offscreen=*/true, "main"};
  vtkSmartPointer<vtkRenderWindowInteractor> iren;
  std::unique_ptr<cvc::gl::ImGuiOverlay> ui;
  char buf[64] = {};
  bool focus = true;
  bool ctrl = false, super = false; // ImGui's io.KeyCtrl / io.KeySuper at the last frame

  explicit Keys(bool mac, bool field = true) {
    focus = field; // no field: the keys are not ImGui's
    iren = vtkSmartPointer<vtkRenderWindowInteractor>::New();
    iren->SetRenderWindow(view.renderWindow()); // before the overlay, which looks for it
    ui = std::make_unique<cvc::gl::ImGuiOverlay>(view);
    ui->setTouchMode(false);
    ui->setVisible(true);
    // This test's imgui and cvcGL's: on Windows each binary links its own, with its own current
    // context.
    ImGui::SetCurrentContext(ui->imguiContext());
    cvc::gl::ImGuiBackend::setImGuiContext(ui->imguiContext());
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigMacOSXBehaviors = mac;
    io.DisplaySize = ImVec2(320.0f, 240.0f);
    // As the overlay's renderer does: the fonts (added at size 0) are baked as they are drawn.
    // No GL: nothing uploads them.
    io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
    frame();
  }
  ~Keys() {
    ImGui::SetCurrentContext(nullptr);
    cvc::gl::ImGuiBackend::setImGuiContext(nullptr);
  }

  void frame() {
    ImGuiIO &io = ImGui::GetIO();
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(300.0f, 100.0f));
    ImGui::Begin("Keys");
    if (focus) {
      ImGui::SetKeyboardFocusHere();
      focus = false;
    }
    ImGui::InputText("##field", buf, sizeof buf);
    ImGui::End();
    ImGui::Render();
    ctrl = io.KeyCtrl;
    super = io.KeySuper;
  }

  // A key event as VTK's window sends it: KEYSYM with the control flag CTRL and the character
  // CODE, which a press also sends as a CharEvent when it has one. Then a frame.
  void send(bool press, const char *keysym, int ctrlFlag, char code) {
    iren->SetKeyEventInformation(ctrlFlag, 0, code, 1, keysym);
    iren->InvokeEvent(press ? vtkCommand::KeyPressEvent : vtkCommand::KeyReleaseEvent, nullptr);
    if (press && code != '\0')
      iren->InvokeEvent(vtkCommand::CharEvent, nullptr);
    frame();
  }
  void type(const char *text) {
    for (const char *p = text; *p; ++p) {
      const char sym[2] = {*p, '\0'};
      send(true, sym, 0, *p);
      send(false, sym, 0, *p);
    }
  }
  // The control flag held over a letter: Control_L's press (with the flag set, as Cocoa's
  // flagsChanged has it), the letter, typing CODE, and Control_L's release. Records whether
  // ImGui had its Ctrl and its Super while the letter was down.
  bool heldCtrl = false, heldSuper = false;
  void chord(const char *letter, char code) {
    send(true, "Control_L", 1, '\0');
    send(true, letter, 1, code);
    heldCtrl = ctrl;
    heldSuper = super;
    send(false, letter, 1, code);
    send(false, "Control_L", 0, '\0');
  }
  std::string text() const { return buf; }
};

void run(bool mac) {
  const std::string on = mac ? " (Mac behaviours on)" : " (Mac behaviours off)";
  Keys k(mac);
  if (!k.ui->enabled()) {
    chk(false, "the overlay is enabled" + on);
    return;
  }
  k.type("abc");
  chk(k.text() == "abc", "typed characters reach the field: '" + k.text() + "'" + on);

  if (mac) {
    // Cmd+Z: the flag, and a "z" the field must not take.
    k.chord("z", 'z');
    chk(k.heldCtrl && !k.heldSuper,
        "VTK's control flag is ImGui's shortcut key (io.KeyCtrl), not Super" + on);
    chk(k.text() == "ab",
        "Cmd+Z undoes the last character, typing no 'z': '" + k.text() + "'" + on);
    // Cocoa sets the flag for Ctrl as well: Ctrl+Z, typing ^Z, undoes too.
    k.chord("z", '\x1a');
    chk(k.text() == "a", "Ctrl+Z, the same flag, undoes too: '" + k.text() + "'" + on);
    // Cmd+A selects all, so the next character replaces it.
    k.type("bc");
    k.chord("a", 'a');
    k.type("x");
    chk(k.text() == "x", "Cmd+A selects all, typing no 'a': '" + k.text() + "'" + on);
    // A Mac sends no key-up for a key let go while Cmd is down (Chrome and Safari; Cocoa, unless
    // the app asks): under Cmd a press is a tap, so Cmd held a second after Cmd+Z undoes once,
    // and a second Z while Cmd is still down undoes again.
    k.type("pq");
    k.send(true, "Control_L", 1, '\0');
    k.send(true, "z", 1, 'z'); // and no key-up for it
    for (int i = 0; i < 60; ++i)
      k.frame();
    chk(k.text() == "xp",
        "Cmd+Z with Cmd held a second and no key-up for Z: one undo: '" + k.text() + "'" + on);
    k.send(true, "z", 1, 'z');
    k.frame();
    chk(k.text() == "x",
        "a second Z while Cmd is still down undoes again: '" + k.text() + "'" + on);
    // A key down before Cmd, whose key-up a Mac drops while Cmd is down: Cmd's release lets go.
    k.send(true, "Right", 0, '\0');
    k.send(true, "Control_L", 1, '\0');
    k.send(false, "Control_L", 0, '\0');
    k.frame(); // ImGui takes the release a frame later: it trickles its queue a key at a time
    chk(!ImGui::IsKeyDown(ImGuiKey_RightArrow) && !ImGui::IsKeyDown(ImGuiKey_Z),
        "Cmd's release lets go of a key held from before it" + on);
  } else {
    k.chord("z", '\x1a');
    chk(k.heldCtrl && !k.heldSuper, "VTK's control flag is ImGui's Ctrl" + on);
    chk(k.text() == "ab", "Ctrl+Z undoes the last character: '" + k.text() + "'" + on);
    k.chord("a", '\x01');
    k.type("x");
    chk(k.text() == "x", "Ctrl+A selects all: '" + k.text() + "'" + on);
  }

  // What the overlay sent before: ImGuiMod_Ctrl, which ImGui's Mac behaviours turn into Super, so
  // Z does not undo there (and does elsewhere).
  const std::string before = k.text();
  k.type("yz");
  ImGuiIO &io = ImGui::GetIO();
  io.AddKeyEvent(ImGuiMod_Ctrl, true);
  io.AddKeyEvent(ImGuiKey_Z, true);
  k.frame();
  io.AddKeyEvent(ImGuiKey_Z, false);
  io.AddKeyEvent(ImGuiMod_Ctrl, false);
  k.frame();
  chk(k.text() == before + (mac ? "yz" : "y"), std::string("ImGuiMod_Ctrl+Z itself ") +
                                                   (mac ? "does not undo" : "undoes") + ": '" +
                                                   k.text() + "'" + on);
}

#endif

} // namespace

#ifdef CVC_ENABLE_IMGUI
// SH20 F7: the key gate, with no field holding the keyboard (ImGui wants none).
void gate() {
  Keys k(/*mac=*/false, /*field=*/false);
  cvc::gl::CameraController cam(k.view);
  cam.attach(k.iren);
  k.ui->attachCamera(cam);
  bool elsewhere = false;
  k.ui->setKeyGate([&elsewhere] { return elsewhere; });
  k.send(true, "w", 0, 'w');
  chk(cam.keyHeld("w"), "with the key gate open, W reaches the camera");
  elsewhere = true;
  k.send(true, "s", 0, 's');
  chk(!cam.keyHeld("w"), "as the gate shuts, the camera's held keys are let go");
  chk(!cam.keyHeld("s"), "and a key while it is shut never reaches the camera");
  k.send(false, "s", 0, 's');
  k.send(false, "w", 0, 'w');
  elsewhere = false;
  k.send(true, "d", 0, 'd');
  chk(cam.keyHeld("d"), "open again, keys reach the camera");
  k.send(false, "d", 0, 'd');
  chk(!cam.keyHeld("d"), "and its release");
  k.ui->setKeyGate({});
  cam.detach();
}
#endif

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
  run(/*mac=*/true);
  run(/*mac=*/false);
  gate();
  std::printf("%s\n", failures ? "FAILED" : "all passed");
  return failures ? 1 : 0;
#endif
}
