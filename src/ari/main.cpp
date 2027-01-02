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
// run --headless draws nothing and leaves the terminal alone: the document's stdin, stdout and
// stderr are ari's own, so it works in a pipe (printf 'a\nb\n' | ari run --headless cat.ari). The
// document's bytes go out unchanged (escaped on a terminal, unless --stdio-raw); what a module it
// mounts writes is labelled and escaped. It ends when the document calls (quit [code]), when a
// signal no on_signal: takes arrives, when stdout's reader leaves (141), or when nothing is left
// that could run (headless.h; docs/ARIADNE.md 9.9).
// snapshot drains N frames (default 1) and prints the last one as text — for CI, logs, and docs.
// With --click TEXT (repeatable) it then clicks where each TEXT is drawn, as the mouse does, and
// waits for what the click started, so a test can follow a link or press a button. With --input
// FILE it then plays a scripted input (keys, text, clicks, waits; input_script.h), a step a frame.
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
#include <cvc/ariadne/ari_move.h> // --accept-moves, --move-to (ARIADNE_SHELL_SH17.md 4.15)
#include <cvc/ariadne/aria.h>     // ari pack: .aria archives (ARIADNE_SHELL.md 4.12)
#include <cvc/ariadne/conference/relay_session.h> // --relay, a relay: block
#include <cvc/ariadne/doc_args.h>
#include <cvc/ariadne/doc_coverage.h> // ari coverage report (ACV-5)
#include <cvc/ariadne/document_stdio.h> // a document's stdin, stdout and stderr
#include <cvc/ariadne/fmt.h>          // ari fmt (docs/CLEW.md)
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/headless.h> // ari run --headless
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
#include <cvc/ariadne/host_test.h> // ari test: DocumentTest
#include <cvc/ariadne/host_warnings.h>
#include <cvc/ariadne/loader.h> // ari validate, ari schema
#include <cvc/ariadne/proc_host.h> // --proc-*: proc-run (ARIADNE_STDIO.md 5.10)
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
#include <cvc/state/state_exec/stdio_edge.h> // --headless: ari's own stdin and stdout
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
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
// wrong; a join that fails fails the load. `ari check` reads the block but joins nothing. ari
// draws no 3D view: for a block that asks for the room's entities (entities: true) it says once,
// at the first frame once the join is made or begun, that it draws none (the session never
// watches them). The frame hook is copied before each call (AppRuntime::drain), so a shared flag
// holds that it said.
std::shared_ptr<cvc::ariadne::conference::relay_session>
join_relay(cvc::app &app, cvc::ariadne::AppRuntime &rt, const cvc::ariadne::HostOptions &o,
           bool join, std::string &error) {
  auto relay = cvc::ariadne::conference::attach_host_relay(
      app, rt, o, kRuntimeName, join, error,
      [](const std::string &n) { std::fprintf(stderr, "%s: %s\n", kRuntimeName, n.c_str()); });
  if (relay && join)
    rt.add_frame_hook([weak = std::weak_ptr<cvc::ariadne::conference::relay_session>(relay),
                       said = std::make_shared<bool>(false)] {
      if (*said)
        return;
      if (const auto s = weak.lock(); s && s->entities_asked()) {
        *said = true;
        std::fprintf(stderr, "relay: entities: this host draws no entities\n");
      }
    });
  return relay;
}

