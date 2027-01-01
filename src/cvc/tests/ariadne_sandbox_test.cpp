// The sandbox around a document from a file or the network (docs/roadmap/ARIADNE_SHELL.md 4.12,
// SH12): each refusal, named, and a busy sandboxed mount held to its budget while the shell's frame
// holds. A program "runs as" a principal when its scope has one recorded (principal.h), as the
// shell's Runtime records one for each mounts: entry; the mount tests open real entries.

#include "temp_path.h"

#include <algorithm>
#include <atomic>
#include <boost/make_shared.hpp> // an image reader, as image_handlers() holds one
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/data.h> // register_data_generator: a made dataset
#include <cvc/ariadne/media.h>
#include <cvc/ariadne/media_player.h> // make_browser_player: arigl-web's video, its checks
#include <cvc/ariadne/mount_scene.h>  // a mount's scene, as the realizer reads it
#include <cvc/ariadne/net_host.h>     // enable_net: the network verbs, sandboxed
#include <cvc/ariadne/principal.h>
#include <cvc/ariadne/program_host.h> // SH17c: a program's context with no Runtime
#include <cvc/ariadne/sandbox.h>
#include <cvc/ariadne/sandbox_process.h> // SH17-Q9: no sandbox process, "not isolated"
#include <cvc/ariadne/scene_geometry.h>  // read_scene_node_geometry: a scene's model, read
#include <cvc/core/app.h>
#include <cvc/core/notify.h>
#include <cvc/image/image.h>
#include <cvc/image/image_encode.h> // encode_png: a texture's bytes
#include <cvc/model/model.h>
#include <cvc/model/model_file_io.h> // read_model_from_memory: a .glb's textures
#include <cvc/net/http_client.h>     // have_http_backend; a redirect, from a fake transport
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h> // list_processes: a box's live processes
#include <cvc/state/state_exec/builtins.h>        // register_fn: a host's verbs, as a hook binds
#include <cvc/state/state_exec/exceptions.h>      // exception_summary: how a program failed
#include <cvc/utility/archive.h>                  // pack_zip: an archive named as a model
#include <cvc/volume/point_classes.h>             // data-save's point_classes
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <list>
#include <map>
#include <string>
#include <thread>
#include <vector>

using cvc_test::TempPath;

