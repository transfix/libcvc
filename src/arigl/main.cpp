/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// arigl — the GL Ariadne runtime: run a .ari document over cvcGL (VTK + ImGui). `ari` is the
// GL-free core runtime and `arisrv` the headless server; arigl is the one that draws a 3D scene.
//
//   arigl run      [flags] doc.ari [document args...]
//   arigl snapshot [flags] doc.ari [document args...]
//   arigl check    [flags] doc.ari
//
// In the browser shell (arigl-web, web/arigl-web.html) doc.ari is a URL: arigl fetches it and the
// files it imports first (cvc/ariadne/web_document.h).
//
// By default the document runs in a real window with a GL context: its widgets are ImGui over the
// VTK scene. With --terminal it runs in the terminal instead: the widgets go through libcvc's
// terminal backends (FTXUI, or --backend tvision) and the scene is rendered offscreen and drawn
// behind them (cvc::gl::ariadne::TerminalScene).
//
// The flags are the ones every Ariadne runtime takes (host_cli.h) plus --terminal, and they come
// BEFORE the document path. Everything after it belongs to the document (doc_args.h): it reads it
// as argv, or declares an args: block (`arigl run doc.ari --help` then shows its options).
//
// run ends on a "quit" action (a menu item with `on: quit`, or a program calling (quit [code]),
// whose code is the exit status of run, snapshot and check), when the
// window closes, or on Ctrl-C in the terminal. OS signals (SIGTERM, SIGHUP, SIGINT, SIGQUIT,
// SIGUSR1/2) go to the document's on_signal: in both modes; one it does not handle ends the run
// with exit status 128 + the signal number.
// snapshot renders N frames, paced like run so a live stream delivers into them (a window's scene
// clock steps a fixed 1/30 s a frame, not the wall time, so its frames are reproducible): in a
// window, offscreen at --width x --height pixels (default 1024 x 768), writing the last one to
// --png FILE; with --terminal, the last frame as text (--ansi keeps its colours), plus the rendered
// scene as --png if given. In a window, --seconds S runs the scene clock S seconds instead, at
// --fps frames a second (30 by default), each frame exactly 1/fps of scene time whatever the wall
// time; --mp4 FILE records those frames as a video (gla::record_frames, cvc::media::VideoWriter:
// in process through cvcMedia's FFmpeg, else an ffmpeg program on PATH).
// check loads the document as run would, offscreen, and prints its warnings.
//
// run in a window adds a Settings menu after the document's own (the scene's shadows, grid, axis
// and bounding boxes).
//
// The Ariadne shell (docs/roadmap/ARIADNE_SHELL.md SH10): `arigl --shell [catalog]` runs
// cvc://components/shell.ari on a catalog of documents (gallery.h's format; by default
// $CVC_ARIGL_GALLERY's, else <prefix>/share/libcvc-examples/gallery.json), whose Apps menu loads
// each when it is picked. Natively $CVC_ARIGL_GALLERY makes run and snapshot of a document open the
// shell on its catalog, the document one of its applications (stage_shell). In the browser it still
// gives the old gallery's menu bar, the same for every document: Demos, Document (the document's
// own menus) and Settings, where a .ari demo picked from Demos replaces the running one and any
// other opens its page.
//
// The network is off unless a flag turns it on, in both modes and in the browser: --net,
// --net-allow ORIGIN, --net-policy FILE and --credential-store NAME|PATH (net_host.h;
// docs/ARIADNE.md §10.3). In a browser --net alone lets the document reach the page's own origin.
// With it on, snapshot (in a window or with --terminal) waits after its frames until the
// document's requests have come back and its programs are idle (at most --settle seconds, 10 by
// default).

#include <algorithm>
#include <cctype> // std::isalnum / std::isdigit — sanitize the conference node id
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib> // std::getenv — the conference relay / room / name come from the environment
#include <cstring> // std::memcpy — a peer's f32 mic chunk out of its payload
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/bind.h> // read_or: the avatar's walk keys, from the state tree
#include <cvc/ariadne/conference/relay_session.h> // a document's relay: block and --relay
#include <cvc/ariadne/controls.h> // the control schemes: walk, car, boat (section 18.6)
#include <cvc/ariadne/doc_args.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/host_cli.h>
#include <cvc/ariadne/host_info.h>
#include <cvc/ariadne/host_signals.h>
#include <cvc/ariadne/host_warnings.h>
#include <cvc/ariadne/keys.h>   // split_keys, MouseControls
#include <cvc/ariadne/loader.h> // run_init — seed conf.room / conf.self before the first tick
#include <cvc/ariadne/media_player.h> // §5.13 the play policy (--media-play)
#include <cvc/ariadne/stream/stream_view.h>
#include <cvc/ariadne/tvision_backend.h>
#include <cvc/ariadne/uri.h>            // register_cvc_uri_handler: the Network cache window
#include <cvc/ariadne/uri_http_cache.h> // has_http_cache: Settings > Network cache...
#include <cvc/ariadne/web_document.h>   // arigl-web: a document named by URL
#include <cvc/core/app.h>
#include <cvc/core/process.h> // self_path: the examples' catalog beside arigl (--shell)
#include <cvc/media/player.h> // cvcMedia's FFmpeg + SDL3 player for video: / audio:
#include <cvc/net/browser.h>
#include <filesystem> // --shell: the shell document and its catalog
#include <random>     // std::random_device — the conference node id's per-launch suffix
#include <set>
#include <sstream> // arigl info: the GL report, line by line
#if CVC_ENABLE_WS || CVC_ENABLE_GRPC
// Conference mode: a state transport joins a hosted room, chosen by the relay URL scheme —
// ws://|wss:// (WebSocket, what browsers dial; the host page sets wss://<page-origin>/…) or grpc://
// (native gRPC). register_conference supplies the room verbs and the shard/transport are wired here
// in the host; both transports carry the canonical media_frame and interop via the relay's router.
#include <cvc/ariadne/conference/avatar_panel.h>    // the Avatar window: settings, energy, ledger
#include <cvc/ariadne/conference/room_aoi.h>        // the relay's AOI params -> peers' audio gain
#include <cvc/ariadne/conference/room_calls.h>      // room-call: the relay's functions
#include <cvc/ariadne/conference/room_intrinsics.h> // room_join, room_reassert (after a reconnect)
#include <cvc/ariadne/conference/room_lane.h>       // the fast lane (CVC_ARIADNE_LANE=1)
#include <cvc/ariadne/conference/room_net.h>        // our link quality + voice activity to the room
#include <cvc/ariadne/conference/voice_monitor.h>   // the Audio window: jitter buffers
#include <cvc/ariadne/holon.h>                 // the client replica of the room holon (avatars, H1)
#include <cvc/ariadne/holon_sync.h>            // client_pump / propose_intent over the room tree
#include <cvc/ariadne/stream/frame.h>          // frame_ptr — forward the local camera/mic streams
#include <cvc/ariadne/stream/stream.h>         // stream::open — per-peer decode proxies
#include <cvc/ariadne/stream/stream_channel.h> // subscribe / publish_external
#include <cvc/ariadne/stream/stream_registry.h> // look up the local camera/mic streams by token
#include <cvc/core/clock_driver.h>        // one-advance-per-frame fan-out over the world_clock
#include <cvc/core/world_clock.h>         // app.world_clock().t() — the common media timestamp
#include <cvc/gl/LodGraphicsNode.h>       // lod_stats — the room's LOD selection, logged
#include <cvc/gl/ariadne/room_view.h>     // the room scene + avatar markers in the 3D view
#include <cvc/gl/capture/audio_source.h>  // list_audio_capture_devices — mic picker
#include <cvc/gl/capture/camera_source.h> // list_cameras — camera picker
#include <cvc/gl/playback/audio_output.h> // open_audio_output — play each peer's mic
#include <cvc/media/media_frame.h>        // cvc::media_frame — the canonical media frame
#include <cvc/media/media_opus.h>         // our mic in Opus, and peers' Opus mics decoded
#include <cvc/media/voice_mixer.h>        // peers' voices: a jitter buffer each, one mix
#include <cvc/media/web_audio.h>          // a browser's audio clock: mic and mix off frames
#include <cvc/net/fast_lane_rtc.h>        // fast_lane_rtc_available
#include <cvc/state/state.h>              // cvc::state::instance — conference media state keys
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_device_key.h> // load_device_seed, state_device_signer
#include <cvc/state/state_identity.h>   // default_device_id, valid_room_token
#if CVC_ENABLE_WS
#include <cvc/state/state_transport_ws.h>
#endif
#if CVC_ENABLE_GRPC
#include <cvc/state/state_transport_grpc.h>
#endif
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <iterator> // std::make_move_iterator — requeue the frames the audio tick leaves
#include <map>
#include <mutex>
#include <optional>
#endif
#ifdef __EMSCRIPTEN__
#include <cvc/gl/state_publisher.h> // single-thread wasm: flush the publisher at frame cadence
#include <emscripten.h>             // emscripten_sleep — yield the asyncify loop to the browser
// The frame loop's yield to the browser (Asyncify): until its next animation frame, so each frame
// is drawn just after a display refresh and stays up for whole refreshes. A 0 ms timer runs the
// loop out of step with the display: on a 144 Hz screen frames stay up for one, two or three
// refreshes unevenly, and the view judders as the mouse turns it. A hidden tab draws no animation
// frames; there the timer (100 ms, which the browser stretches to about a second) keeps the loop,
// and the room's link, going.
// clang-format off: a JavaScript body
EM_ASYNC_JS(void, arigl_wait_frame, (), {
  await new Promise(function(resolve) {
    var done = false, timer = 0;
    var go = function() {
      if (done)
        return;
      done = true;
      clearTimeout(timer);
      resolve();
    };
    timer = setTimeout(go, 100);
    requestAnimationFrame(go);
  });
});
// clang-format on
#endif
#include "gallery.h" // the Demos menu over $CVC_ARIGL_GALLERY

#include <cvc/gl/CameraController.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/SdlGamepad.h>
#include <cvc/gl/SdlInput.h>
#include <cvc/gl/Settings.h> // UiSettings: the overlay's UI size, for the Controls window
#include <cvc/gl/StageLighting.h>
#include <cvc/gl/TouchGestures.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#ifdef CVC_ARIADNE_PYTHON
#include "python_engine.h" // ariglx: the embedded Python (src/ariadne_python)
#ifdef CVC_ARIADNE_WASM
#include "wasm_engine.h" // ariglx: WebAssembly guests (src/ariadne_wasm)

#include <cvc/ariadne/script_engine.h>
#endif

#include <functional>
#endif
#include <cvc/gl/ariadne/TerminalScene.h>
#include <cvc/gl/ariadne/bundles.h>
#include <cvc/gl/ariadne/record.h> // snapshot --mp4 / --seconds: the scene on its clock, recorded
#include <cvc/gl/ariadne/scene_panels.h>
#include <cvc/gl/ariadne/scene_realize.h>
#include <cvc/gl/ariadne/stream_view_widget.h> // jpeg_frame_decoder
#include <cvc/image/image.h>
#include <exception>
#include <memory>
#include <string>
#include <thread>
#include <utility> // std::exchange
#include <vector>
#include <vtkRenderWindow.h> // arigl info: the GL it renders with

namespace {

namespace ari = cvc::ariadne;
namespace gla = cvc::gl::ariadne;

const char *const kDefaultPrefix = "ui.docs.ari"; // the same root ari uses, in both modes

// The scripting engines arigl_main() makes before any app or runtime, so they outlive every
// runtime they are lent, handed down to the runs that lend them. Nothing in arigl itself.
struct Scripting {
#ifdef CVC_ARIADNE_PYTHON
  ari::python::Engine *python = nullptr; // ariglx's Python
#ifdef CVC_ARIADNE_WASM
  // The WebAssembly guests' engine (src/ariadne_wasm): use_script_engine registers it on each
  // runtime's app. Null when its runtime could not start: documents then load without their
  // wasm: blocks run.
  std::shared_ptr<cvc::ariadne::ScriptEngine> wasm;
#endif
#endif
};

#ifdef CVC_ARIADNE_PYTHON
constexpr const char *kRuntimeName = "ariglx"; // arigl with an embedded Python

#ifdef CVC_ARIADNE_WASM
// The WebAssembly guests' engine, or null (and why, on stderr) when its runtime could not start.
std::shared_ptr<cvc::ariadne::ScriptEngine> make_wasm_guests() {
  std::string error;
  std::shared_ptr<cvc::ariadne::ScriptEngine> engine = cvc::ariadne::wasm::make_engine(error);
  if (!engine)
    std::fprintf(stderr, "%s: no WebAssembly guests: %s\n", kRuntimeName, error.c_str());
  return engine;
}
#endif

// Lend a window's app, document runtime and GL objects to the Python (_arihost), for the life of
// the loan: the document's python: block runs at load, and a Python program's Host() adopts them.
// `loop` is what the program's host.run() runs.
ari::python::Attachment lend_python(const Scripting &scripting, cvc::app &app, gla::AriRuntime &rt,
                                    cvc::gl::SceneRenderer &view, cvc::gl::CameraController &cam,
                                    cvc::gl::ImGuiOverlay &ui, const char *mode,
                                    std::function<int()> loop) {
  ari::python::HostHandles h;
  h.app = &app;
  h.runtime = &rt.app_runtime();
  h.mode = mode;
  h.ari_runtime = &rt;
  h.view = &view;
  h.camera = &cam;
  h.overlay = &ui;
  h.run_loop = std::move(loop);
  h.in_frame = [&rt] { return rt.in_frame(); }; // host.run() from a frame's hook: refused
  ari::python::Attachment lent = scripting.python->attach(h);
#ifdef CVC_ARIADNE_WASM
  if (scripting.wasm)
    rt.app_runtime().use_script_engine(
        scripting.wasm); // and its wasm: block, after the python: one
#endif
  return lent;
}

// ... and a terminal's (no GL objects: a Python program runs in a window).
ari::python::Attachment lend_python(const Scripting &scripting, cvc::app &app, ari::AppRuntime &rt,
                                    const char *mode) {
  ari::python::HostHandles h;
  h.app = &app;
  h.runtime = &rt;
  h.mode = mode;
  ari::python::Attachment lent = scripting.python->attach(h);
#ifdef CVC_ARIADNE_WASM
  if (scripting.wasm)
    rt.use_script_engine(scripting.wasm);
#endif
  return lent;
}

// A Python program in place of the document: ariglx run app.py.
bool is_python_program(const std::string &doc) {
  return doc.size() > 3 && doc.compare(doc.size() - 3, 3, ".py") == 0;
}
#else
constexpr const char *kRuntimeName = "arigl";
#endif

// Errors, warnings and info only (level L prints when L < log_verbosity), as the native examples
// do; $CVC_LOG_VERBOSITY overrides it (6 = every debug line). The debug lines cost: on wasm each is
// a console call, and the water's transfer function alone logs a dozen every few frames.
void set_log_verbosity(cvc::app &app) {
  const char *v = std::getenv("CVC_LOG_VERBOSITY");
  app.properties("system.log_verbosity", v && *v ? v : "2");
}

int usage(int code) {
  std::fprintf(code ? stderr : stdout,
               "usage: arigl run|snapshot|check [flags] doc.ari [document args...]\n"
               "       arigl info [--terminal] [--json] [--functions] [--backend B]\n"
               "\n"
               "flags (before the document):\n"
               "  --terminal             run in the terminal, the scene drawn behind the widgets\n"
               "  --world-thread         run: step the scene's world on a thread of its own, in a\n"
               "                         local holon (not in a browser, or with --terminal)\n"
               "%s"
               "\n"
               "A window by default (ImGui over the VTK scene). snapshot renders offscreen: write\n"
               "it with --png FILE, or with --terminal print it as text. Everything after the\n"
               "document path is the document's own: it reads it as argv, or declares an args:\n"
               "block (then `arigl run doc.ari --help` shows its options).\n"
               "\n"
               "snapshot --mp4 FILE --seconds S records a video: S seconds of the scene running\n"
               "on its clock (physics, water, clouds), --fps frames a second (default 30) at\n"
               "--width x --height, each frame 1/fps of scene time however long it takes to\n"
               "render. H.264 where this build's FFmpeg has an H.264 encoder, else an ffmpeg\n"
               "program on PATH, else MPEG-4 Part 2; --png FILE also writes the last frame.\n"
               "\n"
               "info prints what this host provides, in a window or with --terminal: the GL it\n"
               "renders with, the terminal (size, colours, kitty / Sixel), what libcvc was built\n"
               "with, the capabilities a document's requires: and (has? ...) see, and how many\n"
               "functions programs can call (--functions lists them; --json prints JSON).\n"
               "\n"
               "arigl --shell [catalog] [shell args...] (or run|snapshot|check [flags] --shell\n"
               "...) runs the Ariadne shell (cvc://components/shell.ari) on a catalog of\n"
               "documents (gallery.json; by default CVC_ARIGL_GALLERY's, else the examples'\n"
               "installed one): its Apps menu lists them, loads one when it is picked, and\n"
               "runs several at once, each closed again to free it. With CVC_ARIGL_GALLERY\n"
               "naming a catalog, run and snapshot of a document open the shell on it, with\n"
               "the document opened as one of its applications.\n"
               "\n"
               "The network is off unless --net, --net-allow, --net-policy, --credential-store\n"
               "or --credential-env turns it on. Then the document may reach only the origins\n"
               "allowed (in a browser, the page's own origin too), and sign-in tokens stay with\n"
               "arigl: a request names one (auth:, a credential value), it never sees it.\n"
               "With it on, snapshot waits after its frames until the document's requests are\n"
               "back and its programs idle (at most --settle S seconds, 10 by default).\n",
               ari::host_flags_help().c_str());
#ifdef CVC_ARIADNE_PYTHON
  std::fputs("\n"
             "ariglx is arigl with an embedded Python (with pycvc, pycvc_gl, numpy and the\n"
             "packages beside it):\n"
             "  ariglx run|snapshot|check [flags] app.py [program args...]\n"
             "      runs a Python program in place of the document, in a window (snapshot:\n"
             "      offscreen): pycvc.ari.Host() adopts this window, loads a document,\n"
             "      and runs it (host.run(), or by returning)\n"
             "  ariglx python [python args...]\n"
             "      the embedded interpreter as a plain python3 (a REPL, -c, -m, a script)\n"
             "A document's python: block runs at load, and the functions it exports are the\n"
             "document's to call; requires: python (or python.numpy, ...) says it needs them.\n",
             code ? stderr : stdout);
#endif
  return code;
}

// Load the document. Returns -1 to carry on, else the exit status: 0 after printing the
// document's --help, 2 for arguments it does not accept, 1 for a failed load.
template <class Runtime> int load_document(Runtime &rt, const ari::HostOptions &o) {
  std::vector<std::string> warnings;
  try {
    warnings = rt.load(o.doc);
  } catch (const ari::document_args_error &e) {
    if (e.help) {
      std::fputs(e.usage.c_str(), stdout);
      return 0;
    }
    std::fprintf(stderr, "arigl: %s: %s\n", o.doc.c_str(), e.what());
    const std::string note = ari::misplaced_flag_note("arigl", o.doc_args);
    if (!note.empty())
      std::fprintf(stderr, "%s\n", note.c_str());
    std::fprintf(stderr, "\n%s", e.usage.c_str());
    return 2;
  } catch (const std::exception &e) {
    std::fprintf(stderr, "arigl: %s\n", e.what());
    return 1;
  }
  for (const std::string &w : warnings)
    std::fprintf(stderr, "arigl: warning: %s\n", w.c_str());
  return -1;
}

void print_warnings(std::vector<std::string> warnings) {
  for (const std::string &w : warnings)
    std::fprintf(stderr, "arigl: warning: %s\n", w.c_str());
}

// The relay the document joins (relay_session.h; ARIADNE.md §9.8.3): its relay: block, or --relay,
// as ari joins one, so its room-call reaches a server's functions and the namespaces it subscribes
// to are mirrored into its tree. Conference mode (CVC_ARIADNE_RELAY) owns the link to the relay
// when it is on: then the block is read and nothing more. Null after saying why when the flags are
// wrong (exit 2).
std::shared_ptr<cvc::ariadne::conference::relay_session>
attach_document_relay(cvc::app &app, ari::AppRuntime &rt, const ari::HostOptions &o,
                      bool conference) {
  if (conference && !o.relay.empty())
    std::fprintf(stderr,
                 "arigl: --relay: CVC_ARIADNE_RELAY's conference holds the relay link; "
                 "not joining %s\n",
                 o.relay.c_str());
  std::string error;
  const bool join = !conference && o.command != "check" && o.command != "info";
  auto relay = cvc::ariadne::conference::attach_host_relay(
      app, rt, o, kRuntimeName, join, error,
      [](const std::string &n) { std::fprintf(stderr, "%s: %s\n", kRuntimeName, n.c_str()); });
  if (!relay)
    std::fprintf(stderr, "arigl: %s\n", error.c_str());
  return relay;
}

void note_misplaced(const ari::AppRuntime &rt, const ari::HostOptions &o) {
  if (rt.has_args_block())
    return;
  const std::string note = ari::misplaced_flag_note("arigl", o.doc_args);
  if (!note.empty())
    std::fprintf(stderr, "%s\n", note.c_str());
}

// --graphics MODE -> how a terminal draws images (host_cli has checked MODE).
ari::FtxuiBackend::Options::ImageColor image_mode(const std::string &s) {
  using Mode = ari::FtxuiBackend::Options::ImageColor;
  if (s == "kitty")
    return Mode::Kitty;
  if (s == "sixel")
    return Mode::Sixel;
  if (s == "iterm")
    return Mode::Iterm;
  if (s == "color")
    return Mode::Color;
  if (s == "mono")
    return Mode::Mono;
  return Mode::Auto;
}

// --image NAME=FILE: publish each picture for the document's image: widgets, read with app's image
// handlers. False on a bad file.
template <class Backend>
bool publish_images(cvc::app &app, Backend &backend, const ari::HostOptions &o) {
  for (const auto &[name, file] : o.images) {
    try {
      backend.set_image(name, cvc::image::load(app, file));
    } catch (const std::exception &e) {
      std::fprintf(stderr, "arigl: --image %s: %s\n", file.c_str(), e.what());
      return false;
    }
  }
  return true;
}

// A snapshot's frames run at the interactive loop's rate (--fps, else 20 a second), so a live
// stream's producer has time to deliver frames into them. The window's scene clock steps a fixed
// 1/30 s a frame (--seconds: 1/fps).
std::chrono::duration<double> snapshot_period(const ari::HostOptions &o) {
  return std::chrono::duration<double>(1.0 / (o.fps > 0 ? o.fps : 20));
}

// Settings' item that opens the Controls window AppRuntime puts in every document (its keys, and
// the camera's mouse settings).
ari::Widget keys_menu_item() {
  return ari::menu_toggle("Controls...", std::string("tree.") + ari::kKeysWindow + ".open");
}

// Settings' item that shows or hides the tray's clock (§5.22): the key the runtime reads, seeded
// from the document's `clock:` or the host's default before the menu can seed it.
ari::Widget clock_menu_item() { return ari::menu_toggle("Show clock", "ariadne.tray.clock", true); }
// §5.24 the tray's bell, which shows while the notification feed has entries.
ari::Widget bell_menu_item() {
  return ari::menu_toggle("Show notifications", "ariadne.tray.bell", true);
}

// The app's HTTP cache (enable_net's), for every document, whatever it shows: Settings' Network
// cache... item, and the window it opens (components/http_cache.ari, which the host puts in each
// document, closed until asked for). Nothing while the network is off, or when the component
// cannot be found or loaded (said on stderr).
constexpr const char *kHttpCacheWindow = "http_cache";

bool add_http_cache_window(cvc::app &app, ari::AppRuntime &rt,
                           const std::vector<std::string> &component_paths) {
  if (!ari::has_http_cache(app))
    return false;
  ari::register_cvc_uri_handler(app, component_paths); // load() registers it again, the same
  ari::LoadResult lr = ari::load_string(
      app, std::string("import: cvc://components/http_cache.ari\nwindows:\n  - include: ") +
               kHttpCacheWindow + "\n");
  if (lr.ok)
    for (ari::Widget &w : lr.root.children)
      if (w.kind == ari::Kind::Window) {
        rt.set_host_windows({std::move(w)});
        return true;
      }
  std::fprintf(stderr, "arigl: no Network cache window: %s\n",
               lr.ok ? "components/http_cache.ari has no window" : lr.error.c_str());
  return false;
}

ari::Widget http_cache_menu_item() {
  return ari::menu_toggle("Network cache...", std::string("tree.") + kHttpCacheWindow + ".open");
}

// The camera's mouse settings and distance, for the Controls window: it reads them from its own
// state. Mouse look needs a mouse: a touch screen keeps dragging (a tap there must stay a tap on
// the scene).
ari::MouseControls camera_mouse(const cvc::gl::CameraController &cam, bool touch, bool room,
                                const std::string &doc_prefix) {
  const std::string at = "/" + cam.stateName() + ".settings.";
  ari::MouseControls m;
  if (!touch) {
    m.look = at + "mouse_look";
    m.note = room ? "Mouse look: the mouse aims and W walks where you aim, through your own eyes\n"
                    "or over your shoulder. Click the scene to start, Esc to get the mouse back.\n"
                    "Drag to look: click the floor to face it."
                  : "Mouse look: the mouse aims the camera where it stands, W/S move along the\n"
                    "aim, A/D strafe, Space/Ctrl rise and sink. Click the scene to start, Esc to\n"
                    "get the mouse back.";
  }
  if (room && !touch) // mouse look at our own eyes, or over our shoulder (section 18.6)
    m.first_person = at + "first_person";
  if (room) { // in drag to look (a touch screen's only look)
    m.steer = at + "primary_drag_steers";
    m.steer_label = touch ? "Drag the floor to face it (two fingers look around)"
                          : "Drag the floor to face it (right drag looks around)";
  }
  m.sensitivity = at + "mouse_sensitivity";
  m.invert_y = at + "invert_pitch";
  m.invert_x = at + "invert_yaw";
  // The orbit's distance: Orbit's alone (Fly, Track and Map have none), from a metre to a world
  // seen whole. Framing sets it from the scene (about 1.9 km for terrain_lab's 1.2 km world),
  // which the old 1.5-40 m range, made for a room's avatar, could not show or reach. A room keeps
  // that range.
  m.distance = "/" + cam.stateName() + ".orbit.distance";
  // The predicate reads under the document's prefix (the read lane's root), as the camera is.
  const std::string cam_path = cam.stateName();
  if (!doc_prefix.empty() && cam_path.compare(0, doc_prefix.size() + 1, doc_prefix + ".") == 0)
    m.distance_when =
        "(= (state-get \"" + cam_path.substr(doc_prefix.size() + 1) + ".mode\") \"0\")";
  if (!room) {
    m.distance_lo = 0.5;
    m.distance_hi = 50000.0;
    m.distance_log = true;
  }
  return m;
}

// The camera's keys, for the Controls window: the camera reads them from its own state
// (<viewer>.camera.keys.<action>), so the bindings have no `on`.
std::vector<ari::KeyBinding> camera_keys(const cvc::gl::CameraController &cam) {
  const std::string at = "/" + cam.stateName() + ".keys.";
  const std::string group = "Camera";
  std::vector<ari::KeyBinding> keys;
  for (const auto &[key, label] :
       std::vector<std::pair<const char *, const char *>>{{"forward", "Move forward"},
                                                          {"backward", "Move back"},
                                                          {"strafe_left", "Move left"},
                                                          {"strafe_right", "Move right"},
                                                          {"up", "Fly up / zoom out"},
                                                          {"down", "Fly down / zoom in"},
                                                          {"sprint", "Move faster"},
                                                          {"toggle_mode", "Orbit / fly"},
                                                          {"release_pointer", "Free the mouse"},
                                                          {"home", "Reset the view"}})
    keys.push_back({std::string("camera_") + key, label, group, {}, "", at + key});
  return keys;
}

// What we control in a room has a scheme of its own (cvc/ariadne/controls.h; ARIADNE_WORLDS.md
// section 18.6): walking, a car, a boat, each with its own keys. They live beside the camera's,
// under the viewer that walks the avatar, each action one key or more: walking's at
// <viewer>.avatar.keys.<action> (where they always were), the vehicles' at
// <viewer>.controls.<scheme>.<action>.
std::string controls_path(const cvc::gl::SceneRenderer &view, const std::string &scheme) {
  const std::string viewer = view.scene().getStatePrefix() + ".viewers." + view.name();
  return scheme == "walk" ? viewer + ".avatar.keys." : viewer + ".controls." + scheme + ".";
}
// A scheme's gamepad bindings, where they differ from its defaults (controls.h):
// <viewer>.pad.<scheme>.<action>, each one input or more.
std::string pad_path(const cvc::gl::SceneRenderer &view, const std::string &scheme) {
  return view.scene().getStatePrefix() + ".viewers." + view.name() + ".pad." + scheme + ".";
}
std::vector<ari::KeyBinding> avatar_keys(const cvc::gl::SceneRenderer &view) {
  std::vector<ari::KeyBinding> keys;
  for (const cvc::ariadne::control_scheme &s : cvc::ariadne::default_control_schemes()) {
    const std::string at = "/" + controls_path(view, s.id);
    const std::string group = s.id == "walk"  ? "Avatar (mouse look: walk where you aim)"
                              : s.id == "car" ? "Driving a car"
                                              : "Driving a boat";
    // walk's ids are the ones they always had (avatar_<action>); the vehicles' by scheme.
    const std::string id = s.id == "walk" ? std::string("avatar_") : s.id + "_";
    for (const cvc::ariadne::control_action &a : s.actions)
      keys.push_back({id + a.id, a.label, group, a.binding.keys, "", at + a.id, a.binding.pad,
                      "/" + pad_path(view, s.id) + a.id});
  }
  return keys;
}

// The SDL-free cvc::gl::InputEvent, as the runtime's cvc::ariadne::InputEvent.
ari::InputEvent to_ari(const cvc::gl::InputEvent &e) {
  ari::InputEvent a;
  using GK = cvc::gl::InputEvent::Kind;
  using AK = ari::InputEvent::Kind;
  switch (e.kind) {
  case GK::KeyDown:
    a.kind = AK::KeyDown;
    break;
  case GK::KeyUp:
    a.kind = AK::KeyUp;
    break;
  case GK::MouseMove:
    a.kind = AK::MouseMove;
    break;
  case GK::MouseButtonDown:
    a.kind = AK::MouseButtonDown;
    break;
  case GK::MouseButtonUp:
    a.kind = AK::MouseButtonUp;
    break;
  case GK::MouseWheel:
    a.kind = AK::MouseWheel;
    break;
  }
  a.key = e.key;
  a.mods = e.mods;
  a.repeat = e.repeat;
  a.x = e.x;
  a.y = e.y;
  a.dx = e.dx;
  a.dy = e.dy;
  a.button = e.button;
  a.clicks = e.clicks;
  return a;
}

// ── conference mode (optional) ───────────────────────────────────────────────────────────────────
// Enabled when CVC_ARIADNE_RELAY is set in the environment: the browser host page sets it to
// wss://<page-origin>/cyprty-ws (so the deployed client auto-connects to its own server), native
// tests set it to ws://host:port. register_conference supplies the room verbs (room-join/roster);
// the shard + WebSocket transport are owned here and pumped each frame. A plain local .ari run just
// leaves CVC_ARIADNE_RELAY unset and never touches any of this.
struct ConferenceSession {
#if CVC_ENABLE_WS || CVC_ENABLE_GRPC
  // shard is declared BEFORE the transport so the transport (whose destructor stops its reader) is
  // torn down first.
  std::unique_ptr<cvc::state_cluster_shard> shard;
#if CVC_ENABLE_WS
  std::unique_ptr<cvc::state_transport_ws> ws_; // dialed for a ws://|wss:// relay (browsers)
#endif
#if CVC_ENABLE_GRPC
  std::unique_ptr<cvc::state_transport_grpc> grpc_; // dialed for a grpc:// relay (native)
#endif
  // The chosen transport, held via the base for the shared ops (register_shard / pump_all). The
  // media send and stop go through the concrete via these wrappers (publish_media_frame / stop are
  // not on the base interface). Exactly one of ws_/grpc_ is set; tp_ points at it.
  cvc::state_transport *tp_ = nullptr;
  std::function<void(const cvc::media_frame &)> send_media_;
  std::function<void()> stop_;
  bool active = false;
  // room-call (room_calls.h): the document's calls of the relay's functions. After the shard, so it
  // unsubscribes from the shard's bus first.
  std::shared_ptr<cvc::ariadne::conference::room_call_client> calls_;
  // The fast lane (CVC_ARIADNE_LANE=1; docs/roadmap/CONFERENCE_UNRELIABLE_TRANSPORT.md): poses and
  // media on an unreliable WebRTC data channel to the relay, offered over tp_. Declared after the
  // shard and the transports, so it goes first. Until it opens, and whenever it is down, everything
  // stays on tp_. Offered again every few seconds while down (three times, until it has opened
  // once).
  std::unique_ptr<cvc::ariadne::conference::room_lane_session> lane_;
  struct lane_retry {
    double next_s = 0.0; // offer again at or after this (steady_s)
    int offers = 0;      // offers since the connection was made
    bool opened = false; // it has opened at least once on this connection
  };
  lane_retry lane_retry_[2]; // by lane_role: pose, media

