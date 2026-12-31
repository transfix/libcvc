// cvcGL's onscreen window on SDL3 (SdlWindow.h), on a real window: SDL makes the window and its GL
// context and VTK renders into it; an SDL event reaches VTK's interactor as a VTK event (a key with
// its X11 keysym and the character it types, a click at its pixel with y up, typed text as a
// CharEvent) and reaches SdlInput too, in SDL's names; a resize sets VTK's size; VTK's timers tick;
// with two windows open, each window's events reach its own interactor, whichever drains SDL's
// queue; and an SdlInput that is not attached leaves the window's events alone. On Windows the
// process is per-monitor DPI aware and the window is the logical size asked for at the display's
// scale, in the display's own pixels, and a key message sent to SDL's window goes the OS's way,
// through SDL's window procedure, to both. With
// $CVCGL_SDL_WINDOW=0 the window is VTK's own, and SdlInput reads VTK's key events instead (checked
// on Windows, where a key message can be sent to VTK's window). Without SDL, or where SDL opens no
// window, it skips: exit 77, which ctest reports as skipped.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/SdlInput.h>
#include <cvc/gl/ariadne/ImGuiBackend.h> // setImGuiContext: cvcGL's imgui sees this context
#include <string>
#include <vector>
#include <vtkCallbackCommand.h>
#include <vtkCommand.h>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkSmartPointer.h>
#ifdef CVC_ENABLE_SDL
#include "../SdlWindow.h" // SdlRenderWindowInteractor::GetSuperKey

#include <SDL3/SDL.h>
#endif
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#endif
#ifdef _WIN32
#include <windows.h>
#endif

namespace {

int failures = 0;

void chk(bool ok, const std::string &what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok)
    ++failures;
}

// What VTK's interactor saw: the event, its keysym and key code / position / timer.
struct Seen {
  std::vector<std::string> log;
  static void cb(vtkObject *caller, unsigned long eid, void *self, void *data) {
    auto *iren = static_cast<vtkRenderWindowInteractor *>(caller);
    std::string e;
    if (eid == vtkCommand::KeyPressEvent) {
      e = std::string("key:") + (iren->GetKeySym() ? iren->GetKeySym() : "");
      const char c = iren->GetKeyCode();
      if (c >= 32 && c < 127)
        e += std::string(":") + c;
    } else if (eid == vtkCommand::CharEvent)
      e = std::string("char:") + iren->GetKeyCode();
    else if (eid == vtkCommand::LeftButtonPressEvent)
      e = "press:" + std::to_string(iren->GetEventPosition()[0]) + "," +
          std::to_string(iren->GetEventPosition()[1]);
    else if (eid == vtkCommand::TimerEvent)
      e = "timer:" + std::to_string(data ? *static_cast<int *>(data) : 0);
    else
      return;
    static_cast<Seen *>(self)->log.push_back(e);
  }
  bool has(const std::string &s) const {
    for (const std::string &l : log)
      if (l == s)
        return true;
    return false;
  }
  vtkSmartPointer<vtkCallbackCommand> observe(vtkRenderWindowInteractor *iren) {
    auto cb = vtkSmartPointer<vtkCallbackCommand>::New();
    cb->SetClientData(this);
    cb->SetCallback(&Seen::cb);
    for (unsigned long e : {vtkCommand::KeyPressEvent, vtkCommand::CharEvent,
                            vtkCommand::LeftButtonPressEvent, vtkCommand::TimerEvent})
      iren->AddObserver(e, cb);
    return cb;
  }
};

void setenv_(const char *k, const char *v) {
#ifdef _WIN32
  _putenv_s(k, v);
#else
  setenv(k, v, 1);
#endif
}

} // namespace