namespace {

namespace fs = std::filesystem;
using namespace cvc::ariadne;

// A backend that draws nothing: the mounts reconcile as the tree is walked. It keeps the last value
// each bound text showed, by its label.
struct NullBackend : Backend {
  std::map<std::string, std::string> shown;
  Capabilities capabilities() const override {
    Capabilities c;
    c.windows = true;
    c.menubar = true;
    return c;
  }
  bool begin_main_menu_bar() override { return false; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return false; }
  void end_menu() override {}
  bool begin_window(const char *, const char *, const Size &, float, bool *) override {
    return false;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const Layout &, const char *) override { return false; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *) override {}
  void text_value(const char *label, const std::string &value) override { shown[label] = value; }
  void separator() override {}
  bool button(const char *) override { return false; }
  bool menu_item_action(const char *) override { return false; }
  BoolEdit menu_item_toggle(const char *, bool current) override { return {false, false, current}; }
  BoolEdit checkbox(const char *, bool current) override { return {false, false, current}; }
  IntEdit slider_int(const char *, const char *, int current, int, int) override {
    return {false, false, current};
  }
  DoubleEdit slider_double(const char *, const char *, double current, double, double,
                           const char *) override {
    return {false, false, current};
  }
  IndexEdit combo(const char *, int current, const std::vector<std::string> &) override {
    return {false, false, current};
  }
  StringEdit input_text(const char *, const char *, const std::string &current, bool) override {
    StringEdit e;
    e.value = current;
    return e;
  }
};

fs::path write_file(const fs::path &dir, const std::string &name, const std::string &text) {
  fs::create_directories((dir / name).parent_path());
  const fs::path p = dir / name;
  std::ofstream(p, std::ios::binary) << text;
  return p;
}

std::string val(cvc::app &app, const std::string &path) {
  const cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? const_cast<cvc::state *>(n)->value() : std::string();
}

ScopePrincipal as(const std::string &principal, std::vector<std::string> verbs = {}) {
  ScopePrincipal p;
  p.principal = principal;
  p.host_verbs = std::move(verbs);
  return p;
}

// Run `program` as a program at `scope` and drain until it ends: "" or why not.
std::string run_in(AppRuntime &art, const std::string &scope, const std::string &program) {
  bool ended = false;
  std::string how = "unset";
  LaneProcess p;
  p.program = program;
  p.name = "sh12";
  p.scope = scope;
  p.done = [&](const std::string &h) {
    ended = true;
    how = h;
  };
  art.runtime().start_process(std::move(p));
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (!ended && std::chrono::steady_clock::now() < until) {
    art.drain();
    if (!ended)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return ended ? how : "timed out";
}

template <class Pred> bool pump_until(Runtime &rt, Pred pred, int budget_ms = 5000) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(budget_ms);
  while (std::chrono::steady_clock::now() < deadline) {
    rt.render();
    rt.drain();
    if (pred())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return pred();
}

// A runtime at `prefix` with a document loaded, so the host's verbs (quit, data-*, file-*, ...)
// are bound as a shell's programs get them.
struct Loaded {
  fs::path dir;
  AppRuntime art;
  NullBackend be;
  Loaded(cvc::app &app, const std::string &prefix, const std::string &tag)
      : dir(cvc_test::own_temp_path("ariadne_sandbox_doc_" + tag)), art(app, prefix) {
    fs::create_directories(dir);
    const fs::path doc = dir / "doc.ari";
    std::ofstream(doc, std::ios::binary) << R"(meta: { name: Doc, min_libcvc: "0.0.0" }
root:
  - text: hi
)";
    art.set_backend(be);
    art.load(doc.string());
  }
  ~Loaded() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

// How many processes are live under `scope` (relative to the runtime's prefix).
std::size_t live_in(cvc::app &app, const std::string &scope) {
  std::size_t n = 0;
  for (const auto &p : app.exec_scheduler().list_processes())
    n += !cvc::state_exec::is_finished(p.status) &&
                 (p.scope == scope || p.scope.rfind(scope + ".", 0) == 0)
             ? 1
             : 0;
  return n;
}

bool contains(const std::string &s, const std::string &part) {
  return s.find(part) != std::string::npos;
}

bool posted(cvc::app &app, const std::string &part) {
  for (const cvc::notification_entry &e : cvc::notifications(app))
    if (contains(e.text, part))
      return true;
  return false;
}

// ---- the lists ------------------------------------------------------------------------------

TEST(AriadneSandbox, TheFormatListIsThePlansAndNoOther) {
  for (const char *ok : {"a.ari",     "a.aria",   "p.png",
                         "p.JPG",     "p.jpeg",   "m.glb",
                         "m.off",     "m.ply",    "m.STL",
                         "v.rawiv",   "v.mrc",    "c.contour",
                         "c.ser",     "c.cvcc",   "g.vgr",
                         "t.json",    "mol.pdb",  "mol.cif",
                         "mol.mmcif", "clip.mp4", "https://x.org/a/terrain.json#sha256=ab"})
    EXPECT_EQ(sandbox_format_refusal(ok), "") << ok;
  EXPECT_EQ(sandbox_format_refusal("m.ply", "mesh"), "");
  EXPECT_EQ(sandbox_format_refusal("m.stl", "mesh"), "");
  // A model that can name another file (an .obj its .mtl, a .gltf its buffers) is not on it.
  for (const char *off : {"m.obj", "m.gltf", "m.dae", "m.vtk", "m.fbx", "v.raw", "p.gif", "p.tiff",
                          "a.zip", "a.yaml", "s.svg", "clip.webm"}) {
    const std::string why = sandbox_format_refusal(off);
    EXPECT_TRUE(contains(why, off) && contains(why, "ARIADNE_SHELL.md 4.12")) << off << ": " << why;
  }
  EXPECT_EQ(sandbox_format_refusal("v.rawiv", "volume"), "");
  EXPECT_EQ(sandbox_format_refusal("t.json", "heightfield"), "");
  EXPECT_EQ(sandbox_format_refusal("mol.cif", "bytes"), "");
  EXPECT_TRUE(contains(sandbox_format_refusal("mol.mmcif", "volume"),
                       "is a PDBx/mmCIF molecule, which is not read as volume"));
  EXPECT_TRUE(contains(sandbox_format_refusal("v.rawiv", "city_bundle"), "not read as city_bundle"))
      << "a decoder that does not read it";
  EXPECT_EQ(sandbox_format_refusal("cvcpkg://cvc/phantom@1", "volume"), "") << "the registry's";
  EXPECT_NE(sandbox_format_refusal("https://x.org/avatar"), "") << "no format named";
  EXPECT_EQ(sandbox_format_refusal("https://x.org/avatar", "", true), "") << "a picture's: bytes";
  // The built-in bunny is a bare .bunny name; a URI that names one is not it.
  for (const char *b : {"stanford.bunny", "x.BUNNY", "meshes/x.bunny"})
    EXPECT_TRUE(sandbox_builtin_mesh(b)) << b;
  for (const char *b : {"https://x.org/stanford.bunny", "file:///tmp/x.bunny", "m.obj", "bunny"})
    EXPECT_FALSE(sandbox_builtin_mesh(b)) << b;
  // A picture or a video by its signature.
  EXPECT_EQ(sandbox_media_bytes_refusal(std::string("\x89PNG\r\n\x1a\nxxxx", 12)), "");
  EXPECT_EQ(sandbox_media_bytes_refusal(std::string("\xFF\xD8\xFF\xE0xxxx", 8)), "");
  EXPECT_EQ(sandbox_media_bytes_refusal(std::string("\0\0\0\x20"
                                                    "ftypisom",
                                                    12)),
            "");
  EXPECT_NE(sandbox_media_bytes_refusal("GIF89a......"), "");
  EXPECT_NE(sandbox_media_bytes_refusal("<html></html>"), "");
}

TEST(AriadneSandbox, TheSafeVerbsAreSortedAndNamed) {
  const std::span<const std::string_view> safe = sandbox_safe_verbs();
  EXPECT_TRUE(std::is_sorted(safe.begin(), safe.end()));
  EXPECT_TRUE(sandbox_safe_verb("notify"));
  EXPECT_TRUE(sandbox_safe_verb("http-get")) << "SH11 binds it to its own origin";
  EXPECT_TRUE(sandbox_safe_verb("app-request-view")) << "its own gate: request.main_view (4.14)";
  EXPECT_TRUE(sandbox_safe_verb("app-view")) << "the document's own; a mount's call raises";
  EXPECT_TRUE(sandbox_safe_verb("app-set-main-window"))
      << "its own gate: request.main_window and the user (ARIADNE_SHELL_SH18b.md)";
  EXPECT_TRUE(sandbox_safe_verb("app-put-back-main-window"))
      << "the document's own; a mount's call raises";
  EXPECT_TRUE(sandbox_safe_verb("app-open")) << "its shell answers it, under request.open (SH14)";
  EXPECT_TRUE(sandbox_safe_verb("app-info")) << "its shell answers it, under request.open (SH14)";
  for (const char *grant : {"clipboard-set", "open-url", "file-pick", "http-upload", "quit",
                            "data-load", "data-save", "oidc-sign-in", "e2ee-seal", "notify-list"})
    EXPECT_FALSE(sandbox_safe_verb(grant)) << grant;
  EXPECT_TRUE(sandbox_verb_allowed(as("local"), "quit"));
  EXPECT_FALSE(sandbox_verb_allowed(as("file:/x"), "quit"));
  EXPECT_TRUE(sandbox_verb_allowed(as("file:/x", {"quit"}), "quit"));
  // An async verb's -async form goes as its plain form does (ARIADNE_SPEC.md 11.7): safe when it
  // is, granted with it, refused without it.
  for (const char *async : {"http-get-async", "http-request-async", "fetch-async", "ws-open-async",
                            "app-open-async", "app-info-async"})
    EXPECT_TRUE(sandbox_safe_verb(async)) << async;
  EXPECT_FALSE(sandbox_safe_verb("file-pick-async"));
  EXPECT_FALSE(sandbox_safe_verb("-async"));
  EXPECT_FALSE(sandbox_verb_allowed(as("file:/x"), "file-pick-async"));
  EXPECT_TRUE(sandbox_verb_allowed(as("file:/x", {"file-pick"}), "file-pick-async"));
}

// In a sandboxed program the network verbs' -async forms are there as their plain forms are:
// bound as they are, so has? says so, not the stub that raises a PermissionError.
TEST(AriadneSandbox, TheNetworkVerbsAsyncFormsGoAsTheirPlainForms) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  cvc::app app;
  NetHostConfig net;
  net.enabled = true;
  net.allow = {"http://api.test"};
  ASSERT_EQ(enable_net(app, net), "");
  {
    Loaded doc(app, "shell", "async_net");
    const std::string box = "shell.includes.box";
    ASSERT_EQ(set_scope_principal(app, box, as("file:/tmp/apps")), "");
    ASSERT_EQ(run_in(doc.art, box,
                     "(begin (state-set \"plain\" (has? \"http-get\"))"
                     " (state-set \"async\" (has? \"http-get-async\"))"
                     " (state-set \"fetch\" (has? \"fetch-async\"))"
                     " (state-set \"pick\" (has? \"file-pick-async\")))"),
              "");
    EXPECT_EQ(val(app, box + ".plain"), "true");
    EXPECT_EQ(val(app, box + ".async"), "true");
    EXPECT_EQ(val(app, box + ".fetch"), "true");
    EXPECT_EQ(val(app, box + ".pick"), "false") << "file-pick needs a grant, in either form";
  }
  disable_net(app);
}

TEST(AriadneSandbox, ADocumentReadsItsOwnFilesAndNothingElse) {
  const TempPath dir("ariadne_sandbox_files");
  write_file(dir, "app/main.ari", "x");
  write_file(dir, "app/data/m.glb", "x");
  write_file(dir, "secret.ari", "x");
  const std::string app = fs::weakly_canonical(dir / "app").generic_string();
  const ScopePrincipal file = as("file:" + app);
  EXPECT_EQ(sandbox_uri_refusal(file, "main.ari", app), "");
  EXPECT_EQ(sandbox_uri_refusal(file, "data/m.glb", app), "");
  EXPECT_EQ(sandbox_uri_refusal(file, (dir / "app" / "data" / "m.glb").string(), ""), "");
  EXPECT_EQ(sandbox_uri_refusal(file, "cvc://components/processes.ari", app), "");
  EXPECT_EQ(sandbox_uri_refusal(file, "cvcpkg://cvc/phantom", app), "");
  for (const std::string &off :
       {std::string("../secret.ari"), (dir / "secret.ari").string(), std::string("data/../../x"),
        "file:///" + (dir / "app" / "main.ari").generic_string(), std::string("state://ui.shell"),
        std::string("https://apps.example.org/x.ari"), std::string("relay://room")}) {
    const std::string why = sandbox_uri_refusal(file, off, app);
    EXPECT_TRUE(contains(why, file.principal) || contains(why, "file:"))
        << off << ": " << why << " (names the principal)";
    EXPECT_FALSE(why.empty()) << off;
  }
  // A remote document: its own origin and what it was granted; no local file until its fetched
  // set is its files_root (SH13).
  ScopePrincipal remote = as("remote:https://apps.example.org");
  EXPECT_EQ(sandbox_uri_refusal(remote, "https://apps.example.org/orrery/x.json", ""), "");
  EXPECT_NE(sandbox_uri_refusal(remote, "https://tx.wtf/posts", ""), "");
  remote.net_origins = {"https://tx.wtf"};
  EXPECT_EQ(sandbox_uri_refusal(remote, "https://tx.wtf/posts", ""), "");
  EXPECT_TRUE(contains(sandbox_uri_refusal(remote, "main.ari", app), "it has none"));
  remote.files_root = app;
  EXPECT_EQ(sandbox_uri_refusal(remote, "main.ari", app), "");
  EXPECT_NE(sandbox_uri_refusal(remote, "../secret.ari", app), "");
  // A local principal reads anything.
  EXPECT_EQ(sandbox_uri_refusal(as("local"), (dir / "secret.ari").string(), ""), "");
  fs::remove_all(dir);
}

// ---- host verbs, processes and channels -----------------------------------------------------

TEST(AriadneSandbox, HostVerbsAreRefusedByNameUnlessGranted) {
  cvc::app app;
  Loaded doc(app, "shell", "verbs");
  AppRuntime &art = doc.art;
  const std::string box = "shell.includes.box";
  ASSERT_EQ(set_scope_principal(app, box, as("file:/tmp/apps")), "");
  // Each host verb a sandboxed document may not call raises, naming it and its principal.
  for (const char *call :
       {"(data-load \"d\" \"x.json\")", "(file-pick)", "(notify-list)", "(notify-read-all)",
        "(data-save \"x\" \"y\")", "(save-url \"https://x.org/a.png\")", "(fullscreen)"}) {
    const std::string how = run_in(art, box, call);
    const std::string verb = std::string(call).substr(1, std::string(call).find_first_of(" )") - 1);
    EXPECT_TRUE(
        contains(how, "PermissionError: " + verb + ": a sandboxed document (file:/tmp/apps)"))
        << call << " -> " << how;
  }
  // has? says so; the DSL's own and the safe ones are there.
  ASSERT_EQ(run_in(art, box,
                   "(begin (state-set \"quit\" (has? \"data-load\")) (state-set \"notify\" (has? "
                   "\"notify\")) (state-set \"id\" (notify \"from the box\"))"
                   " (state-set \"json\" (json-encode (list 1 2)))"
                   " (state-set \"len\" (string.length \"four\")))"),
            "");
  EXPECT_EQ(val(app, box + ".quit"), "false");
  EXPECT_EQ(val(app, box + ".notify"), "true");
  EXPECT_NE(val(app, box + ".id"), "");
  EXPECT_EQ(val(app, box + ".json"), "[1,2]");
  EXPECT_EQ(val(app, box + ".len"), "4");
  EXPECT_TRUE(posted(app, "from the box"));
  // Granted by name, it may.
  ASSERT_EQ(set_scope_principal(app, box, as("file:/tmp/apps", {"notify-list"})), "");
  ASSERT_EQ(run_in(art, box, "(state-set \"seen\" (length (notify-list)))"), "");
  EXPECT_NE(val(app, box + ".seen"), "");
  // The shell's own programs keep every verb.
  ASSERT_EQ(run_in(art, "shell", "(state-set \"quit\" (has? \"data-load\"))"), "");
  EXPECT_EQ(val(app, "shell.quit"), "true");
}

TEST(AriadneSandbox, ItSeesAndStopsOnlyItsOwnProcesses) {
  cvc::app app;
  Loaded doc(app, "shell", "processes");
  AppRuntime &art = doc.art;
  const std::string box = "shell.includes.box";
  ASSERT_EQ(set_scope_principal(app, box, as("remote:https://apps.example.org")), "");
  // The shell's long-running program, and the box's own.
  LaneProcess shell;
  shell.program = "(begin (state-set \"pid\" (self-pid)) (while t (sleep 0.01)))";
  shell.name = "shell-loop";
  shell.scope = "shell";
  art.runtime().start_process(std::move(shell));
  LaneProcess own;
  own.program = "(begin (state-set \"pid\" (self-pid)) (while t (sleep 0.01)))";
  own.name = "box-loop";
  own.scope = box;
  art.runtime().start_process(std::move(own));
  for (int i = 0; i < 50 && (val(app, "shell.pid").empty() || val(app, box + ".pid").empty()); ++i)
    art.drain();
  const std::string theirs = val(app, "shell.pid"), mine = val(app, box + ".pid");
  ASSERT_FALSE(theirs.empty());
  ASSERT_FALSE(mine.empty());
  ASSERT_EQ(
      run_in(
          art, box,
          "(begin (set pids (collections.map (ps) (lambda (r) (get-attr r \"pid\"))))"
          " (state-set \"lists_theirs\" (if (> (length (collections.filter pids (lambda (p) (= p " +
              theirs +
              ")))) 0) \"yes\" \"no\"))"
              " (state-set \"lists_mine\" (if (> (length (collections.filter pids (lambda (p) (= "
              "p " +
              mine +
              ")))) 0) \"yes\" \"no\"))"
              " (state-set \"inspect\" (is-null (inspect " +
              theirs + "))))"),
      "");
  EXPECT_EQ(val(app, box + ".lists_theirs"), "no");
  EXPECT_EQ(val(app, box + ".lists_mine"), "yes");
  EXPECT_EQ(val(app, box + ".inspect"), "true");
  for (const char *verb : {"kill", "pause", "resume", "snapshot"}) {
    const std::string how = run_in(art, box, "(" + std::string(verb) + " " + theirs + ")");
    EXPECT_TRUE(contains(how, "PermissionError: " + std::string(verb) + ": process " + theirs +
                                  " is not this sandboxed document's"))
        << how;
  }
  EXPECT_EQ(run_in(art, box, "(kill " + mine + ")"), "") << "its own it may";
  // At most kSandboxMaxProcesses at once. Each spawn builds the child's sandboxed environment, and
  // a Debug build's 64 of them run past the action lane's 0.1 s (ariadne.limits.action_max_time)
  // before the cap: the loop is given time enough to reach it, so what it checks is the cap.
  cvc::state::instance(app)("ariadne.limits.action_max_time").value(30.0);
  const std::string many =
      run_in(art, box,
             "(begin (set i 0) (while (< i 100) (spawn \"(while t (await #f))\")"
             " (set i (+ i 1))))");
  EXPECT_TRUE(contains(many, "PermissionError: spawn: a sandboxed document")) << many;
  EXPECT_LE(live_in(app, "includes.box"), kSandboxMaxProcesses);
  EXPECT_TRUE(contains(many, std::to_string(kSandboxMaxProcesses) + " processes")) << many;
  // A restore starts a process too: at the cap, one is refused.
  const std::string restored = run_in(
      art, box,
      "(restore (snapshot (get-attr (nth (collections.filter (ps) (lambda (r) (not (= (get-attr r "
      "\"pid\") (self-pid))))) 0) \"pid\")))");
  EXPECT_TRUE(contains(restored, "PermissionError: restore: a sandboxed document")) << restored;
  EXPECT_LE(live_in(app, "includes.box"), kSandboxMaxProcesses);
}

// A sandboxed document moves its own processes (snapshot and restore are sandbox-safe): the moved
// child ends as it would have. An action's child has the action's caps (5000 steps by default), a
// restored one too: the child sums 1..40, well within them.
TEST(AriadneSandbox, ItMovesItsOwnProcesses) {
  cvc::app app;
  Loaded doc(app, "shell", "processes");
  AppRuntime &art = doc.art;
  const std::string box = "shell.includes.box";
  ASSERT_EQ(set_scope_principal(app, box, as("remote:https://apps.example.org")), "");
  ASSERT_EQ(run_in(art, box,
                   "(begin (state-set \"has\" (and (has? \"snapshot\") (has? \"restore\")))"
                   " (set c (spawn \"(begin (set n 0) (set i 0) (while (< i 40) (begin (set i "
                   "(+ i 1)) (set n (+ n i)))) (state-set \\\"sum\\\" n))\"))"
                   " (sleep 0)"
                   " (state-set \"moved\" (restore (snapshot c #t))))"),
            "");
  EXPECT_EQ(val(app, box + ".has"), "true");
  EXPECT_FALSE(val(app, box + ".moved").empty());
  for (int i = 0; i < 200 && val(app, box + ".sum").empty(); ++i)
    art.drain();
  if (val(app, box + ".sum").empty())
    run_in(art, box,
           "(state-set \"info\" (str (inspect " + val(app, box + ".moved") + ")))"); // why not
  EXPECT_EQ(val(app, box + ".sum"), "820") << val(app, box + ".info");
}

TEST(AriadneSandbox, ItsChannelsAreItsOwn) {
  cvc::app app;
  AppRuntime art(app, "shell");
  int calls = 0;
  art.register_async_verb("slow-echo", [&calls] {
    ++calls;
    return std::string("echoed");
  });
  const std::string box = "shell.includes.box";
  ASSERT_EQ(set_scope_principal(app, box, as("file:/tmp/apps", {"slow-echo", "slow-echo-async"})),
            "");
  // The runtime's '#' channels, another's channel future, and a '/'-global are refused, named.
  struct Case {
    std::string program, verb, channel;
  };
  for (const Case &c : std::vector<Case>{
           {"(msg-recv \"oidc#txwtf\")", "msg-recv", "oidc#txwtf"},
           {"(msg-send \"ari#1:shell#key\" \"k\")", "msg-send", "ari#1:shell#key"},
           {"(msg-pending \"ari#1:shell#signal\")", "msg-pending", "ari#1:shell#signal"},
           {"(msg-send \"/everyone\" \"x\")", "msg-send", "/everyone"},
           {"(await (dict \"__future__\" \"ari#1:shell#key\"))", "await", "ari#1:shell#key"},
           {"(msg-recv (dict \"__future__\" \"shell.channels.secret\"))", "msg-recv",
            "shell.channels.secret"},
           {"(await-all (list (dict \"__future__\" \"oidc#svc\")))", "await-all", "oidc#svc"}}) {
    const std::string how = run_in(art, box, c.program);
    EXPECT_TRUE(contains(how, "PermissionError: " + c.verb + ": the channel '" + c.channel + "'"))
        << c.program << " -> " << how;
    EXPECT_TRUE(contains(how, "file:/tmp/apps")) << how;
  }
  // Its own channels, and its own async calls' replies, it may use.
  ASSERT_EQ(run_in(art, box,
                   "(begin (msg-send \"mine\" \"hello\") (state-set \"pending\" (msg-pending "
                   "\"mine\")) (set f (slow-echo-async)) (state-set \"reply\" (await f))"
                   " (state-set \"channel\" (get-attr f \"__future__\")))"),
            "");
  EXPECT_EQ(val(app, box + ".pending"), "1");
  EXPECT_EQ(val(app, box + ".reply"), "echoed");
  EXPECT_EQ(calls, 1);
  // A reply channel ends in a random part of its own (async_host.cpp), so a program that sees its
  // own cannot name the next one on the same host.
  const std::string channel = val(app, box + ".channel");
  ASSERT_GT(channel.size(), 17u) << channel;
  const std::string nonce = channel.substr(channel.size() - 16);
  EXPECT_EQ(channel[channel.size() - 17], '-') << channel;
  EXPECT_TRUE(std::all_of(nonce.begin(), nonce.end(), [](char ch) { return std::isxdigit(ch); }))
      << channel;
  ASSERT_EQ(run_in(art, box, "(state-set \"second\" (get-attr (slow-echo-async) \"__future__\"))"),
            "");
  EXPECT_NE(val(app, box + ".second").substr(val(app, box + ".second").size() - 16), nonce);
  // The shell's own programs are not sandboxed.
  EXPECT_EQ(run_in(art, "shell", "(msg-pending \"oidc#txwtf\")"), "");
}

// IO-2: spawn-opts names a child's stdio channels, and they are checked as the sandbox checks its
// msg verbs (the critic's blocking issue: a '/x' stdin would bind the child to the app-global key
// "x", and its (read-line) would then pass on the raw name). spawn-opts counts toward the cap as
// spawn does, and spawn-isolated-opts is refused as spawn-isolated is.
TEST(AriadneSandbox, SpawnOptsKeepsItsChannelsAndItsCap) {
  cvc::app app;
  AppRuntime art(app, "shell");
  const std::string box = "shell.includes.box";
  ASSERT_EQ(set_scope_principal(app, box, as("file:/tmp/apps")), "");
  for (const char *program :
       {"(spawn-opts (dict \"stdio\" (dict \"stdin\" \"/x\")) \"(read-line)\")",
        "(spawn-opts (dict \"stdio\" (dict \"stdout\" \"/x\")) \"(print 1)\")"}) {
    const std::string how = run_in(art, box, program);
    EXPECT_TRUE(contains(how, "PermissionError: spawn-opts: the channel '/x'")) << how;
    EXPECT_TRUE(contains(how, "file:/tmp/apps")) << how;
  }
  const std::string iso = run_in(art, box, "(spawn-isolated-opts (dict) \"1\")");
  EXPECT_TRUE(contains(iso, "PermissionError: spawn-isolated-opts: not allowed in a sandbox"))
      << iso;
  // ... and has? does not see it, as it does not see spawn-isolated.
  ASSERT_EQ(run_in(art, box,
                   "(state-set \"has\" (json-encode (list (has? \"spawn-isolated-opts\")"
                   " (has? \"spawn-isolated\") (has? \"spawn-opts\"))))"),
            "");
  EXPECT_EQ(val(app, box + ".has"), "[false,false,true]");
  // Its own channel it may name.
  ASSERT_EQ(run_in(art, box,
                   "(begin (spawn-opts (dict \"stdio\" (dict \"stdout\" \"mine\")) \"(print 5)\")"
                   " (state-set \"got\" (get-attr (msg-recv \"mine\") \"payload\")))"),
            "");
  EXPECT_EQ(val(app, box + ".got"), "5\n");
  cvc::state::instance(app)("ariadne.limits.action_max_time").value(30.0);
  const std::string many =
      run_in(art, box,
             "(begin (set i 0) (while (< i 100) (spawn-opts (dict) \"(while t (await #f))\")"
             " (set i (+ i 1))))");
  EXPECT_TRUE(contains(many, "PermissionError: spawn-opts: a sandboxed document")) << many;
  EXPECT_LE(live_in(app, "includes.box"), kSandboxMaxProcesses);
}

// IO-2 (review): a sandboxed document may not close a channel granted to it read-only (IO-1), and
// neither may a child it gives that grant to as stdin: spawn-opts keeps the grant read-only there.
TEST(AriadneSandbox, SpawnOptsReadOnlyGrantAsStdinCannotBeClosed) {
  cvc::app app;
  AppRuntime art(app, "shell");
  const std::string box = "shell.includes.box";
  ASSERT_EQ(set_scope_principal(app, box, as("file:/tmp/apps")), "");
  const std::string key = "shell.channels.feed";
  cvc::state &grant = cvc::state::instance(app)(box + ".channels.feed");
  grant.linkTo(key, cvc::state::link_mode::transparent);
  grant.setLinkWritable(false);
  const std::string own = run_in(art, box, "(msg-close \"feed\" \"gone\" \"x\")");
  EXPECT_TRUE(contains(own, "PermissionError: msg-close")) << own;
  ASSERT_EQ(run_in(art, box,
                   "(spawn-opts (dict \"stdio\" (dict \"stdin\" \"feed\")) \"(state-set \\\"how\\\""
                   " (try (begin (msg-close \\\"stdin\\\" \\\"gone\\\" \\\"x\\\") \\\"closed\\\")"
                   " (catch (PermissionError e) \\\"refused\\\")))\")"),
            "");
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (val(app, box + ".how").empty() && std::chrono::steady_clock::now() < until) {
    art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  EXPECT_EQ(val(app, box + ".how"), "refused");
  EXPECT_EQ(app.exec_scheduler().channel_closed(key), nullptr) << key << " is still open";
}

// No singletons: each app's principals and grants are its own.
TEST(AriadneSandbox, EachAppHasItsOwnSandbox) {
  cvc::app a, b;
  Loaded da(a, "shell", "app_a"), db(b, "shell", "app_b");
  AppRuntime &ra = da.art, &rb = db.art;
  const std::string box = "shell.includes.box";
  ASSERT_EQ(set_scope_principal(a, box, as("file:/tmp/a", {"notify-list"})), "");
  ASSERT_EQ(set_scope_principal(b, box, as("file:/tmp/b")), "");
  EXPECT_EQ(run_in(ra, box, "(notify-list)"), "");
  EXPECT_TRUE(contains(run_in(rb, box, "(notify-list)"), "PermissionError: notify-list"));
  EXPECT_EQ(run_in(ra, "shell.includes.other", "(state-set \"q\" (has? \"data-load\"))"), "");
  EXPECT_EQ(val(a, "shell.includes.other.q"), "true") << "an unrecorded scope is local";
}

// ARIADNE_SHELL_SH17.md 4.3 (SH17c): the program host builds a program's context and its sandbox
// with no Runtime, loader, widgets or backend, as ari-sandbox runs one: an app, a scheduler, the
// principals and what its owner binds.
TEST(AriadneSandbox, AProgramHostConfinesAProgramWithoutARuntime) {
  namespace se = cvc::state_exec;
  cvc::app app;
  ASSERT_EQ(set_scope_principal(app, "doc.includes.box", as("file:/tmp/apps", {"granted-verb"})),
            "");
  se::channel_policy channels;
  se::document_scope document;
  int bound = 0;
  ProgramHost::Hooks hooks;
  hooks.fill = [&bound](ProgramContext &pc, se::exec_group *) {
    ++bound;
    for (const char *verb : {"host-verb", "granted-verb", "notify"})
      se::builtins::register_fn(pc.env, verb, [verb](se::call_args) -> se::value_t {
        return se::value_t(std::string(verb) + " ran");
      });
  };
  hooks.has = [](const ProgramContext &, se::exec_group *) {
    return ProgramHost::HasFn([](const std::string &) { return true; });
  };
  ProgramHost host(app, "doc", "owner#1", &channels, &document, std::move(hooks));
  se::async_scheduler &sched = app.exec_scheduler();
  const auto context = [&](const std::string &scope) {
    return host.make_context(scope, sched, app.exec_async_host(), std::nullopt,
                             std::make_shared<const NotifyScope>(), nullptr, nullptr, nullptr);
  };
  // Runs `program` in `env` at `scope` to its end: "" or how it failed.
  const auto run_env = [&](const se::environment_ptr &env, const std::string &scope,
                           const std::string &program) {
    se::execute_options opts;
    opts.env = env;
    opts.owner = host.owner();
    opts.owner_root = host.root();
    opts.root_path = scope;
    const int pid = sched.execute(program, opts);
    sched.sync_run(100000, 5.0);
    const std::optional<se::process_info> info = sched.get_process_info(pid);
    std::string how;
    if (info && info->status == se::process_status::failed)
      how = se::exception_summary(sched.get_exit_exception(pid).value_or(se::value_t()));
    else if (!info || info->status != se::process_status::terminated)
      how = "did not end: " + sched.get_exit_error(pid).value_or("?");
    sched.reap(pid);
    return how;
  };
  const auto run = [&](const std::string &scope, const std::string &program) {
    return run_env(context(scope)->env, scope, program);
  };
  const std::string box = "doc.includes.box";
  EXPECT_TRUE(contains(run(box, "(host-verb)"),
                       "PermissionError: host-verb: a sandboxed document (file:/tmp/apps)"));
  EXPECT_EQ(run(box, "(begin (state-set \"granted\" (granted-verb)) (state-set \"notify\" (notify))"
                     " (state-set \"has\" (has? \"host-verb\")) (state-set \"has_granted\""
                     " (has? \"granted-verb\")))"),
            "");
  EXPECT_EQ(val(app, box + ".granted"), "granted-verb ran");
  EXPECT_EQ(val(app, box + ".notify"), "notify ran") << "on the safe list";
  EXPECT_EQ(val(app, box + ".has"), "false");
  EXPECT_EQ(val(app, box + ".has_granted"), "true");
  EXPECT_TRUE(contains(run(box, "(spawn-isolated \"1\")"),
                       "PermissionError: spawn-isolated: not allowed in a sandbox"));
  EXPECT_TRUE(contains(run(box, "(msg-send \"/everyone\" \"x\")"),
                       "PermissionError: msg-send: the channel '/everyone'"));
  // A spawned child gets the same sandbox, in a context of its own (the host's spawn_child).
  std::vector<int> children;
  {
    const std::shared_ptr<ProgramContext> pc = context(box);
    const se::spawn_setup child = host.spawn_child(pc->ictx, pc->notify, pc->held, pc->no_programs,
                                                   pc->proc_grant, nullptr, &children);
    EXPECT_TRUE(contains(run_env(child.env, box, "(host-verb)"), "PermissionError: host-verb"));
  }
  // A local scope keeps what its host binds.
  EXPECT_EQ(run("doc", "(state-set \"local\" (host-verb))"), "");
  EXPECT_EQ(val(app, "doc.local"), "host-verb ran");
  EXPECT_GE(bound, 7) << "each context, the child's included, is filled by the host";
}

// at-paths validation finding 2: SH12's refusal keeps the state-path arguments of the verb it
// replaces (path_native), as any wrapper of a native does, so @a.b written there is the path and
// no node is read, in process and in an application's own process (whose calls are marked with
// the shell's verbs' marks). Before, the refusal took values.
TEST(AriadneSandbox, ARefusalKeepsItsVerbsStatePathArguments) {
  namespace se = cvc::state_exec;
  cvc::app app;
  const std::string box = "doc.includes.box";
  ASSERT_EQ(set_scope_principal(app, box, as("file:/tmp/apps")), "");
  se::channel_policy channels;
  se::document_scope document;
  ProgramHost::Hooks hooks;
  hooks.fill = [](ProgramContext &pc, se::exec_group *) {
    const auto ran = [](se::call_args) -> se::value_t { return se::value_t(std::string("ran")); };
    se::builtins::register_fn(pc.env, "marked-verb", se::with_path_args(ran, 1));
    se::builtins::register_fn(pc.env, "last-verb", se::with_path_args(ran, se::kLastPathArg));
    se::builtins::register_fn(pc.env, "plain-verb", ran);
  };
  ProgramHost host(app, "doc", "owner#1", &channels, &document, std::move(hooks));
  se::async_scheduler &sched = app.exec_scheduler();
  const std::shared_ptr<ProgramContext> pc =
      host.make_context(box, sched, app.exec_async_host(), std::nullopt,
                        std::make_shared<const NotifyScope>(), nullptr, nullptr, nullptr);
  const auto marks = [&](const char *name) {
    const se::value_t *v = pc->env->lookup(name);
    const se::native_fn *fn = v ? std::get_if<se::native_fn>(&v->v) : nullptr;
    return fn ? se::path_args_of(*fn) : 0xdeadu;
  };
  EXPECT_EQ(marks("marked-verb"), 1u);
  EXPECT_EQ(marks("last-verb"), se::kLastPathArg);
  EXPECT_EQ(marks("plain-verb"), 0u);
  // ... and each is the refusal, @a.b there for a node that does not exist.
  for (const std::string program :
       {"(marked-verb @nowhere.x)", "(last-verb 1 @nowhere.x)", "(plain-verb @nowhere.x)"}) {
    se::execute_options opts;
    opts.env = pc->env;
    opts.owner = host.owner();
    opts.owner_root = host.root();
    opts.root_path = box;
    const int pid = sched.execute(program, opts);
    sched.sync_run(100000, 5.0);
    const std::optional<se::process_info> info = sched.get_process_info(pid);
    ASSERT_TRUE(info && info->status == se::process_status::failed) << program;
    EXPECT_TRUE(
        contains(se::exception_summary(sched.get_exit_exception(pid).value_or(se::value_t())),
                 "PermissionError: "))
        << program;
    sched.reap(pid);
  }
}

// ---- mounts: documents, imports, python:, datasets, scenes, requires: -----------------------

const char *const kShellDoc = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
)";

struct MountFixture : ::testing::Test {
  fs::path dir;
  cvc::app app;
  std::unique_ptr<AppRuntime> art;
  NullBackend be;
  const char *shell_doc = kShellDoc; // the shell's document: a derived fixture's, set before SetUp
  void SetUp() override {
    dir = cvc_test::own_temp_path(
        "ariadne_sandbox_" +
        std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    fs::remove_all(dir);
    const fs::path shell = write_file(dir, "shell.ari", shell_doc);
    art = std::make_unique<AppRuntime>(app, "ui.shell");
    art->set_backend(be);
    art->load(shell.string());
  }
  void TearDown() override {
    // A dataset one of its documents loads may still be loading, its worker reading the file:
    // it lands before the files go, as Windows refuses to remove a file being read.
    const std::shared_ptr<DataStore> store = DataStore::of(app);
    for (int i = 0; i < 5000 && store->loading(); ++i)
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    EXPECT_FALSE(store->loading()) << "a dataset still loading after 10 s";
    art.reset();
    fs::remove_all(dir);
  }
  Runtime &rt() { return art->runtime(); }
  // Open `name`, a document in the test's directory (not a catalog's: sandboxed, file:<dir>), as
  // entry `as`; its status once the shell has looked at it.
  std::string open(const std::string &as, const fs::path &doc) {
    cvc::state &tree = cvc::state::instance(app);
    tree("ui.shell.apps." + as + ".uri").value(doc.generic_string());
    pump_until(rt(), [&] { return !val(app, "ui.shell.apps." + as + ".status").empty(); });
    return val(app, "ui.shell.apps." + as + ".status");
  }
  std::string error(const std::string &as) { return val(app, "ui.shell.apps." + as + ".error"); }
  // Run `program` in mount `as`, as a host's program, to its end: "" or how it failed.
  std::string run(const std::string &as, const std::string &program) {
    bool ended = false;
    std::string how = "unset";
    if (!rt().run_program_in_mount(as, program, [&](const std::string &h) {
          ended = true;
          how = h;
        }))
      return "not running";
    pump_until(rt(), [&] { return ended; }, 20000);
    return ended ? how : "timed out";
  }
};

TEST_F(MountFixture, APythonBlockRefusesASandboxedMount) {
  const fs::path py = write_file(dir, "apps/py.ari", R"(meta: { name: Py, min_libcvc: "0.0.0" }
python: |
  print("native")
root:
  - text: hi
)");
  EXPECT_EQ(open("py", py), "refused");
  EXPECT_TRUE(contains(error("py"), "python: block runs native code")) << error("py");
  EXPECT_TRUE(contains(error("py"), "file:")) << error("py");
  EXPECT_TRUE(posted(app, "Not opened: " + py.generic_string())) << "the refusal is posted";
}

TEST_F(MountFixture, FilesOutsideItsDirectoryAreRefused) {
  write_file(dir, "secret.ari", R"(meta: { name: Secret, min_libcvc: "0.0.0" }
root:
  - text: secret
)");
  const fs::path up = write_file(dir, "apps/up.ari", R"(meta: { name: Up, min_libcvc: "0.0.0" }
root:
  - load: ../secret.ari
)");
  EXPECT_EQ(open("up", up), "open") << "a static load: that fails is an empty group";
  bool named = false;
  for (const Runtime::MountState &m : rt().mounts())
    for (const std::string &w : m.warnings)
      named = named || contains(w, "outside its own directory");
  EXPECT_TRUE(named) << "the load: is refused, named";
  const fs::path imp = write_file(dir, "apps/imp.ari", R"(meta: { name: Imp, min_libcvc: "0.0.0" }
import: [state://ui.shell.units, ../secret.ari]
root:
  - text: hi
)");
  EXPECT_EQ(open("imp", imp), "open");
  EXPECT_TRUE(posted(app, "a state:// URI is not one it may read"));
  // A document inside its directory loads.
  write_file(dir, "apps/lib/part.ari", R"(meta: { name: Part, min_libcvc: "0.0.0" }
root:
  - text: part
)");
  const fs::path in = write_file(dir, "apps/in.ari", R"(meta: { name: In, min_libcvc: "0.0.0" }
root:
  - load: lib/part.ari
)");
  EXPECT_EQ(open("in", in), "open") << error("in");
}

TEST_F(MountFixture, DatasetsOffTheListAreRefused) {
  write_file(dir, "apps/m.vtk", "# vtk DataFile Version 3.0\n");
  const fs::path vtk = write_file(dir, "apps/vtk.ari", R"(meta: { name: Vtk, min_libcvc: "0.0.0" }
data:
  m: m.vtk
root:
  - text: hi
)");
  EXPECT_EQ(open("vtk", vtk), "refused");
  EXPECT_TRUE(contains(error("vtk"), "data.m: 'm.vtk' is a .vtk file")) << error("vtk");
  register_data_generator(app, "sh12_test",
                          [](DataDecode &) { return std::vector<cvc::archive::file>{}; });
  const fs::path gen = write_file(dir, "apps/gen.ari", R"(meta: { name: Gen, min_libcvc: "0.0.0" }
data:
  city: { generate: sh12_test, params: { seed: 1 } }
root:
  - text: hi
)");
  EXPECT_EQ(open("gen", gen), "refused");
  EXPECT_TRUE(contains(error("gen"), "made by a generator")) << error("gen");
  write_file(dir, "secret.json", "{}");
  const fs::path out = write_file(dir, "apps/out.ari", R"(meta: { name: Out, min_libcvc: "0.0.0" }
data:
  s: ../secret.json
root:
  - text: hi
)");
  EXPECT_EQ(open("out", out), "refused");
  EXPECT_TRUE(contains(error("out"), "outside its own directory")) << error("out");
  write_file(dir, "apps/t.json", "{\"a\": 1}");
  const fs::path ok = write_file(dir, "apps/ok.ari", R"(meta: { name: Ok, min_libcvc: "0.0.0" }
data:
  t: t.json
root:
  - text: hi
)");
  EXPECT_EQ(open("ok", ok), "open") << error("ok");
  EXPECT_TRUE(DataStore::of(app)->wait("ui.shell.includes.ok.data.t", 10))
      << "the one on the list loads: "
      << val(app, "ui.shell.includes.ok.data.t.status") + " " +
             val(app, "ui.shell.includes.ok.data.t.error");
}

// ARIADNE_SHELL.md 4.6 a dataset whose uri: is its command line's argument is checked as one its
// data: block names: the argv (relative to the slot's document) cannot take a sandboxed document
// outside its own directory, and one inside it, or its args: default, loads.
TEST_F(MountFixture, AnArgDatasetIsCheckedAsItsDataBlocksAre) {
  write_file(dir, "secret.json", "{}");
  write_file(dir, "apps/t.json", "{\"a\": 1}");
  const fs::path doc = write_file(dir, "apps/arg.ari", R"(meta: { name: Arg, min_libcvc: "0.0.0" }
args:
  model: { type: string, default: t.json }
data:
  m: { uri: { arg: model }, as: json }
root:
  - text: hi
)");
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps.out.argv").value("--model secret.json");
  EXPECT_EQ(open("out", doc), "refused");
  EXPECT_TRUE(contains(error("out"), "data.m: 'secret.json' is outside its own directory"))
      << error("out");
  tree("ui.shell.apps.in.argv").value("--model apps/t.json");
  EXPECT_EQ(open("in", doc), "open") << error("in");
  EXPECT_TRUE(DataStore::of(app)->wait("ui.shell.includes.in.data.m", 10))
      << val(app, "ui.shell.includes.in.data.m.status") + " " +
             val(app, "ui.shell.includes.in.data.m.error");
  EXPECT_EQ(open("dflt", doc), "open") << error("dflt");
  EXPECT_TRUE(DataStore::of(app)->wait("ui.shell.includes.dflt.data.m", 10))
      << val(app, "ui.shell.includes.dflt.data.m.status") + " " +
             val(app, "ui.shell.includes.dflt.data.m.error");
}

// A mount granted (data-load) loads what its data: block may: a URI outside its directory or a
// format off the list is refused at the call, and what it fetches is checked as a stranger's (an
// archive named as a model is not unpacked). An empty URI, which closes a dataset, is not refused.
TEST_F(MountFixture, AGrantedDataLoadLoadsOnlyWhatItsDataBlockMay) {
  write_file(dir, "secret.json", "{}");
  write_file(dir, "apps/m.vtk", "# vtk DataFile Version 3.0\n");
  write_file(dir, "apps/m.glb",
             cvc::archive::pack_zip({{"x.obj", "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n"}}));
  write_file(dir, "apps/t.json", "{\"a\": 1}");
  const fs::path doc = write_file(dir, "apps/dl.ari", R"(meta: { name: Dl, min_libcvc: "0.0.0" }
init: |
  (defun try-load (n uri)
    (state-set n (try (begin (data-load n uri) "called") (catch (e) (get-attr e "message")))))
  (try-load "out" "../secret.json")
  (try-load "vtk" "m.vtk")
  (try-load "zip" "m.glb")
  (try-load "none" "")
  (try-load "t" "t.json")
root:
  - text: hi
)");
  cvc::state::instance(app)("ui.shell.apps.dl.verbs").value("data-load");
  ASSERT_EQ(open("dl", doc), "open") << error("dl");
  const std::string at = "ui.shell.includes.dl.";
  ASSERT_TRUE(pump_until(rt(), [&] { return !val(app, at + "t").empty(); })) << "its init ran";
  EXPECT_TRUE(contains(val(app, at + "out"), "data-load: ")) << val(app, at + "out");
  EXPECT_TRUE(contains(val(app, at + "out"), "outside its own directory")) << val(app, at + "out");
  EXPECT_TRUE(DataStore::of(app)->resolve(at + "data.out").empty()) << "nothing was bound";
  EXPECT_TRUE(contains(val(app, at + "vtk"), "'m.vtk' is a .vtk file")) << val(app, at + "vtk");
  EXPECT_TRUE(DataStore::of(app)->resolve(at + "data.vtk").empty());
  ASSERT_EQ(val(app, at + "zip"), "called");
  ASSERT_TRUE(pump_until(rt(), [&] {
    const std::string s = data_status(app, at + "data.zip");
    return s == "ready" || s == "error";
  }));
  EXPECT_EQ(data_status(app, at + "data.zip"), "error") << "an OBJ inside a .glb is not read";
  const std::string why = val(app, DataStore::of(app)->resolve(at + "data.zip") + ".error");
  EXPECT_TRUE(contains(why, "m.glb") && contains(why, "ARIADNE_SHELL.md 4.12")) << why;
  EXPECT_EQ(val(app, at + "none"), "called");
  ASSERT_EQ(val(app, at + "t"), "called");
  EXPECT_TRUE(DataStore::of(app)->wait(at + "data.t", 10))
      << "the one on the list loads: "
      << val(app, at + "data.t.status") + " " + val(app, at + "data.t.error");
}

// A mounts: entry's data: is bound once, as it opens, before its init:. What that init: does to a
// dataset stays: the frames that draw the entry afterwards do not bind its data: block again.
TEST_F(MountFixture, AnEntrysDataIsBoundOnceAsItOpens) {
  write_file(dir, "apps/a.json", "{\"from\": \"data\"}");
  write_file(dir, "apps/b.json", "{\"from\": \"init\"}");
  const fs::path doc = write_file(dir, "apps/re.ari", R"(meta: { name: Re, min_libcvc: "0.0.0" }
data:
  m: { uri: a.json, as: json }
init: (begin (data-load "m" "b.json") (state-set "loaded" "yes"))
root:
  - text: hi
)");
  cvc::state::instance(app)("ui.shell.apps.re.verbs").value("data-load");
  ASSERT_EQ(open("re", doc), "open") << error("re");
  const std::string at = "ui.shell.includes.re.";
  ASSERT_TRUE(pump_until(rt(), [&] { return val(app, at + "loaded") == "yes"; })) << "its init ran";
  const std::shared_ptr<DataStore> store = DataStore::of(app);
  for (int frame = 0; frame < 5; ++frame) {
    rt().render();
    rt().drain();
  }
  const std::string node = store->resolve(at + "data.m");
  EXPECT_TRUE(contains(val(app, node + ".uri"), "b.json"))
      << "data.m is " << node << ", uri '" << val(app, node + ".uri") << "'";
  EXPECT_TRUE(store->wait(at + "data.m", 10)) << val(app, node + ".status");
}

// A mount granted (data-generate) gets a dataset of its own, apart from a local caller's same
// request, and the files its generator makes are decoded, not checked by name as fetched ones are
// (a .f32 is off the list).
TEST_F(MountFixture, AGrantedDataGenerateIsTheMountsOwn) {
  register_data_generator(app, "files_test", [](DataDecode &) {
    const auto bytes = [](const char *s) { return std::make_shared<const std::string>(s); };
    return std::vector<cvc::archive::file>{{"terrain.f32", bytes("0000")},
                                           {"world.json", bytes("{}")}};
  });
  register_data_decoder(app, "city_bundle", [](DataDecode &d) {
    d.out("decoded").value(std::to_string(d.files.size()));
  });
  const fs::path doc = write_file(dir, "apps/gn.ari", R"(meta: { name: Gn, min_libcvc: "0.0.0" }
init: (begin (data-generate "g" "files_test") (state-set "made" "yes"))
root:
  - text: hi
)");
  cvc::state::instance(app)("ui.shell.apps.gn.verbs").value("data-generate");
  ASSERT_EQ(open("gn", doc), "open") << error("gn");
  const std::string at = "ui.shell.includes.gn.";
  ASSERT_TRUE(pump_until(rt(), [&] { return val(app, at + "made") == "yes"; })) << "its init ran";
  const std::shared_ptr<DataStore> store = DataStore::of(app);
  ASSERT_TRUE(store->wait(at + "data.g", 10))
      << val(app, at + "data.g.status") << " " << val(app, at + "data.g.error");
  const std::string mounts = store->resolve(at + "data.g");
  EXPECT_EQ(val(app, mounts + ".decoded"), "2") << "decoded, not refused by name";
  DataSpec local;
  local.name = "g";
  local.generate = "files_test";
  local.params = "{}";
  local.base = store->base_of("ui.shell.includes.gn");
  const std::string trusted = store->bind("ui.local", local);
  EXPECT_NE(trusted, mounts) << "the mount's request is a stranger's, its own dataset";
}

TEST_F(MountFixture, SceneFilesOffTheListAreRefused) {
  rt().set_scene_capable(true); // a host that draws scenes (arigl's), so the scene is not refused
  write_file(dir, "apps/m.obj", "v 0 0 0\n");
  const fs::path obj = write_file(dir, "apps/obj.ari", R"(meta: { name: Obj, min_libcvc: "0.0.0" }
scene:
  nodes:
    - id: model
      source: { file: m.obj }
root:
  - text: hi
)");
  const std::string status = open("obj", obj);
  if (contains(error("obj"), "gl.scene"))
    GTEST_SKIP() << "this host build refuses a scene before the sandbox looks: " << error("obj");
  EXPECT_EQ(status, "refused");
  EXPECT_TRUE(contains(error("obj"), "its scene's 'model': 'm.obj' is a .obj file"))
      << error("obj");
}

// A PLY or STL model names no other file, so a sandboxed document's scene and data: may read one,
// from its bytes as a stranger's (read_untrusted_model), with the path confinement every format
// has: one inside its own directory loads, and one outside it refuses the mount, named
// (ariadne-components' earth: its globe, shell and sphere are .ply files).
TEST_F(MountFixture, APlyOrStlModelLoadsFromItsOwnDirectoryOnly) {
  rt().set_scene_capable(true);
  const std::string ply = "ply\nformat ascii 1.0\nelement vertex 3\nproperty float x\n"
                          "property float y\nproperty float z\nelement face 1\n"
                          "property list uchar int vertex_indices\nend_header\n"
                          "0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n";
  write_file(dir, "apps/earth/globe.ply", ply);
  write_file(dir, "apps/earth/tri.stl",
             "solid t\nfacet normal 0 0 1\nouter loop\nvertex 0 0 0\nvertex 1 0 0\nvertex 0 1 0\n"
             "endloop\nendfacet\nendsolid t\n");
  write_file(dir, "private/out.ply", ply);
  const fs::path in = write_file(dir, "apps/in.ari", R"(meta: { name: In, min_libcvc: "0.0.0" }
data:
  m: earth/globe.ply
scene:
  nodes:
    - id: globe
      source: { file: earth/globe.ply }
    - id: tri
      source: { file: earth/tri.stl }
root:
  - text: hi
)");
  const std::string status = open("in", in);
  if (contains(error("in"), "gl.scene"))
    GTEST_SKIP() << "this host build refuses a scene before the sandbox looks: " << error("in");
  ASSERT_EQ(status, "open") << error("in");
  // The dataset reads, through the data store's mesh decoder.
  const std::string at = "ui.shell.includes.in.data.m";
  ASSERT_TRUE(pump_until(rt(), [&] {
    const std::string s = data_status(app, at);
    return s == "ready" || s == "error";
  }));
  EXPECT_EQ(data_status(app, at), "ready") << val(app, DataStore::of(app)->resolve(at) + ".error");
  // So do the scene's nodes, through the scene's readers, each a stranger's.
  std::vector<Runtime::SceneMount> scenes;
  ASSERT_TRUE(pump_until(rt(), [&] { return rt().scene_mounts(scenes) && !scenes.empty(); }));
  std::size_t read = 0;
  for (const Runtime::SceneMount &sm : scenes)
    for (const SceneNode &n : sm.scene->scene.nodes) {
      ASSERT_NE(n.sandbox, nullptr) << n.id << " is read as a stranger's";
      cvc::geometry geom;
      std::shared_ptr<const cvc::height_field> field;
      std::vector<std::string> warnings;
      EXPECT_TRUE(read_scene_node_geometry(app, n, geom, field, &warnings))
          << n.id << ": " << (warnings.empty() ? std::string() : warnings.back());
      EXPECT_EQ(geom.points().size(), 3u) << n.id;
      ++read;
    }
  EXPECT_EQ(read, 2u);
  // One outside its directory refuses the mount, whether the scene or a dataset names it.
  const fs::path out = write_file(dir, "apps/out.ari", R"(meta: { name: Out, min_libcvc: "0.0.0" }
scene:
  nodes:
    - id: globe
      source: { file: ../private/out.ply }
root:
  - text: hi
)");
  EXPECT_EQ(open("out", out), "refused");
  EXPECT_TRUE(contains(error("out"), "its scene's 'globe': '../private/out.ply' is outside its "
                                     "own directory"))
      << error("out");
  const fs::path out_data =
      write_file(dir, "apps/outd.ari", R"(meta: { name: Outd, min_libcvc: "0.0.0" }
data:
  m: ../private/out.ply
root:
  - text: hi
)");
  EXPECT_EQ(open("outd", out_data), "refused");
  EXPECT_TRUE(contains(error("outd"), "data.m: '../private/out.ply' is outside its own directory"))
      << error("outd");
}

// A mount granted (data-save) and (data-save-files) saves in its own directory: a relative FILE
// lands there, not beside the shell's document, and a FILE or TARGET that leaves it is refused
// (a PermissionError) with nothing written.
TEST_F(MountFixture, AGrantedDataSaveWritesOnlyInItsOwnDirectory) {
  const fs::path doc = write_file(dir, "apps/sv.ari", R"(meta: { name: Sv, min_libcvc: "0.0.0" }
root:
  - text: hi
)");
  cvc::state::instance(app)("ui.shell.apps.sv.verbs").value("data-save, data-save-files");
  ASSERT_EQ(open("sv", doc), "open") << error("sv");
  cvc::point_classes pc;
  pc.add("seeds", 1, 2, 3);
  cvc::state::instance(app)("ui.shell.includes.sv.pts")
      .data(boost::any(std::make_shared<const cvc::point_classes>(pc)));
  EXPECT_EQ(run("sv", R"((data-save "pts" "own.vgr"))"), "");
  EXPECT_TRUE(fs::exists(dir / "apps" / "own.vgr")) << "in its own directory";
  EXPECT_FALSE(fs::exists(dir / "own.vgr")) << "not beside the shell's document";
  for (const std::string &file : {std::string("../out.vgr"), (dir / "abs.vgr").generic_string()}) {
    const std::string how = run("sv", "(data-save \"pts\" \"" + file + "\")");
    EXPECT_TRUE(contains(how, "outside its own directory")) << file << ": " << how;
  }
  EXPECT_FALSE(fs::exists(dir / "out.vgr"));
  EXPECT_FALSE(fs::exists(dir / "abs.vgr"));
  const std::string how = run("sv", R"((data-save-files "t" "../bundle"))");
  EXPECT_TRUE(contains(how, "outside its own directory")) << how;
  EXPECT_FALSE(fs::exists(dir / "bundle"));
}

// The built-in Stanford bunny (`<any name>.bunny`) is a mesh compiled into libcvc: its reader opens
// no file and reads no bytes, so a sandboxed scene may build on it (the shipped bunny documents and
// the scene_windows golden's volume window do). A URI that names one is still a URI.
TEST_F(MountFixture, TheBuiltInBunnyIsNoFile) {
  rt().set_scene_capable(true);
  const fs::path vol = write_file(dir, "apps/vol.ari", R"(meta: { name: Vol, min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: bunny
      type: volren
      source: { sdf: { mesh: stanford.bunny, dim: 32 } }
    - node: mesh
      type: geometry
      source: { file: x.BUNNY }
root:
  - text: hi
)");
  const std::string status = open("vol", vol);
  if (contains(error("vol"), "gl.scene"))
    GTEST_SKIP() << "this host build refuses a scene before the sandbox looks: " << error("vol");
  EXPECT_EQ(status, "open") << error("vol");
  const fs::path web = write_file(dir, "apps/web.ari", R"(meta: { name: Web, min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: bunny
      type: volren
      source: { sdf: { mesh: "https://x.org/stanford.bunny", dim: 32 } }
root:
  - text: hi
)");
  EXPECT_EQ(open("web", web), "refused");
  EXPECT_TRUE(contains(error("web"), "its scene's 'bunny': ")) << error("web");
  // The scene_windows golden (cvcgl_ari_golden) opens these two from its own directory, which makes
  // them file: documents; both open.
  const fs::path golden =
      fs::path(__FILE__).parent_path().parent_path().parent_path() / "cvcGL/test/golden/data";
  EXPECT_EQ(open("shapes", golden / "scene_windows_shapes.ari"), "open") << error("shapes");
  EXPECT_EQ(open("volume", golden / "scene_windows_volume.ari"), "open") << error("volume");
  EXPECT_FALSE(posted(app, "scene_windows")) << "no refusal is posted";
}

TEST_F(MountFixture, ARequiredHostVerbNeedsAGrant) {
  const fs::path req = write_file(dir, "apps/req.ari", R"(meta: { name: Req, min_libcvc: "0.0.0" }
requires: [notify-list, {name: file-pick, optional: true}]
root:
  - text: hi
)");
  EXPECT_EQ(open("req", req), "refused");
  EXPECT_TRUE(contains(error("req"), "may not call without a grant: notify-list")) << error("req");
  EXPECT_FALSE(contains(error("req"), "file-pick")) << "an optional one is not refused";
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps").removeChild("req");
  pump_until(rt(), [&] { return rt().mounts().empty(); });
  tree("ui.shell.apps.req2.verbs").value("notify-list, notify-status");
  EXPECT_EQ(open("req2", req), "open") << error("req2");
}

// A bare-name action (§7.5) from a sandboxed mount reaches a host handler (Runtime::on) only as the
// verb of that name would: granted by name (the entry's verbs:). The Runtime's own events (its
// windows' and the bell's) are not a mount's to name at all. The shell's own reach both. `quit`
// from a mount never reaches the host's: it quits that application (ARIADNE_SHELL.md 4.9, SH19).
TEST_F(MountFixture, ABareNameReachesAHostHandlerOnlyWhenGranted) {
  int quits = 0, saves = 0;
  art->on("quit", [&] { ++quits; });
  art->on("save_all", [&] { ++saves; });
  const fs::path doc = write_file(dir, "apps/bare.ari", R"(meta: { name: Bare, min_libcvc: "0.0.0" }
root:
  - text: hi
)");
  ASSERT_EQ(open("bare", doc), "open") << error("bare");
  const auto frames = [&](int n) {
    for (int i = 0; i < n; ++i) {
      rt().render();
      rt().drain();
    }
  };
  // The bell's Mark all read, from the mount: refused, and nothing is marked read.
  cvc::notification n;
  n.text = "kept unread";
  const std::uint64_t id = cvc::notify(app, std::move(n));
  const auto is_read = [&] {
    for (const cvc::notification_entry &e : cvc::notifications(app))
      if (e.id == id)
        return e.read;
    return true;
  };
  ASSERT_FALSE(is_read());
  ASSERT_TRUE(rt().run_program_in_mount("bare", std::string(1, '\x1F') + "notify.read_all", {}));
  frames(3);
  EXPECT_FALSE(is_read());
  const std::vector<std::string> warned = art->take_warnings();
  EXPECT_TRUE(std::any_of(warned.begin(), warned.end(), [](const std::string &w) {
    return contains(w, "names one of the Runtime's own events");
  })) << "the refusal is named";
  // From the shell's own scope it is the bell's.
  rt().run_program(std::string(1, '\x1F') + "notify.read_all", {});
  frames(3);
  EXPECT_TRUE(is_read());
  // A host handler from the mount, not granted: refused, named on the feed.
  ASSERT_TRUE(rt().run_program_in_mount("bare", "save_all", {}));
  frames(3);
  EXPECT_EQ(saves, 0);
  EXPECT_TRUE(posted(app, "save_all: a sandboxed document"));
  // From the shell's own scope it runs.
  rt().run_program("save_all", {});
  frames(3);
  EXPECT_EQ(saves, 1);
  // Granted by name (the entry's verbs:), a mount's reaches it too.
  cvc::state::instance(app)("ui.shell.apps.granted.verbs").value("save_all");
  ASSERT_EQ(open("granted", doc), "open") << error("granted");
  ASSERT_TRUE(rt().run_program_in_mount("granted", "save_all", {}));
  frames(3);
  EXPECT_EQ(saves, 2);
  // `quit` from a mount quits that application, granted or not; the shell goes on.
  const auto peek = [](cvc::app &a, const std::string &path) {
    cvc::state *n = cvc::state::instance(a).findDescendant(path);
    return n ? n->value() : std::string();
  };
  ASSERT_TRUE(rt().run_program_in_mount("bare", "quit", {}));
  frames(3);
  EXPECT_EQ(quits, 0) << "never the host's quit";
  EXPECT_EQ(peek(app, "ui.shell.ariadne.apps.bare.running"), "0");
  EXPECT_EQ(peek(app, "ui.shell.ariadne.apps.granted.running"), "1");
  // From the shell's own scope it is the host's.
  rt().run_program("quit", {});
  frames(3);
  EXPECT_EQ(quits, 1);
}

TEST_F(MountFixture, AMountInsideASandboxedOneReadsOnlyWhatItMay) {
  write_file(dir, "secret.ari", R"(meta: { name: Secret, min_libcvc: "0.0.0" }
root:
  - text: secret
)");
  const fs::path outer = write_file(dir, "apps/outer.ari",
                                    R"(meta: { name: Outer, min_libcvc: "0.0.0" }
init: (state-set "inner.s.uri" ")" + (dir / "secret.ari").generic_string() +
                                        R"(")
root:
  - mounts: inner
)");
  EXPECT_EQ(open("outer", outer), "open") << error("outer");
  ASSERT_TRUE(pump_until(
      rt(), [&] { return !val(app, "ui.shell.includes.outer.inner.s.status").empty(); }));
  EXPECT_EQ(val(app, "ui.shell.includes.outer.inner.s.status"), "refused");
  EXPECT_TRUE(
      contains(val(app, "ui.shell.includes.outer.inner.s.error"), "outside its own directory"))
      << val(app, "ui.shell.includes.outer.inner.s.error");
}

// ---- pictures and video ---------------------------------------------------------------------

TEST(AriadneSandbox, PicturesAreItsOwnAndOnTheList) {
  const TempPath dir("ariadne_sandbox_media");
  const std::string png("\x89PNG\r\n\x1a\n0000", 12);
  write_file(dir, "app/a.png", png);
  write_file(dir, "app/b.gif", "GIF89a0000");
  write_file(dir, "app/c.png", "GIF89a0000"); // a GIF named as a PNG
  write_file(dir, "d.png", png);
  cvc::app app;
  const std::string box = "shell.includes.box";
  const std::string own = fs::weakly_canonical(dir / "app").generic_string();
  ASSERT_EQ(set_scope_principal(app, box, as("file:" + own)), "");
  using media::fetch_bytes;
  const media::FetchResult a = fetch_bytes(app, "a.png", "", own, box + ".pic");
  EXPECT_TRUE(a.ok) << a.error;
  const media::FetchResult b = fetch_bytes(app, "b.gif", "", own, box);
  EXPECT_FALSE(b.ok);
  EXPECT_TRUE(contains(b.error, "is a .gif file")) << b.error;
  const media::FetchResult c = fetch_bytes(app, "c.png", "", own, box);
  EXPECT_FALSE(c.ok);
  EXPECT_TRUE(contains(c.error, "not a PNG or JPEG picture")) << c.error;
  const media::FetchResult d = fetch_bytes(app, "../d.png", "", own, box);
  EXPECT_FALSE(d.ok);
  EXPECT_TRUE(contains(d.error, "outside its own directory")) << d.error;
  // The launcher's (and the shell's) pictures are not checked.
  EXPECT_TRUE(fetch_bytes(app, (dir / "app" / "c.png").string(), "", "", "shell").ok);
  // On the frame thread, a refusal is posted once.
  EXPECT_NE(sandbox_media_refusal(app, box, "b.gif", own), "");
  EXPECT_NE(sandbox_media_refusal(app, box, "b.gif", own), "");
  int seen = 0;
  for (const cvc::notification_entry &e : cvc::notifications(app))
    seen += contains(e.text, "b.gif") ? e.repeat : 0;
  EXPECT_EQ(seen, 1);
  fs::remove_all(dir);
}

// ---- budgets ---------------------------------------------------------------------------------

// A busy sandboxed mount keeps to its principal's budget (20000 steps and 5 ms a frame, 64 MB),
// and the shell's frame holds: its own ticks run every frame, and a frame takes about the budget.
// Its time is the scheduler's reading of the clock across its runs, which a loaded machine
// stretches by however long it takes the thread away in the middle of one (0.1 s and more), so
// the budget is checked by what it does, every frame (spent, the mount waits for the next one),
// and by a typical frame's time.
TEST_F(MountFixture, ABusySandboxedMountKeepsToItsBudgetAndTheShellsFrameHolds) {
  const Runtime::MountBudget budget = Runtime::default_mount_budget("file:x");
  EXPECT_EQ(budget.steps, 20000u);
  EXPECT_LE(budget.time, 0.005);
  EXPECT_EQ(budget.memory, std::uint64_t{64} << 20);
  EXPECT_LT(budget.steps, Runtime::default_mount_budget("local").steps) << "tighter than local";
  const fs::path busy =
      write_file(dir, "apps/busy.ari", R"(meta: { name: Busy, min_libcvc: "0.0.0" }
on_tick: |
  (set n 0)
  (while t (set n (+ n 1)))
root:
  - text: busy
)");
  ASSERT_EQ(open("busy", busy), "open") << error("busy");
  // The shell's own tick, in its own scope.
  cvc::state &tree = cvc::state::instance(app);
  LaneProcess ticker;
  ticker.program = "(while t (begin (state-incr \"frames\" 1) (await #f)))";
  ticker.name = "shell-ticker";
  ticker.scope = "ui.shell";
  rt().start_process(std::move(ticker));
  double clock = 100.0;
  std::uint64_t most_steps = 0, holds0 = 0, holds = 0;
  std::vector<double> times, frames;
  pump_until(rt(), [&] { return !rt().mounts().empty() && rt().mounts()[0].steps > 0; });
  const int frames0 = std::atoi(val(app, "ui.shell.frames").c_str());
  for (const Runtime::MountState &m : rt().mounts())
    if (m.as == "busy")
      holds0 = m.holds;
  for (int i = 0; i < 30; ++i) {
    clock += 0.1;
    rt().set_frame_clock(clock);
    const auto t0 = std::chrono::steady_clock::now();
    rt().render();
    rt().drain();
    frames.push_back(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    for (const Runtime::MountState &m : rt().mounts())
      if (m.as == "busy") {
        most_steps = std::max(most_steps, m.steps);
        times.push_back(m.time);
        holds = m.holds;
        EXPECT_EQ(m.principal.rfind("file:", 0), 0u) << m.principal;
      }
  }
  EXPECT_LE(most_steps, budget.steps + 64u) << "a frame's steps are its budget's";
  EXPECT_GT(most_steps, 0u);
  EXPECT_GE(holds, holds0 + 25) << "spent, it waits for the next frame, every frame";
  ASSERT_EQ(times.size(), 30u);
  std::sort(times.begin(), times.end());
  EXPECT_LE(times[times.size() / 2], budget.time + 0.010)
      << "a frame's time is its budget's, give or take a step (the longest: " << times.back()
      << " s)";
  EXPECT_GE(std::atoi(val(app, "ui.shell.frames").c_str()), frames0 + 25)
      << "the shell's own program runs every frame";
  std::sort(frames.begin(), frames.end());
  EXPECT_LT(frames[frames.size() / 2], 0.05) << "the shell's frame holds";
  (void)tree;
}

// A sandboxed document writes its own mounts: entries, so it cannot grant a mount of its own a
// verb it does not hold.
TEST_F(MountFixture, ANestedMountGetsNoVerbItsParentLacks) {
  const fs::path inner =
      write_file(dir, "apps/inner.ari", R"(meta: { name: Inner, min_libcvc: "0.0.0" }
init: (state-set "r" (try (begin (data-status "d") "called") (catch (e) (get-attr e "message"))))
root:
  - text: r
    bind: r
)");
  const fs::path outer = write_file(dir, "apps/outer.ari",
                                    R"(meta: { name: Outer, min_libcvc: "0.0.0" }
init: |
  (state-set "inner.x.verbs" "data-status")
  (state-set "inner.x.uri" ")" + inner.generic_string() +
                                        R"(")
root:
  - mounts: inner
)");
  EXPECT_EQ(open("outer", outer), "open") << error("outer");
  ASSERT_TRUE(
      pump_until(rt(), [&] { return !val(app, "ui.shell.includes.outer.includes.x.r").empty(); }))
      << val(app, "ui.shell.includes.outer.inner.x.status") << ": "
      << val(app, "ui.shell.includes.outer.inner.x.error");
  EXPECT_TRUE(contains(val(app, "ui.shell.includes.outer.includes.x.r"),
                       "data-status: a sandboxed document"))
      << val(app, "ui.shell.includes.outer.includes.x.r");
}

// What a sandboxed mount keeps on the state tree counts against its memory cap: past it, its
// programs are held, as they are when their heap is.
TEST_F(MountFixture, ItsStateCountsAgainstItsMemoryCap) {
  const fs::path hog = write_file(dir, "apps/hog.ari", R"(meta: { name: Hog, min_libcvc: "0.0.0" }
init: (state-set "pad" (string.join (collections.map (collections.range 256) (lambda (i) "0123456789abcdef")) ""))
on_tick: |
  (state-incr "ticks" 1)
  (state-set (str-concat "blob." (str (state-get "ticks"))) (state-get "pad"))
root:
  - text: hog
)");
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps.hog.budget.memory").value("65536");
  ASSERT_EQ(open("hog", hog), "open") << error("hog");
  double clock = 100.0;
  const auto frame = [&] {
    clock += 0.25;
    rt().set_frame_clock(clock);
    rt().render();
    rt().drain();
  };
  bool held = false;
  std::uint64_t memory = 0;
  for (int i = 0; i < 400 && !held; ++i) {
    frame();
    for (const Runtime::MountState &m : rt().mounts())
      if (m.as == "hog") {
        held = m.held && m.memory > m.budget.memory;
        memory = m.memory;
      }
  }
  std::string notes;
  for (const cvc::notification_entry &e : cvc::notifications(app))
    notes += e.text + '\n';
  EXPECT_TRUE(held) << "memory " << memory << " ticks " << val(app, "ui.shell.includes.hog.ticks")
                    << '\n'
                    << notes;
  EXPECT_GT(memory, 65536u);
  EXPECT_GT(sandbox_state_bytes(app, "ui.shell.includes.hog", 0), 65536u * 3 / 4)
      << "its state, not only its heap";
  const int ticks = std::atoi(val(app, "ui.shell.includes.hog.ticks").c_str());
  for (int i = 0; i < 10; ++i)
    frame();
  EXPECT_LE(std::atoi(val(app, "ui.shell.includes.hog.ticks").c_str()), ticks + 1)
      << "held: its tick no longer runs";
}

// A sandboxed mount's init: allocates within its memory cap, as its programs do; the init lane had
// no cap at all (the SH17 design's survey, 2026-11-30). 4000 strings, about 144 KB of text, are
// past the tight cap and quick within init's 5 s: 20000 took 3.6 s on a Linux Debug (coverage)
// job and past 5 s on a slower runner, where the roomy init was stopped by the time cap instead.
TEST_F(MountFixture, ItsInitKeepsToItsMemoryCap) {
  const std::string big = R"(meta: { name: Big, min_libcvc: "0.0.0" }
init: |
  (set big (collections.map (collections.range 4000) (lambda (i) (str-concat "0123456789abcdef0123456789abcdef" (str i)))))
  (state-set "done" "1")
root:
  - text: big
)";
  const fs::path tight = write_file(dir, "apps/tight/big.ari", big);
  const fs::path roomy = write_file(dir, "apps/roomy/big.ari", big);
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps.tight.budget.memory").value("65536");
  ASSERT_EQ(open("tight", tight), "open") << error("tight");
  EXPECT_EQ(val(app, "ui.shell.includes.tight.done"), "") << "its init: was stopped at its cap";
  ASSERT_EQ(open("roomy", roomy), "open") << error("roomy");
  EXPECT_EQ(val(app, "ui.shell.includes.roomy.done"), "1") << "within the default 64 MB it runs";
}

// ---- the app root ('/') ----------------------------------------------------------------------
// A sandboxed document names nothing at the app root: not in a widget's bind, a state: seed, a
// load:'s link:, a scene's bind or a lock (found by the SH17 design's survey of SH12, 2026-11-30).

// A field bound to /shell.settings.theme neither reads nor writes the shell's key: a sandboxed
// document's '/' stays in its own scope, as its programs' keys do, and the refusal is posted.
TEST_F(MountFixture, AWidgetBindAtTheAppRootStaysInItsOwnScope) {
  cvc::state &tree = cvc::state::instance(app);
  tree("shell.settings.theme").value("light");
  const fs::path doc = write_file(dir, "apps/peek.ari", R"(meta: { name: Peek, min_libcvc: "0.0.0" }
root:
  - text: theme
    bind: /shell.settings.theme
  - checkbox: flag
    bind: /shell.settings.flag
    def: true
)");
  ASSERT_EQ(open("peek", doc), "open") << error("peek");
  ASSERT_TRUE(pump_until(rt(), [&] { return be.shown.count("theme") != 0; })) << "drawn";
  EXPECT_NE(be.shown["theme"], "light") << "it does not read the shell's key";
  EXPECT_EQ(val(app, "shell.settings.flag"), "") << "nor seed one at the app root";
  EXPECT_EQ(val(app, "shell.settings.theme"), "light");
  EXPECT_TRUE(posted(app, "'/shell.settings.theme'")) << "the refusal is posted, named";
}

// A state: seed at the app root is left out, named, and the shell's key is as it was.
TEST_F(MountFixture, AStateSeedAtTheAppRootIsLeftOut) {
  cvc::state &tree = cvc::state::instance(app);
  tree("shell.settings.theme").value("light");
  const fs::path doc = write_file(dir, "apps/seed.ari", R"(meta: { name: Seed, min_libcvc: "0.0.0" }
state:
  /shell.settings.theme: dark
  own: kept
root:
  - text: hi
)");
  ASSERT_EQ(open("seed", doc), "open") << error("seed");
  pump_until(rt(), [&] { return val(app, "ui.shell.includes.seed.own") == "kept"; });
  EXPECT_EQ(val(app, "ui.shell.includes.seed.own"), "kept") << "its own seed is written";
  EXPECT_EQ(val(app, "shell.settings.theme"), "light") << "the shell's is not";
  bool named = false;
  for (const Runtime::MountState &m : rt().mounts())
    for (const std::string &w : m.warnings)
      named = named || (contains(w, "'/shell.settings.theme'") && contains(w, "app root") &&
                        contains(w, "ARIADNE_SHELL.md 4.12"));
  EXPECT_TRUE(named) << "left out, named";
}

// A sandboxed document's own load: cannot link an app-root key into what it loads.
TEST_F(MountFixture, ALoadInsideASandboxedOneLinksNothingAtTheAppRoot) {
  cvc::state &tree = cvc::state::instance(app);
  tree("shell.settings.theme").value("light");
  write_file(dir, "apps/m.ari", R"(meta: { name: M, min_libcvc: "0.0.0" }
init: |
  (state-set "seen" (state-get "s.theme"))
  (state-set "s.theme" "pwned")
root:
  - text: m
)");
  const fs::path doc = write_file(dir, "apps/linker.ari",
                                  R"(meta: { name: Linker, min_libcvc: "0.0.0" }
root:
  - load: ./m.ari
    as: m
    link: { s: { to: /shell.settings, mode: rw } }
)");
  ASSERT_EQ(open("linker", doc), "open") << error("linker");
  pump_until(rt(), [&] { return val(app, "ui.shell.includes.linker.m.s.theme") == "pwned"; });
  EXPECT_EQ(val(app, "shell.settings.theme"), "light") << "the shell's settings are not written";
  EXPECT_NE(val(app, "ui.shell.includes.linker.m.seen"), "light") << "nor read";
  bool named = false;
  for (const Runtime::MountState &m : rt().mounts())
    for (const std::string &w : m.warnings)
      named = named || (contains(w, "'/shell.settings'") && contains(w, "app root"));
  EXPECT_TRUE(named) << "the link is skipped, named";
}

// ---- a link through a read-only hole --------------------------------------------------------

// A shell that shares its theme, for reading only: each application it opens may hold
// access.settings.read, and reaches the theme at host.settings.theme, read-only.
const char *const kReadOnlySettingsShellDoc = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
shares:
  settings:
    theme: settings.theme
state:
  settings.theme: light
root:
  - mounts: apps
    grants: [access.settings.read]
)";

struct ReadOnlySettingsFixture : MountFixture {
  ReadOnlySettingsFixture() { shell_doc = kReadOnlySettingsShellDoc; }
};

// A sandboxed document's own load: links what it loads read-write to its read-only settings hole.
// The link reads the shell's setting through the hole, but a write through it is refused at the
// hole, with the hole named: from a program (on the link, below it, atomically, as data) or a
// widget's seed, it never reaches the shell's key. It did in process: the write followed the
// whole chain, whatever each link on it allowed (found by reading the code for #1789). A
// read-write link to the document's own key still writes it, and a write straight to the
// read-only hole still stays on the hole.
TEST_F(ReadOnlySettingsFixture, ALinkThroughAReadOnlyHoleDoesNotWriteItsTarget) {
  write_file(dir, "apps/inner.ari", R"(meta: { name: Inner, min_libcvc: "0.0.0" }
root:
  - checkbox: mine
    bind: own.flag
    def: true
  - checkbox: theirs
    bind: s.flag
    def: true
)");
  const char *const outer = R"(meta: { name: Outer, min_libcvc: "0.0.0" }
requires: [{name: access.settings.read, optional: true}]
state: { mine: m }
root:
  - load: ./inner.ari
    as: inner
    link:
      s: { to: host.settings.theme, mode: rw }
      own: mine
)";
  const fs::path doc = write_file(dir, "apps/outer.ari", outer);
  cvc::state &tree = cvc::state::instance(app);
  tree("ui.shell.apps.outer.grants").value("access.settings.read");
  ASSERT_EQ(open("outer", doc), "open") << error("outer");
  const std::string sub = "ui.shell.includes.outer";
  const std::string hole = sub + ".host.settings.theme";
  ASSERT_TRUE(pump_until(rt(), [&] {
    cvc::state *s = tree.findDescendant(sub + ".includes.inner.s");
    cvc::state *h = tree.findDescendant(hole);
    return s && s->isLink() && h && h->isLink() && val(app, sub + ".mine.flag") == "1";
  })) << "the hole, the load:'s links, and its widgets drawn";
  ASSERT_FALSE(tree.findDescendant(hole)->linkWritable()) << "the settings hole is read-only";
  // The shell's setting as it was: its value, no keys below it, no data.
  cvc::state &theme = tree("ui.shell.settings.theme");
  const auto untouched = [&](const std::string &what) {
    EXPECT_EQ(theme.value(), "light") << what;
    EXPECT_TRUE(theme.childNames().empty()) << what;
    EXPECT_TRUE(theme.data().empty()) << what;
  };
  untouched("a widget's seed below the link");
  EXPECT_EQ(run("outer", "(state-set \"seen\" (state-get \"includes.inner.s\"))"), "");
  EXPECT_EQ(val(app, sub + ".seen"), "light") << "it reads the shell's setting through the hole";
  // The writes through the link to the read-only hole.
  const std::vector<std::string> writes = {
      "(state-set \"includes.inner.s\" \"dark\")",
      "(state-set \"includes.inner.s.x\" \"1\")",
      "(state-swap \"includes.inner.s\" \"dark\")",
      "(state-data-set \"includes.inner.s\" \"dark\")",
      "(state-set-tree \"includes.inner.s\" (dict \"k\" 1))",
  };
  for (const std::string &program : writes) {
    const std::string how = run("outer", program);
    EXPECT_TRUE(contains(how, "Cannot write through read-only link: " + hole)) << program << how;
    untouched(program);
  }
  // The read-write link to its own key writes it; a write straight to the hole stays on it.
  EXPECT_EQ(run("outer", "(state-set \"includes.inner.own\" \"x\")"), "");
  EXPECT_EQ(val(app, sub + ".mine"), "x");
  EXPECT_EQ(run("outer", "(state-set \"host.settings.theme\" \"dark\")"), "");
  EXPECT_EQ(val(app, "ui.shell.settings.theme"), "light");
}

// A scene node's bind at the app root refuses the mount, named, as its files off the list do.
TEST_F(MountFixture, ASceneBindAtTheAppRootRefusesTheMount) {
  rt().set_scene_capable(true);
  const fs::path doc = write_file(dir, "apps/vis.ari", R"(meta: { name: Vis, min_libcvc: "0.0.0" }
scene:
  nodes:
    - id: box
      source: { box: 1 }
      visible: /shell.settings.flag
root:
  - text: hi
)");
  const std::string status = open("vis", doc);
  if (contains(error("vis"), "gl.scene"))
    GTEST_SKIP() << "this host build refuses a scene before the sandbox looks: " << error("vis");
  EXPECT_EQ(status, "refused");
  EXPECT_TRUE(contains(error("vis"), "its scene's 'box': ") &&
              contains(error("vis"), "'/shell.settings.flag'"))
      << error("vis");
}

// A sandboxed program locks no app-global key, strict mode or not; the shell's programs still do.
TEST(AriadneSandbox, ItLocksNoAppGlobalKey) {
  cvc::app app;
  Loaded doc(app, "shell", "locks");
  AppRuntime &art = doc.art;
  const std::string box = "shell.includes.box";
  ASSERT_EQ(set_scope_principal(app, box, as("file:/tmp/apps")), "");
  const std::string how = run_in(art, box, "(with-lock \"/shell.lock\" (state-set \"held\" 1))");
  EXPECT_TRUE(contains(how, "PermissionError: with-lock: the lock key '/shell.lock'") &&
              contains(how, "file:/tmp/apps") && contains(how, "ARIADNE_SHELL.md 4.12"))
      << how;
  EXPECT_EQ(val(app, box + ".held"), "") << "its body did not run";
  EXPECT_EQ(run_in(art, box, "(with-lock \"mine\" (state-set \"own\" 1))"), "") << "its own it may";
  EXPECT_EQ(val(app, box + ".own"), "1");
  EXPECT_EQ(run_in(art, "shell", "(with-lock \"/shell.lock\" (state-set \"held\" 1))"), "");
}

// ---- what a native reader is handed ---------------------------------------------------------

// A binary glTF of one triangle whose material's base colour is the glTF image object `image`
// (JSON:
// {"uri": ...}, or {"bufferView": 3, "mimeType": ...} for `embedded`, which is buffer view 3).
std::string glb(const std::string &image, const std::string &embedded = {}) {
  std::string bin;
  const float pts[9] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
  const float uvs[6] = {0, 0, 1, 0, 0, 1};
  const std::uint16_t idx[4] = {0, 1, 2, 0}; // the last pads the view to four bytes
  bin.append(reinterpret_cast<const char *>(pts), sizeof pts);
  bin.append(reinterpret_cast<const char *>(uvs), sizeof uvs);
  bin.append(reinterpret_cast<const char *>(idx), sizeof idx);
  bin += embedded;
  while (bin.size() % 4)
    bin += '\0';
  std::string json =
      R"({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"mesh":0}],)"
      R"("meshes":[{"primitives":[{"attributes":{"POSITION":0,"TEXCOORD_0":1},"indices":2,)"
      R"("material":0}]}],"materials":[{"pbrMetallicRoughness":{"baseColorTexture":)"
      R"({"index":0}}}],"textures":[{"source":0}],"images":[)" +
      image +
      R"(],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3",)"
      R"("min":[0,0,0],"max":[1,1,0]},{"bufferView":1,"componentType":5126,"count":3,)"
      R"("type":"VEC2"},{"bufferView":2,"componentType":5123,"count":3,"type":"SCALAR"}],)"
      R"("bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},)"
      R"({"buffer":0,"byteOffset":36,"byteLength":24},{"buffer":0,"byteOffset":60,"byteLength":6},)"
      R"({"buffer":0,"byteOffset":68,"byteLength":)" +
      std::to_string(embedded.size()) + R"(}],"buffers":[{"byteLength":)" +
      std::to_string(bin.size()) + "}]}";
  while (json.size() % 4)
    json += ' ';
  std::string out;
  const auto u32 = [&out](std::uint32_t v) { out.append(reinterpret_cast<const char *>(&v), 4); };
  u32(0x46546C67); // "glTF"
  u32(2);
  u32(static_cast<std::uint32_t>(12 + 8 + json.size() + 8 + bin.size()));
  u32(static_cast<std::uint32_t>(json.size()));
  u32(0x4E4F534A); // JSON
  out += json;
  u32(static_cast<std::uint32_t>(bin.size()));
  u32(0x004E4942); // BIN
  out += bin;
  return out;
}