  // ── media plane (browser camera + mic over the WS control channel) ──
  cvc::app *app_ = nullptr;
  std::string pid_; // this participant's node id (== the room-join pid; stamps our outgoing frames)
  std::string
      prefix_;       // the document chroot prefix: host state access must prepend it so it reaches
                     // the SAME keys the .ari's (state-get/-set) do (which are prefix-relative)
  std::string room_; // the joined room id (conf.rooms.<room_>)

  // ── link quality + reconnect ──
  // Once a second: read our link to the relay (state_transport::link_reports -- the Ping/Pong
  // round trip and traffic both ways), publish it to the room as participants.<pid>.net.* so every
  // roster shows it next to our name, and show it in our own row (self.ping / self.down / self.up).
  // If the link is gone (the relay restarted, the network dropped, or a long-backgrounded tab was
  // reaped) or silent past kRelayIdleS (gone without closing), dial the relay again every few
  // seconds, and after reconnecting re-assert our presence for a few seconds (the relay marked us
  // as left; our write must land after its snapshot), and what we published (own_): a relay
  // removes a participant away past its grace, and its delete takes our copy too.
  std::string relay_url_;
  bool relay_grpc_ = false;
  bool ever_linked_ = false;
  double next_net_s_ = 0.0, next_reconnect_s_ = 0.0, rejoin_until_s_ = 0.0;
  cvc::ariadne::conference::room_own_leaves own_; // room_own_state before the redial; one outage
  cvc::state_link_rate_meter link_meter_; // our own row, each second
  // What the room gets, over room_net's net_publish_period_s.
  cvc::state_link_rate_meter publish_meter_;
  double next_publish_s_ = 0.0;

  // ── the room in 3D (H1 slice 6): the shared scene + avatars, third-person controls ──
  // A client replica of the room holon, kept in step with the replicated room tree by client_pump
  // each frame: our avatar predicted from our own intent, peers walked between the relay's pose
  // samples. room_view draws the server's scene + one marker per participant into the window's
  // SceneGraph; the camera orbits our avatar. Made by attach_view (window mode only); room_view_
  // is declared after holon_ and torn down first (stop()).
  std::unique_ptr<cvc::ariadne::holon> holon_;
  // The room's entities (the vehicles the relay's document runs; room_entities.h), played out from
  // the same pose snapshots by a holon of their own, and drawn by room_view.
  std::unique_ptr<cvc::ariadne::entity_playout> entities_;
  // The relay's world built from the same document, when this client holds it (OW5c): the statics
  // our walk is predicted against.
  cvc::ariadne::world_replica world_replica_;
  std::string world_status_;
  std::unique_ptr<gla::room_view> room_view_;
  // The Avatar window's model: our avatar's settings, energy budget and ledger, with their recent
  // history, published to the document as self.avatar.* (avatar_panel.h).
  cvc::ariadne::conference::avatar_panel avatar_panel_;
  cvc::gl::CameraController *cam_ = nullptr;
  cvc::ariadne::avatar_intent last_intent_; // the intent our avatar runs on (predicted with)
  cvc::ariadne::avatar_intent last_user_;   // what the keys + facing asked for last frame
  std::uint64_t proposed_tick_ = 0;         // the stamp of our last proposal (propose_intent)
  std::vector<std::string> drawn_pids_;     // avatars drawn at the last log (log on change)
  std::uint64_t logged_realigns_ = 0;       // holon clock re-alignments at the last log
  std::size_t logged_lod_builds_ = 0;       // LOD pyramid builds at the last log
  std::vector<int> logged_lod_rungs_;       // the LOD rung histogram at the last log
  double next_lod_log_s_ = 0.0;             // steady_s() before which the histogram is not logged
  bool framed_ = false;                     // camera framed on our avatar once
  double orbit_center_[3] = {0.0, 0.0, 0.0};
  // Our facing (radians about +Z from +X): WASD walk/strafe relative to it, a click on the scene
  // turns it toward the clicked ground point. Until the first click it follows the camera's heading
  // while no movement key is held (and holds still while one is), so W walks "into" the screen.
  double facing_yaw_ = 0.0;
  bool facing_chosen_ = false; // the user clicked to face (the facing is theirs from then on)
  // Our walk keys ask for the controller's walk_speed (the room's rules: walker@1's params), this
  // until the room says.
  static constexpr double kWalkSpeed = 2.0; // m/s
  static constexpr double kEyeHeight = 1.2; // orbit centre above the avatar's feet (m)
  // Mouse look (the Controls window; CameraController::setMouseLookEnabled): the camera aims, we
  // face where it does and walk that way. Turning proposes at most kTurnHz intents a second (a
  // key still proposes at once; our own avatar turns every frame), and the camera looks past our
  // right shoulder at a point ahead of us.
  // What we control (section 18.6): walking, or the vehicle the relay says we drive, each by its
  // own scheme; its keys as the Controls window has them (controls_path), held only in Orbit.
  cvc::ariadne::control_resolver controls_{cvc::ariadne::default_control_scheme("walk")};
  const cvc::gl::SceneRenderer *view_ = nullptr;
  // The first gamepad plugged in (OW6b): the same actions, on its sticks, triggers and buttons.
  // Played with, we face where the camera looks (as under mouse look) and the right stick turns
  // the camera, kPadLookDegS at a full push.
  cvc::gl::SdlGamepad *pad_ = nullptr; // the run loop's (gamepad()): none while the Controls
                                       // window waits for a button, so it moves nothing
  std::string pad_name_;               // the one logged as connected (log on change)
  static constexpr double kPadLookDegS = 150.0;
  std::uint64_t drive_answered_ = 0; // the relay's answer to our last ask that we have shown
  std::string drive_note_;           // a refusal, shown over us for a moment
  double drive_note_until_s_ = 0.0;
  static constexpr double kChaseS = 0.6;      // the chase camera's swing behind a moving vehicle
  static constexpr double kChaseSpeed = 1.0;  // m/s: slower, the camera orbits as you leave it
  static constexpr double kPromptAbove = 0.8; // the get-in prompt over a vehicle's roof (m)
  unsigned last_keys_ = 0;   // the scheme's keys held at the last proposal (a bit each)
  double next_turn_s_ = 0.0; // steady_s() before which a turn alone proposes nothing
  static constexpr double kTurnHz = 20.0;
  static constexpr double kShoulder = 0.45; // the pivot's offset to the right (m)
  static constexpr double kAimAhead = 4.0;  // and ahead of us: the crosshair's point (m)
  static constexpr double kAimEaseS = 0.2;  // the pivot's easing as mouse look turns on and off
  double aim_blend_ = 0.0;                  // 0 = the pivot on us, 1 = over the shoulder, ahead
  // First person under mouse look: the eyes a share of the body's height up, the camera this far
  // behind them (m); whether it is on, and the orbit's distance to go back to.
  static constexpr double kEyeShare = 0.92;
  static constexpr double kEyeBehind = 0.05;
  bool first_person_ = false;
  double third_distance_ = 0.0;
  // Drag to look: a drag on the floor steers us (CameraController::setPrimaryDragSteers). We face
  // the point under the pointer each time it moves; not nearer our feet than kSteerDeadZone, where
  // the direction swings wildly.
  bool steer_held_ = false;                     // a steering drag was held last frame
  int steer_x_ = 0, steer_y_ = 0;               // and where its pointer was
  static constexpr double kSteerDeadZone = 0.3; // m
  // Either look: the ground under us is the camera's floor (an eye that would go under it, looking
  // up, slides in instead), and an eye inside our own avatar hides it.
  double floor_z_ = -1e300;                       // the floor last given to the camera
  static constexpr double kFloorClearance = 0.25; // the eye's least height above the ground (m)
  static constexpr double kInsideRadius = 0.6;    // around our feet, and up to
  static constexpr double kInsideTop = 1.9;       // this high, the eye is inside our avatar (m)

  // Publish: forward the local camera (latest) and mic (ring) streams. The .ari puts their tokens
  // in "cam_token" / "mic_token". We re-stamp each outgoing frame with a COMMON host clock (one
  // reading per pump) so the receiver can A/V-sync them — the sources' own pts are on unrelated
  // clocks (SDL camera vs SDL audio vs synthetic), not comparable across streams.
  struct publisher {
    std::string key;   // state key holding the stream token
    std::string kind;  // "camera" | "mic"
    bool ring = false; // audio = ring (forward EVERY chunk in order); video = latest (freshest)
    std::string token; // current stream token
    std::shared_ptr<cvc::ariadne::stream::subscription> sub;
    std::int64_t last_seq = -1;
  };
  std::vector<publisher> pubs_;

  // Consume: peers' frames arrive on the ws reader -> inbox_; pump() routes them. Per peer we keep
  // a video decode proxy + a small pts-ordered buffer of video frames (so the display can lag to
  // the audio clock). Its mic does not wait for the frame (receive_voice, below), except where the
  // audio is on the frame's thread (audio_threads_ false): then it is in inbox_ too.
  std::mutex media_mu_;
  std::vector<cvc::media_frame> inbox_;
  // Avatar pose snapshots from the relay (room_pose_relay), queued on the transport's thread and
  // applied to the holon on the frame's (apply_pose_snapshot), through this connection's decoder.
  std::mutex poses_mu_;
  std::vector<cvc::pose_snapshot> pose_inbox_;
  cvc::ariadne::pose_stream_decoder pose_decoder_;
  // The pose lane's samples (room_lane_session decodes and acknowledges them as they arrive), for
  // the frame to apply the same way.
  std::vector<std::pair<std::uint64_t, std::vector<cvc::ariadne::pose_sample>>> lane_pose_samples_;
  struct vframe {
    double pts = 0.0;
    std::shared_ptr<std::vector<std::uint8_t>> bytes;
  };
  struct peer_media {
    std::unique_ptr<cvc::ariadne::stream::stream>
        video_proxy;         // what the peer's stream_view renders
    std::deque<vframe> vbuf; // buffered video frames awaiting their audio-synced display time
    double shown_pts = -1.0; // pts of the frame currently injected into video_proxy
    // From its voice_rx (take_voice), once a frame:
    double last_audio_pts = -1.0;   // world-clock stamp of this peer's last audio chunk
    double last_audio_wall = -1.0;  // steady_s() when that chunk arrived (-1: none yet)
    std::uint64_t audio_chunks = 0; // its chunks received
    bool has_audio = false; // video display follows this peer's audio clock while it is fresh
    // Per-peer LOCAL controls (this client's mix only — never sent to the peer, never change their
    // capture). Driven by the user-list window; applied in mix_audio / sync_and_show.
    float volume = 1.0f;      // playback gain in our mix (slider; 1 = unity)
    bool audio_muted = false; // muted in our mix (we skip their audio)
    bool video_muted = false; // hidden locally (we stop advancing their video)
    double talk_until = 0.0; // wall time until which this peer counts as "talking" (name highlight)
    cvc::voice_mixer::peer_stats voice_logged; // its jitter buffer's counters at the last log
  };
  std::map<std::string, peer_media> peers_; // keyed by origin pid