int main() {
#ifndef CVC_ENABLE_SDL
  std::printf("SKIP: cvcGL built without SDL\n");
  return 77;
#else
  cvc::app app;
  cvc::gl::SceneGraph sg(app, "sdl_attach");
  cvc::gl::SceneRenderer view(sg, 240, 160, /*offscreen=*/false, "main");
  view.render(); // the window and its GL context exist from the first render
  vtkRenderWindow *win = view.renderWindow();
  vtkRenderWindowInteractor *iren = win ? win->GetInteractor() : nullptr;
  SDL_Window *sw = win ? static_cast<SDL_Window *>(win->GetGenericWindowId()) : nullptr;
  if (!win || !iren || !sw || std::string(win->GetClassName()) != "SdlGLRenderWindow") {
    std::printf("SKIP: no SDL window here (%s)\n", win ? win->GetClassName() : "none");
    return 77;
  }
  chk(win->GetSize()[0] > 0 && win->GetSize()[1] > 0, "VTK renders into SDL's window");

#ifdef _WIN32
  // Per-monitor DPI aware, the window is the size asked for in the display's logical pixels times
  // the display's scale (240x160 is 300x200 pixels at 125%), its client area is those pixels (not
  // a 96-dpi window Windows stretches), VTK's DPI and the UI's pixel ratio follow the scale, and a
  // resize asks in logical pixels too. At 100% the scale is 1 and the sizes are the ones asked.
  {
    const float s = SDL_GetWindowDisplayScale(sw);
    const auto px = [s](int v) { return static_cast<int>(std::lround(v * s)); };
    const std::string scale = " (display scale " + std::to_string(s) + ")";
    // Windows 10's calls, which the build's _WIN32_WINNT (Windows 7) does not declare.
    using GetContext = HANDLE(WINAPI *)();
    using SameContext = BOOL(WINAPI *)(HANDLE, HANDLE);
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    const auto getContext = reinterpret_cast<GetContext>(
        reinterpret_cast<void *>(GetProcAddress(user32, "GetThreadDpiAwarenessContext")));
    const auto same = reinterpret_cast<SameContext>(
        reinterpret_cast<void *>(GetProcAddress(user32, "AreDpiAwarenessContextsEqual")));
    const HANDLE perMonitorV2 = reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-4));
    chk(getContext && same && same(getContext(), perMonitorV2),
        "the process is per-monitor DPI aware (v2)");
    chk(win->GetSize()[0] == px(240) && win->GetSize()[1] == px(160),
        "a 240x160 window is " + std::to_string(px(240)) + "x" + std::to_string(px(160)) +
            " pixels" + scale + ": " + std::to_string(win->GetSize()[0]) + "x" +
            std::to_string(win->GetSize()[1]));
    const HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(
        SDL_GetWindowProperties(sw), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    RECT rc{};
    const bool client = hwnd && GetClientRect(hwnd, &rc); // before chk's message reads rc
    chk(client && rc.right == win->GetSize()[0] && rc.bottom == win->GetSize()[1],
        "its client area is the framebuffer's pixels: " + std::to_string(rc.right) + "x" +
            std::to_string(rc.bottom));
    chk(win->GetDPI() == static_cast<int>(std::lround(72.0f * s)),
        "VTK's DPI follows the display's scale: " + std::to_string(win->GetDPI()));
    {
      cvc::gl::ImGuiOverlay ui(view);
#ifdef CVC_ENABLE_IMGUI
      chk(ui.pixelRatio() == s, "the UI's pixel ratio is the display's scale: " +
                                    std::to_string(ui.pixelRatio()) + scale);
#endif
    }
    view.resize(200, 120);
    SDL_SyncWindow(sw);
    view.processUIEvents();
    int rw = 0, rh = 0;
    SDL_GetWindowSizeInPixels(sw, &rw, &rh);
    chk(rw == px(200) && rh == px(120) && win->GetSize()[0] == rw && win->GetSize()[1] == rh,
        "resize(200, 120) asks in logical pixels too: " + std::to_string(rw) + "x" +
            std::to_string(rh) + scale);
  }