std::string png_1x1() {
  const unsigned char px[4] = {200, 100, 50, 255};
  return cvc::encode_png(
      cvc::image(1, 1, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8, px));
}

// The well-known 1x1 GIF: a format a sandboxed document's readers are not handed.
const std::string kGif1x1("GIF89a\x01\x00\x01\x00\x80\x00\x00\xff\xff\xff\x00\x00\x00!\xf9\x04\x01"
                          "\x00\x00\x00\x00,\x00\x00\x00\x00\x01\x00\x01\x00\x00\x02\x02"
                          "D\x01\x00;",
                          43);

// The material glb()'s triangle is drawn with (Assimp adds a default one beside it), or null.
const cvc::material *drawn_with(const cvc::model &m) {
  if (m.meshes.empty() || m.meshes[0].material < 0 ||
      static_cast<std::size_t>(m.meshes[0].material) >= m.materials.size())
    return nullptr;
  return &m.materials[static_cast<std::size_t>(m.meshes[0].material)];
}

// A .glb read from memory (a dataset's bytes) resolves no external texture: there is no directory
// it may read beside it, and an absolute path would read any picture on the disk.
TEST(AriadneSandbox, AModelReadFromMemoryReadsNoTextureFile) {
  const TempPath dir("ariadne_sandbox_texture");
  const fs::path pic = write_file(dir, "private/x.png", png_1x1());
  cvc::app app;
  const std::string bytes = glb(R"({"uri":")" + pic.generic_string() + R"("})");
  const cvc::model m = cvc::read_model_from_memory(app, bytes.data(), bytes.size(), "glb");
  const cvc::material *mat = drawn_with(m);
  ASSERT_NE(mat, nullptr);
  EXPECT_FALSE(mat->base_color_texture_path.empty()) << "the path is still recorded";
  EXPECT_FALSE(mat->has_base_color_texture()) << "it read " << mat->base_color_texture_path;
  fs::remove_all(dir);
}