  // Peers' voices as they arrive (receive_voice). Natively a peer's mic chunk is decoded and pushed
  // to its jitter buffer in voice_ on the thread it arrives on: the transport's reader, or the
  // lane's. So a long frame does not keep audio from the buffers, which the device drains on its
  // own thread. voice_rx_mu_ covers the decoders and each peer's counters below: the connection
  // and the lane can both deliver one peer's packets, and its decodes and pushes must stay in
  // order. The frame takes the counters into peers_ (take_voice), for the talk highlight and the
  // A/V clock. Where the audio is on the frame's thread (audio_threads_ false), the frame receives
  // the mic from inbox_ itself.
  struct voice_rx {
    std::unique_ptr<cvc::opus_decoder> opus; // this peer's Opus mic (a decoder per peer: stateful)
    std::int64_t opus_seq = -1;              // the last Opus packet's seq, for loss concealment
    double last_pts = -1.0;                  // world-clock stamp of its last audio chunk
    double last_wall = -1.0;                 // steady_s() when that chunk arrived
    double talk_until = 0.0;                 // steady_s() until which it counts as "talking"
    std::uint64_t chunks = 0;                // its chunks received
  };
  std::mutex voice_rx_mu_;
  std::map<std::string, voice_rx> voice_rx_; // keyed by origin pid
  bool opus_warned_ = false;                 // said that this build cannot decode a peer's Opus mic
  bool voice_format_warned_ = false;         // said that a peer's mic is in a format the mix is not

  // Natively (audio_threads_), our mic goes out on a thread of its own (mic_send_loop) as the
  // producer delivers each chunk, so a long frame neither delays it nor, past the ring's depth,
  // drops it. The frame still binds the stream (forward_streams) and hands the subscription over
  // (hand_mic). The sender stamps a chunk with the world clock: the last frame's time moved on by
  // the steady clock since (clock_t_, clock_wall_). Single-threaded (a browser, or
  // CVC_ARIGL_AUDIO_THREADS=0), the frame forwards the mic along with the camera.
  bool audio_threads_ = false;
  std::thread mic_sender_;
  std::mutex mic_mu_; // covers mic_sub_ through mic_stamp_
  std::condition_variable mic_cv_;
  std::shared_ptr<cvc::ariadne::stream::subscription> mic_sub_; // what the sender drains
  bool mic_run_ = false;
  double clock_t_ = 0.0, clock_wall_ = -1.0; // the last frame's world-clock t and its steady_s()
  double mic_stamp_ = -1e300;                // the last stamp the sender gave (never steps back)

  std::atomic<double> self_talk_until_{0.0}; // wall time until which WE count as "talking"
  bool voice_talking_ = false; // our voice.talking leaf's value (absent = not talking)
  double now_wall_ = 0.0;      // wall-clock seconds, refreshed once per pump
  bool in_pump_ = false;       // pump() is running (the audio tick leaves the frame its own work)
#ifdef __EMSCRIPTEN__
  // In a browser, the worklets' clock (cvc/media/web_audio.h): audio_tick() runs on each 20 ms
  // block, between frames, and at full rate in a hidden tab, which draws no frames.
  std::unique_ptr<cvc::media::web_audio::audio_clock> audio_clock_;
#endif
  std::vector<std::string> cam_devices_, mic_devices_; // cached device names (index = device index)
  bool devices_enumerated_ = false;                    // devices listed yet (deferred past startup)

  // ALL peers' audio plays through ONE output: SDL/WebAudio multi-stream behaviour in wasm is
  // uncertain and browsers cap AudioContexts, so one mixed sink works for any number of talkers.
  // voice_ holds a jitter buffer per peer and mixes them; the output PULLS from it at the device's
  // pace (open_audio_output_pull), so a voice runs dry only when its audio really is late, and the
  // buffers grow to each link's jitter. voice_ is made in setup(), before any audio can arrive, in
  // the format every mic sends (48 kHz mono; a peer's mic in another is not mixed). The output is
  // opened on the frame's thread once there is audio to play (open_voice_output). voice_ is
  // declared before mix_out_, so the output, whose callback reads voice_, goes first.
  static constexpr int kVoiceRate = 48000, kVoiceChannels = 1;
  std::unique_ptr<cvc::voice_mixer> voice_;
  // The Audio window's data and tuning (cvc://components/audio_buffers.ari): made at setup, so
  // its settings are there before the first audio; mix_audio steps it.
  std::unique_ptr<cvc::ariadne::conference::voice_monitor> voice_mon_;
  std::unique_ptr<cvc::gl::playback::audio_output> mix_out_;
  double out_period_s_ = 0.0;     // the output device's buffer (s): audio's latency past voice_
  double next_voice_log_s_ = 0.0; // now_wall_ at or after which the jitter buffers are logged
  static constexpr double kVoiceLogS = 10.0;

  // Voice activity: RMS of an interleaved f32 chunk (~0..1), smoothed + thresholded for the
  // "talking" name highlight.
  static double chunk_rms(const float *s, std::size_t n) {
    double sumsq = 0.0;
    for (std::size_t i = 0; i < n; ++i)
      sumsq += static_cast<double>(s[i]) * static_cast<double>(s[i]);
    return n ? std::sqrt(sumsq / static_cast<double>(n)) : 0.0;
  }
  static constexpr double kTalkThreshold = 0.02; // RMS above this = "talking"
  static constexpr double kTalkHold = 0.60;      // keep "talking" lit this long (s) after the last
                                            // loud chunk — bridges brief pauses between words and
                                            // jittery delivery (wall time, so frame-rate indep.)
  // Uplink: a mic chunk is sent while its RMS is above kSendThreshold (about -48 dBFS, below quiet
  // speech and above a quiet room) or within kSendHold after one was; a muted camera sends nothing.
  static constexpr double kSendThreshold = 0.004;
  static constexpr double kSendHold = 0.8;
  double mic_send_until_ = 0.0; // wall s: send mic chunks until then
  // Our mic in Opus, 32 kbit/s against f32's 1.5 Mbit/s, whenever this build has libopus.
  static constexpr int kOpusBitrate = 32000;
  std::unique_ptr<cvc::opus_encoder> mic_opus_;
  std::int64_t mic_opus_seq_ = 0;
  bool video_off_ = false; // our video.off leaf's value
  // Whether the user turned our camera off (the document's camera on/off toggle).
  bool camera_off() const {
    return app_ && cvc::state::instance(*app_)(prefix_ + ".cam_on").value() == "0";
  }
  // A peer's audio is FRESH while its last mic chunk is younger than this (wall s; about 23 chunks
  // of 21 ms). Only fresh audio paces its video and says whether it is talking: once the chunks
  // stop (its mic muted or cut, or the relay sending us none of it, out of range in the room) its
  // video runs free and its name follows the peer's own voice.talking leaf.
  static constexpr double kAudioFreshS = 0.5;
  bool audio_fresh(const peer_media &pm) const {
    return pm.has_audio && now_wall_ - pm.last_audio_wall < kAudioFreshS;
  }

  // The relay's AOI params (conf.rooms.<room>.aoi, re-read about once a second by net_step), which
  // shape each peer's audio by distance (aoi_audio_gain). Empty when the relay publishes none (an
  // older relay, or one run with --aoi off): every peer then plays at unity.
  std::optional<cvc::ariadne::conference::aoi_params> aoi_;

  // The state key carrying a peer's video-proxy token, so the .ari can bind that peer's
  // stream_view.
  static std::string media_token_key(const std::string &origin, const std::string &kind) {
    return "media." + origin + "." + kind;
  }

  // The per-frame clock driver: advances the per-app cvc::world_clock from wall time ONCE per frame
  // (the conference .ari declares no `clock:` block, so nothing else drives this app's clock) and
  // fans the conference's per-frame steps out as ordered observers. driver_->frame().t is the ONE
  // media timestamp per frame — world_clock seconds, tick*fixed_dt (drift-free, 1/120 s quanta;
  // sub-frame for media) — stamped on BOTH our camera and mic frames so a receiver can align them
  // (their sources' own pts are on unrelated clocks). Built in setup() once the app is known; null
  // for a plain local document (no relay), where pump() no-ops. install_observers() defines the
  // step order below.
  std::unique_ptr<cvc::clock_driver> driver_;
  cvc::clock_driver::handle dev_enum_h_; // handle of the self-removing device-enum one-shot

  // The order each conference step fires in, each frame (ascending). Gaps leave room to slot a
  // future step between these without renumbering.
  enum : int {
    kOrderPumpAll = 10,   // drain/flush the state transport (replicated room tree) — first
    kOrderNet = 12,       // ~1 Hz: our link quality -> the room; reconnect a lost relay link
    kOrderRoom = 15,      // the room in 3D: keys -> intent, client holon, scene + avatars, camera
    kOrderWall = 20,      // refresh now_wall_ for the wall-time talk-hold
    kOrderControls = 30,  // read the user-list window's per-peer local controls
    kOrderDevEnum = 40,   // lazily enumerate camera/mic devices (one-shot)
    kOrderApplyDev = 50,  // map the device combos' picks to cam/mic.want_device
    kOrderForward = 60,   // forward our camera+mic, each stamped with frame.t
    kOrderDrain = 70,     // route peers' inbound frames into per-peer buffers
    kOrderMix = 80,       // sum peers' queued audio into the single mixed output
    kOrderShow = 90,      // advance each peer's video to its audio clock
    kOrderActivity = 100, // decay + publish talk activity for the roster — last
  };

  // Call AFTER the GL bundles and BEFORE load(): register the room verbs, seed conf.room/conf.self,
  // and dial the relay. Returns false (a plain local document) when no relay is configured.
  bool setup(cvc::app &app, const std::string &prefix, cvc::gl::ImGuiBackend &backend) {
    const char *relay = std::getenv("CVC_ARIADNE_RELAY");
    if (!relay || !*relay)
      return false;
    const char *roomEnv = std::getenv("CVC_ARIADNE_ROOM");
    const char *nameEnv = std::getenv("CVC_ARIADNE_NAME");
    const std::string room = (roomEnv && *roomEnv) ? roomEnv : "standup";
    const std::string self = (nameEnv && *nameEnv) ? nameEnv : "guest";
    // The shard's local_node_id identifies this participant in the replicated room tree and must be
    // a C identifier (letters/digits/underscore, no leading digit). The DISPLAY name (conf.self,
    // shown in the roster) may be any text — e.g. a browser's random "guest-ab12" — and room-join
    // already carries it separately as the "name" attr, so derive a safe node id here rather than
    // passing the display name straight through (a hyphen in it otherwise throws).
    //
    // The id also gets a random per-launch suffix. Replication drops a write whose (origin node id,
    // sequence) it has already seen, so a client that restarts under the SAME id (a reloaded tab,
    // a relaunched native client, two people who both kept the name "guest") would have every
    // write ignored until the relay restarts: it would join a room nobody can see it in. A fresh
    // id per session makes each launch a new participant; the name in the roster is unchanged.
    std::string nodeId;
    for (char c : self)
      nodeId += std::isalnum(static_cast<unsigned char>(c)) ? c : '_';
    if (nodeId.empty() || std::isdigit(static_cast<unsigned char>(nodeId.front())))
      nodeId.insert(0, "n_");
    {
      std::random_device rd;
      const char *digits = "0123456789abcdefghijklmnopqrstuvwxyz";
      nodeId += '_';
      for (int i = 0; i < 6; ++i)
        nodeId += digits[rd() % 36];
    }
    gla::register_conference(app, backend); // room-join/roster + streaming + stream_view
    // Replicate ONLY the shared room tree (conf.rooms.*), never this client's per-document UI state
    // (ui.docs.*). The shard is rooted there, so its adapter observes and journals nothing outside
    // conf: every room write (room-join, presence, intent, net, voice) is under it, while the UI
    // state -- the scene's avatar marker matrices, rewritten at the publisher's rate while anyone
    // walks, the camera and HUD, the ping leaves -- is never journaled, drained or sent (and the
    // journal no longer grows with it). A shard observing from the root would also send a plain
    // (state-set) the .ari makes, above all conf.self, the display name bound to the Name field, so
    // every peer would show the same name (two clients "collide on the name").
    // CVC_ARIGL_REPLICATE_ROOT overrides the root; set empty (or "*") it observes the whole tree
    // again, for an A/B against that.
    std::string replicate_root = "conf";
    if (const char *rootEnv = std::getenv("CVC_ARIGL_REPLICATE_ROOT")) {
      replicate_root = rootEnv;
      if (replicate_root == "*")
        replicate_root.clear();
      std::fprintf(stderr, "arigl: conference: replicating %s (CVC_ARIGL_REPLICATE_ROOT)\n",
                   replicate_root.empty() ? "the whole state tree" : replicate_root.c_str());
    }
    shard = std::make_unique<cvc::state_cluster_shard>(app, "conf", nodeId, replicate_root);
    // The interest filter stays as well, for what arrives: only conf.* is applied, whatever the
    // relay sends. It is dot-segment aware: "conf" matches conf.rooms.* but not
    // ui.docs.ari.conf.self.
    shard->add_interest("conf");
    shard->set_enforce_interest(true);
    shard->attach(); // also installs this as the default shard; room-join derives the pid from it
    app_ = &app;
    pid_ = nodeId;
    prefix_ = prefix;
    room_ = room;
    voice_mon_ = std::make_unique<cvc::ariadne::conference::voice_monitor>(app, prefix);
    voice_mon_->describe();
    // Drive the world clock from wall time via the clock driver: live mode so advance() banks wall
    // time. The driver owns the single advance of this app's clock and fires the conference's
    // per-frame steps in order (install_observers); nothing else advances it.
    app.world_clock().set_mode(cvc::world_clock::mode::live);
    driver_ = std::make_unique<cvc::clock_driver>(app.world_clock());
    install_observers();
    // The streams we forward: the camera (latest — freshest frame) and the mic (ring — every chunk
    // in order, since dropped audio is a glitch). The .ari publishes their tokens in
    // cam_token/mic_token.
    pubs_ = {{"cam_token", "camera", /*ring=*/false, {}, {}, -1},
             {"mic_token", "mic", /*ring=*/true, {}, {}, -1}};
    // Natively the audio is off the frame's thread: peers' mics go to their jitter buffers as they
    // arrive, and our own goes out as it is captured. CVC_ARIGL_AUDIO_THREADS=0 puts both back on
    // the frame (the A/B). A browser build always has them there: its transport, its audio and
    // its frames share the page's one thread.
#ifdef __EMSCRIPTEN__
    audio_threads_ = false;
#else
    const char *threadsEnv = std::getenv("CVC_ARIGL_AUDIO_THREADS");
    audio_threads_ = !(threadsEnv && std::string(threadsEnv) == "0");
#endif
    std::fprintf(stderr, "arigl: conference: audio %s\n",
                 audio_threads_ ? "off the frame (CVC_ARIGL_AUDIO_THREADS=0 puts it on the frame)"
                                : "on the frame");
    voice_ = std::make_unique<cvc::voice_mixer>(kVoiceRate, kVoiceChannels);
    // Peers' media arrives on the transport's reader thread: a mic goes to its jitter buffer there
    // (receive_voice); the rest is just queued (do not touch the stream registry / app tree off
    // the main thread), and routed in pump() on the main thread.
    auto on_media = [this](const cvc::media_frame &m) {
      if (audio_threads_ && m.stream_id == "mic" && !m.origin_node_id.empty() &&
          m.origin_node_id != pid_) {
        receive_voice(m, steady_s());
        return;
      }
      std::lock_guard<std::mutex> lk(media_mu_);
      inbox_.push_back(m);
    };
    auto on_poses = [this](const cvc::pose_snapshot &snap) {
      std::lock_guard<std::mutex> lk(poses_mu_);
      pose_inbox_.push_back(snap);
    };
    // Pick the transport by the relay URL scheme: grpc:// dials the native gRPC state plane;
    // anything else (ws://|wss://) dials the WebSocket plane the browser uses. Both carry the
    // canonical media_frame and interop through the relay's media_router, so a native and a browser
    // client share one room's audio/video. One transport is owned here; tp_ is the base handle for
    // the shared ops and send_media_/stop_ wrap the concrete's publish/stop.
    const std::string relayUrl(relay);
    const bool want_grpc = (relayUrl.rfind("grpc://", 0) == 0);
    relay_url_ = relayUrl;
    relay_grpc_ = want_grpc;
    // Who we are to the relay (§5f): the room token it may require (CVC_ARIADNE_ROOM_TOKEN; the
    // host page takes it from its URL fragment) and this device's default identity, a hash of
    // the machine id, host name and user (CVC_DEVICE_ID overrides it; the page keeps a random
    // one in localStorage). The device id names the device, it is not a credential.
    std::string roomToken;
    if (const char *t = std::getenv("CVC_ARIADNE_ROOM_TOKEN"); t != nullptr && *t != '\0') {
      roomToken = t;
      if (!cvc::valid_room_token(roomToken)) {
        std::fprintf(stderr, "arigl: conference: CVC_ARIADNE_ROOM_TOKEN is not a valid room "
                             "token (16-256 of [A-Za-z0-9._~-]); not sending it\n");
        roomToken.clear();
      }
    } else if (const char *p = std::getenv("CVC_ARIADNE_GUEST_PASSWORD");
               p != nullptr && *p != '\0') {
      // The relay's guest password (ARISRV_IDENTITY.md, ID2; a page takes it from #password=),
      // sent as its hash where a room token goes.
      if (cvc::valid_guest_password(p))
        roomToken = cvc::guest_password_bearer(p);
      else
        std::fprintf(stderr, "arigl: conference: CVC_ARIADNE_GUEST_PASSWORD is not a password "
                             "(1 to 256 bytes, no control characters); not sending it\n");
    }
    // Scoped to this relay, so two relays (two operators) cannot match one device's ids.
    const std::string deviceId = cvc::scoped_device_id(cvc::default_device_id(), relayUrl);
    // The device's key for this relay (state_device_key.h), derived from the seed it keeps
    // (CVC_DEVICE_KEY, else a file under the user's config directory; the page keeps one in
    // localStorage). It answers the relay's challenge, so the relay can pin the device id to it.
    const std::shared_ptr<const cvc::state_device_signer> deviceKey =
        cvc::state_device_signer::derive(cvc::load_device_seed(), relayUrl);
    if (!deviceKey)
      std::fprintf(stderr,
                   "arigl: conference: no device key (%s); the relay will not show this "
                   "device's tag\n",
                   cvc::device_keys_available() ? "no seed could be read or made"
                                                : "no OpenSSL in this build");
    bool ok = false;
    if (want_grpc) {
#if CVC_ENABLE_GRPC
      grpc_ = std::make_unique<cvc::state_transport_grpc>();
      grpc_->set_auth_config({std::string(), roomToken});
      grpc_->set_device_id(deviceId);
      grpc_->set_device_signer(deviceKey);
      grpc_->start("127.0.0.1:0", nodeId,
                   "conf"); // gRPC must start() (ephemeral port) even to dial
      grpc_->register_shard(shard.get());
      grpc_->set_on_media(on_media);
      grpc_->set_on_pose_snapshot(on_poses);
      tp_ = grpc_.get();
      send_media_ = [p = grpc_.get()](const cvc::media_frame &m) { p->publish_media_frame(m); };
      stop_ = [p = grpc_.get()] { p->stop(); };
      ok = grpc_->connect_to_peer(relayUrl.substr(7), std::chrono::milliseconds(8000));
#else
      std::fprintf(stderr, "arigl: conference: relay is grpc:// but this build has no gRPC "
                           "(CVC_ENABLE_GRPC=OFF); running the document locally.\n");
      return false;
#endif
    } else {
#if CVC_ENABLE_WS
      ws_ = std::make_unique<cvc::state_transport_ws>();
      ws_->set_auth_config({std::string(), roomToken});
      ws_->set_device_id(deviceId);
      ws_->set_device_signer(deviceKey);
      ws_->register_shard(shard.get());
      ws_->set_on_media(on_media);
      ws_->set_on_pose_snapshot(on_poses);
      tp_ = ws_.get();
      send_media_ = [p = ws_.get()](const cvc::media_frame &m) { p->publish_media_frame(m); };
      stop_ = [p = ws_.get()] { p->stop(); };
      ok = ws_->connect_to_peer(relayUrl, std::chrono::milliseconds(8000));
#else
      std::fprintf(stderr, "arigl: conference: relay is ws:// but this build has no WebSocket "
                           "(CVC_ENABLE_WS=OFF); running the document locally.\n");
      return false;
#endif
    }
    std::fprintf(stderr, "arigl: conference: %s %s as '%s' (room '%s')\n",
                 ok ? "connected to" : "could NOT reach relay", relay, self.c_str(), room.c_str());
    // Messages to the relay (the chat verbs' requests, room_chat.h; room-call's calls,
    // room_calls.h) leave through the shard.
    shard->set_transport(tp_);
    calls_ = std::make_shared<cvc::ariadne::conference::room_call_client>(*shard, room, nodeId);
    cvc::ariadne::conference::room_call_client::install(app, calls_);
    if (const char *laneEnv = std::getenv("CVC_ARIADNE_LANE");
        laneEnv && *laneEnv && std::string(laneEnv) != "0") {
      if (!cvc::fast_lane_rtc_available()) {
        std::fprintf(stderr,
                     "arigl: conference: CVC_ARIADNE_LANE is set but this build has no "
                     "WebRTC (CVC_ENABLE_RTC=OFF); staying on %s\n",
                     want_grpc ? "gRPC" : "the WebSocket");
      } else {
        lane_ = std::make_unique<cvc::ariadne::conference::room_lane_session>(*shard, *tp_, room,
                                                                              nodeId);
        lane_->set_on_media(on_media);
        lane_->set_on_pose_samples(
            [this](std::uint64_t tick, const std::vector<cvc::ariadne::pose_sample> &samples) {
              std::lock_guard<std::mutex> lk(poses_mu_);
              lane_pose_samples_.emplace_back(tick, samples);
            });
        lane_->set_on_state([this](cvc::ariadne::conference::lane_role role, bool open) {
          lane_retry_[static_cast<int>(role)].opened |= open;
          std::fprintf(stderr, "arigl: conference: %s lane %s\n",
                       cvc::ariadne::conference::lane_role_name(role),
                       open ? "open" : "closed (that traffic is on the connection)");
        });
        // Media rides the lane while it is open; the connection takes what the lane will not.
        send_media_ = [this, onConnection = send_media_](const cvc::media_frame &m) {
          if (!lane_ || !lane_->send_media(m))
            onConnection(m);
        };
        if (ok)
          offer_lanes(steady_s());
      }
    }
    // ?synthetic=1 (the host page sets CVC_ARIADNE_SYNTHETIC_CAM) drives the self-cam from a
    // hardware-free MJPEG test pattern instead of the real camera, so the conference — peer video
    // included — can be exercised in a browser with no camera.
    const char *synthEnv = std::getenv("CVC_ARIADNE_SYNTHETIC_CAM");
    const std::string synth = (synthEnv && *synthEnv && std::string(synthEnv) != "0") ? "1" : "0";
    std::vector<std::string> ce;
    ari::run_init(
        app, prefix,
        "(state-set \"conf.room\" \"" + room + "\") (state-set \"conf.self\" \"" + self +
            "\") (state-set \"cam_synthetic\" \"" + synth + "\") (state-set \"self.pid\" \"" +
            nodeId +
            // Seed peer.count to a valid integer BEFORE the first render, so the roster's
            // `repeat: (state-get "peer.count")` never evaluates an empty node on frame 0
            // (which warns "did not yield an integer" until the first on_tick sets it).
            "\") (state-set \"peer.count\" \"0\")"
            // Seed the device-selection fields to EMPTY STRINGS. state-get on an UNSET node
            // returns nil, not "", so the real-camera on_tick guard (= cam.want_device "")
            // was false before the host first populated it, running the device-switch body
            // and evaluating (int nil) — which THROWS and permanently kills the on_tick
            // resident, so the roster never builds (synthetic skips that block, so it was
            // only ever broken for real cameras). With "" seeded the guard is correct.
            " (state-set \"cam.want_device\" \"\") (state-set \"mic.want_device\" \"\")"
            " (state-set \"cam.cur_device\" \"\") (state-set \"mic.cur_device\" \"\")",
        &ce);
    for (const std::string &e : ce)
      std::fprintf(stderr, "arigl: conference init: %s\n", e.c_str());
    // NOTE: device enumeration is deferred to pump() (see devices_enumerated_), NOT done here —
    // on single-threaded wasm, SDL camera/audio device queries before the Asyncify event loop runs
    // block/stall and hang startup.
    if (audio_threads_) { // send_media_ is final now (the lane wraps it above)
      mic_run_ = true;
      mic_sender_ = std::thread([this] { mic_send_loop(); });
    }
#ifdef __EMSCRIPTEN__
    // Load the AudioWorklets now (asynchronous), so they are in by the time the document opens
    // the mic and the first peer is heard; until then, and where they cannot load, SDL plays.
    cvc::media::web_audio::prepare();
    audio_clock_ = std::make_unique<cvc::media::web_audio::audio_clock>([this] { audio_tick(); });
#endif
    active = true;
    return true;
  }
  static double steady_s() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }

  void net_step() {
    if (!app_ || !tp_)
      return;
    const double now = steady_s();
    if (now < next_net_s_)
      return;
    next_net_s_ = now + 1.0;
    // The relay's AOI params, for the audio gain (mix_audio). Read whether or not the link is up:
    // they are in our replica of the room tree either way.
    if (cvc::ariadne::conference::aoi_params ap;
        cvc::ariadne::conference::read_aoi_params(*app_, room_, ap))
      aoi_ = ap;
    else
      aoi_.reset();
    // A link that went silent (the relay, or the path to it, gone without closing) is closed, so
    // it is no longer a link and we dial again below. The relay probes it every 2 s.
    tp_->reap_idle(std::chrono::seconds(static_cast<long long>(kRelayIdleS)));
    const std::vector<cvc::state_link_report> links = tp_->link_reports();
    const cvc::state_link_report *relay = nullptr;
    for (const cvc::state_link_report &r : links)
      if (!r.accepted) { // the link WE dialed: the relay
        relay = &r;
        break;
      }
    auto &st = cvc::state::instance(*app_);
    if (!relay) {
      st(prefix_ + ".self.ping").value(std::string("--"));
      if (ever_linked_ && now >= next_reconnect_s_)
        reconnect(now);
      return;
    }
    ever_linked_ = true;
    const auto sample = [&](cvc::state_link_rate_meter &meter) {
      const auto rates = meter.update(links, now);
      const auto it = rates.find(cvc::state_link_rate_meter::key_of(*relay));
      cvc::ariadne::conference::net_sample s;
      s.rtt_ms = relay->stats.rtt_ms;
      s.in_kbps = it == rates.end() ? 0.0 : it->second.in_bps * 8.0 / 1000.0;
      s.out_kbps = it == rates.end() ? 0.0 : it->second.out_bps * 8.0 / 1000.0;
      return s;
    };
    const cvc::ariadne::conference::net_sample s = sample(link_meter_);
    // The room's copy, over net_publish_period_s and only when a reading moves (room_net.h);
    // re-sent each second while re-joining after a reconnect, since the relay may have dropped it
    // and a steady reading would never move.
    if (now >= next_publish_s_ || now < rejoin_until_s_) {
      next_publish_s_ = now + cvc::ariadne::conference::net_publish_period_s;
      cvc::ariadne::conference::write_participant_net(*app_, room_, pid_, sample(publish_meter_),
                                                      /*force=*/now < rejoin_until_s_);
    }
    st(prefix_ + ".self.ping").value(cvc::ariadne::conference::format_rtt(s.rtt_ms));
    st(prefix_ + ".self.down").value(cvc::ariadne::conference::format_rate(s.in_kbps));
    st(prefix_ + ".self.up").value(cvc::ariadne::conference::format_rate(s.out_kbps));
    if (holon_ && s.rtt_ms > 0.0)
      set_lead(s.rtt_ms / 1000.0);
    if (lane_) {
      // Each lane on its own: open but silent (the relay pings every second) means the path is
      // gone, and one that is down is offered again -- three times, until it has opened once (a
      // relay without media lanes never answers that one).
      using cvc::ariadne::conference::lane_role;
      lane_->probe();
      for (lane_role role : {lane_role::pose, lane_role::media}) {
        lane_retry &r = lane_retry_[static_cast<int>(role)];
        const bool open = lane_->open(role);
        const bool silent = open && lane_->lane(role).link_report().idle_s > kLaneIdleS;
        if (silent || (!open && now >= r.next_s && (r.opened || r.offers < 3))) {
          lane_->start(role);
          ++r.offers;
          r.next_s = now + kLaneRetryS;
        }
      }
    }
    if (now < rejoin_until_s_) {
      cvc::ariadne::conference::room_join(*app_, room_, pid_, st(prefix_ + ".conf.self").value());
      cvc::ariadne::conference::room_reassert(*app_, room_, pid_, own_);
    } else {
      own_.clear(); // back for the whole window: the next outage takes its own
    }
  }

  // Run our holon's clock ahead of the relay's by the round trip plus a margin (holon::
  // set_lead_ticks): a sample takes one way to reach us and our intent one way back, so an intent
  // we apply at our tick T then reaches the relay before it integrates T, and the relay's pose
  // agrees with our prediction -- no correction. The margin covers the frame our write waits to
  // flush, the relay's room step (~50 ms) and jitter. Small RTT changes leave the lead alone (a
  // change re-aligns the clock, which costs a correction).
  void set_lead(double rtt_s) {
    const double dt = holon_->clock().fixed_dt();
    const auto lead = static_cast<std::uint64_t>(std::ceil((rtt_s + kLeadMarginS) / dt));
    const std::uint64_t cur = holon_->lead_ticks();
    if (lead > cur + 2 || lead + 6 < cur)
      holon_->set_lead_ticks(lead);
  }
  static constexpr double kLeadMarginS = 0.06;
  static constexpr double kLaneRetryS = 5.0; // a lane that has not opened by then is offered again
  static constexpr double kLaneIdleS = 3.0;  // an open lane silent this long is offered anew
  static constexpr double kRelayIdleS = 10.0; // the relay link silent this long is closed

  void reconnect(double now) {
    next_reconnect_s_ = now + 3.0;
    std::fprintf(stderr, "arigl: conference: lost the relay link; reconnecting to %s\n",
                 relay_url_.c_str());
    // What we published, before the relay's admit can delete it here: added to what an earlier
    // try of this outage took, which that admit may have deleted since.
    for (auto &kv : cvc::ariadne::conference::room_own_state(*app_, room_, pid_))
      own_[kv.first] = std::move(kv.second);
    bool ok = false;
#if CVC_ENABLE_GRPC
    if (relay_grpc_ && grpc_)
      ok = grpc_->connect_to_peer(relay_url_.substr(7), std::chrono::milliseconds(3000));
#endif
#if CVC_ENABLE_WS
    if (!relay_grpc_ && ws_)
      ok = ws_->connect_to_peer(relay_url_, std::chrono::milliseconds(3000));
#endif
    if (ok)
      rejoin_until_s_ = now + 6.0; // re-assert presence until the relay's snapshot has landed
    if (ok && lane_)
      offer_lanes(now); // a new connection: the relay's end of the old lanes went with the old one
  }

  // Offer both lanes afresh, for a new connection.
  void offer_lanes(double now) {
    lane_->start();
    for (lane_retry &r : lane_retry_)
      r = lane_retry{now + kLaneRetryS, 1, false};
  }

  // Window mode: show the room in 3D in `view` — the server's shared scene and an avatar per
  // participant, each peer named — with third-person controls: W/S walk our avatar forward/back
  // along its facing and A/D strafe, a click on the scene turns it to face the clicked point, and
  // `cam` (Orbit) keeps orbiting it. A no-op for a document with no relay.
  // The gamepad the room's controls read this frame (the run loop's; null: none).
  void gamepad(cvc::gl::SdlGamepad *pad) { pad_ = pad; }

  void attach_view(cvc::gl::SceneRenderer &view, cvc::gl::CameraController &cam,
                   cvc::gl::ImGuiOverlay &ui) {
    if (!active || !driver_ || !app_)
      return;
    holon_ = std::make_unique<cvc::ariadne::holon>(cvc::ariadne::holon_role::client,
                                                   cvc::ariadne::room_holon_config(*app_, room_));
    entities_ = std::make_unique<cvc::ariadne::entity_playout>(
        cvc::ariadne::room_holon_config(*app_, room_));
    set_lead(0.06); // until the first round trip is measured (net_step)
    room_view_ =
        std::make_unique<gla::room_view>(view, *app_, room_, pid_, view.scene().getStatePrefix());
    // CVC_ARIGL_LOD=0 draws every room mesh at full detail (the LOD A/B), keeping the platform's
    // usual screen-error budget for when it is switched back on.
    if (const char *lod = std::getenv("CVC_ARIGL_LOD"); lod && std::string(lod) == "0") {
#ifdef __EMSCRIPTEN__
      room_view_->set_lod(false, cvc::lod::quality_preset::aggressive);
#else
      room_view_->set_lod(false, cvc::lod::quality_preset::balanced);
#endif
      std::fprintf(stderr, "arigl: room: LOD off (CVC_ARIGL_LOD=0): meshes at full detail\n");
    }
    cam_ = &cam;
    cam.setPrimaryDragSteers(true); // the right button, or two fingers, turns the view
    cam.setOrbitKeys(false);        // in Orbit the movement keys walk our avatar (controls_)
    cam.setMouseLookOrbits(true);   // mouse look turns the camera about us (or our eyes)
    // Mouse look is first person until the Controls window says otherwise (section 18.6).
    cvc::ariadne::read_or_seed<int>(*app_, cam.stateName("settings.first_person"), 1);
    view_ = &view;
    // Peers' names over their markers: a scene annotation, so it shows with the panels hidden too
    // and sits under the document's windows.
    ui.setSceneDrawCallback([this] {
      if (room_view_)
        room_view_->draw_labels();
    });
    driver_->add_frame_observer(kOrderRoom,
                                [this](const cvc::clock_driver::clock_frame &f) { step_room(f); });
  }

  // Our holon at the room's rate (ARIADNE_WORLDS.md section 18.9). The relay publishes the rate
  // its world runs at (conf.rooms.<room>.clock), and a holon cannot change its quantum in place
  // (every tick would mean another time), so ours is built again at it: when the room's tree
  // first brings a rate other than the 120 Hz it was built at, or a relay restarts at another.
  // The roster puts everyone back in it at the next pump, and the stream's next entries their
  // poses; our lead is kept in seconds.
  void follow_room_clock() {
    if (cvc::ariadne::on_room_clock(*holon_, *app_, room_))
      return;
    const double lead_s = static_cast<double>(holon_->lead_ticks()) * holon_->clock().fixed_dt();
    const cvc::ariadne::holon_config cfg = cvc::ariadne::room_holon_config(*app_, room_);
    holon_ = std::make_unique<cvc::ariadne::holon>(cvc::ariadne::holon_role::client, cfg);
    entities_ = std::make_unique<cvc::ariadne::entity_playout>(cfg);
    holon_->set_lead_ticks(static_cast<std::uint64_t>(std::ceil(lead_s / cfg.clock.fixed_dt)));
    proposed_tick_ = 0; // a stamp on the old clock
    logged_realigns_ = 0;
    std::fprintf(stderr, "arigl: room: the relay runs the world at %.0f Hz; our holon follows\n",
                 1.0 / cfg.clock.fixed_dt);
  }

  void step_room(const cvc::clock_driver::clock_frame &f) {
    if (!holon_ || !room_view_ || !cam_)
      return;
    follow_room_clock();
    const bool look =
        cam_->mouseLookEnabled() && cam_->mode() == cvc::gl::CameraController::Mode::Orbit;
    // A click on the scene (not one the UI took) turns us to face the ground point under it, and
    // so does a drag (in drag to look): we face the point under the pointer as it moves, until the
    // button comes up. Only once we are in the room: the pick needs our position. (Under mouse look
    // the camera takes the clicks: one captures the pointer.)
    int cx = 0, cy = 0;
    double self[3];
    const bool placed = room_view_->self_position(self);
    const auto face = [&](int x, int y, double dead_zone) {
      double g[3];
      if (room_view_->pick_ground(x, y, self[2], g) &&
          std::hypot(g[0] - self[0], g[1] - self[1]) > dead_zone) { // on our own feet: no turn
        facing_yaw_ = std::atan2(g[1] - self[1], g[0] - self[0]);
        facing_chosen_ = true;
      }
    };
    if (cam_->takeClick(cx, cy) && placed)
      face(cx, cy, 0.05);
    // Only as the pointer moves: two fingers turning the view (the press's finger held) leave us
    // as we were.
    const bool steering = cam_->steerPoint(cx, cy);
    if (steering && placed && (!steer_held_ || cx != steer_x_ || cy != steer_y_))
      face(cx, cy, kSteerDeadZone);
    steer_held_ = steering;
    steer_x_ = cx;
    steer_y_ = cy;
    // What we control (section 18.6): walking, or the vehicle the relay says we drive, by its
    // scheme (a car's or a boat's); getting in or out switches it.
    const std::uint64_t driving = cvc::ariadne::read_driving(*app_, room_, pid_);
    const cvc::ariadne::conference::room_entity *ride =
        driving != 0 && entities_ ? entities_->find(driving) : nullptr;
    const std::string scheme =
        driving == 0 ? "walk" : (ride && !ride->controls.empty() ? ride->controls : "car");
    if (scheme != controls_.scheme().id)
      controls_.set_scheme(cvc::ariadne::default_control_scheme(scheme));
    // Keys -> intent, only in Orbit: in Fly the same keys move the camera instead. The camera's
    // held set is dropped while the UI has the keyboard, so typing a name never walks. The
    // scheme's keys as the Controls window has them (their defaults until the document's load
    // seeds them): any of an action's keys held.
    const std::string keys_at = controls_path(*view_, scheme);
    const std::string pad_at = pad_path(*view_, scheme);
    for (const cvc::ariadne::control_action &a :
         cvc::ariadne::default_control_scheme(scheme).actions) {
      const std::string stored =
          cvc::ariadne::read_or<std::string>(*app_, keys_at + a.id, std::string());
      controls_.set_keys(a.id, stored.empty() ? a.binding.keys : cvc::ariadne::split_keys(stored));
      const std::string pad =
          cvc::ariadne::read_or<std::string>(*app_, pad_at + a.id, std::string());
      controls_.set_pad(a.id, pad.empty() ? a.binding.pad : cvc::ariadne::split_keys(pad));
    }
    const bool orbit_mode = cam_->mode() == cvc::gl::CameraController::Mode::Orbit;
    const bool pad_on = pad_ && pad_->connected();
    if (pad_ && pad_->name() != pad_name_) {
      pad_name_ = pad_->name();
      std::fprintf(stderr, "arigl: room: gamepad %s%s\n", pad_on ? "connected: " : "gone",
                   pad_name_.c_str());
    }
    controls_.update(
        [&](const std::string &k) { return orbit_mode && cam_->keyHeld(k); }, f.wall_dt,
        orbit_mode && pad_on ? cvc::ariadne::control_resolver::pad_fn(
                                   [&](const std::string &n) { return pad_->input(n); })
                             : cvc::ariadne::control_resolver::pad_fn());
    // The right stick turns the camera about us (look_*): right turns the view right, up looks up.
    double look_x = 0.0, look_y = 0.0;
    controls_.look_axes(look_x, look_y);
    const bool pad_looking = orbit_mode && (look_x != 0.0 || look_y != 0.0);
    if (pad_looking) {
      const double turn = kPadLookDegS * std::max(0.0, f.wall_dt);
      const auto deg = [&](const char *leaf, double fallback) {
        return cvc::ariadne::read_or<double>(*app_, cam_->stateName(leaf), fallback);
      };
      cvc::state &az = app_->root()(cam_->stateName("orbit.azimuth"));
      az.value(deg("orbit.azimuth", 0.0) - look_x * turn);
      cvc::state &el = app_->root()(cam_->stateName("orbit.elevation"));
      el.value(std::clamp(deg("orbit.elevation", 0.0) - look_y * turn,
                          deg("orbit.min_elevation", -89.0), deg("orbit.max_elevation", 89.0)));
    }
    // Played on the gamepad, we face where the camera looks, as under mouse look.
    const bool pad_aims = orbit_mode && driving == 0 && controls_.from_pad();
    unsigned keys = 0, bit = 1;
    for (const cvc::ariadne::control_action &a : controls_.scheme().actions) {
      keys |= controls_.held(a.id) ? bit : 0u;
      bit <<= 1;
    }
    if (controls_.pressed("mouse_look"))
      cam_->setMouseLookEnabled(!cam_->mouseLookEnabled());
    double walk_f = 0.0, walk_r = 0.0;
    controls_.walk_axes(walk_f, walk_r);
    const bool walking = driving == 0 && (walk_f != 0.0 || walk_r != 0.0);
    cvc::ariadne::avatar_intent in;
    if (look || pad_aims) {
      // We face where the camera looks, standing or walking: the mouse aims.
      double eye[3], focal[3], up[3];
      cam_->getPose(eye, focal, up);
      facing_yaw_ = gla::heading_yaw(eye, focal);
      facing_chosen_ = true; // back in drag to look, we keep facing where we last aimed
    } else if (!facing_chosen_ && !walking) {
      // No facing of the user's own yet: track where the camera looks, so the first W walks into
      // the screen. A default, not an ask: mirrored into last_user_ so it proposes nothing.
      double eye[3], focal[3], up[3];
      cam_->getPose(eye, focal, up);
      facing_yaw_ = gla::heading_yaw(eye, focal);
      last_user_.yaw = facing_yaw_;
    }
    in.yaw = facing_yaw_;
    if (orbit_mode && driving == 0) {
      // As fast as the stick is pushed; a key is a full push.
      in = gla::intent_from_axes(walk_f, walk_r, facing_yaw_,
                                 holon_->controller().param("walk_speed", kWalkSpeed));
      in.jump = controls_.held("jump");
      in.move.z = controls_.held("dive") ? -1.0 : 0.0; // a swimmer's dive (walker@2)
    } else if (driving != 0) {
      controls_.drive_axes(in); // the vehicle's: steer, throttle, brake
    }
    step_drive(driving, ride, placed ? self : nullptr);
    // Propose when the USER changed what they ask for (a key, a click to face) -- a replicated
    // write, so only on change. Otherwise run on whatever intent the tree holds for us: the
    // document may drive the avatar itself with (room-set-intent ...), and our prediction must
    // follow it rather than overrule it. (A stale walk under our id cannot linger: the node id is
    // fresh per launch and the relay zeroes a departed participant's intent.)
    const auto differs = [](const cvc::ariadne::avatar_intent &a,
                            const cvc::ariadne::avatar_intent &b) {
      const auto ne = [](double x, double y) { // none (NaN) is none
        return std::isnan(x) != std::isnan(y) || (!std::isnan(x) && x != y);
      };
      return a.move.x != b.move.x || a.move.y != b.move.y || a.move.z != b.move.z ||
             a.yaw != b.yaw || ne(a.steer, b.steer) || ne(a.throttle, b.throttle) ||
             ne(a.brake, b.brake) || a.jump != b.jump;
    };
    // An intent in the tree stamped before our last proposal is an echo of an earlier one (the
    // relay's re-broadcast can carry it back after the newer write left): not ours any more.
    // Under mouse look, or while a drag steers, the facing moves every frame, the walk's direction
    // with it: what only turned waits until kTurnHz allows, a key at once.
    const double now = steady_s();
    // Driving, the steering ramps every frame while a key is held: as often as a turn.
    const bool turning = look || pad_aims || pad_looking || steering || driving != 0;
    bool ask = differs(in, last_user_);
    if (ask && turning && keys == last_keys_ && now < next_turn_s_)
      ask = false;
    if (ask) {
      proposed_tick_ = cvc::ariadne::propose_intent(*holon_, *app_, room_, pid_, in);
      last_intent_ = in;
      last_user_ = in;
      last_keys_ = keys;
      next_turn_s_ = now + 1.0 / kTurnHz;
    } else if (cvc::ariadne::avatar_intent tree;
               cvc::ariadne::read_current_intent(*app_, room_, pid_, proposed_tick_, tree) &&
               differs(tree, last_intent_)) {
      last_intent_ = tree;
    }
    // Re-assert it locally every frame: our avatar joins the holon only once our room-join is in
    // the tree, so an intent proposed before then must still reach the prediction. Under mouse look
    // (or a steering drag) our own avatar also turns every frame, between the proposals that tell
    // the relay: only its facing, so the walk we predict stays the one the relay runs. (Not while
    // the document drives us: the tree's intent is not the one we last proposed then.)
    cvc::ariadne::avatar_intent local = last_intent_;
    if (turning && !differs(last_intent_, last_user_))
      local.yaw = facing_yaw_;
    holon_->set_intent(pid_, local);
    // The relay's pose snapshots since the last frame, in order, then the tree (roster, statics)
    // and the frame itself.
    std::vector<cvc::pose_snapshot> snaps;
    std::vector<std::pair<std::uint64_t, std::vector<cvc::ariadne::pose_sample>>> lane_samples;
    {
      std::lock_guard<std::mutex> lk(poses_mu_);
      snaps.swap(pose_inbox_);
      lane_samples.swap(lane_pose_samples_);
    }
    for (const cvc::pose_snapshot &snap : snaps)
      cvc::ariadne::apply_pose_snapshot(*holon_, pose_decoder_, snap, entities_.get());
    for (const auto &[tick, samples] : lane_samples) // decoded (and acked) on the pose lane
      cvc::ariadne::apply_pose_samples(*holon_, samples, tick, entities_.get());
    // The entities first: client_pump holds each where it is shown this frame, so the walk we
    // predict meets the vehicles we see (ARIADNE_WORLDS.md section 18.5).
    if (entities_)
      entities_->pump(*app_, room_, f.wall_dt);
    cvc::ariadne::client_pump(*holon_, *app_, room_, pid_, f.wall_dt, entities_.get(),
                              &world_replica_);
    // The relay's sea and storms in the document we draw, at the relay's time (OW5q).
    cvc::ariadne::show_relay_seas(*app_, room_, *holon_, world_replica_, prefix_);
    if (world_replica_.status() != world_status_) {
      world_status_ = world_replica_.status();
      std::fprintf(stderr, "arigl: room: world document: %s\n", world_status_.c_str());
    }
    // The vehicle we drive is drawn where we predict it (section 18.5, OW5b), not a round trip
    // behind our keys where its samples put it.
    if (entities_) {
      const std::uint64_t driving = cvc::ariadne::read_driving(*app_, room_, pid_);
      if (driving != 0 && holon_->predicts_vehicle(pid_))
        entities_->show_predicted(driving, holon_->display_pose(pid_));
      else
        entities_->show_predicted(0, cvc::physics::pose{});
    }
    avatar_panel_.update(*holon_, *app_, room_, pid_, f.wall_dt);
    if (avatar_panel_.sampled())
      avatar_panel_.publish(*app_, prefix_);
    // Each re-alignment of our clock to the relay's drops our unacknowledged input (a visible
    // jump). The first sample after joining is one; any after that is worth a line.
    if (holon_->clock_realigns() != logged_realigns_) {
      logged_realigns_ = holon_->clock_realigns();
      std::fprintf(stderr, "arigl: room: clock re-aligned to the relay (%llu)\n",
                   static_cast<unsigned long long>(logged_realigns_));
    }
    room_view_->update(*holon_, f.wall_dt, &world_replica_); // and the relay's world (OW9e)
    if (entities_)
      room_view_->update_entities(*entities_);
    log_lod();
    // Log who is drawn whenever that changes (the browser page shows stderr in its footer and the
    // console): the quickest check that a client sees the room the relay holds.
    const std::vector<std::string> drawn = room_view_->avatar_pids();
    if (drawn != drawn_pids_) {
      std::string who;
      for (const std::string &pid : drawn)
        who += (who.empty() ? "" : ", ") + pid;
      std::fprintf(stderr, "arigl: room: %zu avatar(s): %s\n", drawn.size(), who.c_str());
      drawn_pids_ = drawn;
    }
    for (const std::string &w : room_view_->take_warnings())
      std::fprintf(stderr, "arigl: room: %s\n", w.c_str());
    // Third person: frame our avatar once, then keep the orbit centre on it.
    double p[3];
    if (room_view_->self_position(p)) {
      if (!framed_) {
        // Frame the room around you, not just you: arriving at a party, you want to see who's here.
        cam_->frameBounds(p[0] - 8.0, p[1] - 8.0, p[2], p[0] + 8.0, p[1] + 8.0, p[2] + 2.0);
        framed_ = true;
      }
      // Under mouse look the camera looks past us: at a point over our right shoulder and
      // kAimAhead down the way we face, so the crosshair marks where we aim, ahead of us, and
      // clears our own head. We face where the camera looks, so that point turns with us and the
      // camera still turns about us. Never more than a third of the orbit's distance ahead, so the
      // camera stays behind us; eased in and out as mouse look turns on and off.
      aim_blend_ += ((look ? 1.0 : 0.0) - aim_blend_) *
                    (1.0 - std::exp(-std::max(0.0, f.wall_dt) / kAimEaseS));
      if (std::fabs(aim_blend_ - (look ? 1.0 : 0.0)) < 1e-3)
        aim_blend_ = look ? 1.0 : 0.0;
      // First person (the Controls window's, on by default): walking under mouse look, the camera
      // is at our eyes, a hair behind them, and we are hidden. The orbit's distance comes back as
      // it was when it ends.
      const bool first_person =
          look && driving == 0 &&
          cvc::ariadne::read_or<int>(*app_, cam_->stateName("settings.first_person"), 1) != 0;
      if (first_person != first_person_) {
        first_person_ = first_person;
        cvc::state &dist = app_->root()(cam_->stateName("orbit.distance"));
        if (first_person) {
          third_distance_ = cam_->orbitDistance();
          dist.value(kEyeBehind);
        } else if (third_distance_ > kEyeBehind) {
          dist.value(third_distance_);
        }
      }
      const double over = first_person ? 0.0 : aim_blend_;
      const double ahead = over * std::min(kAimAhead, cam_->orbitDistance() / 3.0);
      const double side = over * kShoulder;
      const double fx = std::cos(facing_yaw_), fy = std::sin(facing_yaw_); // right is (fy, -fx)
      const double rise = first_person ? kEyeShare * holon_->body().height : kEyeHeight;
      double c[3] = {p[0] + ahead * fx + side * fy, p[1] + ahead * fy - side * fx, p[2] + rise};
      if (std::fabs(c[0] - orbit_center_[0]) + std::fabs(c[1] - orbit_center_[1]) +
              std::fabs(c[2] - orbit_center_[2]) >
          1e-4) {
        cam_->setOrbitCenter(c[0], c[1], c[2]);
        orbit_center_[0] = c[0], orbit_center_[1] = c[1], orbit_center_[2] = c[2];
      }
      if (std::fabs(p[2] - floor_z_) > 1e-3) { // we stand on the ground: the camera's floor
        cam_->setOrbitFloor(p[2], kFloorClearance);
        floor_z_ = p[2];
      }
      // Looking straight up from just above the floor, the eye comes inside our own avatar: hide
      // it then, rather than show its inside.
      double eye[3], focal[3], up[3];
      cam_->getPose(eye, focal, up);
      // Driving: the camera swings round behind the vehicle as it moves (a chase camera), unless
      // the mouse or a drag is turning it; parked, it orbits as you leave it.
      if (driving != 0 && !look && !steering && !pad_looking) {
        const cvc::physics::body_state car = holon_->state(pid_);
        const cvc::physics::quat &q = car.rotation;
        const double heading =
            std::atan2(2.0 * (q.w * q.z + q.x * q.y), 1.0 - 2.0 * (q.y * q.y + q.z * q.z));
        const double speed = std::hypot(car.linear_velocity.x, car.linear_velocity.y);
        if (speed > kChaseSpeed) {
          constexpr double kPi = 3.14159265358979323846;
          const double off = std::remainder(heading - gla::heading_yaw(eye, focal), 2.0 * kPi);
          const double k = 1.0 - std::exp(-std::max(0.0, f.wall_dt) / kChaseS);
          cvc::state &az = app_->root()(cam_->stateName("orbit.azimuth"));
          az.value(std::strtod(az.value().c_str(), nullptr) + off * k * 180.0 / kPi);
        }
      }
      room_view_->set_self_visible(!first_person &&
                                   (std::hypot(eye[0] - p[0], eye[1] - p[1]) >= kInsideRadius ||
                                    eye[2] >= p[2] + kInsideTop));
    }
  }