#endif

  Seen seen;
  auto cb = seen.observe(iren);

  const SDL_WindowID id = SDL_GetWindowID(sw);
  const auto key = [](SDL_WindowID to, SDL_Keycode k, bool down, SDL_Keymod mod = SDL_KMOD_NONE) {
    SDL_Event e{};
    e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
    e.key.windowID = to;
    e.key.key = k;
    e.key.mod = mod;
    e.key.down = down;
    SDL_PushEvent(&e);
  };

  // An SdlInput that is not attached leaves SDL's queue to the window.
  {
    cvc::gl::SdlInput loose;
    loose.init();
    key(id, SDLK_HOME, true);
    chk(loose.poll().empty(), "an SdlInput not attached takes nothing off the window's queue");
    view.processUIEvents();
    chk(seen.has("key:Home"), "and the window's interactor still gets the key");
  }

  cvc::gl::SdlInput in;
  chk(in.attach(win) && in.attached(), "SdlInput takes the window's events");

  // The window's focus events, among its keys and in their order; the window's own (it may gain
  // or lose the desktop's focus as this runs) may come between.
  {
    in.poll();
    const auto focus = [&](Uint32 type) {
      SDL_Event e{};
      e.type = type;
      e.window.windowID = id;
      SDL_PushEvent(&e);
    };
    key(id, SDLK_F5, true);
    focus(SDL_EVENT_WINDOW_FOCUS_LOST);
    key(id, SDLK_F5, false);
    focus(SDL_EVENT_WINDOW_FOCUS_GAINED);
    view.processUIEvents();
    using K = cvc::gl::InputEvent::Kind;
    std::string got;
    for (const cvc::gl::InputEvent &e : in.poll()) {
      if (e.kind == K::KeyDown || e.kind == K::KeyUp)
        got += (e.kind == K::KeyDown ? "down:" : "up:") + e.key + " ";
      else if (e.kind == K::FocusLost || e.kind == K::FocusGained)
        got += e.kind == K::FocusLost ? "lost " : "gained ";
    }
    std::size_t at = 0;
    for (const char *want : {"down:F5", "lost", "up:F5", "gained"}) {
      at = got.find(want, at);
      if (at == std::string::npos)
        break;
    }
    chk(at != std::string::npos, "the window's focus lost and gained come with its keys: " + got);
  }

  key(id, SDLK_LEFT, true);
  key(id, SDLK_LEFT, false);
  key(id, SDLK_PAGEUP, true);
  key(id, SDLK_COMMA, true);
  key(id, SDLK_A, true, SDL_KMOD_LSHIFT);
  SDL_Event text{};
  text.type = SDL_EVENT_TEXT_INPUT;
  text.text.windowID = id;
  text.text.text = "x\xc3\xa9"; // "xé" -- a literal: it outlives the queue
  SDL_PushEvent(&text);
  int lw = 0, lh = 0, pw = 0, ph = 0;
  SDL_GetWindowSize(sw, &lw, &lh);
  SDL_GetWindowSizeInPixels(sw, &pw, &ph);
  SDL_Event click{};
  click.type = SDL_EVENT_MOUSE_BUTTON_DOWN;
  click.button.windowID = id;
  click.button.button = SDL_BUTTON_LEFT;
  click.button.down = true;
  click.button.clicks = 1;
  click.button.x = 40.0f;
  click.button.y = 30.0f;
  SDL_PushEvent(&click);
  view.processUIEvents(); // the interactor drains SDL's queue

  chk(seen.has("key:Left") && seen.has("key:Prior"),
      "VTK's interactor gets the keys by their X11 keysyms (Left, Prior)");
  chk(seen.has("key:comma:,") && seen.has("key:a:A"),
      "a printable key is its unshifted keysym, with the character it types (comma ',', a 'A')");
  chk(seen.has("char:x") && seen.has(std::string("char:") + static_cast<char>(0xE9)),
      "typed text reaches VTK as CharEvents, Latin-1 (ImGui's text fields)");
  const int px = lw > 0 ? 40 * pw / lw : 40, py = lh > 0 ? 30 * ph / lh : 30;
  const std::string press = "press:" + std::to_string(px) + "," + std::to_string(ph - 1 - py);
  chk(seen.has(press), "a click reaches VTK at its pixel, y up (" + press + ")");

  bool left_down = false, left_up = false, page_up = false, click_seen = false;
  for (const cvc::gl::InputEvent &e : in.poll()) {
    left_down |= e.kind == cvc::gl::InputEvent::Kind::KeyDown && e.key == "Left";
    left_up |= e.kind == cvc::gl::InputEvent::Kind::KeyUp && e.key == "Left";
    page_up |= e.kind == cvc::gl::InputEvent::Kind::KeyDown && e.key == "PageUp";
    click_seen |= e.kind == cvc::gl::InputEvent::Kind::MouseButtonDown && e.button == 1;
  }
  chk(left_down && left_up && page_up, "SdlInput gets the same keys in SDL's names (PageUp)");
  chk(click_seen, "and the click");

  SDL_SetWindowSize(sw, 320, 200);
  SDL_SyncWindow(sw);
  view.processUIEvents();
  SDL_GetWindowSizeInPixels(sw, &pw, &ph);
  chk(win->GetSize()[0] == pw && win->GetSize()[1] == ph && iren->GetSize()[1] == ph,
      "a resize sets VTK's size to the window's pixels (" + std::to_string(pw) + "x" +
          std::to_string(ph) + ")");

  // VTK's timers run on SDL's.
  const int timer = iren->CreateOneShotTimer(5);
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!seen.has("timer:" + std::to_string(timer)) && std::chrono::steady_clock::now() < until)
    view.processUIEvents();
  chk(timer != 0 && seen.has("timer:" + std::to_string(timer)), "a VTK timer ticks");
  iren->DestroyTimer(timer);

  // Ctrl and the GUI key (Cmd on a Mac) stay apart: Ctrl is VTK's control flag, the GUI key the
  // interactor's GetSuperKey (VTK has no flag for it). ImGuiOverlay hands ImGui each as it is, and
  // ImGui's Mac behaviours make Cmd its shortcut key: Cmd+Z undoes in a field there, Ctrl+Z
  // elsewhere.
  {
    auto *sdlIren = cvc::gl::SdlRenderWindowInteractor::SafeDownCast(iren);
    int at[2] = {-1, -1}; // the control flag and GetSuperKey at the last press of Z
    auto mods = vtkSmartPointer<vtkCallbackCommand>::New();
    mods->SetClientData(at);
    mods->SetCallback([](vtkObject *caller, unsigned long, void *at, void *) {
      auto *sdl = static_cast<cvc::gl::SdlRenderWindowInteractor *>(caller);
      if (sdl->GetKeySym() && std::string(sdl->GetKeySym()) == "z") {
        static_cast<int *>(at)[0] = sdl->GetControlKey();
        static_cast<int *>(at)[1] = sdl->GetSuperKey();
      }
    });
    iren->AddObserver(vtkCommand::KeyPressEvent, mods);
    key(id, SDLK_Z, true, SDL_KMOD_LGUI);
    view.processUIEvents();
    chk(sdlIren && at[0] == 0 && at[1] == 1, "GUI+Z: the GUI key is GetSuperKey, not Ctrl");
    key(id, SDLK_Z, false, SDL_KMOD_LGUI);
    key(id, SDLK_Z, true, SDL_KMOD_LCTRL);
    view.processUIEvents();
    chk(at[0] == 1 && at[1] == 0, "Ctrl+Z: Ctrl is the control flag, not GetSuperKey");
    key(id, SDLK_Z, false, SDL_KMOD_LCTRL);
    view.processUIEvents();
    iren->RemoveObserver(mods);

#ifdef CVC_ENABLE_IMGUI
    // The overlay never renders here: the test runs ImGui's frames on its context, no GL.
    for (const bool mac : {true, false}) {
      const std::string on = mac ? " (Mac behaviours on)" : " (Mac behaviours off)";
      cvc::gl::ImGuiOverlay ui(view);
      ui.setTouchMode(false);
      // This test's imgui and cvcGL's: on Windows each binary links its own, with its own
      // current context.
      ImGui::SetCurrentContext(ui.imguiContext());
      cvc::gl::ImGuiBackend::setImGuiContext(ui.imguiContext());
      ImGuiIO &io = ImGui::GetIO();
      io.ConfigMacOSXBehaviors = mac;
      io.DisplaySize = ImVec2(240.0f, 160.0f);
      // As the overlay's renderer does: the fonts (added at size 0) are baked as they are drawn.
      // No GL: nothing uploads them.
      io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
      char buf[32] = {};
      bool focus = true, ctrl = false, super = false;
      const auto frame = [&] {
        io.DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::Begin("Keys");
        if (focus)
          ImGui::SetKeyboardFocusHere();
        focus = false;
        ImGui::InputText("##field", buf, sizeof buf);
        ImGui::End();
        ImGui::Render();
        ctrl = io.KeyCtrl;
        super = io.KeySuper;
      };
      const auto pump = [&] {
        view.processUIEvents();
        frame();
      };
      frame();
      for (const char *c : {"a", "b"}) {
        SDL_Event t{};
        t.type = SDL_EVENT_TEXT_INPUT;
        t.text.windowID = id;
        t.text.text = c; // a literal: it outlives the queue
        SDL_PushEvent(&t);
        pump();
      }
      chk(std::string(buf) == "ab",
          "typed text reaches the overlay's field: '" + std::string(buf) + "'" + on);
      // The shortcut key: Cmd (GUI) on a Mac, Ctrl elsewhere.
      const SDL_Keycode held = mac ? SDLK_LGUI : SDLK_LCTRL;
      const SDL_Keymod mod = mac ? SDL_KMOD_LGUI : SDL_KMOD_LCTRL;
      key(id, held, true, mod);
      key(id, SDLK_Z, true, mod);
      pump();
      chk(ctrl && !super,
          std::string(mac ? "Cmd" : "Ctrl") + " is ImGui's shortcut key (io.KeyCtrl)" + on);
      key(id, SDLK_Z, false, mod);
      key(id, held, false);
      pump();
      chk(std::string(buf) == "a", std::string(mac ? "Cmd" : "Ctrl") +
                                       "+Z undoes the last character: '" + std::string(buf) + "'" +
                                       on);
      // The other one is Super, which undoes nothing.
      const SDL_Keycode other = mac ? SDLK_LCTRL : SDLK_LGUI;
      const SDL_Keymod otherMod = mac ? SDL_KMOD_LCTRL : SDL_KMOD_LGUI;
      key(id, other, true, otherMod);
      key(id, SDLK_Z, true, otherMod);
      pump();
      chk(super && !ctrl, std::string(mac ? "Ctrl" : "the GUI key") + " is ImGui's Super" + on);
      key(id, SDLK_Z, false, otherMod);
      key(id, other, false);
      pump();
      chk(std::string(buf) == "a", "and Super+Z undoes nothing: '" + std::string(buf) + "'" + on);
      ImGui::SetCurrentContext(nullptr);
      cvc::gl::ImGuiBackend::setImGuiContext(nullptr);
    }
#endif
  }

  // A second SDL window: SDL has one queue, and each window's events reach its own interactor,
  // whichever interactor drains it.
  {
    cvc::gl::SceneGraph sg2(app, "sdl_attach_two");
    cvc::gl::SceneRenderer view2(sg2, 200, 120, /*offscreen=*/false, "second");
    view2.render();
    vtkRenderWindow *win2 = view2.renderWindow();
    vtkRenderWindowInteractor *iren2 = win2 ? win2->GetInteractor() : nullptr;
    SDL_Window *sw2 = win2 ? static_cast<SDL_Window *>(win2->GetGenericWindowId()) : nullptr;
    chk(iren2 && sw2 && std::string(win2->GetClassName()) == "SdlGLRenderWindow",
        "a second window is SDL's too");
    if (iren2 && sw2) {
      Seen seen2;
      auto cb2 = seen2.observe(iren2);
      seen.log.clear();
      key(SDL_GetWindowID(sw2), SDLK_END, true);
      key(id, SDLK_INSERT, true);
      view.processUIEvents(); // the first window's interactor drains both
      chk(seen.has("key:Insert") && !seen.has("key:End"), "the first window gets only its key");
      view2.processUIEvents();
      chk(seen2.has("key:End") && !seen2.has("key:Insert"),
          "the second window gets its own, kept for it");
    }
  }