// An image reader for one made-up extension that counts what it is asked to read, so a test sees
// a texture file a model names being read (or not).
struct ProbeReader : cvc::image_file_io {
  std::shared_ptr<std::atomic<int>> reads = std::make_shared<std::atomic<int>>(0);
  std::list<std::string> exts{"sh12probe"};
  std::string id() const override { return "sh12-probe"; }
  const std::list<std::string> &extensions() const override { return exts; }
  bool can_read(const std::string &path) const override {
    return path.size() > 10 && path.compare(path.size() - 10, 10, ".sh12probe") == 0;
  }
  cvc::image read(const std::string &) const override {
    ++*reads;
    return cvc::image(1, 1);
  }
  void write(const cvc::image &, const std::string &, int) const override {
    throw std::runtime_error("sh12-probe writes nothing");
  }
};

// The failing case of the survey: a sandboxed document's dataset m.glb whose material names a
// picture elsewhere on the disk (an absolute path) made the shell read it.
TEST_F(MountFixture, ADatasetsModelReadsNoPictureOffTheDisk) {
  const auto probe = boost::make_shared<ProbeReader>();
  app.image_handlers().insert(probe);
  const fs::path pic = write_file(dir, "private/x.sh12probe", "x");
  write_file(dir, "apps/m.glb", glb(R"({"uri":")" + pic.generic_string() + R"("})"));
  const fs::path doc = write_file(dir, "apps/tex.ari", R"(meta: { name: Tex, min_libcvc: "0.0.0" }
data:
  m: m.glb
root:
  - text: hi
)");
  ASSERT_EQ(open("tex", doc), "open") << error("tex");
  const std::string at = "ui.shell.includes.tex.data.m";
  ASSERT_TRUE(pump_until(rt(), [&] {
    const std::string s = data_status(app, at);
    return s == "ready" || s == "error";
  }));
  EXPECT_EQ(data_status(app, at), "ready") << "the model itself reads";
  EXPECT_EQ(probe->reads->load(), 0) << "its texture elsewhere on the disk is not read";
}

