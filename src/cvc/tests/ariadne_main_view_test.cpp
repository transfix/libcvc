// An application's scene in the main view (docs/roadmap/ARIADNE_SHELL.md 4.4, SH6), on the GL-free
// path: an AppRuntime with a scene adapter that records what it is told (a host with gl.scene) or
// with none (ari's terminals). Checked: the front application is drawn in the main view and its
// scene window hidden; another taking the main view sends it back; its menu's Show in the main
// view / Show in a window; Escape held a second sends it back and a tap does not; a request without
// request.main_view, or refused, leaves it in its window; only an application with a scene can be
// in front, and without gl.scene none can, refused by name while the shell runs on; view: main on
// a load: and on a mounts: entry; a press on the main view gives the front application the focus
// and the Settings' scene. The cvcGL side (its own viewport into the frame, the camera and the
// world kept) is cvcgl_ariadne_main_view.
#include "temp_path.h"

#include <algorithm>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/input.h>
#include <cvc/ariadne/main_window.h>
#include <cvc/ariadne/scene_adapter.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/core/notify.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace cvc::ariadne;
namespace fs = std::filesystem;

namespace {

// A backend that draws nothing and records what the walk hands it: the main window, the windows
// and the menu items. It opens every menu, and picks the menu item whose label is `click`. It says
// which window has the focus as ImGui does: `focus`, by title ("" none).
struct RecordingBackend : Backend {
  std::vector<MainWindowDraw> drawn;
  std::vector<std::string> windows, items;
  std::string click, focus;
  bool focused_now = false;

  Capabilities capabilities() const override {
    Capabilities c;
    c.windows = true;
    c.menubar = true;
    c.color = true;
    c.bitmap = true;
    return c;
  }
  void begin_frame() override {
    drawn.clear();
    windows.clear();
    items.clear();
  }
  void draw_main_window(const MainWindowDraw &mw) override { drawn.push_back(mw); }
  bool begin_main_menu_bar() override { return true; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return true; }
  void end_menu() override {}
  bool begin_window(const char *title, const char *, const Size &, float, bool *) override {
    windows.emplace_back(title);
    focused_now = !focus.empty() && focus == title;
    return true;
  }
  void end_window() override { focused_now = false; }
  bool reports_focus() const override { return true; }
  bool window_focused() const override { return focused_now; }
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *) override {}
  void text_value(const char *, const std::string &) override {}
  void separator() override {}
  BoolEdit checkbox(const char *, bool) override { return {}; }
  IntEdit slider_int(const char *, const char *, int, int, int) override { return {}; }
  DoubleEdit slider_double(const char *, const char *, double, double, double,
                           const char *) override {
    return {};
  }
  IndexEdit combo(const char *, int, const std::vector<std::string> &) override { return {}; }
  StringEdit input_text(const char *, const char *, const std::string &current, bool) override {
    StringEdit e;
    e.value = current;
    return e;
  }
  bool button(const char *) override { return false; }
  bool menu_item_action(const char *label) override {
    items.emplace_back(label);
    if (click.empty() || click != label)
      return false;
    click.clear();
    return true;
  }
  BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  bool has_window(const std::string &t) const {
    return std::find(windows.begin(), windows.end(), t) != windows.end();
  }
  bool has_item(const std::string &t) const {
    return std::find(items.begin(), items.end(), t) != items.end();
  }
};

// A host with gl.scene that records what it is told: the mounts it realized, the one in the main
// view, and whether the document's own main view is drawn. `own_only`: it draws only the
// document's own scene, as arigl --terminal's TerminalScene does.
struct FrontScene : SceneAdapter {
  bool own_only = false;
  bool draws_mounts() const override { return !own_only; }
  std::set<std::string> mounts;
  std::string front;
  std::vector<std::string> fronts; // each show_front
  bool main_view = true;
  void realize(const Scene &, const std::string &, std::vector<std::string> *) override {}
  bool realize_mount(const std::string &id, const Scene &, const std::vector<Scene> &,
                     const std::string &, std::vector<std::string> *) override {
    if (own_only)
      return false;
    mounts.insert(id);
    return true;
  }
  void clear_mount(const std::string &id) override {
    mounts.erase(id);
    if (front == id)
      front.clear();
  }
  bool show_front(const std::string &id) override {
    if (!id.empty() && !mounts.count(id))
      return false;
    if (id != front)
      fronts.push_back(id);
    front = id;
    return true;
  }
  void show_main_view(bool on) override { main_view = on; }
  void sync_visibility(cvc::app &) override {}
  void tick() override {}
};