  // Getting in and out (section 18.6), once a frame from step_room: the scheme's interact held
  // for its hold asks the relay to put us in the drivable vehicle nearest us (the one ahead of us
  // first), or, driving, to let us out; the prompt over that vehicle fills as it is held; a
  // refusal shows over us for a moment. And whoever drives anything is hidden: they are in it.
  // DRIVING is the entity we drive (0: none), RIDE its identity, SELF where we stand (null before
  // our first pose).
  void step_drive(std::uint64_t driving, const cvc::ariadne::conference::room_entity *ride,
                  const double *self) {
    namespace conf = cvc::ariadne::conference;
    std::uint64_t target = 0;
    if (driving == 0 && self && entities_)
      target = cvc::ariadne::drive_target(*entities_, cvc::physics::vec3{self[0], self[1], self[2]},
                                          facing_yaw_);
    // A vehicle that is our body (our archetype's, section 18.6): there is no getting out of it.
    const bool embodied = ride && ride->avatar == pid_;
    if (controls_.fired("interact") && !embodied) {
      if (driving != 0)
        cvc::ariadne::request_drive(*app_, room_, pid_, 0);
      else if (target != 0)
        cvc::ariadne::request_drive(*app_, room_, pid_, target);
    }
    // The relay's answer: a refusal is said over us, for kDriveNoteS.
    constexpr double kDriveNoteS = 2.5;
    const cvc::ariadne::drive_status st = cvc::ariadne::read_drive_status(*app_, room_, pid_);
    if (st.seq != drive_answered_) {
      drive_answered_ = st.seq;
      if (!st.ok && !st.why.empty()) {
        drive_note_ = "Can't drive: " + st.why;
        drive_note_until_s_ = steady_s() + kDriveNoteS;
        std::fprintf(stderr, "arigl: room: %s\n", drive_note_.c_str());
      }
    }
    // The prompt: the interact's first key (its first gamepad button, played on the gamepad),
    // and what it does.
    const cvc::ariadne::control_action *interact = controls_.scheme().find("interact");
    std::string key = "E";
    if (interact && controls_.from_pad() && !interact->binding.pad.empty())
      key = interact->binding.pad.front();
    else if (interact && !interact->binding.keys.empty())
      key = interact->binding.keys.front();
    const double progress = controls_.progress("interact");
    cvc::physics::pose at;
    if (driving == 0 && target != 0 && entities_->pose(target, at)) {
      const conf::room_entity *e = entities_->find(target);
      const std::string what = e && !e->name.empty() ? e->name : e ? e->archetype : "it";
      room_view_->set_prompt(
          key + "  Drive " + what, progress,
          cvc::physics::vec3{at.position.x, at.position.y,
                             at.position.z + 0.5 * (e ? e->size[2] : 1.0) + kPromptAbove});
    } else if (driving != 0 && !embodied && progress > 0.0 && self) {
      const double roof = ride ? 0.5 * ride->size[2] : 1.0;
      room_view_->set_prompt(key + "  Get out", progress,
                             cvc::physics::vec3{self[0], self[1], self[2] + roof + kPromptAbove});
    } else if (self && steady_s() < drive_note_until_s_) {
      room_view_->set_prompt(drive_note_, 0.0,
                             cvc::physics::vec3{self[0], self[1], self[2] + 2.0 + kPromptAbove});
    } else {
      room_view_->set_prompt(std::string(), 0.0, cvc::physics::vec3{0.0, 0.0, 0.0});
    }
    // Whoever drives is in their vehicle: no marker of their own.
    std::set<std::string> riders;
    for (const conf::room_participant &p : conf::room_roster(*app_, room_))
      if (cvc::ariadne::read_driving(*app_, room_, p.pid) != 0)
        riders.insert(p.pid);
    room_view_->set_riders(std::move(riders));
  }

  // The room's LOD at work, for a scene that has mesh objects (the default room has none, so this
  // never prints there): a line per new pyramid build, and the rung histogram with drawn against
  // full-detail triangles when it changes, at most every 5 s.
  void log_lod() {
    if (room_view_->lod_builds() != logged_lod_builds_) {
      logged_lod_builds_ = room_view_->lod_builds();
      std::fprintf(stderr, "arigl: room: %zu LOD pyramid build(s) started\n", logged_lod_builds_);
    }
    const cvc::gl::lod_stats &s = room_view_->lod_stats();
    const double now = steady_s();
    if (s.nodes == 0 || s.rung_nodes == logged_lod_rungs_ || now < next_lod_log_s_)
      return;
    logged_lod_rungs_ = s.rung_nodes;
    next_lod_log_s_ = now + 5.0;
    std::string rungs;
    for (std::size_t k = 0; k < s.rung_nodes.size(); ++k)
      rungs += (k ? " " : "") + std::to_string(s.rung_nodes[k]);
    std::fprintf(stderr, "arigl: room: LOD %d object(s), per rung [%s], %llu of %llu tris drawn\n",
                 s.nodes, rungs.c_str(), static_cast<unsigned long long>(s.drawn_tris),
                 static_cast<unsigned long long>(s.full_tris));
  }

  // One advance per frame. The driver advances the per-app world_clock from wall time (the single
  // media stamp, frame().t) and fires the conference's per-frame steps as the ordered observers
  // install_observers() registered. Called from the input pump (run mode) and directly per frame
  // (snapshot mode); a plain local document has no driver and no-ops.
  // A snapshot's last frame: the relay's world the room view draws (OW9e) all in, its dataset's
  // job and install run to their end, rather than the pieces that went in during its frames.
  void finish_view() {
    if (room_view_)
      room_view_->finish_world();
  }

  void pump() {
    if (!tp_ || !driver_)
      return;
    in_pump_ = true;
    struct pumping { // in_pump_ goes false however advance() returns
      bool &on;
      ~pumping() { on = false; }
    } guard{in_pump_};
    driver_->advance(); // measured wall delta; fires kOrderPumpAll .. kOrderActivity in order
  }

  // A browser's audio step, on the worklets' clock (audio_clock_): send what the mic has, and
  // hand peers' audio that has come to their jitter buffers, so neither waits for a frame. The
  // frame loop does the same each frame (forward_streams, drain_inbox), and whichever runs first
  // takes a chunk. A mic chunk is stamped as the native sender stamps it (mic_send_loop): the last
  // frame's world-clock time moved on by the steady clock since, never stepping back.
  void audio_tick() {
    if (!active || in_pump_ || !app_ || !tp_ || !send_media_)
      return;
    now_wall_ =
        std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
    bool stamped = false;
    double stamp = 0.0;
    {
      std::lock_guard<std::mutex> lk(mic_mu_);
      if (clock_wall_ >= 0.0) { // a frame has stamped: the mic's stamps go on from it
        stamp = std::max(mic_stamp_, clock_t_ + (now_wall_ - clock_wall_));
        mic_stamp_ = stamp;
        stamped = true;
      }
    }
    if (stamped)
      forward_streams(stamp, /*audio_only=*/true);
    drain_inbox(/*audio_only=*/true);
  }

  // Register the per-frame steps as ordered observers on the driver, once, in setup(). They fire
  // in ascending kOrder* each advance(), all BEFORE the document's on:tick (conf.pump runs before
  // app_rt_.drain()), preserving the deliberate one-frame lag read_peer_controls relies on.
  void install_observers() {
    using cf = cvc::clock_driver::clock_frame;
    // Drive the state transport first: flush replicated room-tree writes and service queued reads
    // so room-join/roster are in place before anything this frame reads them.
    driver_->add_frame_observer(kOrderPumpAll, [this](const cf &) { tp_->pump_all(); });
    // Our link quality to the room, and reconnecting a lost relay link (~1 Hz).
    driver_->add_frame_observer(kOrderNet, [this](const cf &) { net_step(); });
    // Wall-clock seconds for the talk-hold — deliberately wall time, not world time, so the hold is
    // frame-rate independent and does not freeze when the sim clock is paused or scaled.
    // The mic's sender (or a browser's audio tick) reads the world clock from here too: this
    // frame's t, at now_wall_.
    driver_->add_frame_observer(kOrderWall, [this](const cf &f) {
      now_wall_ = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
                      .count();
      std::lock_guard<std::mutex> lk(mic_mu_); // the native sender, or a browser's audio tick
      clock_t_ = f.t;
      clock_wall_ = now_wall_;
    });
    // Pull the user-list window's per-peer volume/mute (local only, never sent).
    driver_->add_frame_observer(kOrderControls, [this](const cf &) { read_peer_controls(); });
    // Enumerate the camera/mic devices for the pickers LAZILY — once the camera stream is open, so
    // the SDL audio/camera subsystems are already initialized (enumeration is then a cheap refcount
    // bump) and the Asyncify event loop is running. Doing this at setup instead STALLS startup on
    // single-threaded wasm (SDL device queries before the loop runs block / can't resolve). A
    // self-removing one-shot: it checks every frame until the camera token appears, enumerates
    // once, then unregisters so the per-frame check stops.
    dev_enum_h_ = driver_->add_frame_observer(kOrderDevEnum, [this](const cf &) {
      if (!devices_enumerated_ && app_ &&
          !cvc::state::instance(*app_)(prefix_ + ".cam_token").value().empty()) {
        enumerate_devices();
        devices_enumerated_ = true;
        driver_->remove(dev_enum_h_);
      }
    });
    // Map the device combos' picks to cam/mic.want_device for the .ari to re-capture against.
    driver_->add_frame_observer(kOrderApplyDev, [this](const cf &) { apply_device_selection(); });
    // Forward our camera (latest) + mic (ring), each re-stamped with THIS frame's single
    // world-clock reading (frame.t) so a receiver can A/V-align them; also measures our own mic
    // level. (Off the frame, the mic is only bound here, and its sender forwards it.)
    driver_->add_frame_observer(kOrderForward, [this](const cf &f) { forward_streams(f.t); });
    // Route peers' inbound frames (queued by the reader thread) into per-peer buffers, and take
    // in what each peer's audio did since the last frame.
    driver_->add_frame_observer(kOrderDrain, [this](const cf &) { drain_inbox(); });
    // Sum all peers' queued audio into the single mixed output (per-peer volume times the room's
    // distance gain, skip muted).
    driver_->add_frame_observer(kOrderMix, [this](const cf &) { mix_audio(); });
    // Advance each peer's video to its audio clock (skip locally video-muted).
    driver_->add_frame_observer(kOrderShow, [this](const cf &) { sync_and_show(); });
    // Decay talk levels + publish media.<pid>.talking for the name highlight (and our own
    // voice.talking to the room).
    driver_->add_frame_observer(kOrderActivity, [this](const cf &) { publish_activity(); });
  }

  // Pull the per-peer LOCAL controls the user-list window writes — keyed by roster INDEX, which the
  // .ari maps to a pid in peer.<i>.pid — and apply them to peers_. Reads last frame's on_tick
  // values (conf.pump runs before the document tick), a negligible one-frame lag. LOCAL only: never
  // sent.
  void read_peer_controls() {
    if (!app_)
      return;
    auto &st = cvc::state::instance(*app_);
    auto get = [&](const std::string &k) { return st(prefix_ + "." + k).value(); };
    int count = 0;
    try {
      count = std::stoi(get("peer.count"));
    } catch (...) {
      count = 0;
    }
    for (int i = 0; i < count; ++i) {
      const std::string base = "peer." + std::to_string(i);
      const std::string pid = get(base + ".pid");
      if (pid.empty() || pid == pid_)
        continue;
      auto it = peers_.find(pid);
      if (it == peers_.end())
        continue;
      peer_media &pm = it->second;
      const std::string vol = get(base + ".vol");
      if (!vol.empty()) {
        try {
          pm.volume = std::max(0.0f, std::stof(vol));
        } catch (...) {
        }
      }
      // aon/von are "on" checkboxes (default on): muted only when explicitly "0".
      pm.audio_muted = (get(base + ".aon") == "0");
      pm.video_muted = (get(base + ".von") == "0");
    }
  }

  // Enumerate the camera + mic devices and publish their names (newline-joined) to state so the
  // own-camera window's combos can list them (the .ari splits on "\n"); default each selection to
  // the current device (0). Call on the SDL main thread (setup / pump). Browser labels may be
  // generic until camera/mic permission is granted; switching still works by index.
  void enumerate_devices() {
    if (!app_)
      return;
    cam_devices_ = cvc::gl::capture::list_cameras();
    mic_devices_ = cvc::gl::capture::list_audio_capture_devices();
    auto &st = cvc::state::instance(*app_);
    auto join = [](const std::vector<std::string> &v) {
      std::string s;
      for (std::size_t i = 0; i < v.size(); ++i) {
        if (i)
          s += '\n';
        s += v[i];
      }
      return s;
    };
    st(prefix_ + ".cam.devices").value(join(cam_devices_));
    st(prefix_ + ".mic.devices").value(join(mic_devices_));
    if (st(prefix_ + ".cam.sel").value().empty() && !cam_devices_.empty())
      st(prefix_ + ".cam.sel").value(cam_devices_[0]);
    if (st(prefix_ + ".mic.sel").value().empty() && !mic_devices_.empty())
      st(prefix_ + ".mic.sel").value(mic_devices_[0]);
  }

  // Map the combo's selected device NAME (cam.sel / mic.sel) to its index and publish it as
  // cam.want_device / mic.want_device; the .ari re-captures when that index differs from the one it
  // currently has open (cam.cur_device / mic.cur_device).
  void apply_device_selection() {
    if (!app_)
      return;
    auto &st = cvc::state::instance(*app_);
    auto want = [&](const std::vector<std::string> &devs, const char *selkey, const char *wantkey) {
      const std::string sel = st(prefix_ + "." + selkey).value();
      if (sel.empty())
        return;
      for (std::size_t i = 0; i < devs.size(); ++i)
        if (devs[i] == sel) {
          st(prefix_ + "." + wantkey).value(std::to_string(i));
          return;
        }
    };
    want(cam_devices_, "cam.sel", "cam.want_device");
    want(mic_devices_, "mic.sel", "mic.want_device");
  }

