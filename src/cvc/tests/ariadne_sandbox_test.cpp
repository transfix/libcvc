// The sandbox around a document from a file or the network (docs/roadmap/ARIADNE_SHELL.md 4.12,
// SH12): each refusal, named, and a busy sandboxed mount held to its budget while the shell's frame
// holds. A program "runs as" a principal when its scope has one recorded (principal.h), as the
// shell's Runtime records one for each mounts: entry; the mount tests open real entries.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/data.h> // register_data_generator: a made dataset
#include <cvc/ariadne/media.h>
#include <cvc/ariadne/net_host.h> // enable_net: the network verbs, sandboxed
#include <cvc/ariadne/principal.h>
#include <cvc/ariadne/sandbox.h>
#include <cvc/core/app.h>
#include <cvc/core/notify.h>
#include <cvc/net/http_client.h> // have_http_backend
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h> // list_processes: a box's live processes
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace fs = std::filesystem;
using namespace cvc::ariadne;

// A backend that draws nothing: the mounts reconcile as the tree is walked.
struct NullBackend : Backend {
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
  void text_value(const char *, const std::string &) override {}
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
      : dir(fs::temp_directory_path() / ("ariadne_sandbox_doc_" + tag)), art(app, prefix) {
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
  for (const char *ok : {"a.ari", "a.aria", "p.png", "p.JPG", "p.jpeg", "m.glb", "m.off", "v.rawiv",
                         "v.mrc", "c.contour", "c.ser", "c.cvcc", "g.vgr", "t.json", "mol.pdb",
                         "clip.mp4", "https://x.org/a/terrain.json#sha256=ab"})
    EXPECT_EQ(sandbox_format_refusal(ok), "") << ok;
  for (const char *off : {"m.obj", "m.vtk", "m.ply", "m.stl", "m.fbx", "v.raw", "p.gif", "p.tiff",
                          "a.zip", "a.yaml", "s.svg", "clip.webm"}) {
    const std::string why = sandbox_format_refusal(off);
    EXPECT_TRUE(contains(why, off) && contains(why, "ARIADNE_SHELL.md 4.12")) << off << ": " << why;
  }
  EXPECT_EQ(sandbox_format_refusal("v.rawiv", "volume"), "");
  EXPECT_EQ(sandbox_format_refusal("t.json", "heightfield"), "");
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
  const fs::path dir = fs::temp_directory_path() / "ariadne_sandbox_files";
  fs::remove_all(dir);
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
  for (const char *verb : {"kill", "pause", "resume"}) {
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
  void SetUp() override {
    dir = fs::temp_directory_path() /
          ("ariadne_sandbox_" +
           std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    fs::remove_all(dir);
    const fs::path shell = write_file(dir, "shell.ari", kShellDoc);
    art = std::make_unique<AppRuntime>(app, "ui.shell");
    art->set_backend(be);
    art->load(shell.string());
  }
  void TearDown() override {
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
// windows' and the bell's) are not a mount's to name at all. The shell's own reach both.
TEST_F(MountFixture, ABareNameReachesAHostHandlerOnlyWhenGranted) {
  int quits = 0;
  art->on("quit", [&] { ++quits; });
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
  // `quit` from the mount, not granted: refused, named on the feed.
  ASSERT_TRUE(rt().run_program_in_mount("bare", "quit", {}));
  frames(3);
  EXPECT_EQ(quits, 0);
  EXPECT_TRUE(posted(app, "quit: a sandboxed document"));
  // From the shell's own scope it runs.
  rt().run_program("quit", {});
  frames(3);
  EXPECT_EQ(quits, 1);
  // Granted by name (the entry's verbs:), a mount's reaches it too.
  cvc::state::instance(app)("ui.shell.apps.granted.verbs").value("quit");
  ASSERT_EQ(open("granted", doc), "open") << error("granted");
  ASSERT_TRUE(rt().run_program_in_mount("granted", "quit", {}));
  frames(3);
  EXPECT_EQ(quits, 2);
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
  const fs::path dir = fs::temp_directory_path() / "ariadne_sandbox_media";
  fs::remove_all(dir);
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
  std::uint64_t most_steps = 0;
  double most_time = 0.0;
  std::vector<double> frames;
  pump_until(rt(), [&] { return !rt().mounts().empty() && rt().mounts()[0].steps > 0; });
  const int frames0 = std::atoi(val(app, "ui.shell.frames").c_str());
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
        most_time = std::max(most_time, m.time);
        EXPECT_EQ(m.principal.rfind("file:", 0), 0u) << m.principal;
      }
  }
  EXPECT_LE(most_steps, budget.steps + 64u) << "a frame's steps are its budget's";
  EXPECT_GT(most_steps, 0u);
  EXPECT_LE(most_time, budget.time + 0.010) << "and its time, give or take a step";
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

} // namespace
