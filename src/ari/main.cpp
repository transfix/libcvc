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

// ari — run an Ariadne (.ari) document in the terminal, through the FTXUI backend. Headless and
// GL-free: no window, no VTK, no ImGui. A document's scene: block is dropped with a warning (a
// terminal has no scene renderer); its widgets, menus, windows, state and programs all run. arigl
// is the GL runtime (cvcGL), for a real window or a 3D scene behind the terminal widgets.
//
//   ari run      [flags] doc.ari [document args...]
//   ari snapshot [flags] doc.ari [document args...]
//   ari check    [flags] doc.ari
//   ari test     [flags] doc.ari...
//   ari pack     DIR [-o OUT.aria] [--sign KEYFILE]   (an .aria archive, ARIADNE_SHELL.md 4.12)
//
// ari's own flags (host_cli.h) come BEFORE the document path; everything after it belongs to the
// document (doc_args.h). The document reads it as the read-only list argv, or declares an args:
// block that ari parses it against: `ari run doc.ari --help` then prints the document's usage,
// and an argument the block doesn't accept exits 2.
//
// run takes over the terminal until a "quit" action (a menu item with `on: quit`, or a program
// calling (quit [code])) or Ctrl-C. run, snapshot and check exit with the code a program passed
// to (quit code) (0 without one). A document with an on_signal: program gets Ctrl-C as SIGINT and
// decides for itself; three Ctrl-Cs within two seconds always quit. Signals sent to the process
// (SIGTERM, SIGHUP, SIGINT, SIGQUIT, SIGUSR1/2) reach on_signal: too, with source "os"; one the
// document doesn't handle ends the run with exit status 128 + the signal number.
// Warnings while a document runs (a program that failed, an on_tick: or on_key: resident that
// stopped, was restarted or given up) show at once: on the bottom line of run's screen for a few
// seconds, appended to --log FILE (or $ARIADNE_LOG), and on stderr when stderr is not the terminal
// (2>file, a pipe, the browser page's console). At exit run lists them all on stderr, or counts
// them when they already went there.
// snapshot drains N frames (default 1) and prints the last one as text — for CI, logs, and docs.
// With --click TEXT (repeatable) it then clicks where each TEXT is drawn, as the mouse does, and
// waits for what the click started, so a test can follow a link or press a button.
// check loads the document and prints its warnings; it exits non-zero when the load fails.
// test runs each document headless, with no terminal, until it calls (quit code), its tests:
// block has run, --frames N frames, or --timeout (docs/ARIADNE.md "Testing a document"). A
// document fails when it quits non-zero, a program raises an error nothing catches, its load
// fails or warns, or it times out. One line per document (TAP with --tap); exit 1 when any failed.
//
// --graphics picks how images draw: auto (the default: Kitty, else Sixel, where the terminal has
// them, else half-blocks), kitty, sixel, color (half-blocks) or mono. --image NAME=FILE publishes
// a picture for the document's `image:` widgets with `src: NAME`. With --ansi and --graphics kitty
// or sixel, snapshot also prints the images, after clearing the screen, at the terminal's cell size
// in pixels (--cell-size WxH where it can't be asked).
//
// The network is off unless a flag turns it on, for run, snapshot and check alike and with either
// backend: --net, --net-allow ORIGIN (repeatable),
// --net-policy FILE and --credential-store NAME|PATH (net_host.h; docs/ARIADNE.md §10.3). Then the
// document's programs get the http verbs, every request checked against the allowed origins, and
// the host keeps any credential they sign in with, out of the document's reach. With it on,
// snapshot waits after its frames until the document is idle, its requests back and its programs
// done (AppRuntime::settle, at most --settle seconds, 10 by default).

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/aria.h> // ari pack: .aria archives (ARIADNE_SHELL.md 4.12)
#include <cvc/ariadne/conference/relay_session.h> // --relay, a relay: block
#include <cvc/ariadne/doc_args.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/grants.h> // ari test --mounted: the tokens a document alone holds
#include <cvc/ariadne/host_cli.h>
#include <cvc/ariadne/host_info.h>
#include <cvc/ariadne/media_player.h> // §5.13 the play policy (--media-play)
#ifdef ARI_MEDIA
#include <cvc/media/player.h> // ari-media: cvcMedia's FFmpeg + SDL3 player
#endif
#ifdef ARI_MEDIA
#include <cvc/media/playback/audio_output.h> // ari-media: sound through SDL3's audio subsystem
#endif
#include <cvc/ariadne/host_signals.h>
#include <cvc/ariadne/host_warnings.h>
#include <cvc/ariadne/loader.h> // ari validate, ari schema
#include <cvc/ariadne/stream/stream_view.h>
#include <cvc/ariadne/tvision_backend.h>
#include <cvc/ariadne/uri.h>          // ari validate: the cvc:// component library
#include <cvc/ariadne/web_document.h> // the browser page's document, named by URL
#ifdef CVC_ARIADNE_PYTHON
#include "python_engine.h" // arix: the embedded Python (src/ariadne_python)
#ifdef CVC_ARIADNE_WASM
#include "wasm_engine.h" // arix: WebAssembly guests (src/ariadne_wasm)

#include <cvc/ariadne/script_engine.h>
#endif

#include <functional>
#endif
#include <cvc/core/app.h>
#include <cvc/image/image.h>
#include <cvc/net/browser.h>
#include <cvc/state/state.h> // ari test: the run's action time backstop
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

// --click TEXT: the cell where TEXT is first drawn on a plain frame (row by row), counted in
// characters, as a terminal's mouse reports name a cell. False when it is not drawn.
bool find_drawn(const std::string &frame, const std::string &text, int &x, int &y) {
  int row = 0;
  std::size_t start = 0;
  while (start <= frame.size()) {
    const std::size_t nl = frame.find('\n', start);
    const std::string line =
        frame.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
    if (const std::size_t at = line.find(text); at != std::string::npos) {
      int col = 0;
      for (std::size_t i = 0; i < at; ++i)
        if ((static_cast<unsigned char>(line[i]) & 0xC0) != 0x80)
          ++col;
      x = col;
      y = row;
      return true;
    }
    if (nl == std::string::npos)
      break;
    start = nl + 1;
    ++row;
  }
  return false;
}

// What `ari info` and the like call this runtime: ari-media is ari with cvcMedia's sound.
#ifdef ARI_MEDIA
constexpr const char *kRuntimeName = "ari-media";
#elif defined(CVC_ARIADNE_PYTHON)
constexpr const char *kRuntimeName = "arix"; // ari with an embedded Python
#else
constexpr const char *kRuntimeName = "ari";
#endif

// The relay the document joins (relay_session.h, ARIADNE_SCRIPTING_HOSTS.md §6.5.7): --relay, or
// its relay: block, at its load, before its init: runs. Null with `error` set when the flags are
// wrong; a join that fails fails the load. `ari check` reads the block but joins nothing.
std::shared_ptr<cvc::ariadne::conference::relay_session>
join_relay(cvc::app &app, cvc::ariadne::AppRuntime &rt, const cvc::ariadne::HostOptions &o,
           bool join, std::string &error) {
  return cvc::ariadne::conference::attach_host_relay(
      app, rt, o, kRuntimeName, join, error,
      [](const std::string &n) { std::fprintf(stderr, "%s: %s\n", kRuntimeName, n.c_str()); });
}