  // Publish each participant's boolean "talking" to media.<pid>.talking (self included) — true
  // while its talk-hold has not expired; the .ari copies it into peer.<i>.talking for the name
  // highlight. Ours also goes to the room tree as our voice.talking leaf, on change only, and a
  // peer whose audio is not fresh here (the relay sends us none of it, or its mic is off) is lit
  // by that leaf of its own instead -- so a peer out of earshot still lights up while it talks.
  void publish_activity() {
    if (!app_)
      return;
    auto &st = cvc::state::instance(*app_);
    auto set_talk = [&](const std::string &pid, bool on) {
      st(prefix_ + "." + media_token_key(pid, "talking")).value(on ? "1" : "0");
    };
    const bool self_on = self_talk_until_.load() > now_wall_;
    set_talk(pid_, self_on);
    if (self_on != voice_talking_) {
      // Forced: our tree may hold self_on already, echoed back stale by the relay's re-broadcast.
      cvc::ariadne::conference::write_participant_voice(*app_, room_, pid_, self_on,
                                                        /*force=*/true);
      voice_talking_ = self_on;
    }
    // Our camera on or off, for viewers: we send no frames while it is off (forward_frame), so
    // they show "camera off" from this leaf rather than our last frame.
    const bool video_off = camera_off();
    if (video_off != video_off_) {
      cvc::ariadne::conference::write_participant_video_off(*app_, room_, pid_, video_off,
                                                            /*force=*/true);
      video_off_ = video_off;
    }
    const auto lit = [&](const std::string &pid, const peer_media *pm) {
      if (pm && pm->talk_until > now_wall_)
        return true;
      if (pm && audio_fresh(*pm))
        return false; // its own audio says it is quiet
      bool leaf = false;
      return cvc::ariadne::conference::read_participant_voice(*app_, room_, pid, leaf) && leaf;
    };
    for (auto &kv : peers_)
      set_talk(kv.first, lit(kv.first, &kv.second));
    // Participants that have sent us no media at all (out of range since they joined) are in the
    // room's holon, not in peers_.
    if (holon_)
      for (const std::string &pid : holon_->participants())
        if (pid != pid_ && peers_.find(pid) == peers_.end())
          set_talk(pid, lit(pid, nullptr));
  }

  void stop() {
#ifdef __EMSCRIPTEN__
    audio_clock_.reset(); // no audio tick into what goes below
#endif
    room_view_.reset(); // remove the room's nodes while the SceneGraph is still alive
    peers_.clear();     // close decode proxies before the transport/shard go away
    stop_mic_sender();  // it sends through the lane and the transport: joined before either goes
    mix_out_.reset();   // stops the output's callback, which reads voice_
    for (publisher &p : pubs_)
      p.sub.reset();
    lane_.reset(); // its callbacks feed inbox_, voice_ and the shard: gone before any
    if (calls_ && app_) {
      cvc::ariadne::conference::room_call_client::install(*app_, nullptr);
      calls_->fail_all("the host left its relay");
    }
    if (shard)
      shard->set_transport(nullptr); // a chat request after this stays local
    if (stop_)
      stop_(); // joins the transport reader thread (idempotent: _running.exchange(false))
    // After the readers, which push to it.
    voice_.reset();
    voice_mon_.reset();
  }

  // Stop and join the mic's sender (idempotent): a pop() it is parked in returns once its
  // subscription is closed.
  void stop_mic_sender() {
    if (!mic_sender_.joinable())
      return;
    std::shared_ptr<cvc::ariadne::stream::subscription> sub;
    {
      std::lock_guard<std::mutex> lk(mic_mu_);
      mic_run_ = false;
      sub = std::move(mic_sub_);
    }
    mic_cv_.notify_all();
    if (sub)
      sub->close();
    mic_sender_.join();
  }

  // Join the transport reader BEFORE any member is destroyed. stop() runs in the destructor body,
  // ahead of reverse-order member destruction, so the reader (which the transport destructor would
  // otherwise join only AFTER media_mu_/inbox_ are already gone — they are declared after
  // ws_/grpc_) can no longer fire on_media into a destroyed mutex/vector. This covers every
  // teardown path: snapshot/check/info and a document-load failure return without the run loop's
  // explicit stop(), and an exception unwinding the run loop skips it too. stop() is idempotent, so
  // the run path's explicit call followed by this one is safe. (Single-threaded wasm has no reader
  // thread.)
  ~ConferenceSession() { stop(); }

  // PID's audio gain for its distance from us in the room: aoi_audio_gain over the XY distance from
  // where our avatar is drawn to where PID's is. Unity until the relay has published its AOI params
  // and both poses are known (a peer not placed yet has no distance to fade by).
  float room_gain(const std::string &pid) const {
    if (!aoi_ || !holon_ || !holon_->pose_known(pid) || !holon_->pose_known(pid_))
      return 1.0f;
    const cvc::physics::vec3 a = holon_->display_pose(pid_).position;
    const cvc::physics::vec3 b = holon_->display_pose(pid).position;
    return cvc::ariadne::conference::aoi_audio_gain(std::hypot(b.x - a.x, b.y - a.y), *aoi_);
  }

  // The mix's step each frame: hand voice_ each peer's gain, its local volume (the user's slider)
  // times its distance gain in the room (muted: 0, consumed unheard). The output's callback does
  // the mixing. The Audio window's data is sampled (voice_mon_), and its tuning applied. Every
  // kVoiceLogS, a line per peer heard since the last on how its jitter buffer is doing.
  void mix_audio() {
    if (!voice_)
      return;
    for (const auto &kv : peers_)
      voice_->set_gain(kv.first,
                       kv.second.audio_muted ? 0.0f : kv.second.volume * room_gain(kv.first));
    if (voice_mon_) { // the Audio window: each voice's buffer sampled, and its tuning applied
      double ahead_s = 0.0;
      if (mix_out_ && voice_->rate() > 0 && voice_->channels() > 0)
        ahead_s = static_cast<double>(mix_out_->queued_bytes()) /
                  (static_cast<double>(voice_->rate()) * voice_->channels() * sizeof(float));
      voice_mon_->step(*voice_, steady_s(), out_period_s_, ahead_s);
    }
    if (now_wall_ < next_voice_log_s_)
      return;
    next_voice_log_s_ = now_wall_ + kVoiceLogS;
    for (auto &kv : peers_) {
      cvc::voice_mixer::peer_stats st;
      if (!voice_->stats(kv.first, st))
        continue;
      cvc::voice_mixer::peer_stats &was = kv.second.voice_logged;
      if (st.played_frames == was.played_frames)
        continue; // not heard since the last log
      const double ms_per_frame = 1000.0 / static_cast<double>(voice_->rate());
      std::fprintf(stderr,
                   "arigl: voice %s: target %.0f ms, buffered %.0f ms, ran dry %llu (late %llu), "
                   "trimmed %.0f ms, overflow %.0f ms in %.0f s; device %.0f ms\n",
                   kv.first.c_str(), st.target_s * 1000.0, st.buffered_s * 1000.0,
                   static_cast<unsigned long long>(st.underruns - was.underruns),
                   static_cast<unsigned long long>(st.late_underruns - was.late_underruns),
                   static_cast<double>(st.trimmed_frames - was.trimmed_frames) * ms_per_frame,
                   static_cast<double>(st.overflow_frames - was.overflow_frames) * ms_per_frame,
                   static_cast<double>(st.played_frames - was.played_frames) * ms_per_frame /
                       1000.0,
                   out_period_s_ * 1000.0);
      was = st;
    }
  }

  // Open the ONE mixed output, in voice_'s format, on the frame's thread. The output pulls from the
  // mixer on its own thread (or the page's audio callback). A device that takes its audio in large
  // blocks (a browser's 43 ms) gets jitter buffers that hold a block and then some. A failed open
  // (no audio device) leaves it null and is tried again on a frame with more audio; talk and the
  // roster do not need it.
  void open_voice_output() {
    cvc::voice_mixer *v = voice_.get();
    if (!v)
      return;
    cvc::gl::playback::audio_output_spec spec;
    spec.sample_rate = v->rate();
    spec.channels = v->channels();
    cvc::gl::playback::audio_output_open opened;
    try {
      opened = cvc::gl::playback::open_audio_output_pull(
          spec, [v](float *out, std::size_t frames) { v->pull(out, frames, steady_s()); });
    } catch (...) {
      opened = cvc::gl::playback::audio_output_open();
    }
    if (!opened.sink)
      return;
    out_period_s_ = opened.sink->device_period_s();
    if (out_period_s_ > 0.0)
      v->set_delay_floor(out_period_s_ + 0.02, 2.0 * out_period_s_);
    mix_out_ = std::move(opened.sink);
    const cvc::voice_mixer::params vp = v->parameters();
    std::fprintf(stderr,
                 "arigl: audio out %s at %d Hz x %d, device %.1f ms, jitter buffers start at %.0f "
                 "ms (least %.0f)\n",
                 opened.name.c_str(), spec.sample_rate, spec.channels, out_period_s_ * 1000.0,
                 vp.start_delay_s * 1000.0, vp.min_delay_s * 1000.0);
  }

  // Forward our local streams (camera: freshest frame; mic: every chunk in order) to the relay,
  // which fans them to the peers. EVERY outgoing frame is stamped with the common world-clock time
  // so a receiver can A/V-sync them — the sources' own pts (SDL camera vs SDL audio vs synthetic)
  // are not comparable across streams. AUDIO_ONLY: the mic alone (the audio tick).
  void forward_streams(double stamp, bool audio_only = false) {
    if (!app_)
      return;
    auto &reg = cvc::ariadne::stream::stream_registry::for_app(*app_);
    for (publisher &p : pubs_) {
      if (audio_only && !p.ring)
        continue;
      const std::string token = cvc::state::instance(*app_)(prefix_ + "." + p.key).value();
      if (token.empty())
        continue;
      // The mic off the frame: bound here, drained by its sender (mic_send_loop).
      const bool sender = p.ring && audio_threads_;
      if (token != p.token) { // the .ari (re)opened the stream — rebind
        p.token = token;
        p.sub.reset();
        p.last_seq = -1;
        if (sender)
          hand_mic(nullptr);
      }
      if (!p.sub) {
        cvc::ariadne::stream::stream_channel *ch = reg.lookup(p.token);
        if (!ch)
          continue; // not open yet
        p.sub = ch->subscribe(p.ring ? cvc::ariadne::stream::deliver_mode::ring
                                     : cvc::ariadne::stream::deliver_mode::latest,
                              p.ring ? 8 : 1);
        if (!p.sub)
          continue;
        if (sender)
          hand_mic(p.sub);
      }
      if (sender)
        continue;
      if (p.ring) { // audio: forward every new chunk in order
        cvc::ariadne::stream::frame_ptr f;
        while (p.sub->try_pop(f))
          if (f)
            forward_frame(p, *f, stamp);
      } else { // video: forward the freshest frame if it is new
        cvc::ariadne::stream::frame_ptr f = p.sub->latest();
        if (f && f->seq > p.last_seq)
          forward_frame(p, *f, stamp);
      }
    }
  }

  void forward_frame(publisher &p, const cvc::ariadne::stream::frame &f, double stamp) {
    p.last_seq = f.seq;
    if (p.kind == "mic") {
      send_mic(f, now_wall_, stamp);
      return;
    }
    // A muted camera sends nothing: viewers show "camera off" from our video.off leaf.
    if (!camera_off())
      send_frame(p.kind, f, stamp);
  }

  // Send our mic chunk F, captured by NOW (steady_s), stamped STAMP: in Opus where this build has
  // it, else as it is; nothing through a silence. On the mic's sender off the frame, else on the
  // frame (the one thread that touches the uplink's state below either way).
  void send_mic(const cvc::ariadne::stream::frame &f, double now, double stamp) {
    if (f.format.codec == "f32" && f.data && f.size >= sizeof(float)) {
      const double rms = chunk_rms(reinterpret_cast<const float *>(f.data), f.size / sizeof(float));
      // Self voice activity: measure our own forwarded mic so OUR name lights up in the list too.
      if (rms > kTalkThreshold)
        self_talk_until_.store(now + kTalkHold);
      // Silence is not sent: a chunk goes out while the voice is on or within kSendHold after it,
      // so a quiet or muted mic costs nothing (receivers mix silence for a peer with no chunks).
      if (rms > kSendThreshold)
        mic_send_until_ = now + kSendHold;
      if (now > mic_send_until_) {
        if (mic_opus_)
          mic_opus_->reset(); // the next talk spurt starts afresh
        return;
      }
      if (send_opus(f, stamp))
        return;
    }
    send_frame("mic", f, stamp);
  }

  // Send F as it is, as our stream KIND, stamped STAMP.
  void send_frame(const std::string &kind, const cvc::ariadne::stream::frame &f, double stamp) {
    cvc::media_frame mf;
    mf.origin_node_id = pid_;
    mf.stream_id = kind;
    mf.codec = f.format.codec;
    mf.width = static_cast<std::uint32_t>(f.format.w);
    mf.height = static_cast<std::uint32_t>(f.format.h);
    mf.sample_rate = static_cast<std::uint32_t>(f.format.sample_rate);
    mf.channels = static_cast<std::uint32_t>(f.format.channels);
    mf.seq = f.seq;
    mf.pts_seconds = stamp; // the COMMON clock, not the source pts
    mf.payload.assign(f.data, f.data + f.size);
    send_media_(mf);
  }

  // Give the mic's sender SUB to drain (null: none). The one it had is closed, which returns its
  // pop().
  void hand_mic(std::shared_ptr<cvc::ariadne::stream::subscription> sub) {
    std::shared_ptr<cvc::ariadne::stream::subscription> old;
    {
      std::lock_guard<std::mutex> lk(mic_mu_);
      old = std::exchange(mic_sub_, sub);
    }
    mic_cv_.notify_all();
    if (old && old != sub)
      old->close();
  }

  // The mic's sender: each chunk out as the producer delivers it, stamped with the world clock
  // moved on from the last frame's reading (stamps never step back).
  void mic_send_loop() {
    std::unique_lock<std::mutex> lk(mic_mu_);
    while (mic_run_) {
      const std::shared_ptr<cvc::ariadne::stream::subscription> sub = mic_sub_;
      if (!sub) {
        mic_cv_.wait(lk);
        continue;
      }
      lk.unlock();
      cvc::ariadne::stream::frame_ptr f;
      const bool got = sub->pop(f); // until a chunk comes, or the subscription is closed
      lk.lock();
      if (!got) {
        if (mic_sub_ == sub)
          mic_sub_.reset(); // its stream closed: wait for the next one
        continue;
      }
      if (!f || mic_sub_ != sub)
        continue; // handed another meanwhile: this chunk is the old stream's
      const double now = steady_s();
      const double stamp = std::max(mic_stamp_, clock_t_ + (now - clock_wall_));
      mic_stamp_ = stamp;
      lk.unlock();
      send_mic(*f, now, stamp);
      lk.lock();
    }
  }

  // Send mic chunk F as Opus packets, when this build has libopus and the encoder opens at the
  // mic's rate (Opus has 8, 12, 16, 24 and 48 kHz). False: send it as f32.
  bool send_opus(const cvc::ariadne::stream::frame &f, double stamp) {
    if (!cvc::opus_available() || f.format.channels <= 0)
      return false;
    if (!mic_opus_ || mic_opus_->rate() != f.format.sample_rate ||
        mic_opus_->channels() != f.format.channels)
      mic_opus_ = std::make_unique<cvc::opus_encoder>(f.format.sample_rate, f.format.channels,
                                                      kOpusBitrate);
    if (!mic_opus_->valid())
      return false;
    const int frames = static_cast<int>(f.size / sizeof(float)) / f.format.channels;
    for (cvc::opus_packet &pk :
         mic_opus_->encode(reinterpret_cast<const float *>(f.data), frames)) {
      cvc::media_frame mf;
      mf.origin_node_id = pid_;
      mf.stream_id = "mic";
      mf.codec = "opus";
      mf.sample_rate = static_cast<std::uint32_t>(f.format.sample_rate);
      mf.channels = static_cast<std::uint32_t>(f.format.channels);
      mf.seq = mic_opus_seq_++; // packets, not chunks: a receiver reads a gap as a lost packet
      mf.pts_seconds = stamp;
      mf.payload = std::move(pk.bytes);
      send_media_(mf);
    }
    return true;
  }

  // Peer PM's Opus packet M as f32, after concealment for a packet or two lost before it.
  // voice_rx_mu_ held.
  std::vector<float> decode_opus(voice_rx &pm, const cvc::media_frame &m) {
    const int rate = m.sample_rate > 0 ? static_cast<int>(m.sample_rate) : 48000;
    const int ch = m.channels > 0 ? static_cast<int>(m.channels) : 1;
    if (!pm.opus || pm.opus->rate() != rate || pm.opus->channels() != ch) {
      pm.opus = std::make_unique<cvc::opus_decoder>(rate, ch);
      pm.opus_seq = -1;
    }
    std::vector<float> out;
    if (!pm.opus->valid()) {
      if (!opus_warned_)
        std::fprintf(stderr, "arigl: a peer's mic is Opus, and this build has no libopus to "
                             "decode it: that mic is silent here\n");
      opus_warned_ = true;
      return out;
    }
    // A packet at or behind the last one (a duplicate, or one overtaken on an unordered lane) is
    // dropped; far behind, the sender started over (it reloaded), and its decoder does too.
    if (pm.opus_seq >= 0 && m.seq <= pm.opus_seq) {
      if (pm.opus_seq - m.seq < 50)
        return out;
      pm.opus = std::make_unique<cvc::opus_decoder>(rate, ch);
      pm.opus_seq = -1;
    }
    if (pm.opus_seq >= 0 && m.seq > pm.opus_seq + 1 && m.seq <= pm.opus_seq + 3)
      for (std::int64_t lost = pm.opus_seq + 1; lost < m.seq; ++lost) {
        const std::vector<float> c = pm.opus->conceal(rate / 50); // a 20 ms packet
        out.insert(out.end(), c.begin(), c.end());
      }
    pm.opus_seq = m.seq;
    const std::vector<float> d = pm.opus->decode(m.payload.data(), m.payload.size());
    out.insert(out.end(), d.begin(), d.end());
    return out;
  }

  // Peer M.origin_node_id's mic chunk M, arriving at NOW (steady_s): decode it and push it to that
  // peer's jitter buffer in voice_, which the device drains on its own thread. On the thread it
  // arrives on (the transport's reader, or the lane's) where the audio is off the frame, else from
  // drain_inbox.
  void receive_voice(const cvc::media_frame &m, double now) {
    std::lock_guard<std::mutex> lk(voice_rx_mu_);
    voice_rx &rx = voice_rx_[m.origin_node_id];
    std::vector<float> pcm;
    if (m.codec == "opus") {
      pcm = decode_opus(rx, m);
    } else if (!m.payload.empty() && (m.payload.size() % sizeof(float)) == 0) {
      pcm.resize(m.payload.size() / sizeof(float));
      std::memcpy(pcm.data(), m.payload.data(), m.payload.size());
    }
    if (!pcm.empty()) {
      // Voice activity: a loud chunk holds the peer "talking" for kTalkHold seconds, for the name
      // highlight. Independent of the audio output (which can fail to open with no device), so
      // "talking" works even where playback does not.
      if (chunk_rms(pcm.data(), pcm.size()) > kTalkThreshold)
        rx.talk_until = now + kTalkHold;
      const int rate = m.sample_rate > 0 ? static_cast<int>(m.sample_rate) : 48000;
      const int ch = m.channels > 0 ? static_cast<int>(m.channels) : 1;
      if (voice_ && rate == voice_->rate() && ch == voice_->channels()) {
        voice_->push(m.origin_node_id, pcm.data(), pcm.size(), now);
      } else if (voice_ && !voice_format_warned_) {
        std::fprintf(stderr, "arigl: a peer's mic is %d Hz x %d, the mix %d Hz x %d: not mixed\n",
                     rate, ch, voice_->rate(), voice_->channels());
        voice_format_warned_ = true;
      }
    }
    rx.last_pts = m.pts_seconds;
    rx.last_wall = now;
    ++rx.chunks;
  }

  // What each peer's audio did since the last frame, into peers_: its talk highlight and its A/V
  // clock. The first frame with audio to play opens the mixed output.
  void take_voice() {
    bool more = false;
    {
      std::lock_guard<std::mutex> lk(voice_rx_mu_);
      for (const auto &kv : voice_rx_) {
        const voice_rx &rx = kv.second;
        peer_media &pm = peers_[kv.first];
        if (rx.chunks == pm.audio_chunks)
          continue;
        more = true;
        pm.audio_chunks = rx.chunks;
        pm.last_audio_pts = rx.last_pts;
        pm.last_audio_wall = rx.last_wall;
        pm.talk_until = rx.talk_until;
        pm.has_audio = true;
      }
    }
    if (more && !mix_out_)
      open_voice_output();
  }

  // Route each queued peer frame: camera -> a pts-ordered buffer + a lazily-opened decode proxy
  // the tile renders; mic (where the audio is on the frame) -> receive_voice. Then take in what
  // each peer's audio did (take_voice). AUDIO_ONLY (a browser's audio tick): the mic frames; the
  // rest stay queued, in order, for the frame.
  void drain_inbox(bool audio_only = false) {
    std::vector<cvc::media_frame> batch;
    {
      std::lock_guard<std::mutex> lk(media_mu_);
      batch.swap(inbox_);
    }
    std::vector<cvc::media_frame> later; // not the audio tick's
    for (cvc::media_frame &m : batch) {
      if (audio_only && m.stream_id != "mic") {
        later.push_back(std::move(m));
        continue;
      }
      if (m.origin_node_id.empty() || m.origin_node_id == pid_)
        continue; // never play/show ourselves as a peer
      if (m.stream_id == "mic") {
        receive_voice(m, now_wall_);
        continue;
      }
      peer_media &pm = peers_[m.origin_node_id]; // "camera" (video)
      if (!pm.video_proxy && m.width > 0 && m.height > 0) {
        cvc::ariadne::stream::stream_params p;
        p.id = "peer_" + m.origin_node_id + "_camera"; // origin is already a safe node id
        p.format.kind = cvc::ariadne::stream::frame_kind::video_raw;
        p.format.codec = m.codec.empty() ? std::string("mjpeg") : m.codec;
        p.format.w = static_cast<int>(m.width);
        p.format.h = static_cast<int>(m.height);
        p.format.stride = static_cast<int>(m.width) * 4; // descriptor only; bytes alias on inject
        p.expected_subscribers = 1;
        pm.video_proxy = cvc::ariadne::stream::stream::open(*app_, p);
        if (pm.video_proxy)
          cvc::state::instance (*app_)(prefix_ + "." + media_token_key(m.origin_node_id, "camera"))
              .value(pm.video_proxy->token());
      }
      if (pm.video_proxy && m.width > 0 && m.height > 0) {
        vframe vf;
        vf.pts = m.pts_seconds;
        vf.bytes = std::make_shared<std::vector<std::uint8_t>>(std::move(m.payload));
        pm.vbuf.push_back(std::move(vf));
        while (pm.vbuf.size() > 60) // never buffer more than ~1 s (bounds a stalled/absent clock)
          pm.vbuf.pop_front();
      }
    }
    if (!later.empty()) { // ahead of what has come since
      std::lock_guard<std::mutex> lk(media_mu_);
      inbox_.insert(inbox_.begin(), std::make_move_iterator(later.begin()),
                    std::make_move_iterator(later.end()));
    }
    take_voice();
  }