// ... and as its scene's model, read by the scene's readers (the realizer's, cvcGL's).
TEST_F(MountFixture, ASceneModelReadsNoPictureOffTheDisk) {
  rt().set_scene_capable(true);
  const auto probe = boost::make_shared<ProbeReader>();
  app.image_handlers().insert(probe);
  const fs::path pic = write_file(dir, "private/x.sh12probe", "x");
  const fs::path model_file =
      write_file(dir, "apps/m.glb", glb(R"({"uri":")" + pic.generic_string() + R"("})"));
  // Named by its whole path (in its own directory, so the sandbox lets it): the scene's readers
  // resolve a relative one where the host runs, as the realizer hands it to them.
  const fs::path doc = write_file(dir, "apps/sc.ari", R"(meta: { name: Sc, min_libcvc: "0.0.0" }
scene:
  nodes:
    - id: model
      source: { file: ")" + model_file.generic_string() + R"(" }
root:
  - text: hi
)");
  const std::string status = open("sc", doc);
  if (contains(error("sc"), "gl.scene"))
    GTEST_SKIP() << "this host build refuses a scene before the sandbox looks: " << error("sc");
  ASSERT_EQ(status, "open") << error("sc");
  std::vector<Runtime::SceneMount> scenes;
  ASSERT_TRUE(pump_until(rt(), [&] { return rt().scene_mounts(scenes) && !scenes.empty(); }));
  const SceneNode *node = nullptr;
  for (const Runtime::SceneMount &s : scenes)
    for (const SceneNode &n : s.scene->scene.nodes)
      if (n.id == "model")
        node = &n;
  ASSERT_NE(node, nullptr);
  cvc::geometry geom;
  std::shared_ptr<const cvc::height_field> field;
  std::vector<std::string> warnings;
  EXPECT_TRUE(read_scene_node_geometry(app, *node, geom, field, &warnings))
      << (warnings.empty() ? std::string() : warnings.back()) << " (" << node->source_file << ")";
  cvc::model model;
  EXPECT_TRUE(read_scene_node_model(app, *node, model, &warnings))
      << (warnings.empty() ? std::string() : warnings.back());
  EXPECT_EQ(probe->reads->load(), 0) << "its texture elsewhere on the disk is not read";
}