// The scripting engines main() makes before any app or runtime, so they outlive every runtime
// they are lent, handed down to the runs that lend them. Nothing in ari itself.
struct Scripting {
#ifdef CVC_ARIADNE_PYTHON
  cvc::ariadne::python::Engine *python = nullptr; // arix's Python
#ifdef CVC_ARIADNE_WASM
  // The WebAssembly guests' engine (src/ariadne_wasm): use_script_engine registers it on each
  // runtime's app. Null when its runtime could not start: documents then load without their
  // wasm: blocks run.
  std::shared_ptr<cvc::ariadne::ScriptEngine> wasm;
#endif
#endif
};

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

#ifdef CVC_ARIADNE_PYTHON
// Lend a document's app and runtime to the Python (_arihost), for the life of the loan: its
// python: block runs at load, and a Python program's Host() adopts them. `loop` is what the
// program's host.run() runs.
cvc::ariadne::python::Attachment lend_python(const Scripting &scripting, cvc::app &app,
                                             cvc::ariadne::AppRuntime &rt, const char *mode,
                                             std::function<int()> loop = nullptr) {
  cvc::ariadne::python::HostHandles h;
  h.app = &app;
  h.runtime = &rt;
  h.mode = mode;
  h.run_loop = std::move(loop);
  cvc::ariadne::python::Attachment lent = scripting.python->attach(h);
#ifdef CVC_ARIADNE_WASM
  if (scripting.wasm)
    rt.use_script_engine(scripting.wasm); // and its wasm: block, after the python: one
#endif
  return lent;
}

// A Python program in place of the document: arix run app.py.
bool is_python_program(const std::string &doc) {
  return doc.size() > 3 && doc.compare(doc.size() - 3, 3, ".py") == 0;
}
#endif

int usage(int code) {
  std::fprintf(code ? stderr : stdout,
               "usage: ari run|snapshot|check [flags] doc.ari [document args...]\n"
               "       ari test [flags] [--tap] [--mounted] [--timeout S] [--frames N]\n"
               "                [--action-time S] doc.ari...\n"
               "       ari validate [--structural-only] [--strict] [--json] doc.ari|-...\n"
               "       ari schema\n"
               "       ari info [--json] [--functions] [--backend B] [--graphics MODE]\n"
               "       ari pack DIR [-o OUT.aria] [--sign KEYFILE]   (ari pack --help)\n"
               "\n"
               "flags (before the document):\n"
               "%s"
               "\n"
               "Everything after the document path is the document's own: it reads it as argv, or\n"
               "declares an args: block (then `ari run doc.ari --help` shows its options).\n"
               "\n"
               "info prints what this host provides: the terminal (size, colours, kitty / Sixel\n"
               "graphics), what libcvc was built with, the capabilities a document's requires:\n"
               "and (has? ...) see, and how many functions programs can call (--functions lists\n"
               "them; --json prints it all as JSON).\n"
               "\n"
               "test runs each document headless until it calls (quit code), its tests: block\n"
               "has run, --frames N frames, or --timeout S seconds (default 30). A document\n"
               "fails when it quits non-zero, a program raises an error nothing catches (an\n"
               "assert, say), its load fails or warns, or it times out. One line per document,\n"
               "with what failed and in which program; --tap prints TAP. Exits 1 if any failed.\n"
               "A program may run as long as the timeout (a running app allows 0.1 s), or\n"
               "--action-time S.\n"
               "run, snapshot and check exit with the code a document passed to (quit code).\n"
               "\n"
               "validate checks each document against the .ari schema (ari schema prints it):\n"
               "every key known and every value of its type, in the document, its units:, and,\n"
               "as a load reaches them, its import:ed libraries, load: fragments and include:\n"
               "expansions. It then loads the document without running it and lists what the\n"
               "loader warns about. --structural-only checks the document and its units: alone\n"
               "(nothing is resolved); --strict fails on a loader warning too; --json prints\n"
               "the findings as JSON. It runs nothing: no init:, no network. Exits 0 when every\n"
               "document is valid, 1 for a schema problem, 2 when a load fails (or warns, with\n"
               "--strict), 3 when the YAML does not parse, 4 when this build cannot validate.\n"
               "\n"
               "Warnings while a document runs (a program that failed, an on_tick: or on_key:\n"
               "program that stopped, was restarted or given up) show at once: on run's bottom\n"
               "line for a few seconds, in --log FILE (or $ARIADNE_LOG) with the time, and on\n"
               "stderr when it is not the terminal (ari run doc.ari 2>warnings.txt). run lists\n"
               "them all on stderr when it exits.\n"
               "\n"
               "The network is off unless --net, --net-allow, --net-policy, --credential-store\n"
               "or --credential-env turns it on, for run, snapshot and check alike and with\n"
               "either backend. Then the document may reach only the origins allowed, and\n"
               "sign-in tokens stay with ari: a request names one (auth:, a credential value),\n"
               "it never sees it. With it on, snapshot waits after its frames until the\n"
               "document's requests are back and its programs idle (at most --settle S\n"
               "seconds, 10 by default).\n"
               "\n"
               "A document signs in with an OpenID Connect provider by itself (oidc-sign-in):\n"
               "through the system browser where there is one, else with a code to enter on\n"
               "another device (over SSH). --oidc-issuer and --oidc-client pin the provider\n"
               "and the client; the tokens stay with ari like any other credential.\n",
               cvc::ariadne::host_flags_help().c_str());
#ifdef CVC_ARIADNE_PYTHON
  std::fputs("\n"
             "arix is ari with an embedded Python (with pycvc, numpy and the packages beside it):\n"
             "  arix run|snapshot|check [flags] app.py [program args...]\n"
             "      runs a Python program in place of the document: pycvc.ari.Host()\n"
             "      adopts this host, loads a document, and runs it (host.run(), or by returning)\n"
             "  arix python [python args...]\n"
             "      the embedded interpreter as a plain python3 (a REPL, -c, -m, a script)\n"
             "A document's python: block runs at load, and the functions it exports are the\n"
             "document's to call; requires: python (or python.numpy, ...) says it needs them.\n",
             code ? stderr : stdout);
#endif
  return code;
}