  // A/V sync: display the newest buffered video frame the peer's audio has reached. The audio
  // currently at the speaker has pts (last-enqueued pts - queued seconds); both streams were
  // stamped with the sender's world clock, so showing the frame at that pts lines the lips to the
  // sound. With no fresh audio from a peer (none yet, or none for kAudioFreshS: a muted or cut mic)
  // the target is +inf, so the freshest frame shows immediately (no added delay) instead of waiting
  // on an audio clock that has stopped.
  void sync_and_show() {
    double out_s = out_period_s_;
    if (mix_out_ && voice_ && voice_->rate() > 0 && voice_->channels() > 0)
      out_s += static_cast<double>(mix_out_->queued_bytes()) /
               (static_cast<double>(voice_->rate()) * voice_->channels() * sizeof(float));
    for (auto &kv : peers_) {
      peer_media &pm = kv.second;
      if (!pm.video_proxy)
        continue;
      if (pm.video_muted) { // locally hidden: stop advancing (the tile freezes); drop the backlog
        pm.vbuf.clear();
        continue;
      }
      // This peer's audio latency = what its jitter buffer holds + the output's (its device
      // buffer, and what it holds queued: a browser's worklet ring). Show the video frame whose pts
      // the audio has reached: last_audio_pts minus that. (With no output open nothing drains the
      // buffers, and they say nothing of what is heard.)
      double target = 1e18;
      if (audio_fresh(pm) && mix_out_)
        target = pm.last_audio_pts - out_s - voice_->buffered_s(kv.first);
      std::shared_ptr<std::vector<std::uint8_t>> show;
      double show_pts = pm.shown_pts;
      while (!pm.vbuf.empty() &&
             pm.vbuf.front().pts <= target) { // drop all due frames, keep the last
        show = pm.vbuf.front().bytes;
        show_pts = pm.vbuf.front().pts;
        pm.vbuf.pop_front();
      }
      if (show && show_pts > pm.shown_pts) {
        pm.video_proxy->channel().publish_external(show->data(), show->size(), show_pts, show);
        pm.shown_pts = show_pts;
      }
    }
  }
#else
  bool active = false;
  bool setup(cvc::app &, const std::string &, cvc::gl::ImGuiBackend &) {
    if (const char *r = std::getenv("CVC_ARIADNE_RELAY"); r && *r)
      std::fprintf(stderr, "arigl: CVC_ARIADNE_RELAY is set but this build has no conference "
                           "transport (CVC_ENABLE_WS=OFF and CVC_ENABLE_GRPC=OFF); running the "
                           "document locally.\n");
    return false;
  }
  void attach_view(cvc::gl::SceneRenderer &, cvc::gl::CameraController &, cvc::gl::ImGuiOverlay &) {
  }
  void gamepad(cvc::gl::SdlGamepad *) {}
  void pump() {}
  void finish_view() {}
  void stop() {}
#endif
};

// ── a real window (ImGui over the VTK scene) ────────────────────────────────────────────────────

bool has_flag(const ari::HostOptions &o, const char *flag) {
  return std::find(o.extra_flags.begin(), o.extra_flags.end(), flag) != o.extra_flags.end();
}

// The GL a SceneRenderer renders with: its vendor, renderer and version lines, from one offscreen
// render. False where there is no usable OpenGL (checked first, so a headless box says so rather
// than failing in VTK).
bool describe_gl(cvc::gl::SceneRenderer &view, std::string &out) {
  vtkRenderWindow *w = view.renderWindow();
  if (!w || !w->SupportsOpenGL())
    return false;
  w->Render();
  const char *caps = w->ReportCapabilities();
  if (!caps)
    return true;
  std::istringstream lines(caps);
  for (std::string line; std::getline(lines, line);)
    if (line.rfind("OpenGL vendor", 0) == 0 || line.rfind("OpenGL renderer", 0) == 0 ||
        line.rfind("OpenGL version", 0) == 0)
      out += line + "\n";
  return true;
}

int print_info(ari::HostInfo info, const ari::HostOptions &o) {
  if (!o.doc.empty()) {
    std::fprintf(stderr,
                 "arigl: info takes no document (arigl check doc.ari reports what one needs)\n");
    return 2;
  }
  std::fputs(ari::format_host_info(info, has_flag(o, "--json"), has_flag(o, "--functions")).c_str(),
             stdout);
  return 0;
}

// §5.13 video: / audio:: `app`'s player (cvcMedia's FFmpeg + SDL3, where this host has it) and
// where it may play (--media-play; by default not over SSH, where the sound would play remotely).
// Each app the host makes gets its own.
void setup_media(cvc::app &app, const ari::HostOptions &o) {
#ifdef __EMSCRIPTEN__
  cvc::ariadne::media::register_browser_player(app); // arigl-web: the page's <video> / <audio>
#else
  cvc::media::register_ariadne_player(app);
#endif
  if (!o.media_play.empty()) {
    cvc::ariadne::media::PlayPolicy policy = cvc::ariadne::media::PlayPolicy::Auto;
    cvc::ariadne::media::parse_play_policy(o.media_play, policy);
    cvc::ariadne::media::set_play_policy(app, policy);
  }
}

// snapshot --seconds / --mp4: what gla::record_frames runs, from the flags.
gla::RecordOptions record_options(const ari::HostOptions &o) {
  gla::RecordOptions r;
  r.mp4 = o.mp4;
  r.png = o.png;
  r.seconds = o.seconds;
  r.fps = o.fps > 0 ? o.fps : 30;
  r.lead_frames = o.frames;
  return r;
}

int run_window(const ari::HostOptions &o, [[maybe_unused]] const Scripting &scripting) {
  const bool offscreen = o.command != "run"; // snapshot and check never open a window
  if (o.command == "snapshot" && o.png.empty() && o.mp4.empty()) {
    std::fprintf(stderr, "arigl: a window snapshot needs --png FILE or --mp4 FILE (or use "
                         "--terminal)\n");
    return 2;
  }
  const int width = o.width ? o.width : 1024, height = o.height ? o.height : 768;
  if (!o.mp4.empty()) { // an encoder, and a size it takes, before the document loads
    std::string why;
    if (width % 2 || height % 2) {
      std::fprintf(stderr,
                   "arigl: --mp4 needs an even --width and --height (H.264's 4:2:0), "
                   "not %dx%d\n",
                   width, height);
      return 2;
    }
    if (cvc::media::video_encoder(gla::record_writer_options(record_options(o), width, height),
                                  &why)
            .empty()) {
      std::fprintf(stderr, "arigl: --mp4: no video encoder: %s\n", why.c_str());
      return 2;
    }
  }

  cvc::app app;
  ari::apply_exec_policy(app, o); // --exec-policy, before anything builds the scheduler
  setup_media(app, o);
  set_log_verbosity(app);
  cvc::gl::SceneGraph sg(app, o.prefix.empty() ? kDefaultPrefix : o.prefix);
  // The viewer is "main", as the shared components expect: camera_controls binds
  // viewers.main.camera.settings.*.
  cvc::gl::SceneRenderer view(sg, width, height, offscreen, "main");
  view.setBackground(0.09, 0.10, 0.12);
  cvc::gl::CameraController cam(view);
  cam.setMode(cvc::gl::CameraController::Mode::Orbit);
  cvc::gl::TouchGestures touch(view, cam); // Tab orbit / fly, drag to look
  cvc::gl::ImGuiOverlay ui(view);
  ui.attachCamera(cam);
  ui.setVisible(true);

  gla::AriRuntime rt(view, cam, ui);
  if (const std::string error = rt.enable_net(o.net); !error.empty()) {
    std::fprintf(stderr, "arigl: %s\n", error.c_str());
    return 2;
  }
  // ARIADNE_SHELL.md 4.13 a run keeps what the document's saved: names (not a snapshot or a
  // check): the owner-only file natively, localStorage in the browser.
  if (o.command == "run" && o.saved_settings)
    rt.app_runtime().set_settings_store(ari::default_settings_store(o.settings_dir));
  gla::register_gl_basics(app);
  gla::register_streaming(app);
  gla::register_window_widgets(rt.backend(), app);
  if (!publish_images(app, rt.backend(), o))
    return 1;
  // Conference mode (no-op unless CVC_ARIADNE_RELAY is set): register the room verbs and dial the
  // relay (WebSocket for ws://|wss://, gRPC for grpc://), so the document (conference_roster.ari)
  // joins a hosted room.
  cvc::gl::SdlGamepad pad; // the first gamepad plugged in: the room's controls and the Controls
                           // window read it (declared first: it outlives the session)
  ConferenceSession conf;
  // A conference-setup failure must not take down the runtime — fall back to running the document
  // locally (no relay) and say why, rather than letting the exception abort main.
  try {
    if (conf.setup(app, sg.getStatePrefix(), rt.backend()))
      conf.attach_view(view, cam, ui); // the room in 3D behind the conference windows
  } catch (const std::exception &e) {
    std::fprintf(stderr, "arigl: conference setup failed (%s); running the document locally\n",
                 e.what());
  }
  const auto relay = attach_document_relay(app, rt.app_runtime(), o, conf.active);
  if (!relay)
    return 2;
  for (const std::string &d : o.component_paths)
    rt.add_component_path(d);
  rt.app_runtime().register_quit(); // on: quit and (quit [code]): the exit status is the code
#ifdef CVC_ARIADNE_PYTHON
  if (is_python_program(o.doc)) // its args are the program's: sys.argv
    rt.app_runtime().set_document_args({}, "arigl " + o.command + " " + o.doc,
                                       /*validate=*/o.command != "check");
  else
#endif
    rt.app_runtime().set_document_args(o.doc_args, "arigl " + o.command + " " + o.doc,
                                       /*validate=*/o.command != "check");
  if (o.command == "info") {
    ari::HostInfo info = ari::gather_host_info(rt.app_runtime().runtime(), kRuntimeName);
    info.backend = "imgui";
    info.gl = describe_gl(view, info.gl_info);
    return print_info(std::move(info), o);
  }
  // A gallery ($CVC_ARIGL_GALLERY) in the browser: a demo picked from its Demos menu that is a
  // document loads in this window between frames (the run loop below). Natively the shell has
  // taken its place (stage_shell): the catalog is its Apps menu.
  std::string gallery_error;
#ifdef __EMSCRIPTEN__
  const arigl::gallery gallery = arigl::gallery::load(
      std::getenv("CVC_ARIGL_GALLERY") ? std::getenv("CVC_ARIGL_GALLERY") : "", &gallery_error);
#else
  const arigl::gallery gallery{};
#endif
  if (!gallery_error.empty())
    std::fprintf(stderr, "arigl: CVC_ARIGL_GALLERY: %s\n", gallery_error.c_str());
  std::string gallery_next;  // a document the Demos menu asked for
  bool gallery_left = false; // the Demos menu started another program
  // The Network cache window, in every document, while the network is on.
  const bool http_cache = add_http_cache_window(app, rt.app_runtime(), o.component_paths);
  // arigl's menus: Settings after the document's own; with a gallery, a menu bar of arigl's that
  // stays the same from document to document, the document's menus under Document. Settings opens
  // the Keys window (every document's keys, and the camera's) and the Network cache window, and
  // holds the scene's display settings.
  const auto host_menus = [&](const std::string &doc) {
    std::vector<ari::Widget> menus;
    if (!gallery.empty())
      menus.push_back(gallery.menu(doc));
    menus.push_back(ari::AppRuntime::document_menus(gallery.empty() ? "" : "Document"));
    // Controls... (the camera's keys and mouse) and the scene's display settings mean nothing to a
    // document with no scene (a feed, a form): they show only while the loaded one has a scene
    // (AriRuntime::load writes ariadne.scene), so they come and go with a gallery's documents.
    // In the Ariadne shell they also show while an application's scene has the focus, and act on
    // it (ariadne.scene_focus, ARIADNE_SHELL.md 4.4). The cache is the app's, so its item is in
    // every document's.
    const auto scene_only = [](ari::Widget w) {
      w.visible_when = "(or (= (state-get \"ariadne.scene\") \"1\")"
                       " (not (or (is-null (state-get \"ariadne.scene_focus\"))"
                       " (= (state-get \"ariadne.scene_focus\") \"\"))))";
      return w;
    };
    std::vector<ari::Widget> settings = {scene_only(keys_menu_item()), clock_menu_item(),
                                         bell_menu_item()};
    if (http_cache)
      settings.push_back(http_cache_menu_item());
    settings.push_back(scene_only(ari::separator()));
    settings.push_back(scene_only(ari::custom("scene_settings")));
    menus.push_back(ari::menu("Settings", std::move(settings)));
    return menus;
  };
  // The Controls window's UI size: the overlay's own scale in the state tree, which it applies at
  // the next frame (1, on a touch device as with a mouse, until the user picks another). On a
  // touch screen, the friction a finger's fling glides against as well.
  {
    const std::string ui_path =
        "/" + cvc::gl::UiSettings::viewerStatePath(sg.getStatePrefix(), view.name());
    ari::UiSizeControl ui_size;
    ui_size.path = ui_path + ".scale";
    if (ui.touchMode())
      ui_size.scroll_friction = ui_path + ".scroll_friction";
    rt.app_runtime().set_host_ui_size(std::move(ui_size));
  }
  rt.app_runtime().runtime().set_clock(o.command == "run"); // the tray's clock (§5.22)
  rt.app_runtime().set_host_menus(host_menus(o.doc));
  std::vector<ari::KeyBinding> host_keys = camera_keys(cam);
  if (conf.active) // walking our avatar in the room
    for (ari::KeyBinding &k : avatar_keys(view))
      host_keys.push_back(std::move(k));
  rt.app_runtime().set_host_keys(std::move(host_keys));
  rt.app_runtime().set_host_mouse(
      camera_mouse(cam, ui.touchMode(), conf.active, rt.app_runtime().prefix()));
  // $CVC_ARIGL_LOOK=mouse starts in mouse look (the browser page's ?look=mouse), =drag in drag to
  // look; otherwise the camera's own setting stands.
  if (const char *look = std::getenv("CVC_ARIGL_LOOK"); look && !ui.touchMode()) {
    if (std::string(look) == "mouse")
      cam.setMouseLookEnabled(true);
    else if (std::string(look) == "drag")
      cam.setMouseLookEnabled(false);
  }
  if (!gallery.empty())
    gallery.install(rt.app_runtime(), &gallery_next, &gallery_left);
  // What follows the load: check's status, snapshot's frames, or run's loop. A Python
  // program's host.run() runs it too.
  const auto after_load = [&]() -> int {
    ari::report_running(); // the browser shell takes its loading screen down
    // The rich scene panels (scene_panel / stage_lighting_panel / scene_menu), for a document that
    // uses them rather than the declarative components, and Settings' scene_settings. They need the
    // realized lighting rig, so a document loaded later registers them again.
    const auto register_panels = [&] {
      const gla::RealizedScene *realized = rt.realized();
      cvc::gl::StageLighting *rig =
          realized && !realized->rigs.empty() ? realized->rigs.front().get() : nullptr;
      // Settings' scene items act on the scene that has the focus: an Ariadne shell application's
      // in the main view or in its scene window, else the document's (ARIADNE_SHELL.md 4.4).
      gla::register_scene_panels(rt.backend(), sg, rig, [&rt] { return rt.focused_scene(); });
    };
    register_panels();
    // Between frames: load the document the Demos menu picked, in place of this one. A document
    // that fails to load leaves the current one running.
    const auto switch_document = [&] {
      if (gallery_left)
        rt.request_close();
      if (gallery_next.empty())
        return;
      const std::string next = std::exchange(gallery_next, std::string());
      rt.app_runtime().set_host_menus(host_menus(next));
      rt.app_runtime().set_document_args({}, "arigl run " + next);
      try {
        print_warnings(rt.load(next));
        register_panels();
        arigl::gallery::show_in_url(next);
      } catch (const std::exception &e) {
        std::fprintf(stderr, "arigl: %s\n", e.what());
      }
    };
    if (o.command == "check")
      return rt.app_runtime().exit_code(); // an init: that called (quit code)

    if (o.command == "snapshot" && o.seconds > 0) { // the scene on its clock, maybe recorded
      gla::RecordOptions rec = record_options(o);
      rec.before_frame = [&conf] { conf.pump(); }; // as below: a live conference must pump too
      const gla::RecordResult r = gla::record_frames(rt, view, rec);
      print_warnings(rt.take_warnings());
      if (!r.ok) {
        std::fprintf(stderr, "arigl: %s\n", r.error.c_str());
        return 1;
      }
      if (!o.mp4.empty())
        std::fprintf(stderr, "arigl: recorded %d frames (%.3g s at %d fps, %dx%d, %s) to %s\n",
                     r.frames, r.frames / static_cast<double>(rec.fps), rec.fps, r.width, r.height,
                     r.encoder.c_str(), o.mp4.c_str());
      return rt.app_runtime().exit_code();
    }
    if (o.command == "snapshot") {
      rt.set_fixed_clock(true); // reproducible: the scene clock advances 1/30 s a frame
      const int frames = std::max(1, o.frames);
      bool settle = false;
      const auto period = snapshot_period(o);
      for (int f = 0; f < frames; ++f) {
        const auto start = std::chrono::steady_clock::now();
        conf.pump(); // publish this frame's room-tree + media to the relay (run mode does this via
                     // the input pump, set below; a snapshot of a live conference must pump too)
        rt.frame(1.0 / 30.0);
        // (quit code) ends the snapshot at the frame it quit on, as ari's does.
        const bool last = f + 1 == frames || rt.app_runtime().should_close();
        // The last frame waits for the document's requests and pictures (§5.11), if it has any out.
        if (last)
          settle = !rt.app_runtime().should_close() &&
                   (o.net.enabled || rt.app_runtime().runtime().media_stale());
        if (last)
          conf.finish_view(); // the relay's world drawn all in (OW9e)
        if (last && !settle)
          view.writePNG(o.png.c_str()); // renders and writes the last frame
        else
          rt.render();
        if (last)
          break;
        std::this_thread::sleep_until(start + period);
      }
      if (settle) { // the frame shows what the document's requests brought back
        rt.app_runtime().settle(
            [&] {
              rt.frame(1.0 / 30.0);
              rt.render();
            },
            o.settle > 0 ? o.settle : ari::kDefaultSettleSeconds);
        rt.frame(1.0 / 30.0);
        view.writePNG(o.png.c_str());
      }
      print_warnings(rt.take_warnings());
      return rt.app_runtime().exit_code();
    }

    // The frame loop prints each warning as it comes (print_warnings below); they also go to
    // --log FILE and to the browser page (host_warnings.h).
    ari::LiveWarnings live("arigl", o.log, /*stderr_when_not_a_terminal=*/false);
    if (!live.error().empty()) {
      std::fprintf(stderr, "arigl: %s\n", live.error().c_str());
      return 2;
    }
    rt.app_runtime().set_warning_listener([&live](const std::string &w) { live(w); });
    // The listener and the input pump point at this loop's locals (live, sdl): take them back
    // when it ends, however it ends, so no later frame calls into what has gone.
    struct Unhook {
      gla::AriRuntime &rt;
      ~Unhook() {
        rt.set_input_pump({});
        rt.app_runtime().set_warning_listener({});
      }
    } unhook{rt};

    // Input the VTK interactor does not carry: touch navigation, SDL's keys and pointer (the
    // documents' on_key / on_pointer), and the OS signals trapped below. Fed before the drain, so
    // the document sees them this frame.
    cvc::gl::SdlInput sdl;
    sdl.init();
    std::string exit_signal;
    ari::host_signals &osSignals = ari::signals_of(app); // trapped while signalRoute (below) lives
    rt.set_input_pump([&] {
      conf.pump(); // push this frame's room-tree writes (room-join + roster) to the relay
      touch.update();
      if (!sdl.attached())
        sdl.attach(view.renderWindow()); // once VTK has made its window
      // What ImGui takes -- the keys typed into a field, a click on a window -- is not the
      // document's: it goes marked `ui`, for a mounted application whose window has the focus or
      // the pointer, if it holds delegate.keys or delegate.pointer (ARIADNE_SHELL.md 4.6). A
      // release always is the document's, so nothing the document saw go down stays held.
      for (const cvc::gl::InputEvent &e : sdl.poll()) {
        using K = cvc::gl::InputEvent::Kind;
        ari::InputEvent ev = to_ari(e);
        ev.ui =
            (e.kind == K::KeyDown && ui.wantsKeyboard()) ||
            ((e.kind == K::MouseMove || e.kind == K::MouseButtonDown || e.kind == K::MouseWheel) &&
             ui.wantsMouse());
        rt.post_input(ev);
      }
      // The gamepad: its new presses for the Controls window's gamepad Change, and itself for the
      // room's controls, unless that Change is waiting for one.
      pad.update();
      for (const std::string &input : pad.pressed())
        rt.app_runtime().runtime().post_pad_press(input);
      conf.gamepad(pad.connected() && !rt.app_runtime().runtime().key_capture_pending() ? &pad
                                                                                        : nullptr);
      for (std::string sig = osSignals.take_trapped(); !sig.empty(); sig = osSignals.take_trapped())
        if (!rt.post_signal(sig, "os")) { // no on_signal: the host's default is to stop
          exit_signal = sig;
          rt.request_close();
        }
    });
    std::optional<ari::signal_route> signalRoute(std::in_place, app, ari::signal_route::mode::trap);
    view.setFrameYield(cvc::gl::SceneRenderer::FrameYield::App);
    const double fps = o.fps > 0 ? o.fps : 120.0;
#ifndef __EMSCRIPTEN__
    const auto period = std::chrono::duration<double>(1.0 / fps);
    if (has_flag(o, "--world-thread")) // D3: the world steps while the frame renders and sleeps
      rt.set_world_thread(true);
#else
    // A browser steps the world on the frame's thread (single-threaded or not, its main thread
    // must not wait on a worker's step), as it does without the flag; the scene's max_lag is then
    // the catch-up a frame may run.
    if (has_flag(o, "--world-thread"))
      std::fprintf(stderr, "arigl: --world-thread: a browser steps the scene's world on the "
                           "frame's thread\n");
    // $CVC_ARIGL_YIELD=timeout (the page's ?yield=timeout) yields on a 0 ms timer instead of the
    // next animation frame: the pacing's A/B.
    const char *yield_env = std::getenv("CVC_ARIGL_YIELD");
    const bool yield_timer = yield_env && std::string(yield_env) == "timeout";
#endif
    while (!rt.should_close()) {
#ifdef __EMSCRIPTEN__
      // Browser: one frame, then yield to the event loop (Asyncify) until the next animation
      // frame (arigl_wait_frame): the display paces the loop. FrameYield::App above keeps VTK from
      // yielding twice.
      rt.step(1.0 / fps);
      print_warnings(rt.take_warnings());
      switch_document();
#ifndef __EMSCRIPTEN_PTHREADS__
      sg.publisher().flush(); // single-thread wasm: no worker drains publishes, so do it per frame
#endif
      if (yield_timer)
        emscripten_sleep(0);
      else
        arigl_wait_frame();
#else
      const auto start = std::chrono::steady_clock::now();
      rt.step(1.0 / fps);
      print_warnings(rt.take_warnings());
      switch_document();
      std::this_thread::sleep_until(start + period);
#endif
    }
    conf.stop(); // join the transport reader before the shard (owned by conf) is destroyed
    signalRoute.reset(); // the previous handlers
    cam.detach();
    if (!exit_signal.empty())
      return 128 + ari::signal_number(exit_signal);
    return rt.app_runtime().exit_code();
  };

  ari::apply_state_sets(app, sg.getStatePrefix(), o.sets); // --set: before the nodes seed theirs

#ifdef CVC_ARIADNE_PYTHON
  // The window is lent to the Python: the document's python: block runs at its load. A Python
  // program in place of the document has its Host() adopt this window and load a document; its
  // host.run() runs after_load, and when it returns without, this host does.
#ifdef __EMSCRIPTEN__
  // In a browser the loop yields to the page between frames (Asyncify), and Python must never be
  // on the stack then (docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md §5.3): host.run() returns 0 at
  // once, and the loop runs once the program has returned.
  const std::function<int()> loop = [] { return 0; };
#else
  const std::function<int()> loop = after_load;
#endif
  const ari::python::Attachment lent =
      lend_python(scripting, app, rt, view, cam, ui, offscreen ? "offscreen" : "window", loop);
  if (is_python_program(o.doc)) {
    bool loaded = false;
    rt.app_runtime().add_load_hook(
        [&loaded](ari::LoadResult &, const std::string &) { loaded = true; });
    ari::python::Engine &python = *scripting.python;
    const int status = python.run_script(o.doc, o.doc_args);
#ifndef __EMSCRIPTEN__
    if (python.loop_ran())
      return status ? status : python.loop_status();
#endif
    return status != 0 || !loaded ? status : python.run_loop(after_load);
  }
#endif
  if (const int status = load_document(rt, o); status >= 0)
    return status;
  // --set's view keys again: realizing the scene framed the camera over the pose they set.
  ari::apply_state_sets(app, sg.getStatePrefix(), ari::view_state_sets(o.sets));
  note_misplaced(rt.app_runtime(), o);
#ifdef CVC_ARIADNE_PYTHON
  return scripting.python->run_loop(after_load); // the document's python: may not run another
#else
  return after_load();
#endif
}