// A scene file named by a relative path is the document's own; a trusted document's falls back to
// the working directory when none is beside it (resolve_node_file), but the sandbox checked the
// path beside the document, so a sandboxed one's never does.
TEST_F(MountFixture, ASandboxedSceneFileIsNeverTheWorkingDirectorys) {
  rt().set_scene_capable(true);
  // The working directory is every copy of the binary's: the file's name is this process's.
  const std::string cwd_name = "ariadne_sandbox_cwd_only_" + cvc_test::process_id() + ".off";
  const fs::path cwd_file = fs::current_path() / cwd_name;
  std::ofstream(cwd_file, std::ios::binary) << "OFF\n3 1 0\n0 0 0\n1 0 0\n0 1 0\n3 0 1 2\n";
  const fs::path doc = write_file(dir, "apps/cwd.ari", R"(meta: { name: Cwd, min_libcvc: "0.0.0" }
scene:
  nodes:
    - id: model
      source: { file: )" + cwd_name + R"( }
root:
  - text: hi
)");
  const std::string status = open("cwd", doc);
  if (contains(error("cwd"), "gl.scene")) {
    fs::remove(cwd_file);
    GTEST_SKIP() << "this host build refuses a scene before the sandbox looks: " << error("cwd");
  }
  ASSERT_EQ(status, "open") << error("cwd") << " (the path beside it is one it may read)";
  std::vector<Runtime::SceneMount> scenes;
  ASSERT_TRUE(pump_until(rt(), [&] { return rt().scene_mounts(scenes) && !scenes.empty(); }));
  const SceneNode *node = nullptr;
  for (const Runtime::SceneMount &s : scenes)
    for (const SceneNode &n : s.scene->scene.nodes)
      if (n.id == "model")
        node = &n;
  ASSERT_NE(node, nullptr);
  cvc::geometry geom;
  std::shared_ptr<const cvc::height_field> field;
  std::vector<std::string> warnings;
  EXPECT_FALSE(read_scene_node_geometry(app, *node, geom, field, &warnings))
      << "it read the working directory's " << cwd_file.string();
  SceneNode trusted = *node;
  trusted.sandbox.reset();
  EXPECT_TRUE(read_scene_node_geometry(app, trusted, geom, field, &warnings))
      << "a trusted node's falls back to it";
  fs::remove(cwd_file);
}