fs::path write_doc(const fs::path &dir, const std::string &name, const std::string &text) {
  fs::create_directories(dir);
  const fs::path p = dir / name;
  std::ofstream(p, std::ios::binary) << text;
  return p;
}

std::string peek(cvc::app &app, const std::string &path) {
  const cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? const_cast<cvc::state *>(n)->value() : std::string();
}

void put(cvc::app &app, const std::string &path, const std::string &value) {
  cvc::state::instance(app)(path).value(value);
}

bool posted(cvc::app &app, const std::string &part) {
  for (const cvc::notification_entry &e : cvc::notifications(app))
    if (e.text.find(part) != std::string::npos)
      return true;
  return false;
}

// An application with a scene, its name `who`, which may ask for the main view.
const char *const kSceneApp = R"(meta: { name: "{who}", min_libcvc: "0.0.0" }
requires:
  - {name: request.main_view, optional: true}
scene:
  nodes:
    - { node: box, source: { primitive: cube } }
root:
  - text: "{who}"
)";
// One without a scene.
const char *const kPlainApp = R"(meta: { name: Plain, min_libcvc: "0.0.0" }
root:
  - text: plain
)";
// The shell: a front: key, the main window's settings (override always unless a test says so), a
// slot granting request.main_view, and a static load: that opens in the main view when asked.
const char *const kShellDoc = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
front: shell.front
main_window:
  bind: shell.settings.main_window
  show: color
  override: always
root:
  - mounts: shell.apps
    grants: [extend.tray, extend.settings, request.main_view]
)";