// ARIADNE_SHELL_SH17.md 4.15 (SH17h) --accept-moves, --move-to and their credentials: the app's
// move host (ari_move.h), through which the runtime moves an application to another ari or takes
// one in. Nothing when no move flag is given. "" or why not (a usage error).
std::string install_moves(cvc::app &app, const cvc::ariadne::HostOptions &o,
                          const std::shared_ptr<cvc::ariadne::conference::relay_session> &relay) {
  namespace ari = cvc::ariadne;
  if (o.accept_moves.empty() && o.move_to.empty() && o.move_token.empty() && o.move_key.empty() &&
      o.move_trust.empty() && o.move_name.empty())
    return std::string();
  ari::MoveHost::Options mo;
  mo.accept = o.accept_moves;
  mo.to = o.move_to;
  mo.name = o.move_name;
  mo.creds.insecure = o.move_insecure;
  if (!o.move_token.empty())
    if (const std::string why =
            ari::read_move_token(o.move_token, !o.accept_moves.empty(), mo.creds.token);
        !why.empty())
      return why;
  if (!o.move_key.empty())
    if (const std::string why = ari::read_move_seed(o.move_key, mo.creds.seed); !why.empty())
      return why;
  for (const std::string &t : o.move_trust)
    if (const std::string why = ari::read_move_trust(t, mo.creds.trusted); !why.empty())
      return why;
  mo.note = [](const std::string &n) {
    std::fprintf(stderr, "%s: %s\n", kRuntimeName, n.c_str());
    std::fflush(stderr);
  };
  // The key it proves its moves with, for the other ari's --move-trust (a browser page has no
  // `ari move-key` to ask).
  const std::string key =
      mo.creds.seed.empty() ? std::string() : ari::move_public_key(mo.creds.seed);
  std::string error;
  std::shared_ptr<ari::MoveHost> host =
      ari::MoveHost::make(app, std::move(mo), o.relay.empty() ? nullptr : relay, error);
  if (!host)
    return error;
  if (const std::string at = host->accepting(); !at.empty()) {
    std::fprintf(stderr, "%s: accepting moves at %s\n", kRuntimeName, at.c_str());
    if (o.move_insecure)
      std::fprintf(stderr,
                   "%s: warning: --move-insecure: anyone who reaches %s can move a program here "
                   "to run, with no proof of who they are\n",
                   kRuntimeName, at.c_str());
    std::fflush(stderr);
  }
  if (o.move_insecure && !o.move_to.empty() && o.move_token.empty() && o.move_key.empty()) {
    std::fprintf(stderr,
                 "%s: warning: --move-insecure: moves to %s prove nothing; only an ari started "
                 "with --move-insecure takes them\n",
                 kRuntimeName, o.move_to.c_str());
    std::fflush(stderr);
  }
  if (!key.empty()) {
    std::fprintf(stderr, "%s: move key %s\n", kRuntimeName, ari::move_hex(key).c_str());
    std::fflush(stderr);
  }
  ari::install_move_host(app, std::move(host));
  return std::string();
}