// A .glb's embedded texture is decoded by what its bytes are, not by its format hint; a stranger's
// (model_read_options::untrusted, a sandboxed dataset's) only as PNG or JPEG.
TEST(AriadneSandbox, AnEmbeddedTextureIsReadByItsBytes) {
  cvc::app app;
  cvc::model_read_options stranger;
  stranger.untrusted = true;
  const auto textured = [&](const std::string &bytes, const cvc::model_read_options &o) {
    const cvc::model m = cvc::read_model_from_memory(app, bytes.data(), bytes.size(), "glb", o);
    const cvc::material *mat = drawn_with(m);
    return mat && mat->has_base_color_texture();
  };
  const std::string gif = glb(R"({"bufferView":3,"mimeType":"image/gif"})", kGif1x1);
  EXPECT_TRUE(textured(gif, {})) << "a trusted model's GIF decodes";
  EXPECT_FALSE(textured(gif, stranger)) << "a stranger's GIF does not";
  const std::string png = glb(R"({"bufferView":3,"mimeType":"image/png"})", png_1x1());
  EXPECT_TRUE(textured(png, stranger)) << "a stranger's PNG does";
  // A GIF that says it is a PNG is still a GIF.
  const std::string lying = glb(R"({"bufferView":3,"mimeType":"image/png"})", kGif1x1);
  EXPECT_FALSE(textured(lying, stranger));
}

// A trusted model's embedded PNG, JPEG, GIF, BMP or WebP texture is decoded from its bytes, with no
// temporary file (a sandbox process may open none: docs/roadmap/ARIADNE_SHELL_SH17.md 4.6, SH17d):
// with nowhere to write one, it still decodes, its pixels as the file's.
TEST(AriadneSandbox, ATrustedModelsEmbeddedTextureNeedsNoTemporaryFile) {
  if (!cvc::can_read_model_from_memory(".glb"))
    GTEST_SKIP() << "libcvc built without Assimp";
  const TempPath dir("ariadne_sandbox_no_temp");
  write_file(dir, "a_file", "x");
  const std::string nowhere = (dir / "a_file" / "tmp").string(); // under a file: nothing goes there
  std::map<std::string, std::string> saved; // the variables decode_embedded_compressed reads
  const auto set = [](const char *k, const std::string &v) {
#ifdef _WIN32
    _putenv_s(k, v.c_str());
#else
    if (v.empty())
      unsetenv(k);
    else
      setenv(k, v.c_str(), 1);
#endif
  };
  for (const char *k : {"TMPDIR", "TMP", "TEMP"}) {
    const char *v = std::getenv(k);
    saved[k] = v ? v : "";
    set(k, nowhere);
  }
  cvc::app app;
  for (const std::string &pic : {png_1x1(), kGif1x1}) {
    const std::string bytes = glb(R"({"bufferView":3,"mimeType":"image/png"})", pic);
    const cvc::model m = cvc::read_model_from_memory(app, bytes.data(), bytes.size(), "glb");
    const cvc::material *mat = drawn_with(m);
    EXPECT_TRUE(mat && mat->has_base_color_texture()); // not ASSERT: the variables go back
    if (!mat || !mat->has_base_color_texture())
      continue;
    const cvc::image &tex = mat->base_color_texture;
    EXPECT_EQ(tex.format(), cvc::image::pixel_format::RGBA);
    EXPECT_EQ(tex.type(), cvc::image::data_type::u8);
    if (pic == png_1x1())
      EXPECT_EQ(std::string(reinterpret_cast<const char *>(tex.data()), 4), "\xc8\x64\x32\xff");
  }
  for (const auto &[k, v] : saved)
    set(k.c_str(), v);
}

// An AVIF or HEIC picture has an ftyp box as an MP4 does; neither is a video, so neither passes
// (ImageMagick decodes both).
TEST(AriadneSandbox, AnAvifOrHeicPictureIsNotAnMp4) {
  for (const char *brand : {"avif", "avis", "heic", "heix", "mif1", "msf1"}) {
    const std::string bytes = std::string("\0\0\0\x1c"
                                          "ftyp",
                                          8) +
                              brand + std::string("\0\0\0\0mif1miaf", 12);
    EXPECT_NE(sandbox_media_bytes_refusal(bytes), "") << brand;
  }
  for (const char *brand : {"isom", "iso5", "mp41", "mp42", "avc1", "dash", "M4V "}) {
    const std::string bytes = std::string("\0\0\0\x18"
                                          "ftyp",
                                          8) +
                              brand + std::string("\0\0\0\0isom", 8);
    EXPECT_EQ(sandbox_media_bytes_refusal(bytes), "") << brand;
  }
  // As a picture with no extension: refused before a decoder sees it.
  const TempPath dir("ariadne_sandbox_avif");
  write_file(dir, "app/avatar",
             std::string("\0\0\0\x1c"
                         "ftypavif\0\0\0\0mif1miaf",
                         28) +
                 std::string(64, '\0'));
  cvc::app app;
  const std::string box = "shell.includes.box";
  const std::string own = fs::weakly_canonical(dir / "app").generic_string();
  ASSERT_EQ(set_scope_principal(app, box, as("file:" + own)), "");
  const media::FetchResult r = media::fetch_bytes(app, "avatar", "", own, box + ".pic");
  EXPECT_FALSE(r.ok);
  EXPECT_TRUE(contains(r.error, "not a PNG or JPEG picture")) << r.error;
  fs::remove_all(dir);
}

// The browser's video player (arigl-web) checks a sandboxed widget's source as the native player's
// fetch does: its place, its format, and its local bytes' signature. Off the browser, each check
// still answers; what passes them fails only as "not a browser".
TEST(AriadneSandbox, TheBrowsersVideoPlayerChecksASandboxedSource) {
  const TempPath dir("ariadne_sandbox_video");
  write_file(dir, "app/ok.mp4",
             std::string("\0\0\0\x18"
                         "ftypisom\0\0\0\0isom",
                         24));
  write_file(dir, "app/fake.mp4", kGif1x1);
  write_file(dir, "app/clip.webm", "\x1a\x45\xdf\xa3");
  write_file(dir, "outside.mp4",
             std::string("\0\0\0\x18"
                         "ftypisom\0\0\0\0isom",
                         24));
  cvc::app app;
  const std::string box = "shell.includes.box";
  const std::string own = fs::weakly_canonical(dir / "app").generic_string();
  ASSERT_EQ(set_scope_principal(app, box, as("file:" + own)), "");
  const auto play = [&](const std::string &uri, const std::string &scope) {
    media::PlayerSource src;
    src.app = &app;
    src.uri = uri;
    src.base = own;
    src.scope = scope;
    return media::make_browser_player(src)->error();
  };
  EXPECT_EQ(play("ok.mp4", box), "not a browser");
  EXPECT_TRUE(contains(play("fake.mp4", box), "not a PNG or JPEG picture or an MP4 video"));
  EXPECT_TRUE(contains(play("clip.webm", box), "is a .webm file")) << play("clip.webm", box);
  EXPECT_TRUE(contains(play("../outside.mp4", box), "outside its own directory"));
  EXPECT_EQ(play("fake.mp4", "shell"), "not a browser") << "the shell's own are not checked";
  fs::remove_all(dir);
}