struct Shell {
  fs::path dir;
  cvc::app app;
  FrontScene scene;
  std::unique_ptr<AppRuntime> art;
  RecordingBackend be;
  std::string scene_uri, plain_uri;
  // `gl`: a host with a scene adapter (arigl), else none (ari). `own_only`: that adapter draws
  // only the document's own scene (arigl --terminal).
  Shell(const std::string &name, bool gl = true, const std::string &doc = kShellDoc,
        bool own_only = false)
      : dir(cvc_test::own_temp_path(name)) {
    fs::remove_all(dir);
    scene.own_only = own_only;
    scene_uri = write_doc(dir, "scene.ari", kSceneApp).generic_string();
    plain_uri = write_doc(dir, "plain.ari", kPlainApp).generic_string();
    const fs::path shell = write_doc(dir, "shell.ari", doc);
    art = std::make_unique<AppRuntime>(app, "ui.shell", gl ? &scene : nullptr);
    art->set_backend(be);
    art->load(shell.string()); // a static load: of the scene app warns that request.main_view is
                               // not granted it (optional): expected
  }
  ~Shell() {
    art.reset();
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  Runtime &rt() { return art->runtime(); }
  void frame() {
    rt().render();
    art->drain();
  }
  template <class Pred> bool until(Pred pred, int frames = 200) {
    for (int i = 0; i < frames; ++i) {
      frame();
      if (pred())
        return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }
  bool open(const std::string &as, const std::string &uri) {
    put(app, "ui.shell.shell.apps." + as + ".uri", uri);
    put(app, "ui.shell.shell.apps." + as + ".args.who", as);
    return until([&] { return peek(app, "ui.shell.shell.apps." + as + ".status") == "open"; });
  }
  bool open_scene(const std::string &as) {
    return open(as, scene_uri) && until([&] { return scene_of(as) == "1"; });
  }
  std::string sub(const std::string &as) { return "ui.shell.includes." + as; }
  std::string scene_of(const std::string &as) { return peek(app, sub(as) + ".ariadne.scene"); }
  std::string front() { return peek(app, "ui.shell.shell.front"); }
  // A program of the shell's, run to its end: "" or why it failed.
  std::string run(const std::string &program) {
    bool ended = false;
    std::string how;
    art->run_program(program, [&](const std::string &h) {
      ended = true;
      how = h;
    });
    return until([&] { return ended; }) ? how : "timed out";
  }
  // A program of application `as`'s own (its scope), run to its end.
  std::string run_in(const std::string &as, const std::string &program) {
    bool ended = false;
    std::string how = "unset";
    LaneProcess p;
    p.program = program;
    p.name = "sh6";
    p.scope = sub(as);
    p.done = [&](const std::string &h) {
      ended = true;
      how = h;
    };
    rt().start_process(std::move(p));
    return until([&] { return ended; }) ? how : "timed out";
  }
  std::string ask(const std::string &as) {
    const std::string how = run_in(as, "(state-set \"answer\" (app-request-view \"main\"))");
    return how.empty() ? peek(app, sub(as) + ".answer") : how;
  }
};

} // namespace

// (app-view AS "main") puts the application in the main view: the host draws its scene there, its
// scene window hides (ariadne.scene "main"), the main window draws nothing and the document's own
// main view stops. Another one put there sends it back to its window; "window" gives it back.
TEST(AriadneMainView, TheFrontApplicationIsDrawnInTheMainView) {
  Shell s("ariadne_main_view_front");
  // The default main window is the shell's own 3D scene, so its main view is drawn until an
  // application takes it.
  put(s.app, "ui.shell.shell.settings.main_window.show", "scene");
  ASSERT_TRUE(s.open_scene("a"));
  ASSERT_TRUE(s.open_scene("b"));
  s.frame();
  EXPECT_TRUE(s.be.has_window("a")) << "its scene window";
  EXPECT_EQ(s.be.drawn.size(), 1u) << "the default main window";
  EXPECT_EQ(s.rt().front_scope(), "");
  EXPECT_TRUE(s.scene.main_view) << "the shell's own scene in the main view";

  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
  EXPECT_EQ(s.front(), "a");
  EXPECT_EQ(s.scene.front, s.sub("a")) << "the host draws a's scene in the main view";
  EXPECT_EQ(s.rt().front_scope(), s.sub("a"));
  EXPECT_EQ(s.rt().front_scene(), s.sub("a"));
  EXPECT_FALSE(s.scene.main_view) << "the shell's own main view is not drawn under it";
  s.frame();
  EXPECT_FALSE(s.be.has_window("a")) << "its scene window is hidden while it is in front";
  EXPECT_TRUE(s.be.has_window("b"));
  EXPECT_TRUE(s.be.drawn.empty()) << "the main window draws nothing under it";
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.main_window.shows"), "front");
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.apps.a.front"), "1");

  ASSERT_EQ(s.run("(app-view \"b\" \"main\")"), "");
  ASSERT_TRUE(s.until([&] { return s.scene_of("b") == "main"; }));
  EXPECT_EQ(s.scene_of("a"), "1") << "a is back in its window";
  EXPECT_EQ(s.scene.front, s.sub("b"));
  s.frame();
  EXPECT_TRUE(s.be.has_window("a"));
  EXPECT_FALSE(s.be.has_window("b"));

  ASSERT_EQ(s.run("(app-view \"b\" \"window\")"), "");
  ASSERT_TRUE(s.until([&] { return s.scene_of("b") == "1"; }));
  EXPECT_EQ(s.front(), "");
  EXPECT_EQ(s.scene.front, "");
  EXPECT_TRUE(s.scene.main_view) << "the shell's own main view draws again";
  s.frame();
  EXPECT_EQ(s.be.drawn.size(), 1u) << "and the default main window";
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.main_window.shows"), "scene");
  const std::vector<std::string> want = {s.sub("a"), s.sub("b"), ""};
  EXPECT_EQ(s.scene.fronts, want);

  // Closing the one in front lets the main view go.
  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  ASSERT_TRUE(s.until([&] { return s.scene.front == s.sub("a"); }));
  cvc::state::instance(s.app)("ui.shell.shell.apps").removeChild("a");
  ASSERT_TRUE(s.until([&] { return s.scene.front.empty(); }));
  EXPECT_EQ(s.front(), "");
  EXPECT_TRUE(s.scene.main_view);
}

// Its menu offers the other place, the user's choice whatever the override says; an application
// without a scene, or a document without a front: key, offers neither.
TEST(AriadneMainView, TheApplicationMenuMovesIt) {
  Shell s("ariadne_main_view_menu");
  ASSERT_TRUE(s.open_scene("a"));
  ASSERT_TRUE(s.open("p", s.plain_uri));
  put(s.app, "ui.shell.shell.settings.main_window.override", "never");
  s.frame();
  EXPECT_TRUE(s.be.has_item("Show in the main view"));
  EXPECT_FALSE(s.be.has_item("Show in a window"));
  EXPECT_TRUE(s.be.has_item("Close Plain")) << "the plain application's menu is there";
  s.be.click = "Show in the main view";
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; })) << "never does not gate the user";
  s.frame();
  EXPECT_TRUE(s.be.has_item("Show in a window"));
  EXPECT_FALSE(s.be.has_item("Show in the main view"))
      << "only the scene application offers it, and a is in front";
  for (int i = 0; i < 3; ++i)
    s.frame();
  EXPECT_EQ(s.front(), "a") << "the user's choice is never sent back";
  s.be.click = "Show in a window";
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "1"; }));
  EXPECT_EQ(s.front(), "");

  // No front: key, no items.
  Shell n("ariadne_main_view_menu_no_front", true, R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: shell.apps
)");
  ASSERT_TRUE(n.open_scene("a"));
  n.frame();
  EXPECT_TRUE(n.be.has_item("Close a"));
  EXPECT_FALSE(n.be.has_item("Show in the main view"));
}