// ── the terminal (FTXUI / tvision widgets, the scene rendered behind them) ──────────────────────

// TerminalScene plus the scene-node customs check a GL host makes before realizing.
class CheckedTerminalScene : public gla::TerminalScene {
public:
  using gla::TerminalScene::TerminalScene;
  bool verify(const ari::LoadResult &loaded, std::vector<std::string> *errors) override {
    return gla::verify_scene_customs(scene().appContext(), loaded, errors);
  }
};

int run_terminal(const ari::HostOptions &o, [[maybe_unused]] const Scripting &scripting) {
  if (!ari::FtxuiBackend::available()) {
    std::fprintf(stderr, "arigl: libcvc was built without FTXUI (no terminal backend)\n");
    return 1;
  }
  // snapshot / check always lay out with FTXUI; tvision only changes the interactive chrome.
  const bool tvision = o.backend == "tvision" && o.command == "run";
  if (tvision && !ari::TvisionBackend::available()) {
    std::fprintf(stderr, "arigl: libcvc was built without tvision (try --backend ftxui)\n");
    return 1;
  }

  cvc::app app;
  ari::apply_exec_policy(app, o); // --exec-policy, before anything builds the scheduler
  setup_media(app, o);
  set_log_verbosity(app);
  // Lifetime order: the backend outlives the scene adapter, which outlives the AppRuntime.
  ari::FtxuiBackend::Options look;
  look.image_color = image_mode(o.graphics);
  std::unique_ptr<ari::FtxuiBackend> backend = tvision ? std::make_unique<ari::TvisionBackend>(look)
                                                       : std::make_unique<ari::FtxuiBackend>(look);
  if (!publish_images(app, *backend, o))
    return 1;
  // stream_view in the terminal: live frames as the backend's images, JPEG ones decoded by cvcGL.
  const auto streams = ari::register_stream_view_widget(*backend, app);
  streams->set_decoder("mjpeg", gla::jpeg_frame_decoder());
  streams->set_decoder("jpeg", gla::jpeg_frame_decoder());
  // One state root for the document AND the scene graph, as in a window (AriRuntime uses the
  // scene's prefix): node realizers seed their state (forest.*, light.*, ...) under the scene's
  // prefix, so a different one leaves the document's panels reading nothing.
  const std::string prefix = o.prefix.empty() ? kDefaultPrefix : o.prefix;
  CheckedTerminalScene scene(app, *backend, /*supersample=*/2, prefix);
  ari::AppRuntime rt(app, prefix, &scene);
  rt.set_backend(*backend);
#ifdef CVC_ARIADNE_PYTHON
  const ari::python::Attachment lent =
      lend_python(scripting, app, rt, o.command == "run" ? "terminal" : "headless");
#endif
  if (const std::string error = rt.enable_net(o.net); !error.empty()) {
    std::fprintf(stderr, "arigl: %s\n", error.c_str());
    return 2;
  }
  // ARIADNE_SHELL.md 4.13 a run keeps what the document's saved: names, as in a window.
  if (o.command == "run" && o.saved_settings)
    rt.set_settings_store(ari::default_settings_store(o.settings_dir));
  gla::register_gl_basics(app);
  gla::register_streaming(app);
  const auto relay = attach_document_relay(app, rt, o, /*conference=*/false);
  if (!relay)
    return 2;
  for (const std::string &d : o.component_paths)
    rt.add_component_path(d);
  rt.register_quit(); // on: quit and (quit [code]): the exit status is the code
  // As in a window, Settings after the document's own menus opens the Keys window (the terminal's
  // camera has no keys to list; the scene's display settings are ImGui's) and, while the network
  // is on, the Network cache window.
  std::vector<ari::Widget> settings = {keys_menu_item(), clock_menu_item(), bell_menu_item()};
  if (add_http_cache_window(app, rt, o.component_paths))
    settings.push_back(http_cache_menu_item());
  rt.set_host_menus(
      {ari::AppRuntime::document_menus(), ari::menu("Settings", std::move(settings))});
  rt.runtime().set_clock(o.command == "run"); // the tray's clock (§5.22)
  rt.set_host_keys({});
  rt.set_document_args(o.doc_args, "arigl " + o.command + " --terminal " + o.doc,
                       /*validate=*/o.command != "check");
  // Ask the terminal what it can draw before the load, so requires: / (has? "term.kitty") see it
  // (the interactive loop then does not ask again). tvision draws half-blocks only.
  ari::HostInfo term;
  ari::describe_terminal(term);
  ari::TermGraphics graphics;
  const bool probe = (o.command == "run" || o.command == "info") && o.backend != "tvision" &&
                     term.tty &&
                     (look.image_color == ari::FtxuiBackend::Options::ImageColor::Auto ||
                      look.image_color == ari::FtxuiBackend::Options::ImageColor::Kitty ||
                      look.image_color == ari::FtxuiBackend::Options::ImageColor::Sixel ||
                      look.image_color == ari::FtxuiBackend::Options::ImageColor::Iterm);
  if (probe) {
    graphics = ari::gfx::probe_terminal();
    if (o.cell_w > 0) {
      graphics.cell_w = o.cell_w;
      graphics.cell_h = o.cell_h;
    }
    backend->set_terminal_graphics(graphics);
  }
  if (o.command == "info") {
    ari::HostInfo info = ari::gather_host_info(rt.runtime(), "arigl --terminal");
    info.backend = o.backend == "tvision" ? "tvision" : "ftxui";
    info.gl = true; // the scene behind the widgets renders offscreen
    info.gl_info = "offscreen, at the cells' size (the scene behind the widgets)\n";
    if (probe) {
      info.graphics = graphics;
      info.probed = true;
    }
    return print_info(std::move(info), o);
  }
  ari::apply_state_sets(app, prefix, o.sets); // --set: before the nodes seed theirs
  if (const int status = load_document(rt, o); status >= 0)
    return status;
  // --set's view keys again: realizing the scene framed the camera over the pose they set.
  ari::apply_state_sets(app, prefix, ari::view_state_sets(o.sets));
  note_misplaced(rt, o);
  if (o.command == "check")
    return rt.exit_code(); // an init: that called (quit code)

  if (o.command == "snapshot") {
    const int width = std::max(10, o.width ? o.width : 100);
    const int height = std::max(4, o.height ? o.height : 30);
    using Mode = ari::FtxuiBackend::Options::ImageColor;
    const bool pixels =
        o.ansi && (look.image_color == Mode::Kitty || look.image_color == Mode::Sixel ||
                   look.image_color == Mode::Iterm);
    if (pixels) { // the cell size images are drawn at: the terminal's, or --cell-size
      ari::TermGraphics g = ari::gfx::probe_terminal();
      if (o.cell_w > 0) {
        g.cell_w = o.cell_w;
        g.cell_h = o.cell_h;
      }
      backend->set_terminal_graphics(g);
    }
    backend->set_screen_size(width, height);
    std::string frame;
    const auto period = snapshot_period(o);
    for (int f = 0; f < std::max(2, o.frames); ++f) { // the first drain realizes; then a frame
      const auto start = std::chrono::steady_clock::now();
      rt.drain(); // services and renders the scene, publishing the frame
      frame = backend->render_to_string(rt.runtime(), width, height, o.ansi);
      std::this_thread::sleep_until(start + period);
    }
    // The frame shows what the document's requests brought back, and its pictures (§5.11).
    if (o.net.enabled || rt.runtime().media_stale())
      rt.settle_and_render(
          [&] { rt.drain(); },
          [&] { frame = backend->render_to_string(rt.runtime(), width, height, o.ansi); },
          o.settle > 0 ? o.settle : ari::kDefaultSettleSeconds);
    if (pixels) { // Sixel draws at screen positions, so the frame starts at the top-left
      const int rows = static_cast<int>(std::count(frame.begin(), frame.end(), '\n')) + 1;
      frame = "\x1b[H\x1b[2J" + frame + backend->take_graphics() + "\x1b[" +
              std::to_string(rows + 1) + ";1H";
    }
    std::fputs(frame.c_str(), stdout);
    if (!o.png.empty())
      scene.write_png(o.png);
    print_warnings(rt.take_warnings());
    return rt.exit_code();
  }

  // Warnings as they happen, as ari's (host_warnings.h): the screen's bottom line, --log FILE, and
  // stderr when it is not the terminal.
  ari::LiveWarnings live("arigl", o.log, /*stderr_when_not_a_terminal=*/true);
  if (!live.error().empty()) {
    std::fprintf(stderr, "arigl: %s\n", live.error().c_str());
    return 2;
  }
  rt.set_warning_listener([&live](const std::string &w) { live(w); });
  ari::FtxuiBackend::RunOptions run;
  if (o.fps > 0)
    run.fps = o.fps;
  run.mouse = o.mouse;
  // The OS's signals go to this app while the terminal is the loop's (host_signals.h).
  std::optional<ari::signal_route> signalRoute;
  run.on_start = [&] { signalRoute.emplace(app, ari::signal_route::mode::trap); };
  run.on_stop = [&] { signalRoute.reset(); };
  run.take_signal = [&] { return ari::signals_of(app).take_trapped(); };
  run.background_input = [&](const ari::TermEvent &e) { return scene.handle_input(e); };
  run.notice = [&live] { return live.notice(); }; // the latest warning, for a few seconds
  // The screen is the document's: a URL the host cannot open in a browser (open-url, a sign-in)
  // is the document's to show, not printed over the frame.
  cvc::net::set_url_notice(app, [](const std::string &) {});
  ari::FtxuiBackend::RunExit how;
  if (tvision)
    how = static_cast<ari::TvisionBackend &>(*backend).run(rt, run);
  else
    how = backend->run(rt, run);
  live.summarize(rt.take_warnings());
  if (how.from_os) // an OS signal the document didn't handle: report it the way a shell expects
    return 128 + ari::signal_number(how.signal);
  return rt.exit_code();
}

// ── the Ariadne shell in place of the gallery (docs/roadmap/ARIADNE_SHELL.md SH10) ──────────────

// The shell document, cvc://components/shell.ari, where the component library's search list finds
// it (--component-path first); "" when it is not there.
std::string find_shell_document(const std::vector<std::string> &component_paths) {
  namespace fs = std::filesystem;
  for (const std::string &d : ari::cvc_uri_search_dirs(component_paths)) {
    std::error_code ec;
    const fs::path p = fs::path(d) / "components" / "shell.ari";
    if (fs::is_regular_file(p, ec))
      return p.lexically_normal().string();
  }
  return std::string();
}

// The examples' catalog installed beside arigl (<prefix>/share/libcvc-examples/gallery.json), or
// "".
std::string installed_catalog() {
#ifndef __EMSCRIPTEN__
  namespace fs = std::filesystem;
  const fs::path self = cvc::process::self_path().parent_path();
  std::error_code ec;
  const fs::path p = self / ".." / "share" / "libcvc-examples" / "gallery.json";
  if (!self.empty() && fs::is_regular_file(p, ec))
    return p.lexically_normal().string();
#endif
  return std::string();
}

// `--shell [catalog]` runs the shell on the catalog (by default $CVC_ARIGL_GALLERY's, else the
// examples' installed one), the arguments after the catalog its own (--open SLUG,...). Natively,
// $CVC_ARIGL_GALLERY makes `run` and `snapshot` of a document open the shell on that catalog with
// the document as one of its applications: its catalog entry when the catalog lists it, else as a
// document from elsewhere. The browser keeps the Demos menu (gallery.h) for now. Rewrites `o` to
// run the shell; returns -1 to go on, else the exit status.
int stage_shell(ari::HostOptions &o) {
  namespace fs = std::filesystem;
  const char *env = std::getenv("CVC_ARIGL_GALLERY");
  const std::string gallery = env ? env : "";
  const bool asked = has_flag(o, "--shell");
  bool from_env = false;
#ifndef __EMSCRIPTEN__
  from_env = !asked && !gallery.empty() && (o.command == "run" || o.command == "snapshot");
#ifdef CVC_ARIADNE_PYTHON
  from_env = from_env && !is_python_program(o.doc);
#endif
#endif
  if (o.command == "info" || (!asked && !from_env))
    return -1;
  const std::string shell = find_shell_document(o.component_paths);
  if (shell.empty()) {
    std::fprintf(stderr,
                 "arigl: the Ariadne shell (cvc://components/shell.ari) is not in the component "
                 "library; name its directory with --component-path%s\n",
                 asked ? "" : " (CVC_ARIGL_GALLERY: running the document on its own)");
    return asked ? 2 : -1;
  }
  std::vector<std::string> args;
  if (asked) {
    std::string catalog = o.doc; // the catalog took the document's place on the command line
    if (catalog.empty())
      catalog = !gallery.empty() ? gallery : installed_catalog();
    if (catalog.empty()) {
      std::fprintf(stderr, "arigl: --shell: no catalog given, and none installed beside arigl "
                           "(share/libcvc-examples/gallery.json); name one: arigl --shell "
                           "CATALOG\n");
      return 2;
    }
    args = {"--catalog", catalog};
    args.insert(args.end(), o.doc_args.begin(), o.doc_args.end());
  } else {
    std::error_code ec;
    if (fs::equivalent(o.doc, shell, ec))
      return -1; // the shell itself, run as asked
    if (!o.doc_args.empty()) {
      std::fprintf(stderr,
                   "arigl: CVC_ARIGL_GALLERY: the shell opens a document without arguments of "
                   "its own, so %s runs on its own\n",
                   o.doc.c_str());
      return -1;
    }
    std::string error;
    const arigl::gallery g = arigl::gallery::load(gallery, &error);
    if (!error.empty()) {
      std::fprintf(stderr, "arigl: CVC_ARIGL_GALLERY: %s (running %s on its own)\n", error.c_str(),
                   o.doc.c_str());
      return -1;
    }
    std::string open = g.slug_of(o.doc);
    if (open.empty())
      open = fs::absolute(fs::path(o.doc), ec).lexically_normal().generic_string();
    args = {"--catalog", gallery, "--open", open};
  }
  o.doc = shell;
  o.doc_args = std::move(args);
  return -1;
}

int arigl_main(int argc, char **argv) {
#ifdef CVC_ARIGL_WASM_TERMINAL
  // arigl_term, the browser terminal (web/arigl_term.html): the page passes the command line, and
  // opened without one it runs terminal_scene. Always in the terminal: its canvas is the scene's.
  const char *baked[] = {"arigl",      "run",
                         "--terminal", "--component-path",
                         "/",          "/ariadne/documents/terminal_scene.ari"};
  if (argc < 2) {
    argc = static_cast<int>(sizeof baked / sizeof *baked);
    argv = const_cast<char **>(baked);
  }
  constexpr bool kTerminalOnly = true;
#else
  constexpr bool kTerminalOnly = false;
#endif
#ifdef CVC_ARIADNE_PYTHON
  if (argc >= 2 && std::string(argv[1]) == "python") // ariglx python [args]: a plain python3
    return ari::python::Engine::python_main({kRuntimeName, {}},
                                            std::vector<std::string>(argv + 2, argv + argc));
#endif
  // `arigl --shell [catalog]` is `arigl run --shell [catalog]`; --shell's catalog takes the
  // document's place, so with none there is no document yet (stage_shell finds the catalog).
  std::vector<const char *> args(argv, argv + argc);
  if (argc >= 2 && std::string(argv[1]) == "--shell")
    args.insert(args.begin() + 1, "run");
  ari::HostOptions o =
      ari::parse_host_args(static_cast<int>(args.size()), args.data(),
                           {"--terminal", "--json", "--functions", "--world-thread", "--shell"});
  if (has_flag(o, "--shell") && o.doc.empty() && o.error == "no document given")
    o.error.clear();
  if (o.help)
    return usage(0);
  if (!o.error.empty()) {
    std::fprintf(stderr, "arigl: %s\n", o.error.c_str());
    return usage(2);
  }
  if (o.command != "run" && o.command != "snapshot" && o.command != "check" &&
      o.command != "info") {
    std::fprintf(stderr, "arigl: unknown command '%s'\n", o.command.c_str());
    return usage(2);
  }
  if (!o.backend.empty() && o.backend != "ftxui" && o.backend != "tvision") {
    std::fprintf(stderr, "arigl: --backend is ftxui or tvision, not '%s'\n", o.backend.c_str());
    return 2;
  }
  const bool terminal = kTerminalOnly || has_flag(o, "--terminal");
  if (o.command != "info" && (has_flag(o, "--json") || has_flag(o, "--functions"))) {
    std::fprintf(stderr, "arigl: --json and --functions are for arigl info\n");
    return usage(2);
  }
  if (!terminal && (!o.backend.empty() || !o.graphics.empty() || o.cell_w > 0)) {
    std::fprintf(stderr, "arigl: --backend, --graphics and --cell-size are for a terminal; add "
                         "--terminal\n");
    return 2;
  }
  if (!o.mp4.empty() || o.seconds > 0) { // a recording: a window's snapshot, natively
#ifdef __EMSCRIPTEN__
    std::fprintf(stderr, "arigl: --mp4 and --seconds are not available in a browser\n");
    return 2;
#endif
    if (o.command != "snapshot") {
      std::fprintf(stderr, "arigl: --mp4 and --seconds are for snapshot\n");
      return 2;
    }
    if (terminal) {
      std::fprintf(stderr, "arigl: --mp4 and --seconds run the scene in an offscreen window; "
                           "drop --terminal\n");
      return 2;
    }
    if (!o.mp4.empty() && !(o.seconds > 0)) {
      std::fprintf(stderr, "arigl: --mp4 needs --seconds S, how long to record\n");
      return 2;
    }
  }
  if (!ari::AppRuntime::have_yaml()) {
    std::fprintf(stderr, "arigl: libcvc was built without yaml-cpp, so it cannot load a .ari\n");
    return 1;
  }
  // arigl-web, the browser shell, names its document by URL: fetch it into MEMFS first.
  ari::HostOptions staged = o;
  if (ari::is_url_document(staged.doc))
    if (const int status = ari::stage_url_document(staged, "arigl"); status >= 0)
      return status;
#ifdef CVC_ARIGL_COMPONENT_DIR
  staged.component_paths.push_back(CVC_ARIGL_COMPONENT_DIR); // arigl-web's embedded library
#endif
  if (const int status = stage_shell(staged); status >= 0) // --shell, $CVC_ARIGL_GALLERY
    return status;
#ifdef CVC_ARIADNE_PYTHON
  if (terminal && is_python_program(staged.doc)) {
    std::fprintf(stderr,
                 "%s: a Python program runs in a window (or snapshot --png); "
                 "--terminal takes a .ari document\n",
                 kRuntimeName);
    return 2;
  }
  // Before any app or runtime: the interpreter outlives every runtime it is lent.
  ari::python::Engine python({kRuntimeName, o.python_path});
  if (!python.ok()) {
    std::fprintf(stderr, "%s: %s\n", kRuntimeName, python.error().c_str());
    return 1;
  }
  Scripting scripting;
  scripting.python = &python;
#ifdef CVC_ARIADNE_WASM
  scripting.wasm = make_wasm_guests(); // before any app or runtime, too
#endif
#else
  if (!o.python_path.empty()) {
    std::fprintf(stderr, "arigl: --python-path is for the scripting hosts (arix, ariglx); arigl "
                         "has no Python\n");
    return 2;
  }
  const Scripting scripting{};
#endif
  return terminal ? run_terminal(staged, scripting) : run_window(staged, scripting);
}

} // namespace

int main(int argc, char **argv) {
  const int status = arigl_main(argc, argv);
  cvc::ariadne::report_exit(status); // the browser shell's error page, or that the document ended
  return status;
}