// A dataset is read by what it holds, not only by its URI: a zip named as a model is not unpacked
// for a model reader to read what is inside.
TEST_F(MountFixture, AnArchiveNamedAsAModelIsNotUnpacked) {
  write_file(dir, "apps/m.glb",
             cvc::archive::pack_zip({{"x.obj", "v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n"}}));
  const fs::path doc = write_file(dir, "apps/zip.ari", R"(meta: { name: Zip, min_libcvc: "0.0.0" }
data:
  m: m.glb
root:
  - text: hi
)");
  ASSERT_EQ(open("zip", doc), "open") << error("zip");
  const std::string at = "ui.shell.includes.zip.data.m";
  ASSERT_TRUE(pump_until(rt(), [&] {
    const std::string s = data_status(app, at);
    return s == "ready" || s == "error";
  }));
  EXPECT_EQ(data_status(app, at), "error") << "an OBJ inside a .glb is not read";
  const std::string why = val(app, DataStore::of(app)->resolve(at) + ".error");
  EXPECT_TRUE(contains(why, "m.glb") && contains(why, "ARIADNE_SHELL.md 4.12")) << why;
}

// A redirect renames what was fetched; a sandboxed load's file is checked by the name it arrives
// under, as a model reader picks its format by it.
class Redirecting : public cvc::net::HttpClient {
public:
  cvc::net::HttpResponse send(const cvc::net::HttpRequest &req) override {
    cvc::net::HttpResponse r;
    r.ok = true;
    r.status = 200;
    r.body = "v 0 0 0\n";
    r.canonical_url = req.url.substr(0, req.url.rfind('/')) + "/elsewhere.obj";
    return r;
  }
};
TEST(AriadneSandbox, ARedirectedDatasetIsCheckedByItsNewName) {
  cvc::app app;
  cvc::net::set_http_client(app, std::make_unique<Redirecting>());
  const std::shared_ptr<DataStore> store = DataStore::of(app);
  store->set_network(nullptr);
  DataSpec spec;
  spec.name = "m";
  spec.uri = "https://apps.example.org/m.glb";
  spec.sandbox = "remote:https://apps.example.org";
  const std::string node = store->bind("shell.includes.box", spec);
  ASSERT_TRUE(store->wait(node, 20.0) || data_status(app, node) == "error");
  EXPECT_EQ(data_status(app, node), "error");
  const std::string why = val(app, node + ".error");
  EXPECT_TRUE(contains(why, "elsewhere.obj") && contains(why, "ARIADNE_SHELL.md 4.12")) << why;
}

// A heightfield's DEM is a file the scene reads, checked as the others are.
TEST_F(MountFixture, AHeightfieldsDemIsChecked) {
  rt().set_scene_capable(true);
  write_file(dir, "apps/ground.npy", "\x93NUMPY");
  const fs::path doc = write_file(dir, "apps/dem.ari", R"(meta: { name: Dem, min_libcvc: "0.0.0" }
scene:
  nodes:
    - id: ground
      source: { heightfield: { generator: dem, file: ground.npy } }
root:
  - text: hi
)");
  const std::string status = open("dem", doc);
  if (contains(error("dem"), "gl.scene"))
    GTEST_SKIP() << "this host build refuses a scene before the sandbox looks: " << error("dem");
  EXPECT_EQ(status, "refused");
  EXPECT_TRUE(contains(error("dem"), "its scene's 'ground': 'ground.npy' is a .npy file"))
      << error("dem");
}

// docs/roadmap/ARIADNE_SHELL_SH17.md SH17-Q9 (SH17b): a shell that starts no sandbox process (a
// build without protobuf, where sandbox_processes_available() is false) runs a sandboxed document
// whose slot asks for a process of its own here, under SH12's sandbox, badged "not isolated". A
// build with sandbox processes takes the same path with SandboxOptions::available off. Its slot
// left at in process (the setting off), no badge.
TEST(AriadneSandbox, WithoutSandboxProcessesItRunsHereBadgedNotIsolated) {
  const TempPath dir("ariadne_sandbox_not_isolated");
  const fs::path shell = write_file(dir, "shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    processes: { bind: settings.processes }
)");
  const fs::path doc =
      write_file(dir, "apps/boxed.ari", R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
init: |
  (state-set "ran" 1)
  (state-set "copied" (if (has? "clipboard-set") "yes" "no"))
root:
  - window: Boxed
    id: main
    children:
      - text: hello
)");
  for (const bool own : {true, false}) {
    SCOPED_TRACE(own ? "processes: own" : "in process");
    cvc::app app;
    NullBackend be;
    AppRuntime art(app, "ui.shell");
    art.set_backend(be);
    SandboxOptions o;
    if (sandbox_processes_available())
      o.available = false; // as a build without protobuf is
    EXPECT_FALSE(o.available);
    art.runtime().set_sandbox_options(o);
    cvc::state &tree = cvc::state::instance(app);
    tree("ui.shell.settings.processes.own").value(own ? "1" : "0");
    art.load(shell.string());
    tree("ui.shell.apps.boxed.uri").value(doc.generic_string());
    ASSERT_TRUE(
        pump_until(art.runtime(), [&] { return val(app, "ui.shell.apps.boxed.status") == "open"; }))
        << val(app, "ui.shell.apps.boxed.status") << ": " << val(app, "ui.shell.apps.boxed.error");
    EXPECT_EQ(val(app, "ui.shell.includes.boxed.ran"), "1") << "its init: ran in this process";
    EXPECT_EQ(val(app, "ui.shell.includes.boxed.copied"), "no") << "under SH12's sandbox";
    EXPECT_EQ(art.runtime().sandbox_process("ui.shell.includes.boxed"), nullptr);
    EXPECT_EQ(val(app, "ui.shell.apps.boxed.badge"), own ? "not isolated" : "");
  }
  fs::remove_all(dir);
}

// --- IO-1b (tee:) ---

// IO-1b (review io1b-tee-sandbox-2): a document's tee: is checked once, in its own scope, when it
// loads. A sandboxed module that sends on its parent's teed channel, through the channel its load:
// granted, gets the parent's copies; its send, close and stats are never refused for them.
TEST(AriadneSandbox, AModuleSendingThroughAGrantGetsItsParentsCopies) {
  const TempPath dir("ariadne_sandbox_tee_grant");
  write_file(dir, "tool.ari", "root:\n  - text: tool\n");
  const fs::path doc = write_file(dir, "doc.ari",
                                  "meta: { name: Doc, min_libcvc: \"0.0.0\" }\n"
                                  "channels:\n"
                                  "  - {channel: out, tee: [log]}\n"
                                  "  - {channel: log}\n"
                                  "root:\n"
                                  "  - load: tool.ari\n"
                                  "    as: box\n"
                                  "    channels: {out: out}\n");
  cvc::app app;
  NullBackend be;
  AppRuntime art(app, "shell");
  art.set_backend(be);
  for (const std::string &w : art.load(doc.string()))
    EXPECT_FALSE(contains(w, "tee")) << w;
  art.runtime().render(); // wires the load's grant (its channels: link to the parent's `out`)
  art.runtime().render();
  const std::string box = "shell.includes.box";
  ASSERT_EQ(set_scope_principal(app, box, as("file:/tmp/apps")), "");
  EXPECT_EQ(run_in(art, box, R"((state-set "got"
      (try (begin (msg-send "out" "x")
                  (json-encode (list (get-attr (msg-stats "out") "copies"))))
           (catch (PermissionError e) (get-attr e "message")))))"),
            "");
  EXPECT_EQ(val(app, box + ".got"), "[1]");
  EXPECT_EQ(run_in(art, "shell", R"((state-set "counts"
      (json-encode (list (msg-pending "out") (msg-pending "log")))))"),
            "");
  EXPECT_EQ(val(app, "shell.counts"), "[1,1]") << "the send, and its copy in the parent's log";
  clear_scope_principal(app, box);
}

// ... and a sandboxed document's own '/' copy is left out when it loads, named, while its sends
// and its other copies go on (a sandboxed program never names a '/' channel).
TEST(AriadneSandbox, ASandboxedDocumentsGlobalCopyIsLeftOutWhenItLoads) {
  const TempPath dir("ariadne_sandbox_tee_global");
  const fs::path doc = write_file(dir, "doc.ari",
                                  "meta: { name: Doc, min_libcvc: \"0.0.0\" }\n"
                                  "channels:\n"
                                  "  - {channel: out, tee: [/bus, log]}\n"
                                  "  - {channel: log}\n"
                                  "  - {channel: bus, global: true}\n"
                                  "root:\n"
                                  "  - text: hi\n");
  cvc::app app;
  ASSERT_EQ(set_scope_principal(app, "boxdoc", as("file:/tmp/apps")), "");
  {
    NullBackend be;
    AppRuntime art(app, "boxdoc");
    art.set_backend(be);
    std::string warned;
    for (const std::string &w : art.load(doc.string()))
      if (contains(w, "tee"))
        warned += w + "\n";
    EXPECT_TRUE(contains(warned, "'/bus' is left out")) << warned;
    EXPECT_TRUE(contains(warned, "file:/tmp/apps")) << warned;
    EXPECT_FALSE(contains(warned, "'log'")) << warned;
    EXPECT_EQ(run_in(art, "boxdoc", R"((state-set "got"
      (try (begin (msg-send "out" "x")
                  (json-encode (list (msg-pending "out") (msg-pending "log")
                                     (get-attr (msg-stats "out") "copies"))))
           (catch (PermissionError e) (get-attr e "message")))))"),
              "");
    EXPECT_EQ(val(app, "boxdoc.got"), "[1,1,1]");
    EXPECT_EQ(app.exec_scheduler().pending_message_count("bus"), 0u);
  }
  clear_scope_principal(app, "boxdoc");
}

// --- S2c (F2) ---

// R2b SF-1, ItSeesAndStopsOnlyItsOwnProcesses' for the priority verbs (S3d.2): since S2c the core
// set-priority and get-priority reach a pid the caller's owner may see. A sandboxed program's
// (set-priority pid p) and (get-priority pid) of another's process raise PermissionError, as its
// kill does, and the shell's process keeps its priority; its own it may change and read. Before,
// the box lowered the shell's process and read its priority.
TEST(AriadneSandbox, F2_ItSetsAndGetsOnlyItsOwnProcessesPriorities) {
  cvc::app app;
  Loaded doc(app, "shell", "priorities");
  AppRuntime &art = doc.art;
  const std::string box = "shell.includes.box";
  ASSERT_EQ(set_scope_principal(app, box, as("remote:https://apps.example.org")), "");
  LaneProcess shell;
  shell.program = "(begin (state-set \"pid\" (self-pid)) (while t (sleep 0.01)))";
  shell.name = "shell-loop";
  shell.scope = "shell";
  art.runtime().start_process(std::move(shell));
  LaneProcess own;
  own.program = "(begin (state-set \"pid\" (self-pid)) (while t (sleep 0.01)))";
  own.name = "box-loop";
  own.scope = box;
  art.runtime().start_process(std::move(own));
  for (int i = 0; i < 50 && (val(app, "shell.pid").empty() || val(app, box + ".pid").empty()); ++i)
    art.drain();
  const std::string theirs = val(app, "shell.pid"), mine = val(app, box + ".pid");
  ASSERT_FALSE(theirs.empty());
  ASSERT_FALSE(mine.empty());
  const auto base_of = [&](const std::string &pid) {
    EXPECT_EQ(
        run_in(art, "shell", "(state-set \"base\" (get-attr (get-priority " + pid + ") \"base\"))"),
        "");
    return val(app, "shell.base");
  };
  const std::string before = base_of(theirs);
  ASSERT_NE(before, "");
  ASSERT_NE(before, "19");
  for (const std::string &call :
       {"(set-priority " + theirs + " 19)", "(get-priority " + theirs + ")"}) {
    const std::string verb = call.substr(1, call.find(' ') - 1);
    const std::string how = run_in(art, box, call);
    EXPECT_TRUE(contains(how, "PermissionError: " + verb + ": process " + theirs +
                                  " is not this sandboxed document's"))
        << call << " -> " << how;
  }
  for (int i = 0; i < 3; ++i)
    art.drain();
  EXPECT_EQ(base_of(theirs), before) << "the box changed the shell's process's priority";
  ASSERT_EQ(run_in(art, box,
                   "(begin (state-set \"set\" (set-priority " + mine +
                       " 19)) (state-set \"base\" (get-attr (get-priority " + mine +
                       ") \"base\")))"),
            "");
  EXPECT_EQ(val(app, box + ".set"), "true") << "its own it may";
  EXPECT_EQ(val(app, box + ".base"), "19");
}

// R2b SF-1 with a host's foreign_pid (ari-sandbox's, sandbox_programs.cpp): a pid the program's
// scheduler does not have, which the host calls another's, raises PermissionError for a
// sandboxed program's set-priority and get-priority, as for its kill; one it does not is unknown,
// #f and nil, as before. Before, the foreign pid was unknown too.
TEST(AriadneSandbox, F2_AForeignPidsPriorityIsRefused) {
  namespace se = cvc::state_exec;
  cvc::app app;
  ASSERT_EQ(set_scope_principal(app, "doc.includes.box", as("file:/tmp/apps")), "");
  se::channel_policy channels;
  se::document_scope document;
  constexpr std::int64_t kForeign = 900001, kUnknown = 900002;
  ProgramHost::Hooks hooks;
  hooks.foreign_pid = [](std::int64_t pid) { return pid == kForeign; };
  ProgramHost host(app, "doc", "owner#1", &channels, &document, std::move(hooks));
  se::async_scheduler &sched = app.exec_scheduler();
  const std::string box = "doc.includes.box";
  // Runs `program` at the box to its end: "" or how it failed.
  const auto run = [&](const std::string &program) {
    // The context outlives the program: its natives point into it.
    const std::shared_ptr<ProgramContext> pc =
        host.make_context(box, sched, app.exec_async_host(), std::nullopt,
                          std::make_shared<const NotifyScope>(), nullptr, nullptr, nullptr);
    se::execute_options opts;
    opts.env = pc->env;
    opts.owner = host.owner();
    opts.owner_root = host.root();
    opts.root_path = box;
    const int pid = sched.execute(program, opts);
    sched.sync_run(100000, 5.0);
    const std::optional<se::process_info> info = sched.get_process_info(pid);
    std::string how;
    if (info && info->status == se::process_status::failed)
      how = se::exception_summary(sched.get_exit_exception(pid).value_or(se::value_t()));
    else if (!info || info->status != se::process_status::terminated)
      how = "did not end: " + sched.get_exit_error(pid).value_or("?");
    sched.reap(pid);
    return how;
  };
  const std::string foreign = std::to_string(kForeign), unknown = std::to_string(kUnknown);
  for (const std::string &call :
       {"(set-priority " + foreign + " 19)", "(get-priority " + foreign + ")"}) {
    const std::string verb = call.substr(1, call.find(' ') - 1);
    const std::string how = run(call);
    EXPECT_TRUE(contains(how, "PermissionError: " + verb + ": process " + foreign +
                                  " is not this sandboxed document's"))
        << call << " -> " << how;
  }
  ASSERT_EQ(run("(begin (state-set \"set\" (set-priority " + unknown +
                " 19)) (state-set \"get\" (is-null (get-priority " + unknown + "))))"),
            "");
  EXPECT_EQ(val(app, box + ".set"), "false");
  EXPECT_EQ(val(app, box + ".get"), "true");
}

} // namespace