// Escape held for a second sends the front application back to its window, whatever anything
// binds; a tap, and its auto-repeat, does not.
TEST(AriadneMainView, EscapeHeldForASecondSendsItBack) {
  Shell s("ariadne_main_view_escape");
  ASSERT_TRUE(s.open_scene("a"));
  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
  double t = 100.0;
  const auto at = [&](double seconds) {
    t = seconds;
    s.rt().set_frame_clock(t);
    s.frame();
  };
  InputEvent down;
  down.kind = InputEvent::Kind::KeyDown;
  down.key = "Escape";
  InputEvent up = down;
  up.kind = InputEvent::Kind::KeyUp;
  InputEvent repeat = down;
  repeat.repeat = true;

  // A tap: down and up a fifth of a second apart.
  at(100.0);
  s.rt().post_input(down);
  at(100.1);
  at(100.3);
  s.rt().post_input(up);
  at(101.5);
  at(102.0);
  EXPECT_EQ(s.front(), "a") << "a tap does not send it back";

  // Held, its auto-repeat coming in: back after a second, not before.
  s.rt().post_input(down);
  at(103.0);
  s.rt().post_input(repeat);
  at(103.5);
  s.rt().post_input(repeat);
  at(103.9);
  EXPECT_EQ(s.front(), "a") << "under a second";
  at(104.05);
  EXPECT_EQ(s.front(), "") << "held a second";
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "1"; }));
  // Still held: one a hold.
  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
  at(106.0);
  EXPECT_EQ(s.front(), "a") << "the same hold sends back no more";
  s.rt().post_input(up);
  at(106.5);
  s.rt().set_frame_clock(std::nullopt);
}