// `ari move-key [--move-key SPEC]`: the public key of this ari's move seed (the device's when no
// --move-key is given), to give the ari that accepts its moves (--move-trust).
int print_move_key(const cvc::ariadne::HostOptions &o) {
  namespace ari = cvc::ariadne;
  std::string seed;
  if (const std::string why = ari::read_move_seed(o.move_key.empty() ? "device" : o.move_key, seed);
      !why.empty()) {
    std::fprintf(stderr, "%s: %s\n", kRuntimeName, why.c_str());
    return 1;
  }
  const std::string key = ari::move_public_key(seed);
  if (key.empty()) {
    std::fprintf(stderr, "%s: this build has no Ed25519 (built without OpenSSL)\n", kRuntimeName);
    return 1;
  }
  std::printf("%s\n", ari::move_hex(key).c_str());
  return 0;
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
               "       ari run --headless [--stdio-raw] [--stdin-bytes] [flags] doc.ari\n"
               "                [document args...]\n"
               "       ari test [flags] [--tap] [--mounted] [--timeout S] [--frames N]\n"
               "                [--action-time S] [--max-steps N] doc.ari...\n"
               "       ari validate [--structural-only] [--strict] [--json] doc.ari|-...\n"
               "       ari schema\n"
               "       ari move-key [--move-key SPEC]\n"
               "       ari info [--json] [--functions] [--backend B] [--graphics MODE]\n"
               "       ari pack DIR [-o OUT.aria] [--sign KEYFILE]   (ari pack --help)\n"
               "       ari coverage report --code-base FILE --shards DIR --lcov OUT.info ...\n"
               "                (ari coverage --help)\n"
               "       ari fmt [--to sexp|clew] [--check] [--stdout] [--width N] doc.ari...\n"
               "                (ari fmt --help)\n"
               "\n"
               "flags (before the document):\n"
               "%s"
               "\n"
               "Everything after the document path is the document's own: it reads it as argv, or\n"
               "declares an args: block (then `ari run doc.ari --help` shows its options).\n"
               "\n"
               "run --headless draws nothing: the document's stdin, stdout and stderr are ari's\n"
               "own, so it works in a pipe. Its output goes out byte for byte; toward a terminal\n"
               "control characters are escaped, unless --stdio-raw lets the document's own\n"
               "through (never a mounted module's, whose lines are always escaped, with the\n"
               "module's name before each). Its stdin comes a line at a time, or as bytes with\n"
               "--stdin-bytes. It ends when the document calls (quit [code]), on a signal no\n"
               "on_signal: takes (128 + its number), when stdout's reader has left (141), or when\n"
               "nothing is left that could run (0, or 1 when its init: failed). --fps is the rate\n"
               "on_tick: runs at.\n"
               "\n"
               "info prints what this host provides: the terminal (size, colours, kitty / Sixel\n"
               "graphics), what libcvc was built with, the capabilities a document's requires:\n"
               "and (has? ...) see, and how many functions programs can call (--functions lists\n"
               "them; --json prints it all as JSON).\n"
               "\n"
               "test runs each document headless until it calls (quit code), its tests: block\n"
               "has run, --frames N frames, or --timeout S seconds (default 30). A document\n"
               "fails when it quits non-zero, a program raises an error nothing catches (an\n"
               "assert, say), its load fails or warns, or it times out. An optional requires:\n"
               "entry this host lacks is a note, not a failure. One line per document, with\n"
               "what failed and in which program; --tap prints TAP. Exits 1 if any failed.\n"
               "A program may run as long as the timeout (a running app allows 0.1 s), or\n"
               "--action-time S, and take 5000 steps, or --max-steps N (a test's own\n"
               "max_steps: wins).\n"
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
               "and the client; the tokens stay with ari like any other credential.\n"
               "\n"
               "A running application moves to another ari that is already running, its state\n"
               "and programs with it, without a restart (ARIADNE_SHELL_SH17.md 4.15). The other\n"
               "ari opts in: --accept-moves 127.0.0.1:7781 (or relay:NAME, through --relay)\n"
               "with --move-token FILE (it makes FILE, owner-only) or --move-trust KEY. This\n"
               "one gives --move-to ADDR with the same --move-token FILE, or --move-key SPEC\n"
               "whose public key (ari move-key) the other trusts. Each application's menu then\n"
               "has Move to ari at ADDR, and (app-move AS) moves one; (document-move) moves the\n"
               "whole document, and this ari quits once the other runs it. Both print the\n"
               "move's SHA-256 checksum on stderr; a mismatch refuses it, and it runs on here.\n"
               "For testing on one machine or a trusted LAN, --move-insecure on both ari moves\n"
               "with no token or key: the other takes a move from anyone who reaches it, and\n"
               "both warn so. The checksum is still checked.\n",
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
  if (const std::string error = ari::enable_proc(app, o.proc); !error.empty()) {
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

// Run one document headless (cvc::ariadne::DocumentTest): load it, then drain frames until it
// quits, its tests: have all run, --frames N frames have run, or the timeout. Each frame is laid
// out (as snapshot does) so its bound expressions run, but nothing is drawn.
cvc::ariadne::TestOutcome run_test_document(const cvc::ariadne::HostOptions &o,
                                            const std::string &path,
                                            [[maybe_unused]] const Scripting &scripting) {
  namespace ari = cvc::ariadne;
  ari::DocumentTest test(o, path); // the clock starts before the load
  cvc::app app;
  ari::apply_exec_policy(app, o); // --exec-policy, before anything builds the scheduler
  setup_media(app, o);
  test.limit_actions(app);
  ari::FtxuiBackend backend{ari::FtxuiBackend::Options{}};
  for (const auto &[name, file] : o.images) {
    try {
      backend.set_image(name, cvc::image::load(app, file));
    } catch (const std::exception &e) {
      test.fail("--image " + file + ": " + e.what());
      return test.finish();
    }
  }
  ari::register_stream_view_widget(backend, app);
  ari::AppRuntime rt(app, o.prefix.empty() ? "ui.docs.ari" : o.prefix);
  rt.set_backend(backend);
  if (const std::string error = rt.enable_net(o.net); !error.empty()) {
    test.fail(error);
    return test.finish();
  }
  // Without a --proc-* flag that allows a program, proc-run is unbound here as anywhere: a test
  // stubs it (cvc://testing/stubs.ari).
  if (const std::string error = ari::enable_proc(app, o.proc); !error.empty()) {
    test.fail(error);
    return test.finish();
  }
  for (const std::string &d : o.component_paths)
    rt.add_component_path(d);
  rt.register_quit();
  // No command line of its own: declared arguments take their defaults, as in a check.
  rt.set_document_args({}, "ari test " + path, /*validate=*/false);
  std::string relayError;
  const auto relay = join_relay(app, rt, o, /*join=*/true, relayError);
  if (!relay) {
    test.fail(relayError);
    return test.finish();
  }
  if (const std::string error = install_moves(app, o, relay); !error.empty()) {
    test.fail(error);
    return test.finish();
  }
#ifdef CVC_ARIADNE_PYTHON
  const cvc::ariadne::python::Attachment lent = lend_python(scripting, app, rt, "headless");
#endif
  ari::apply_state_sets(app, rt.prefix(), o.sets);
  const int width = std::max(10, o.width ? o.width : 100);
  const int height = o.height ? o.height : 30;
  ari::TestHost host;
  host.load = [&](const std::string &p) { return rt.load(p); };
  host.frame = [&] {
    rt.drain();
    backend.render_to_string(rt.runtime(), width, height, false);
  };
  host.settle_step = [&] { rt.drain(); };
  // A tests: case written as input steps (§13): each event as `ari run` delivers what the terminal
  // sends, and targets found in the frame just laid out.
  host.deliver = [&](const ari::TermEvent &ev) { backend.deliver(rt, ev); };
  host.locate = [&](const ari::InputTarget &t, int &x, int &y) {
    return t.by == ari::InputTarget::By::Id ? backend.find_widget(t.what, x, y)
                                            : backend.find_text(t.what, x, y);
  };
  host.screen = [&] { return backend.shown_text(); };
  return test.run(rt, host);
}

// `ari test`: each document in turn, one line each (or TAP), then a summary. 1 if any failed.
int run_tests(const cvc::ariadne::HostOptions &o, const Scripting &scripting) {
  return cvc::ariadne::run_test_documents(
      o, "ari", [&](const std::string &doc) { return run_test_document(o, doc, scripting); });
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

// ari coverage report (ACV-5, docs/ARIADNE.md §13, "Document coverage"): the ari-coverage/1 shards
// in a directory, written by runs with --coverage or CVC_ARI_COVERAGE, added up over a code base's
// .ari files (and .sx scripts), as lcov and a Markdown summary: doc_coverage.h coverage_command,
// which `cvc coverage report` is too. Exits 0, 1 when it failed, 2 for a bad command line.
int run_coverage(const std::vector<std::string> &args) {
  return cvc::ariadne::coverage_command(args, "ari");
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
  if (argc >= 2 && std::string(argv[1]) == "coverage") // ACV-5 so has coverage
    return run_coverage(std::vector<std::string>(argv + 2, argv + argc));
  if (argc >= 2 && std::string(argv[1]) == "fmt") // and fmt (fmt.h, docs/CLEW.md)
    return ari::fmt_command(std::vector<std::string>(argv + 2, argv + argc), "ari");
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
  ari::HostOptions o =
      ari::parse_host_args(argc, argv,
                           {"--json", "--functions", "--tap", "--mounted", "--structural-only",
                            "--strict", "--headless", "--stdio-raw", "--stdin-bytes"});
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
      cmd != "validate" && cmd != "schema" && cmd != "move-key") {
    std::fprintf(stderr, "ari: unknown command '%s'\n", cmd.c_str());
    return usage(2);
  }
  if (!o.backend.empty() && o.backend != "ftxui" && o.backend != "tvision") {
    std::fprintf(stderr, "ari: --backend is ftxui or tvision, not '%s'\n", o.backend.c_str());
    return 2;
  }
  for (const std::string &f : o.extra_flags) {
    // The command a flag is for: --tap test's, --structural-only and --strict validate's,
    // --headless run's, the rest info's (and --json validate's too).
    const bool stdio = f == "--stdio-raw" || f == "--stdin-bytes"; // run --headless's
    const char *for_cmd = (f == "--tap" || f == "--mounted")              ? "test"
                          : (f == "--structural-only" || f == "--strict") ? "validate"
                          : (f == "--headless" || stdio)                  ? "run"
                                                                          : "info";
    if (cmd != for_cmd && !(f == "--json" && cmd == "validate")) {
      std::fprintf(stderr, "ari: %s is for ari %s%s\n", f.c_str(), for_cmd,
                   stdio ? " --headless" : "");
      return usage(2);
    }
    // With a screen the terminal is the UI's: a document's bytes never reach it (S4), and its
    // stdin is at its end.
    if (stdio && !has_flag(o, "--headless")) {
      std::fprintf(stderr, "ari: %s is for ari run --headless\n", f.c_str());
      return usage(2);
    }
  }
  const bool headless = cmd == "run" && has_flag(o, "--headless");
#ifdef __EMSCRIPTEN__
  if (headless) {
    std::fprintf(stderr, "ari: --headless needs a process of its own: this is a page\n");
    return 2;
  }
#endif
  if (o.timeout > 0 && cmd != "test") {
    std::fprintf(stderr, "ari: --timeout is for ari test\n");
    return usage(2);
  }
  if (!o.input.empty() && cmd != "snapshot") {
    std::fprintf(stderr, "ari: --input is for ari snapshot (ari test plays a tests: case written "
                         "as a list of steps)\n");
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
  if (cmd == "move-key") // SH17h the public key of this ari's move seed, for --move-trust
    return print_move_key(o);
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
  // The browser page names its document by URL (?src=): fetch it into MEMFS first. The URL is
  // what another ari opens when the whole document moves there (ARIADNE_SHELL_SH17.md 4.15).
  const std::string doc_url = ari::is_url_document(o.doc) ? o.doc : std::string();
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
  const bool tvision = o.backend == "tvision" && cmd == "run" && !headless;
  if (tvision && !ari::TvisionBackend::available()) {
    std::fprintf(stderr, "ari: libcvc was built without tvision (try --backend ftxui)\n");
    return 1;
  }

  // --headless: the document's stdin, stdout and stderr are this process's (stdio_edge.h). Made
  // before the app, so it outlives everything that writes through it.
  std::optional<cvc::state_exec::stdio_edge> edge;
  if (headless) {
    ari::ignore_sigpipe(); // a reader that left is the run's to end on, not the system's
    cvc::state_exec::stdio_edge_options stdio;
    stdio.raw = has_flag(o, "--stdio-raw");
    stdio.stdin_bytes = has_flag(o, "--stdin-bytes");
    edge.emplace(stdio);
  }
  // However ari ends, what its document wrote last has 2 s to go out, and no more (IO-Q5).
  const std::shared_ptr<void> edge_ends(nullptr, [&edge](void *) {
    if (!edge)
      return;
    edge->finish(std::chrono::seconds(2));
    edge->drop_stuck(); // nor does anything after it wait for a reader that stopped reading
  });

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
  if (const std::string error = ari::enable_proc(app, o.proc); !error.empty()) {
    std::fprintf(stderr, "ari: %s\n", error.c_str());
    return 2;
  }
  for (const std::string &d : o.component_paths)
    rt.add_component_path(d);
  rt.register_quit(); // on: quit and (quit [code]), e.g. from an on_signal: program
  // The document's stdio, before anything of it runs, so init:'s first line takes the path every
  // later one does: ari's own under --headless; else print's, until the screen is the UI's.
  if (cmd == "run") {
    ari::DocumentStdio io = edge ? ari::edge_stdio(*edge) : ari::console_stdio();
    if (edge)
      io.interrupted = [&app] { return ari::signals_of(app).trapped(); };
    rt.set_stdio(std::move(io));
  }
  // the tray's clock (§5.22): not in a snapshot's frames
  rt.runtime().set_clock(cmd == "run" && !headless);
  // ARIADNE_SHELL.md 4.13 a run keeps what the document's saved: names (a snapshot or a check
  // reads nothing kept, so it draws the same every time): the owner-only file natively,
  // localStorage in the browser.
  if (cmd == "run" && o.saved_settings)
    rt.set_settings_store(ari::default_settings_store(o.settings_dir));
  if (!o.appearance.empty()) // ARIADNE_THEMES.md TH2 this run's look, the user's settings untouched
    rt.set_appearance(o.appearance);
  std::string relayError;
  const auto relay = join_relay(app, rt, o, /*join=*/cmd != "check", relayError);
  if (!relay) {
    std::fprintf(stderr, "ari: %s\n", relayError.c_str());
    return 2;
  }
  if (cmd != "check")
    if (const std::string error = install_moves(app, o, relay); !error.empty()) {
      std::fprintf(stderr, "ari: %s\n", error.c_str());
      return 2;
    }
#ifdef CVC_ARIADNE_PYTHON
  if (is_python_program(
          o.doc)) // its args are the program's (sys.argv); Host.load(args=) passes some
    rt.set_document_args({}, "ari " + cmd + " " + o.doc, /*validate=*/cmd != "check");
  else
#endif
    rt.set_document_args(o.doc_args, "ari " + cmd + " " + o.doc, /*validate=*/cmd != "check");
  if (cmd == "run" && !tvision && !headless)
    probe_terminal(*backend, o); // before the load, so requires: / has? see the terminal

  // Warnings as they happen (host_warnings.h). The load's are printed below, before any screen.
  // With no screen to spoil, --headless writes them on stderr whatever that is, in the order the
  // document's own stderr has them.
  using Live = ari::LiveWarnings::Live;
  ari::LiveWarnings live("ari", o.log, headless ? Live::always : Live::not_a_terminal);
  if (!live.error().empty()) {
    std::fprintf(stderr, "ari: %s\n", live.error().c_str());
    return 2;
  }
  if (edge)
    live.use_edge(&*edge);
  // ARIADNE_STDIO.md 5.10 --proc-allow-any and each `*` line: said now, before any screen, and at
  // exit with how many programs ran. Each start and exit goes to the log, without its arguments.
  const std::vector<std::string> proc_warned =
      ari::proc_warnings(ari::proc_host_status(app), "ari", o.doc);
  for (const std::string &w : proc_warned) {
    std::fprintf(stderr, "%s\n", w.c_str());
    live.log(w);
  }
  const bool proc_any = ari::proc_allows_any(app);
  const std::shared_ptr<void> proc_log =
      ari::log_proc_events(app, [&live](const std::string &line) { live.log(line); });
  const auto proc_summary = [&] {
    const ari::ProcHostStatus st = ari::proc_host_status(app);
    if (!st.enabled || cmd == "check")
      return;
    std::string lines;
    for (const std::string &w : proc_warned)
      lines += w + "\n";
    lines += "ari: " + o.doc + ": " + ari::proc_starts_line(st) + "\n";
    if (cmd == "run") // its stderr's reader may have stopped reading
      live.say(lines);
    else
      std::fputs(lines.c_str(), stderr);
  };

  // What follows the load: check's status, snapshot's frames, or run's loop. A Python
  // program's host.run() runs it too.
  const auto after_load_body = [&]() -> int {
    if (cmd == "check") {
      // An init: that failed fails the check, as `arisrvx check --doc` does: the document does not
      // start as written (its error is the load's warning above; ACV-9: 4.0.19 exited 0 on it).
      if (rt.init_failed()) {
        std::fprintf(stderr, "ari check: %s: its init: failed\n", o.doc.c_str());
        return rt.exit_code() != 0 ? rt.exit_code() : 1;
      }
      return rt.exit_code(); // an init: that called (quit code)
    }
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
      // --input FILE (§13): read and checked before any frame, so a malformed script runs nothing.
      ari::InputScript script;
      if (!o.input.empty()) {
        std::string text, error;
        if (o.input == "-") {
          text.assign(std::istreambuf_iterator<char>(std::cin), std::istreambuf_iterator<char>());
        } else {
          std::ifstream in(o.input, std::ios::binary);
          if (!in) {
            std::fprintf(stderr, "ari snapshot: --input %s: cannot read it\n", o.input.c_str());
            return 2;
          }
          text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
        }
        if (!ari::parse_input_script(text, script, error)) {
          std::fprintf(stderr, "ari snapshot: --input %s: %s\n", o.input.c_str(), error.c_str());
          return 2;
        }
        rt.runtime().set_widget_ids(true); // a click: by id finds its widget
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
      // --input FILE: its steps, one a frame (input_script.h). Each frame is laid out plain, so a
      // step finds its target in it; events go in as `ari run` delivers the terminal's. A step
      // that fails fails the snapshot, after printing the frame it failed on. Then, as after a
      // --click, what the steps started comes back.
      if (!script.steps.empty() && !rt.should_close()) {
        ari::InputHost ih;
        ih.deliver = [&](const ari::TermEvent &ev) { backend->deliver(rt, ev); };
        ih.locate = [&](const ari::InputTarget &t, int &x, int &y) {
          return t.by == ari::InputTarget::By::Id ? backend->find_widget(t.what, x, y)
                                                  : backend->find_text(t.what, x, y);
        };
        ih.predicate = [&](const std::string &e) { return rt.runtime().eval_predicate(e); };
        ih.run = [&](const std::string &p, std::function<void(const std::string &)> done) {
          rt.runtime().run_program(p, std::move(done));
        };
        ari::InputPlayer player(std::move(script), std::move(ih));
        for (;;) {
          rt.runtime().set_frame_clock(next_frame++ / fps);
          rt.drain();
          backend->render_to_string(rt.runtime(), width, o.height, false);
          if (rt.should_close() || player.advance() != ari::InputPlayer::State::Running)
            break;
          std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        const bool failed = player.state() == ari::InputPlayer::State::Failed;
        if (!failed && !rt.should_close()) { // the frame that shows what the last step did
          rt.runtime().set_frame_clock(next_frame++ / fps);
          rt.drain();
          backend->render_to_string(rt.runtime(), width, o.height, false);
        }
        frame = o.ansi ? backend->render_to_string(rt.runtime(), width, o.height, true)
                       : backend->shown_text();
        if (failed) {
          std::fputs(frame.c_str(), stdout);
          std::fflush(stdout);
          std::fprintf(stderr, "ari snapshot: --input %s: %s\n", o.input.c_str(),
                       player.failure().c_str());
          live.summarize(rt.take_warnings());
          return 1;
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
    if (edge) { // --headless: no screen, and the document's stdio is the process's (headless.h)
      std::optional<ari::signal_route> signalRoute(std::in_place, app,
                                                   ari::signal_route::mode::trap);
      ari::HeadlessOptions run;
      if (o.fps > 0)
        run.fps = o.fps;
      run.edge = &*edge;
      run.take_signal = [&] { return ari::signals_of(app).take_trapped(); };
      run.stays = relay->started(); // what the others there send may start anything
#ifdef CVC_ARIADNE_PYTHON
      run.ending = [&python] { python.flush_stdio(); };
#endif
      run.frame = [&, width = std::max(10, o.width ? o.width : 100)] {
        backend->render_to_string(rt.runtime(), width, o.height, false);
      };
      const ari::HeadlessExit how = ari::run_headless(rt, run);
      signalRoute.reset();
      rt.set_warning_listener(nullptr);
      // Its writer has stopped. What ari says now goes out through an edge of its own (say), and
      // what is written here after that never waits for a reader that stopped reading.
      live.use_edge(nullptr);
      edge->drop_stuck();
      rt.clear_stdio(); // what comes after the run (Python's atexit) is no longer the document's
      live.summarize(rt.take_warnings());
      if (const std::string lost = ari::unwritten_output("ari", *edge, how.written); !lost.empty())
        live.say(lost);
      return how.status;
    }
    // A program's stdout and stderr while the screen is the UI's: each line to the log, held for
    // the exit and counted, never over the frame (the ariadne-stdio design, IO-Q10, S4), a
    // module's with its name. init:'s went out before the screen.
    rt.set_stdio(ari::line_stdio(
        [&live](cvc::state_exec::stdio_name n, const std::string &mount, std::string_view line) {
          if (n == cvc::state_exec::stdio_name::err)
            live.eprint(std::string(line), mount);
          else
            live.print(std::string(line), mount);
        }));
    ari::FtxuiBackend::RunOptions run;
    if (o.fps > 0)
      run.fps = o.fps;
    run.mouse = o.mouse;
    // The OS's signals go to this app while the terminal is the loop's (host_signals.h).
    std::optional<ari::signal_route> signalRoute;
    run.on_start = [&] { signalRoute.emplace(app, ari::signal_route::mode::trap); };
    run.on_stop = [&] { signalRoute.reset(); };
    run.take_signal = [&] { return ari::signals_of(app).take_trapped(); };
    run.notice = [&live, proc_any] {
      std::string n = live.notice(); // the latest warning, for a few seconds
      if (proc_any)                  // ARIADNE_STDIO.md 5.10: as long as the document runs
        n = n.empty() ? std::string("(runs any program)") : n + "  (runs any program)";
      return n;
    };
    // The screen is the document's: a URL the host cannot open in a browser (open-url, a sign-in)
    // is the document's to show, not printed over the frame.
    cvc::net::set_url_notice(app, [](const std::string &) {});
    ari::FtxuiBackend::RunExit how;
    if (tvision) {
      how = static_cast<ari::TvisionBackend &>(*backend).run(rt, run);
    } else {
      how = backend->run(rt, run);
    }
    // The fullscreen screen is gone: print writes to stdout again, and every warning of the run, or
    // how many went to stderr live, with what the programs printed.
    rt.clear_stdio();
    live.summarize(rt.take_warnings());
    if (how.from_os) { // an OS signal the document didn't handle: report it the way a shell expects
      // ARIADNE_SHELL_SH17.md 4.8: the applications in processes of their own run the handlers it
      // reached there; they get 2 s, then their processes go.
      rt.runtime().finish_signals(2.0);
      return 128 + ari::signal_number(how.signal);
    }
    return rt.exit_code();
  };
  const auto after_load = [&]() -> int {
    const int status = after_load_body();
    proc_summary(); // the exit summary's programs (ARIADNE_STDIO.md 5.10)
    return status;
  };

  ari::apply_state_sets(app, o.prefix.empty() ? "ui.docs.ari" : o.prefix, o.sets); // --set

#ifdef CVC_ARIADNE_PYTHON
  // The runtime is lent to the Python: the document's python: block runs at its load. A Python
  // program in place of the document has its Host() adopt this runtime and load a document; its
  // host.run() runs after_load, and when it returns without, this host does.
  const ari::python::Attachment lent = lend_python(
      scripting, app, rt, cmd == "run" && !headless ? "terminal" : "headless", after_load);
  if (is_python_program(o.doc)) {
    bool loaded = false;
    rt.add_load_hook([&loaded](ari::LoadResult &, const std::string &) { loaded = true; });
    const int status = python.run_script(o.doc, o.doc_args);
    if (python.loop_ran())
      return status ? status : python.loop_status();
    if (status == 0 && loaded)
      return python.run_loop(after_load);
    return edge ? ari::end_headless(
                      rt, *edge, "ari", [&python] { python.flush_stdio(); }, status)
                : status;
  }
#endif
  std::vector<std::string> warnings;
  try {
    warnings = rt.load(o.doc);
    if (!doc_url.empty()) // SH17h: another ari opens the page's document by its URL
      rt.runtime().set_document_uri(doc_url);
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
    if (edge) { // after what init: wrote there
      live(w);
      continue;
    }
    std::fputs(ari::labelled_lines("ari: warning", w).c_str(), stderr);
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