// --graphics MODE -> how images draw (host_cli has checked MODE).
cvc::ariadne::FtxuiBackend::Options::ImageColor image_mode(const std::string &s) {
  using Mode = cvc::ariadne::FtxuiBackend::Options::ImageColor;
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

bool has_flag(const cvc::ariadne::HostOptions &o, const char *flag) {
  return std::find(o.extra_flags.begin(), o.extra_flags.end(), flag) != o.extra_flags.end();
}

// Ask the terminal what it can draw (kitty, Sixel, the cell size) when the image mode could use
// it. Done before the document loads, so its requires: and (has? "term.kitty") see the answer;
// FtxuiBackend::run then does not ask again.
cvc::ariadne::TermGraphics probe_terminal(cvc::ariadne::FtxuiBackend &backend,
                                          const cvc::ariadne::HostOptions &o) {
  using Mode = cvc::ariadne::FtxuiBackend::Options::ImageColor;
  const Mode m = image_mode(o.graphics);
  if (m != Mode::Auto && m != Mode::Kitty && m != Mode::Sixel && m != Mode::Iterm)
    return {};
  cvc::ariadne::TermGraphics g = cvc::ariadne::gfx::probe_terminal();
  if (o.cell_w > 0) {
    g.cell_w = o.cell_w;
    g.cell_h = o.cell_h;
  }
  backend.set_terminal_graphics(g);
  return g;
}

// `ari info`: what this host gives a document, as `ari run` would set it up.
// §5.13 video: / audio:: `app`'s player (cvcMedia's FFmpeg + SDL3, where this host has it) and
// where it may play (--media-play; by default not over SSH, where the sound would play remotely).
// Each app the host makes gets its own.
void setup_media(cvc::app &app, const cvc::ariadne::HostOptions &o) {
#ifdef ARI_MEDIA
  cvc::media::register_ariadne_player(app);
#endif
#ifdef __EMSCRIPTEN__
  cvc::ariadne::media::register_browser_player(app); // ari.html: the page's <video> / <audio>
#endif
  if (!o.media_play.empty()) {
    cvc::ariadne::media::PlayPolicy policy = cvc::ariadne::media::PlayPolicy::Auto;
    cvc::ariadne::media::parse_play_policy(o.media_play, policy);
    cvc::ariadne::media::set_play_policy(app, policy);
  }
}

int print_info(const cvc::ariadne::HostOptions &o) {
  namespace ari = cvc::ariadne;
  if (!o.doc.empty()) {
    std::fprintf(stderr,
                 "ari: info takes no document (ari check doc.ari reports what one needs)\n");
    return 2;
  }
  const bool tvision = o.backend == "tvision";
  cvc::app app;
  setup_media(app, o);
  ari::FtxuiBackend::Options look;
  look.image_color = image_mode(o.graphics);
  std::unique_ptr<ari::FtxuiBackend> backend = tvision ? std::make_unique<ari::TvisionBackend>(look)
                                                       : std::make_unique<ari::FtxuiBackend>(look);
  ari::register_stream_view_widget(*backend, app);
  ari::AppRuntime rt(app, o.prefix.empty() ? "ui.docs.ari" : o.prefix);
  rt.set_backend(*backend);
  if (const std::string error = rt.enable_net(o.net); !error.empty()) {
    std::fprintf(stderr, "ari: %s\n", error.c_str());
    return 2;
  }
  rt.register_quit(); // every document gets (quit [code])
  ari::HostInfo term;
  ari::describe_terminal(term);
  ari::TermGraphics graphics;
  const bool probed = term.tty && !tvision; // tvision draws half-blocks only
  if (probed)
    graphics = probe_terminal(*backend, o);
  ari::HostInfo info = ari::gather_host_info(rt.runtime(), kRuntimeName);
  info.backend = tvision ? "tvision" : "ftxui";
#ifdef ARI_MEDIA
  // ari-media: cvcMedia's SDL3 audio, its subsystem alone (no window, no display).
  info.audio = cvc::media::playback::have_audio_output();
  for (const std::string &dev : cvc::media::playback::list_audio_playback_devices())
    info.audio_info += "device: " + dev + "\n";
#endif
  if (probed) {
    info.graphics = graphics;
    info.probed = true;
  }
  std::fputs(ari::format_host_info(info, has_flag(o, "--json"), has_flag(o, "--functions")).c_str(),
             stdout);
  return 0;
}

// ── ari test ──────────────────────────────────────────────────────────────────────────────────

constexpr double kTestTimeoutSeconds = 30.0;

// How one document's test run went.
struct TestOutcome {
  std::vector<std::string> failures; // each: what failed, and in which program
  std::size_t tests = 0;             // tests: cases that ran to an end
  double seconds = 0;
  bool passed() const { return failures.empty(); }
};

// A warning, without the "ari: " every runtime warning starts with.
std::string trim_ari(std::string w) {
  if (w.rfind("ari: ", 0) == 0)
    w.erase(0, 5);
  return w;
}

// Run one document headless: load it, then drain frames until it quits, its tests: have all run,
// --frames N frames have run, or the timeout. Each frame is laid out (as snapshot does) so its
// bound expressions run, but nothing is drawn.
TestOutcome run_test_document(const cvc::ariadne::HostOptions &o, const std::string &path,
                              [[maybe_unused]] const Scripting &scripting) {
  namespace ari = cvc::ariadne;
  using clock = std::chrono::steady_clock;
  TestOutcome out;
  const auto start = clock::now();
  const double timeout = o.timeout > 0 ? o.timeout : kTestTimeoutSeconds;
  const auto deadline = start + std::chrono::duration<double>(timeout);
  const auto fail = [&](std::string why) { out.failures.push_back(std::move(why)); };
  // --mounted (docs/roadmap/ARIADNE_SHELL.md 4.2, 4.5): the document runs as the one application
  // of a shell document made for the run, whose mounts: slot grants it what it would hold alone,
  // and its tests: run in its scope. A document passes alone and mounted when it runs the same.
  const bool mounted = has_flag(o, "--mounted");
  std::filesystem::path shell_dir;
  const auto finish = [&] {
    out.seconds = std::chrono::duration<double>(clock::now() - start).count();
    if (!shell_dir.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(shell_dir, ec);
    }
    return out;
  };

  cvc::app app;
  ari::apply_exec_policy(app, o); // --exec-policy, before anything builds the scheduler
  setup_media(app, o);
  // A test checks what a document does, not how fast: a program's time backstop
  // (ariadne.limits.action_max_time, 0.1 s in a running app) is the run's own timeout here, so a
  // Debug build or a slow CI runner doesn't kill one that is merely slow. The step cap still stops
  // a runaway. --action-time S sets it (0.1 holds a document to an app's).
  char action_time[32];
  std::snprintf(action_time, sizeof action_time, "%g",
                o.action_time >= 0 ? o.action_time : timeout);
  cvc::state::instance(app)("ariadne.limits.action_max_time").value(std::string(action_time));
  ari::FtxuiBackend backend{ari::FtxuiBackend::Options{}};
  for (const auto &[name, file] : o.images) {
    try {
      backend.set_image(name, cvc::image::load(app, file));
    } catch (const std::exception &e) {
      fail("--image " + file + ": " + e.what());
      return finish();
    }
  }
  ari::register_stream_view_widget(backend, app);
  ari::AppRuntime rt(app, o.prefix.empty() ? "ui.docs.ari" : o.prefix);
  rt.set_backend(backend);
  if (const std::string error = rt.enable_net(o.net); !error.empty()) {
    fail(error);
    return finish();
  }
  for (const std::string &d : o.component_paths)
    rt.add_component_path(d);
  rt.register_quit();
  // No command line of its own: declared arguments take their defaults, as in a check.
  rt.set_document_args({}, "ari test " + path, /*validate=*/false);
  std::string relayError;
  const auto relay = join_relay(app, rt, o, /*join=*/true, relayError);
  if (!relay) {
    fail(relayError);
    return finish();
  }
#ifdef CVC_ARIADNE_PYTHON
  const cvc::ariadne::python::Attachment lent = lend_python(scripting, app, rt, "headless");
#endif
  ari::apply_state_sets(app, o.prefix.empty() ? "ui.docs.ari" : o.prefix, o.sets);
  std::string load_path = path;
  if (mounted) {
    std::error_code ec;
    const std::filesystem::path doc = std::filesystem::absolute(path, ec);
    shell_dir = std::filesystem::temp_directory_path(ec) /
                ("ari_test_mounted_" + std::to_string(clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(shell_dir, ec);
    std::string grants;
    for (const ari::GrantToken &t : ari::grant_tokens())
      if (ari::held_alone(t.name))
        grants += std::string(grants.empty() ? "" : ", ") + t.name;
    const std::filesystem::path shell = shell_dir / "shell.ari";
    std::ofstream(shell, std::ios::binary)
        << "meta: { name: ari test --mounted, min_libcvc: \"0.0.0\" }\n"
        << "root:\n  - mounts: ari_test.apps\n    grants: [" << grants << "]\n";
    load_path = shell.string();
    cvc::state::instance(app)((o.prefix.empty() ? std::string("ui.docs.ari") : o.prefix) +
                              ".ari_test.apps.doc.uri")
        .value((ec ? std::filesystem::path(path) : doc).generic_string());
  }
  try {
    for (const std::string &w : rt.load(load_path))
      fail("load warning: " + trim_ari(w));
  } catch (const std::exception &e) {
    fail("load failed: " + trim_ari(e.what()));
  }
  if (!out.passed())
    return finish();

  // Mounted, its tests are the mount's, once it has opened.
  std::vector<std::pair<std::string, std::string>> tests = mounted ? decltype(tests){} : rt.tests();
  bool opened = !mounted;
  std::size_t next = 0; // the next tests: case to start
  bool running = false; // one is running
  bool ended = false;   // ... and has ended, with `how`
  std::string how;      // "" = it finished normally
  const int width = std::max(10, o.width ? o.width : 100);
  const int height = o.height ? o.height : 30;
  bool by_frames = false;
  for (int frame = 0; !rt.should_close(); ++frame) {
    if (o.frames > 0 && frame >= o.frames) {
      by_frames = true;
      break;
    }
    if (clock::now() >= deadline) {
      char after[64];
      std::snprintf(after, sizeof after, "timed out after %g s", timeout);
      std::string what = after;
      if (running)
        what += " in test '" + tests[next - 1].first + "'";
      else if (tests.empty())
        what += " (a document with no tests: block ends with (quit code), or pass --frames N)";
      fail(what);
      break;
    }
    rt.drain();
    backend.render_to_string(rt.runtime(), width, height, false);
    bool warned = false; // a program nothing caught, a bad expression: the document stops
    for (const std::string &w : rt.take_warnings()) {
      fail(trim_ari(w));
      warned = true;
    }
    if (warned)
      break;
    if (!opened) { // --mounted: it opens as the slot's first frame reconciles, or is refused
      const std::vector<ari::Runtime::MountState> ms = rt.runtime().mounts();
      const auto m = std::find_if(ms.begin(), ms.end(),
                                  [](const ari::Runtime::MountState &s) { return s.as == "doc"; });
      if (m != ms.end() && m->mounted) {
        opened = true;
        tests = m->tests;
        for (const std::string &w : m->warnings)
          fail("load warning: " + trim_ari(w));
        if (!out.passed())
          break;
      } else if (m != ms.end() && !m->refused.empty()) {
        fail("not mounted: " + trim_ari(m->refused));
        break;
      } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        continue;
      }
    }
    if (ended) {
      if (!how.empty())
        fail("test '" + tests[next - 1].first + "' " + how);
      ++out.tests;
      running = ended = false;
    }
    if (!running && next < tests.size()) { // after the first frame: init: has run, residents too
      running = true;
      const auto done = [&](const std::string &h) {
        how = h;
        ended = true;
      };
      if (mounted)
        rt.runtime().run_program_in_mount("doc", tests[next++].second, done);
      else
        rt.runtime().run_program(tests[next++].second, done);
    } else if (!running && !tests.empty()) {
      break; // every test has run
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  // As snapshot: what the document asked for comes back first, and its pictures.
  if (by_frames && (o.net.enabled || rt.runtime().media_stale())) {
    rt.settle([&] { rt.drain(); }, o.settle > 0 ? o.settle : ari::kDefaultSettleSeconds);
    for (const std::string &w : rt.take_warnings())
      fail(trim_ari(w));
  }
  if (rt.should_close()) {
    if (rt.exit_code() != 0)
      fail("(quit " + std::to_string(rt.exit_code()) + ")");
    if (out.tests < tests.size())
      fail("quit with " + std::to_string(tests.size() - out.tests) + " of " +
           std::to_string(tests.size()) + " tests not finished");
  }
  return finish();
}

// `ari test`: each document in turn, one line each (or TAP), then a summary. 1 if any failed.
int run_tests(const cvc::ariadne::HostOptions &o, const Scripting &scripting) {
  std::vector<std::string> docs{o.doc};
  docs.insert(docs.end(), o.doc_args.begin(), o.doc_args.end());
  for (const std::string &d : docs)
    if (!d.empty() && d[0] == '-') {
      std::fprintf(stderr, "ari: test: '%s' comes after a document; flags go before them\n",
                   d.c_str());
      return 2;
    }
  const bool tap = has_flag(o, "--tap");
  if (tap)
    std::printf("TAP version 13\n1..%zu\n", docs.size());
  std::size_t failed = 0;
  for (std::size_t i = 0; i < docs.size(); ++i) {
    const TestOutcome r = run_test_document(o, docs[i], scripting);
    failed += r.passed() ? 0 : 1;
    char took[64];
    std::snprintf(took, sizeof took, "%.2f s", r.seconds);
    std::string detail = took;
    if (r.tests)
      detail = std::to_string(r.tests) + (r.tests == 1 ? " test, " : " tests, ") + detail;
    if (tap) {
      std::printf("%s %zu - %s # %s\n", r.passed() ? "ok" : "not ok", i + 1, docs[i].c_str(),
                  detail.c_str());
      for (const std::string &f : r.failures)
        std::printf("# %s\n", f.c_str());
    } else {
      std::printf("%s %s (%s)\n", r.passed() ? "ok  " : "FAIL", docs[i].c_str(), detail.c_str());
      for (const std::string &f : r.failures)
        std::printf("     %s\n", f.c_str());
    }
    std::fflush(stdout);
  }
  if (!tap)
    std::printf("ari test: %zu document%s, %zu failed\n", docs.size(), docs.size() == 1 ? "" : "s",
                failed);
  return failed ? 1 : 0;
}

// ---- ari validate (docs/ARIADNE.md §14) --------------------------------------------------------

// `ari validate`'s exit codes, worst last: what one document earns, and the run the worst of them.
enum ValidateExit { kValid = 0, kSchemaProblem = 1, kLoadProblem = 2, kBadYaml = 3, kCannot = 4 };

// What validate found in one document.
struct Validated {
  std::string path;
  std::string yaml_error, load_error;
  // Where the load error is, when the loader says (a document nested too deep: its deepest
  // widget), and then load_error without that place in front of it.
  std::string load_error_source;
  int load_error_line = 0, load_error_column = 0;
  std::vector<cvc::ariadne::SchemaIssue> issues;
  std::vector<std::string> warnings; // the loader's own (not the schema's)
  int exit = kValid;
};

std::string json_text(const std::string &s) {
  std::string o = "\"";
  for (const char c : s) {
    if (c == '"' || c == '\\') {
      o += '\\';
      o += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      char buf[8];
      std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned char>(c));
      o += buf;
    } else {
      o += c;
    }
  }
  return o + "\"";
}

// Check one document (`path`, or "-" for stdin): its structure (validate_*), then, unless
// structural_only, a load (load_*: its libraries, fragments and include: expansions against the
// schema, and the loader's own warnings). Loading runs nothing: no init:, no frame.
Validated validate_document(cvc::app &app, const std::string &path, bool structural_only,
                            bool strict) {
  namespace ari = cvc::ariadne;
  Validated v;
  v.path = path;
  std::string text;
  if (path == "-") {
    text.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
    v.path = "<stdin>";
  }
  const ari::ValidationResult s =
      path == "-" ? ari::validate_string(app, text) : ari::validate_file(app, path);
  if (!s.error.empty()) {
    v.yaml_error = s.error;
    v.exit = kBadYaml;
    return v;
  }
  v.issues = s.issues;
  if (path == "-")
    for (ari::SchemaIssue &i : v.issues)
      i.source = v.path;
  if (!structural_only) {
    const ari::LoadResult r = path == "-" ? ari::load_string(app, text) : ari::load_file(app, path);
    // The load names the document by its canonical path; this run, as it was given.
    std::error_code ec;
    for (ari::SchemaIssue i : r.schema_issues) {
      if (path == "-" ? i.source.empty()
                      : (!i.source.empty() && std::filesystem::equivalent(i.source, path, ec)))
        i.source = v.path;
      const bool seen = std::any_of(v.issues.begin(), v.issues.end(),
                                    [&](const auto &o) { return o.text() == i.text(); });
      if (!seen)
        v.issues.push_back(std::move(i));
    }
    for (const std::string &w : r.warnings)
      if (w.rfind("ari: schema: ", 0) != 0)
        v.warnings.push_back(w);
    v.load_error = r.error;
    // A load error with a place (docs/ARIADNE.md §6.7) is reported there, as a compiler does: the
    // loader's message starts "ari: <place>: ", which the report puts first.
    if (r.error_line > 0) {
      const std::string at = (r.error_source.empty() ? "line " : r.error_source + ":") +
                             std::to_string(r.error_line) + ":" + std::to_string(r.error_column);
      if (const std::string lead = "ari: " + at + ": "; v.load_error.rfind(lead, 0) == 0)
        v.load_error = v.load_error.substr(lead.size());
      v.load_error_source = r.error_source;
      if (path == "-"
              ? r.error_source.empty()
              : (!r.error_source.empty() && std::filesystem::equivalent(r.error_source, path, ec)))
        v.load_error_source = v.path;
      v.load_error_line = r.error_line;
      v.load_error_column = r.error_column;
    }
  }
  if (!v.load_error.empty() || (strict && !v.warnings.empty()))
    v.exit = kLoadProblem;
  else if (!v.issues.empty())
    v.exit = kSchemaProblem;
  return v;
}

int run_validate(const cvc::ariadne::HostOptions &o) {
  namespace ari = cvc::ariadne;
  if (!ari::have_yaml() || !ari::have_jsonschema()) {
    std::fprintf(stderr,
                 "ari: validate: this ari was built without %s, so it cannot check a document\n",
                 ari::have_yaml() ? "json-schema-validator" : "yaml-cpp");
    return kCannot;
  }
  std::vector<std::string> docs{o.doc};
  docs.insert(docs.end(), o.doc_args.begin(), o.doc_args.end());
  for (const std::string &d : docs)
    if (d.size() > 1 && d[0] == '-') {
      std::fprintf(stderr, "ari: validate: '%s' comes after a document; flags go before them\n",
                   d.c_str());
      return 2;
    }
  const bool structural_only = has_flag(o, "--structural-only");
  const bool strict = has_flag(o, "--strict");
  const bool json = has_flag(o, "--json");
  // The host a document is checked against: ari's own registrations (its blocks, the cvc://
  // component library), as `ari run` makes them. A load does not run the document.
  cvc::app app;
  ari::AppRuntime rt(app, o.prefix.empty() ? "ui.docs.ari" : o.prefix);
  ari::register_cvc_uri_handler(app, o.component_paths);
  ari::conference::register_relay_block(app);

  int worst = kValid;
  std::size_t invalid = 0;
  std::string out = json ? "{\"documents\": [" : "";
  for (std::size_t n = 0; n < docs.size(); ++n) {
    const Validated v = validate_document(app, docs[n], structural_only, strict);
    worst = std::max(worst, v.exit);
    invalid += v.exit != kValid;
    if (json) {
      out += std::string(n ? "," : "") + "\n  {\"path\": " + json_text(v.path) +
             ", \"valid\": " + (v.exit == kValid ? "true" : "false") +
             ", \"exit\": " + std::to_string(v.exit);
      if (!v.yaml_error.empty())
        out += ", \"yaml_error\": " + json_text(v.yaml_error);
      if (!v.load_error.empty())
        out += ", \"load_error\": " + json_text(v.load_error);
      if (v.load_error_line > 0)
        out += ", \"load_error_source\": " + json_text(v.load_error_source) +
               ", \"load_error_line\": " + std::to_string(v.load_error_line) +
               ", \"load_error_column\": " + std::to_string(v.load_error_column);
      out += ", \"schema\": [";
      for (std::size_t i = 0; i < v.issues.size(); ++i) {
        const ari::SchemaIssue &s = v.issues[i];
        out += std::string(i ? "," : "") + "\n    {\"source\": " + json_text(s.source) +
               ", \"line\": " + std::to_string(s.line) +
               ", \"column\": " + std::to_string(s.column) +
               ", \"context\": " + json_text(s.context) + ", \"pointer\": " + json_text(s.pointer) +
               ", \"message\": " + json_text(s.message) + "}";
      }
      out += "], \"warnings\": [";
      for (std::size_t i = 0; i < v.warnings.size(); ++i)
        out += std::string(i ? ", " : "") + json_text(v.warnings[i]);
      out += "]}";
      continue;
    }
    // Text: each problem on a line of its own, file:line:col first, as a compiler writes them.
    if (!v.yaml_error.empty())
      std::printf("%s: error: %s\n", v.path.c_str(), v.yaml_error.c_str());
    for (const ari::SchemaIssue &s : v.issues)
      std::printf("%s\n", s.text().c_str());
    if (!v.load_error.empty() && v.load_error_line > 0)
      std::printf("%s:%d:%d: error: %s\n", v.load_error_source.c_str(), v.load_error_line,
                  v.load_error_column, v.load_error.c_str());
    else if (!v.load_error.empty())
      std::printf("%s: error: %s\n", v.path.c_str(), v.load_error.c_str());
    for (const std::string &w : v.warnings)
      std::printf("%s: warning: %s\n", v.path.c_str(), w.c_str());
    if (v.exit == kValid)
      std::printf("%s: valid\n", v.path.c_str());
  }
  if (json) {
    out += "\n], \"exit\": " + std::to_string(worst) + "}\n";
    std::fputs(out.c_str(), stdout);
  } else if (docs.size() > 1) {
    std::printf("ari validate: %zu documents, %zu invalid\n", docs.size(), invalid);
  }
  return worst;
}

// ari pack (docs/roadmap/ARIADNE_SHELL.md 4.12): a directory into an .aria archive, a new signing
// key, or an archive checked as the shell reads one. Exits 0, 1 when it failed (or the archive was
// refused), 2 for a bad command line.
int run_pack(const std::vector<std::string> &args) {
  namespace ari = cvc::ariadne;
  const auto hex = [](const std::string &raw) {
    static const char *const digits = "0123456789abcdef";
    std::string out;
    for (const unsigned char c : raw)
      out += {digits[c >> 4], digits[c & 15]};
    return out;
  };
  const auto pack_usage = [](int code) {
    std::fprintf(
        code ? stderr : stdout,
        "usage: ari pack DIR [-o OUT.aria] [--entry PATH] [--publisher NAME]\n"
        "                [--sign KEYFILE]\n"
        "       ari pack --new-key KEYFILE\n"
        "       ari pack --check FILE.aria [--pin SHA256]\n"
        "\n"
        "Packs every file under DIR (names starting with '.' and links left out) into an\n"
        ".aria archive with its aria.manifest: the entry document (main.ari, or DIR's one\n"
        ".ari at its top), its meta (name, version, description, icons) and each file's\n"
        "size and SHA-256. It prints the manifest's SHA-256: a link pins the archive with\n"
        "#sha256=<it>. --sign signs the manifest with a signing key of your own (aria.sig);\n"
        "--publisher names the account that lists the key. --new-key writes a new key and\n"
        "prints its public key, for the account. --check reads an archive strictly, as the\n"
        "shell does, and says what it holds and who signed it.\n");
    return code;
  };
  std::string dir, out, entry, publisher, sign, new_key, check, pin;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const std::string &a = args[i];
    const auto value = [&](std::string &into) {
      if (i + 1 >= args.size())
        return false;
      into = args[++i];
      return true;
    };
    if (a == "-h" || a == "--help")
      return pack_usage(0);
    if ((a == "-o" || a == "--output") ? !value(out)
        : a == "--entry"               ? !value(entry)
        : a == "--publisher"           ? !value(publisher)
        : a == "--sign"                ? !value(sign)
        : a == "--new-key"             ? !value(new_key)
        : a == "--check"               ? !value(check)
        : a == "--pin"                 ? !value(pin)
                                       : false) {
      std::fprintf(stderr, "ari pack: %s needs a value\n", a.c_str());
      return pack_usage(2);
    }
    if (a.rfind("-", 0) != 0) {
      if (!dir.empty()) {
        std::fprintf(stderr, "ari pack: one directory at a time ('%s', '%s')\n", dir.c_str(),
                     a.c_str());
        return pack_usage(2);
      }
      dir = a;
    } else if (a != "-o" && a != "--output" && a != "--entry" && a != "--publisher" &&
               a != "--sign" && a != "--new-key" && a != "--check" && a != "--pin") {
      std::fprintf(stderr, "ari pack: unknown flag '%s'\n", a.c_str());
      return pack_usage(2);
    }
  }
  if (!new_key.empty()) {
    if (!dir.empty() || !check.empty())
      return pack_usage(2);
    ari::AriaSigningKey key;
    if (!ari::aria_new_signing_key(key)) {
      std::fprintf(stderr, "ari pack: this build cannot make signing keys (it has no Ed25519)\n");
      return 1;
    }
    std::string why;
    if (!ari::save_aria_signing_key(new_key, key, &why)) {
      std::fprintf(stderr, "ari pack: %s\n", why.c_str());
      return 1;
    }
    std::printf("wrote %s\npublic key %s\n", new_key.c_str(), hex(key.public_key).c_str());
    return 0;
  }
  if (!check.empty()) {
    std::ifstream in(check, std::ios::binary);
    if (!in) {
      std::fprintf(stderr, "ari pack: cannot read %s\n", check.c_str());
      return 1;
    }
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    ari::AriaOpenOptions o;
    o.pin = pin;
    const ari::AriaContents c = ari::open_aria(bytes, o);
    if (!c.ok) {
      std::printf("%s: refused: %s\n", check.c_str(), c.error.c_str());
      return 1;
    }
    std::uint64_t total = 0;
    for (const auto &f : c.manifest.files)
      total += f.size;
    std::printf("%s: ok\nentry %s\nname %s\nfiles %zu (%llu bytes)\nsha256 %s\nsigned %s%s%s\n",
                check.c_str(), c.manifest.entry.c_str(), c.manifest.name.c_str(),
                c.manifest.files.size(), static_cast<unsigned long long>(total),
                c.manifest_sha256.c_str(), ari::aria_signed_name(c.signature.status),
                c.signature.key.empty() ? "" : " by key ", c.signature.key.c_str());
    return 0;
  }
  if (dir.empty())
    return pack_usage(2);
  ari::AriaPackOptions o;
  o.entry = entry;
  o.publisher = publisher;
  ari::AriaSigningKey key;
  if (!sign.empty()) {
    std::string why;
    if (!ari::load_aria_signing_key(sign, key, &why)) {
      std::fprintf(stderr, "ari pack: %s\n", why.c_str());
      return 1;
    }
    o.key = &key;
  }
  const ari::AriaPacked p = ari::pack_aria(dir, o);
  for (const std::string &w : p.warnings)
    std::fprintf(stderr, "ari pack: warning: %s\n", w.c_str());
  if (!p.ok) {
    std::fprintf(stderr, "ari pack: %s\n", p.error.c_str());
    return 1;
  }
  if (out.empty()) {
    std::filesystem::path d = std::filesystem::absolute(dir).lexically_normal();
    if (d.filename().empty())
      d = d.parent_path();
    out = d.filename().string() + ".aria";
  }
  std::ofstream f(out, std::ios::binary | std::ios::trunc);
  f.write(p.archive.data(), static_cast<std::streamsize>(p.archive.size()));
  f.close();
  if (!f) {
    std::fprintf(stderr, "ari pack: cannot write %s\n", out.c_str());
    return 1;
  }
  std::printf("wrote %s (%zu files, %zu bytes, %s)\nsha256 %s\n", out.c_str(),
              p.manifest.files.size(), p.archive.size(), o.key ? "signed" : "unsigned",
              p.manifest_sha256.c_str());
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  namespace ari = cvc::ariadne;
  if (argc >= 2 && std::string(argv[1]) == "pack") // before the host's flags: pack has its own
    return run_pack(std::vector<std::string>(argv + 2, argv + argc));
#ifdef CVC_ARIADNE_WASM_DOC
  // The browser build (ari.html over xterm.js). Opened on ?src=, the page passes a command line
  // naming the document by URL; without one, run the document baked into MEMFS (see the
  // EMSCRIPTEN block in src/ari/CMakeLists.txt).
  const char *baked[] = {"ari", "run", CVC_ARIADNE_WASM_DOC};
  if (argc < 2) {
    argc = static_cast<int>(sizeof baked / sizeof *baked);
    argv = const_cast<char **>(baked);
  }
#endif
#ifdef CVC_ARIADNE_PYTHON
  if (argc >= 2 && std::string(argv[1]) == "python") // arix python [args]: a plain python3
    return ari::python::Engine::python_main({kRuntimeName, {}},
                                            std::vector<std::string>(argv + 2, argv + argc));
#endif
  ari::HostOptions o = ari::parse_host_args(
      argc, argv, {"--json", "--functions", "--tap", "--mounted", "--structural-only", "--strict"});
#ifdef CVC_ARI_WASM_BACKEND // ari_tvision: its documents run on the tvision desktop
  if (o.backend.empty())
    o.backend = CVC_ARI_WASM_BACKEND;
#endif
#ifdef CVC_ARI_COMPONENT_DIR // the browser build's embedded component library
  o.component_paths.push_back(CVC_ARI_COMPONENT_DIR);
#endif
  if (o.help)
    return usage(0);
  if (!o.error.empty()) {
    std::fprintf(stderr, "ari: %s\n", o.error.c_str());
    return usage(2);
  }
  const std::string &cmd = o.command;
  if (cmd != "run" && cmd != "snapshot" && cmd != "check" && cmd != "info" && cmd != "test" &&
      cmd != "validate" && cmd != "schema") {
    std::fprintf(stderr, "ari: unknown command '%s'\n", cmd.c_str());
    return usage(2);
  }
  if (!o.backend.empty() && o.backend != "ftxui" && o.backend != "tvision") {
    std::fprintf(stderr, "ari: --backend is ftxui or tvision, not '%s'\n", o.backend.c_str());
    return 2;
  }
  for (const std::string &f : o.extra_flags) {
    // The command a flag is for: --tap test's, --structural-only and --strict validate's, the
    // rest info's (and --json validate's too).
    const char *for_cmd = (f == "--tap" || f == "--mounted")              ? "test"
                          : (f == "--structural-only" || f == "--strict") ? "validate"
                                                                          : "info";
    if (cmd != for_cmd && !(f == "--json" && cmd == "validate")) {
      std::fprintf(stderr, "ari: %s is for ari %s\n", f.c_str(), for_cmd);
      return usage(2);
    }
  }
  if (o.timeout > 0 && cmd != "test") {
    std::fprintf(stderr, "ari: --timeout is for ari test\n");
    return usage(2);
  }
#ifdef CVC_ARIADNE_PYTHON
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
    std::fprintf(stderr,
                 "%s: --python-path is for the scripting hosts (arix, ariglx); %s has no Python\n",
                 kRuntimeName, kRuntimeName);
    return 2;
  }
  const Scripting scripting{};
#endif
  if (cmd == "info")
    return print_info(o);
  if (cmd == "schema") { // the .ari schema, for an editor or another tool
    std::fputs(ari::ari_schema_json().c_str(), stdout);
    return 0;
  }
  if (cmd == "validate")
    return run_validate(o);
  if (!o.png.empty()) {
    std::fprintf(stderr, "ari: --png needs a renderer; arigl can write one\n");
    return 2;
  }
  if (!o.mp4.empty() || o.seconds > 0) {
    std::fprintf(stderr, "ari: --mp4 and --seconds run a scene; arigl can record one\n");
    return 2;
  }
  if (!ari::AppRuntime::have_yaml()) {
    std::fprintf(stderr, "ari: libcvc was built without yaml-cpp, so it cannot load a .ari\n");
    return 1;
  }
  // The browser page names its document by URL (?src=): fetch it into MEMFS first.
  if (ari::is_url_document(o.doc))
    if (const int status = ari::stage_url_document(o, "ari"); status >= 0)
      return status;
  if (cmd != "check" && !ari::FtxuiBackend::available()) {
    std::fprintf(stderr, "ari: libcvc was built without FTXUI (no terminal backend)\n");
    return 1;
  }
  if (cmd == "test")
    return run_tests(o, scripting);
  // snapshot / check always lay out with FTXUI; tvision only changes the interactive chrome.
  const bool tvision = o.backend == "tvision" && cmd == "run";
  if (tvision && !ari::TvisionBackend::available()) {
    std::fprintf(stderr, "ari: libcvc was built without tvision (try --backend ftxui)\n");
    return 1;
  }

  cvc::app app;
  ari::apply_exec_policy(app, o); // --exec-policy, before anything builds the scheduler
  setup_media(app, o);
  // Declared before the AppRuntime, so it outlives it. A TvisionBackend is an FtxuiBackend in
  // hosted mode; its run() is its own (see below).
  ari::FtxuiBackend::Options look;
  look.image_color = image_mode(o.graphics);
  std::unique_ptr<ari::FtxuiBackend> backend = tvision ? std::make_unique<ari::TvisionBackend>(look)
                                                       : std::make_unique<ari::FtxuiBackend>(look);
  for (const auto &[name, file] : o.images) {
    try {
      backend->set_image(name, cvc::image::load(app, file));
    } catch (const std::exception &e) {
      std::fprintf(stderr, "ari: --image %s: %s\n", file.c_str(), e.what());
      return 1;
    }
  }
  // stream_view: a live stream's frames, or a still image published under its name (--image).
  ari::register_stream_view_widget(*backend, app);
  ari::AppRuntime rt(app, o.prefix.empty() ? "ui.docs.ari" : o.prefix);
  rt.set_backend(*backend);
  if (const std::string error = rt.enable_net(o.net); !error.empty()) {
    std::fprintf(stderr, "ari: %s\n", error.c_str());
    return 2;
  }
  for (const std::string &d : o.component_paths)
    rt.add_component_path(d);
  rt.register_quit(); // on: quit and (quit [code]), e.g. from an on_signal: program
  rt.runtime().set_clock(cmd == "run"); // the tray's clock (§5.22): not in a snapshot's frames
  // ARIADNE_SHELL.md 4.13 a run keeps what the document's saved: names (a snapshot or a check
  // reads nothing kept, so it draws the same every time): the owner-only file natively,
  // localStorage in the browser.
  if (cmd == "run" && o.saved_settings)
    rt.set_settings_store(ari::default_settings_store(o.settings_dir));
  std::string relayError;
  const auto relay = join_relay(app, rt, o, /*join=*/cmd != "check", relayError);
  if (!relay) {
    std::fprintf(stderr, "ari: %s\n", relayError.c_str());
    return 2;
  }
#ifdef CVC_ARIADNE_PYTHON
  if (is_python_program(
          o.doc)) // its args are the program's (sys.argv); Host.load(args=) passes some
    rt.set_document_args({}, "ari " + cmd + " " + o.doc, /*validate=*/cmd != "check");
  else
#endif
    rt.set_document_args(o.doc_args, "ari " + cmd + " " + o.doc, /*validate=*/cmd != "check");
  if (cmd == "run" && !tvision)
    probe_terminal(*backend, o); // before the load, so requires: / has? see the terminal

  // Warnings as they happen (host_warnings.h). The load's are printed below, before any screen.
  ari::LiveWarnings live("ari", o.log, /*stderr_when_not_a_terminal=*/true);
  if (!live.error().empty()) {
    std::fprintf(stderr, "ari: %s\n", live.error().c_str());
    return 2;
  }

  // What follows the load: check's status, snapshot's frames, or run's loop. A Python
  // program's host.run() runs it too.
  const auto after_load = [&]() -> int {
    if (cmd == "check")
      return rt.exit_code(); // an init: that called (quit code)
    ari::report_running();   // the browser page: the document is loaded

    if (cmd == "snapshot") {
      using Mode = ari::FtxuiBackend::Options::ImageColor;
      const bool pixels =
          o.ansi && (look.image_color == Mode::Kitty || look.image_color == Mode::Sixel ||
                     look.image_color == Mode::Iterm);
      if (pixels) { // the cell size the images are drawn at: the terminal's, or --cell-size
        ari::TermGraphics g = ari::gfx::probe_terminal();
        if (o.cell_w > 0) {
          g.cell_w = o.cell_w;
          g.cell_h = o.cell_h;
        }
        backend->set_terminal_graphics(g);
      }
      std::string frame;
      const int width = std::max(10, o.width ? o.width : 100);
      // The frames are drawn back to back, so the frame clock (a spinner's) reads frame / fps, as
      // if `ari run` had drawn them: reproducible, and it moves from one frame to the next.
      const double fps = o.fps > 0 ? o.fps : 20.0;
      for (int f = 0; f < std::max(1, o.frames); ++f) {
        rt.runtime().set_frame_clock(f / fps);
        rt.drain();
        frame = backend->render_to_string(rt.runtime(), width, o.height, o.ansi);
        if (rt.should_close()) // (quit code): the frame it quit on
          break;
      }
      // The frame shows what the requests brought back, and the pictures it draws.
      const double settle = o.settle > 0 ? o.settle : ari::kDefaultSettleSeconds;
      const auto settle_frame = [&] {
        if ((o.net.enabled || rt.runtime().media_stale()) && !rt.should_close())
          rt.settle_and_render(
              [&] { rt.drain(); },
              [&] { frame = backend->render_to_string(rt.runtime(), width, o.height, o.ansi); },
              settle);
      };
      settle_frame();
      // --click TEXT, each in turn: once a frame shows TEXT, the left button pressed and released
      // on it (its second cell, inside a link or a button's label), as a terminal reports a
      // click, so the document takes it as the user's own input; then a few frames and the wait
      // for what it started. A TEXT no frame shows within --settle seconds fails the snapshot,
      // after printing the last frame.
      int next_frame = std::max(1, o.frames);
      for (const std::string &text : o.clicks) {
        if (rt.should_close())
          break;
        int x = -1, y = -1;
        const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(settle);
        for (;;) {
          rt.runtime().set_frame_clock(next_frame++ / fps);
          rt.drain();
          const std::string plain = backend->render_to_string(rt.runtime(), width, o.height, false);
          if (find_drawn(plain, text, x, y) || std::chrono::steady_clock::now() >= until) {
            if (x < 0)
              frame =
                  o.ansi ? backend->render_to_string(rt.runtime(), width, o.height, true) : plain;
            break;
          }
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        if (x < 0) {
          std::fputs(frame.c_str(), stdout);
          std::fflush(stdout);
          std::fprintf(stderr, "ari snapshot: --click '%s': no frame shows it\n", text.c_str());
          live.summarize(rt.take_warnings());
          return 1;
        }
        const int at = x + (text.size() > 1 ? 1 : 0);
        backend->feed(rt.runtime(),
                      ari::TermEvent::mouse_event(ari::TermEvent::Mouse::Press, at, y));
        backend->feed(rt.runtime(),
                      ari::TermEvent::mouse_event(ari::TermEvent::Mouse::Release, at, y));
        for (int i = 0; i < 3 && !rt.should_close(); ++i) {
          rt.runtime().set_frame_clock(next_frame++ / fps);
          rt.drain();
          frame = backend->render_to_string(rt.runtime(), width, o.height, o.ansi);
        }
        settle_frame();
      }
      if (pixels) { // Sixel draws at screen positions, so the frame starts at the top-left
        const int rows = static_cast<int>(std::count(frame.begin(), frame.end(), '\n')) + 1;
        frame = "\x1b[H\x1b[2J" + frame + backend->take_graphics() + "\x1b[" +
                std::to_string(rows + 1) + ";1H";
      }
      std::fputs(frame.c_str(), stdout);
      std::fflush(stdout);
      live.summarize(rt.take_warnings()); // what the programs complained about
      return rt.exit_code();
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
    run.notice = [&live] { return live.notice(); }; // the latest warning, for a few seconds
    // The screen is the document's: a URL the host cannot open in a browser (open-url, a sign-in)
    // is the document's to show, not printed over the frame.
    cvc::net::set_url_notice(app, [](const std::string &) {});
    ari::FtxuiBackend::RunExit how;
    if (tvision) {
      how = static_cast<ari::TvisionBackend &>(*backend).run(rt, run);
    } else {
      how = backend->run(rt, run);
    }
    // The fullscreen screen is gone: every warning of the run, or how many went to stderr live.
    live.summarize(rt.take_warnings());
    if (how.from_os) { // an OS signal the document didn't handle: report it the way a shell expects
      // ARIADNE_SHELL_SH17.md 4.8: the applications in processes of their own run the handlers it
      // reached there; they get 2 s, then their processes go.
      rt.runtime().finish_signals(2.0);
      return 128 + ari::signal_number(how.signal);
    }
    return rt.exit_code();
  };

  ari::apply_state_sets(app, o.prefix.empty() ? "ui.docs.ari" : o.prefix, o.sets); // --set

#ifdef CVC_ARIADNE_PYTHON
  // The runtime is lent to the Python: the document's python: block runs at its load. A Python
  // program in place of the document has its Host() adopt this runtime and load a document; its
  // host.run() runs after_load, and when it returns without, this host does.
  const ari::python::Attachment lent =
      lend_python(scripting, app, rt, cmd == "run" ? "terminal" : "headless", after_load);
  if (is_python_program(o.doc)) {
    bool loaded = false;
    rt.add_load_hook([&loaded](ari::LoadResult &, const std::string &) { loaded = true; });
    const int status = python.run_script(o.doc, o.doc_args);
    if (python.loop_ran())
      return status ? status : python.loop_status();
    return status != 0 || !loaded ? status : python.run_loop(after_load);
  }
#endif
  std::vector<std::string> warnings;
  try {
    warnings = rt.load(o.doc);
  } catch (const ari::document_args_error &e) {
    if (e.help) {
      std::fputs(e.usage.c_str(), stdout);
      return 0;
    }
    std::fprintf(stderr, "ari: %s: %s\n", o.doc.c_str(), e.what());
    const std::string note = ari::misplaced_flag_note("ari", o.doc_args);
    if (!note.empty())
      std::fprintf(stderr, "%s\n", note.c_str());
    std::fprintf(stderr, "\n%s", e.usage.c_str());
    return 2;
  } catch (const std::exception &e) {
    std::fprintf(stderr, "ari: %s\n", e.what());
    return 1;
  }
  for (const std::string &w : warnings) {
    std::fprintf(stderr, "ari: warning: %s\n", w.c_str());
    live.log(w);
  }
  if (!rt.has_args_block()) {
    const std::string note = ari::misplaced_flag_note("ari", o.doc_args);
    if (!note.empty())
      std::fprintf(stderr, "%s\n", note.c_str());
  }
#ifdef CVC_ARIADNE_PYTHON
  return python.run_loop(after_load); // the document's python: may not run another inside it
#else
  return after_load();
#endif
}