// A request without request.main_view, or one the override refuses, leaves it in its window.
TEST(AriadneMainView, ARequestWithoutTheTokenOrRefusedLeavesItInItsWindow) {
  {
    Shell s("ariadne_main_view_untokened", true, R"(meta: { name: Shell, min_libcvc: "0.0.0" }
front: shell.front
main_window: { bind: shell.settings.main_window, show: color, override: always }
root:
  - mounts: shell.apps
)");
    ASSERT_TRUE(s.open_scene("a"));
    EXPECT_EQ(s.ask("a"), "refused") << "the slot grants only the defaults";
    for (int i = 0; i < 3; ++i)
      s.frame();
    EXPECT_EQ(s.front(), "");
    EXPECT_EQ(s.scene_of("a"), "1") << "it stays in its window";
    EXPECT_EQ(s.scene.front, "");
    EXPECT_TRUE(s.be.has_window("a"));
  }
  {
    Shell s("ariadne_main_view_refused");
    ASSERT_TRUE(s.open_scene("a"));
    put(s.app, "ui.shell.shell.settings.main_window.override", "never");
    EXPECT_EQ(s.ask("a"), "refused");
    for (int i = 0; i < 3; ++i)
      s.frame();
    EXPECT_EQ(s.scene_of("a"), "1") << "refused: it stays in its window";
    EXPECT_EQ(s.scene.front, "");
    // Granted, it is drawn in the main view.
    put(s.app, "ui.shell.shell.settings.main_window.override", "always");
    EXPECT_EQ(s.ask("a"), "granted");
    ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
    EXPECT_EQ(s.scene.front, s.sub("a"));
  }
}

// Only an application with a scene this host draws can be in front: app-view names why, a request
// is refused, and a front: key a program writes anyway goes back to empty, said why.
TEST(AriadneMainView, OnlyAnApplicationWithASceneTakesTheMainView) {
  Shell s("ariadne_main_view_plain");
  ASSERT_TRUE(s.open("p", s.plain_uri));
  s.frame();
  const std::string err = s.run("(app-view \"p\" \"main\")");
  EXPECT_NE(err.find("has no scene to show in the main view"), std::string::npos) << err;
  EXPECT_EQ(s.front(), "");
  put(s.app, "ui.shell.shell.front", "p");
  s.frame();
  EXPECT_EQ(s.front(), "") << "sent back at the next frame";
  EXPECT_TRUE(posted(s.app, "'p' cannot be in the main view: it has no scene"));
  put(s.app, "ui.shell.shell.front", "nobody");
  s.frame();
  EXPECT_EQ(s.front(), "");
  EXPECT_TRUE(posted(s.app, "'nobody' cannot be in the main view"));
}

// Without gl.scene (ari on FTXUI or tvision) nothing can be in the main view: an application with
// a scene is refused at mount (SH1), app-view and a request name gl.scene, a load:'s view: main is
// warned about, and the shell runs on with its main window's colour.
TEST(AriadneMainView, WithoutGlTheMainViewIsRefusedByName) {
  const std::string doc = std::string(kShellDoc) + "  - load: plain.ari\n    as: side\n";
  Shell s("ariadne_main_view_no_gl", /*gl=*/false, doc);
  put(s.app, "ui.shell.shell.apps.a.uri", s.scene_uri);
  ASSERT_TRUE(s.until([&] { return peek(s.app, "ui.shell.shell.apps.a.status") == "refused"; }));
  EXPECT_NE(peek(s.app, "ui.shell.shell.apps.a.error").find("gl.scene"), std::string::npos);
  ASSERT_TRUE(s.open("p", s.plain_uri));
  const std::string err = s.run("(app-view \"p\" \"main\")");
  EXPECT_NE(err.find("gl.scene"), std::string::npos) << err;
  EXPECT_EQ(s.ask("p"), "refused");
  put(s.app, "ui.shell.shell.front", "p");
  s.frame();
  EXPECT_EQ(s.front(), "");
  EXPECT_TRUE(posted(s.app, "the main view needs gl.scene"));
  s.frame();
  EXPECT_EQ(s.be.drawn.size(), 1u) << "the shell runs on, its main window drawn";
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.main_window.shows"), "color");
  EXPECT_FALSE(s.be.has_item("Show in the main view"));
}