#ifdef _WIN32
  // A key the OS sends the window goes through SDL's window procedure to both.
  {
    const HWND hwnd = static_cast<HWND>(SDL_GetPointerProperty(
        SDL_GetWindowProperties(sw), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    seen.log.clear();
    in.poll();
    const LPARAM down = 1 | (0x4D << 16) | (1 << 24); // VK_RIGHT: scan code 0x4D, extended
    SendMessageW(hwnd, WM_KEYDOWN, VK_RIGHT, down);
    SendMessageW(hwnd, WM_KEYUP, VK_RIGHT, down | (LPARAM(1) << 30) | (LPARAM(1) << 31));
    view.processUIEvents();
    bool sdl_right = false;
    for (const cvc::gl::InputEvent &e : in.poll())
      sdl_right |= e.kind == cvc::gl::InputEvent::Kind::KeyDown && e.key == "Right";
    chk(hwnd && seen.has("key:Right") && sdl_right,
        "a key message to SDL's window reaches VTK (Right) and SdlInput");
  }
#endif

  in.shutdown();
  seen.log.clear();
  key(id, SDLK_RIGHT, true);
  view.processUIEvents();
  chk(seen.has("key:Right") && in.poll().empty(), "after shutdown() VTK alone gets keys");

  // VTK's own window, as without SDL: SdlInput reads VTK's key events.
  setenv_("CVCGL_SDL_WINDOW", "0");
  {
    cvc::gl::SceneGraph sg2(app, "sdl_attach_vtk");
    cvc::gl::SceneRenderer vtkView(sg2, 240, 160, /*offscreen=*/false, "vtk");
    vtkView.render();
    vtkRenderWindow *vw = vtkView.renderWindow();
    chk(vw && vw->GetInteractor() && std::string(vw->GetClassName()) != "SdlGLRenderWindow",
        std::string("with $CVCGL_SDL_WINDOW=0 the window is VTK's (") +
            (vw ? vw->GetClassName() : "none") + ")");
#ifdef _WIN32
    // A held key repeats.
    const HWND hwnd = vw ? static_cast<HWND>(vw->GetGenericWindowId()) : nullptr;
    cvc::gl::SdlInput vk;
    chk(hwnd && vk.attach(vw), "and SdlInput takes VTK's keys");
    const LPARAM leftDown = 1 | (0x4B << 16) | (1 << 24);
    SendMessageW(hwnd, WM_KEYDOWN, VK_LEFT, leftDown);
    SendMessageW(hwnd, WM_KEYDOWN, VK_LEFT, leftDown | (LPARAM(1) << 30));
    SendMessageW(hwnd, WM_KEYUP, VK_LEFT, leftDown | (LPARAM(1) << 30) | (LPARAM(1) << 31));
    std::string seq;
    for (const cvc::gl::InputEvent &e : vk.poll())
      seq += std::string(e.kind == cvc::gl::InputEvent::Kind::KeyDown ? "down" : "up") + ":" +
             e.key + (e.repeat ? "(repeat)" : "") + " ";
    chk(seq == "down:Left down:Left(repeat) up:Left ", "a held key repeats, then goes up: " + seq);
#endif
  }
  setenv_("CVCGL_SDL_WINDOW", "");

  std::printf("cvcgl_sdl_attach: %s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
#endif
}