// A host whose adapter draws only its document's own scene (arigl --terminal: TerminalScene) has
// gl.scene, but draws no application's scene: one with a scene is refused at mount, named, and a
// load:'s, which runs without its scene, cannot take the main view, said why.
TEST(AriadneMainView, AHostThatDrawsOnlyItsOwnSceneShowsNoApplicationInFront) {
  const std::string doc = std::string(kShellDoc) + "  - load: scene.ari\n    as: side\n";
  Shell s("ariadne_main_view_own_scene", /*gl=*/true, doc, /*own_only=*/true);
  put(s.app, "ui.shell.shell.apps.a.uri", s.scene_uri);
  ASSERT_TRUE(s.until([&] { return peek(s.app, "ui.shell.shell.apps.a.status") == "refused"; }));
  const std::string why = peek(s.app, "ui.shell.shell.apps.a.error");
  EXPECT_NE(why.find("a mounted scene"), std::string::npos) << why;
  ASSERT_TRUE(s.open("p", s.plain_uri));
  s.frame();
  EXPECT_NE(s.scene_of("side"), "1") << "the load:'s scene is not drawn";
  const std::string err = s.run("(app-view \"side\" \"main\")");
  EXPECT_NE(err.find("draws no application's scene"), std::string::npos) << err;
  EXPECT_EQ(s.front(), "");
  EXPECT_TRUE(s.scene.mounts.empty());
  EXPECT_FALSE(s.be.has_item("Show in the main view"));
}

// view: main on a mounts: entry puts it in front as it opens, and on a load: once; the entry's
// view follows where it is, and writing it moves it.
TEST(AriadneMainView, ViewMainPutsItInFrontAsItOpens) {
  {
    Shell s("ariadne_main_view_entry");
    put(s.app, "ui.shell.shell.apps.a.view", "main");
    ASSERT_TRUE(s.open("a", s.scene_uri));
    ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
    EXPECT_EQ(s.front(), "a");
    ASSERT_TRUE(s.open_scene("b"));
    put(s.app, "ui.shell.shell.apps.b.view", "main");
    ASSERT_TRUE(s.until([&] { return s.scene_of("b") == "main"; }));
    EXPECT_EQ(peek(s.app, "ui.shell.shell.apps.a.view"), "window") << "a's entry follows it";
    put(s.app, "ui.shell.shell.apps.b.view", "window");
    ASSERT_TRUE(s.until([&] { return s.scene_of("b") == "1"; }));
    EXPECT_EQ(s.front(), "");
  }
  {
    const std::string doc = std::string(kShellDoc) +
                            "  - load: scene.ari\n    as: st\n    args: { who: st }\n"
                            "    view: main\n";
    Shell s("ariadne_main_view_load", true, doc);
    ASSERT_TRUE(s.until([&] { return s.scene_of("st") == "main"; }));
    EXPECT_EQ(s.front(), "st");
    ASSERT_EQ(s.run("(app-view \"st\" \"window\")"), "");
    for (int i = 0; i < 4; ++i)
      s.frame();
    EXPECT_EQ(s.front(), "") << "a load:'s view: main applies once";
  }
}

// A press on the main view gives the front application the keyboard focus (ariadne.focus) and the
// Settings' scene (ariadne.scene_focus); a window of an application with a scene, taking the focus,
// takes the Settings' scene.
TEST(AriadneMainView, APressOnTheMainViewFocusesTheFrontApplication) {
  Shell s("ariadne_main_view_focus");
  ASSERT_TRUE(s.open_scene("a"));
  ASSERT_TRUE(s.open_scene("b"));
  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.scene_focus"), "");
  InputEvent press;
  press.kind = InputEvent::Kind::MouseButtonDown;
  press.button = 0;
  s.rt().post_input(press);
  s.frame();
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "includes.a");
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.scene_focus"), "includes.a");
  s.be.focus = "b"; // b's scene window takes the focus
  s.frame();
  s.frame();
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.scene_focus"), "includes.b");
  InputEvent ui = press; // a press the UI took (a menu) moves neither
  ui.ui = true;
  s.be.focus.clear();
  s.rt().post_input(ui);
  s.frame();
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.scene_focus"), "includes.b");
}
