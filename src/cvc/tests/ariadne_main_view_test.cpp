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
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace cvc::ariadne;
namespace fs = std::filesystem;

namespace {

// A backend that draws nothing and records what the walk hands it: the main window, the windows
// and the menu items. It opens every menu, and picks the menu item whose label holds `click` (in
// the menu titled `click_in`, when that is set), and the button labelled `press`. It says which
// window has the focus as ImGui does: `focus`, by title ("" none); focus_next_window makes the
// next window begun the focused one, and focus_main_view leaves none (ARIADNE_SHELL_SH20.md 5.7).
// With `focus_appearing`, a window begun that was not begun the frame before takes the focus, as
// ImGui's does unless it is begun unfocused (NoFocusOnAppearing).
struct RecordingBackend : Backend {
  std::vector<MainWindowDraw> drawn;
  std::vector<std::string> windows, items, marked;
  std::string click, click_in, focus, press;
  bool focused_now = false;
  // SH20 5.7 the focus calls, by the window each applied to: "focus:T", "lift:T", "unfocused:T";
  // "main" for focus_main_view.
  std::vector<std::string> log;
  bool focus_next = false, lift_next = false, unfocused_next = false;
  bool focus_appearing = false;
  std::set<std::string> begun_before; // the windows begun the frame before
  std::vector<std::string> menu_stack;
  // §5.13 a picture's full screen: `picture` clicks the next one that opens it, `leave` exits.
  bool picture = false, leave = false, in_view = false;

  Capabilities capabilities() const override {
    Capabilities c;
    c.windows = true;
    c.menubar = true;
    c.color = true;
    c.bitmap = true;
    c.fullscreen_view = true;
    return c;
  }
  void begin_frame() override {
    drawn.clear();
    begun_before = std::set<std::string>(windows.begin(), windows.end());
    windows.clear();
    items.clear();
    marked.clear();
    menu_stack.clear();
  }
  void draw_main_window(const MainWindowDraw &mw) override { drawn.push_back(mw); }
  bool begin_main_menu_bar() override { return true; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *label) override {
    menu_stack.emplace_back(label);
    return true;
  }
  bool begin_menu_with(const char *label, const MenuItemLook &look) override {
    if (look.attention)
      marked.emplace_back(label);
    return begin_menu(label);
  }
  void end_menu() override {
    if (!menu_stack.empty())
      menu_stack.pop_back();
  }
  void focus_next_window() override { focus_next = true; }
  void raise_next_window() override { lift_next = true; }
  void next_window_unfocused() override { unfocused_next = true; }
  void focus_main_view() override {
    log.emplace_back("main");
    focus.clear();
  }
  bool begin_window(const char *title, const char *, const Size &, float, bool *) override {
    windows.emplace_back(title);
    if (focus_next) {
      log.push_back(std::string("focus:") + title);
      focus = title;
    }
    if (lift_next)
      log.push_back(std::string("lift:") + title);
    if (unfocused_next)
      log.push_back(std::string("unfocused:") + title);
    if (focus_appearing && !focus_next && !unfocused_next && !begun_before.count(title))
      focus = title; // it appeared: ImGui focuses it
    focus_next = lift_next = unfocused_next = false;
    focused_now = !focus.empty() && focus == title;
    return true;
  }
  void end_window() override { focused_now = false; }
  bool item_clicked() override { return std::exchange(picture, false); }
  FullscreenView begin_fullscreen_view() override {
    FullscreenView v;
    v.shown = true;
    v.w = 800.0f;
    v.h = 600.0f;
    v.exit = std::exchange(leave, false);
    in_view = true;
    return v;
  }
  void end_fullscreen_view() override { in_view = false; }
  bool logged(const std::string &e) const {
    return std::find(log.begin(), log.end(), e) != log.end();
  }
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
  bool button(const char *label) override {
    if (press.empty() || press != label)
      return false;
    press.clear();
    return true;
  }
  bool menu_item_action(const char *label) override {
    items.emplace_back(label);
    if (click.empty() || std::string(label).find(click) == std::string::npos)
      return false;
    if (!click_in.empty() &&
        std::find(menu_stack.begin(), menu_stack.end(), click_in) == menu_stack.end())
      return false;
    click.clear();
    click_in.clear();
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

// ARIADNE_SHELL_SH20.md: a scene application named `who` that takes keys (each key down it gets
// appended to `typed`), with a button in its root (Go) and a modal window of its own, shown while
// its `ask` is 1.
const char *const kKeyApp = R"(meta: { name: "{who}", min_libcvc: "0.0.0" }
requires:
  - {name: request.main_view, optional: true}
  - {name: delegate.keys, optional: true}
on_key: |
  (if (= (get-attr event "kind") "key_down")
      (state-set "typed" (str-concat (if (is-null (state-get "typed")) "" (state-get "typed"))
                                    (get-attr event "key")))
      #f)
scene:
  nodes:
    - { node: box, source: { primitive: cube } }
windows:
  - window: Confirm
    id: confirm
    modal: true
    visible_when: (= (state-get "ask") "1")
    children:
      - text: Sure?
root:
  - button: Go
    on: (state-set "went" "1")
)";
// One with a picture that shows full screen (§5.13), in a window of its own.
const char *const kPictureApp = R"(meta: { name: "{who}", min_libcvc: "0.0.0" }
requires:
  - {name: delegate.keys, optional: true}
on_key: (state-set "typed" (get-attr event "key"))
windows:
  - window: Pictures
    id: pics
    children:
      - image: pic
        src: map
        fullscreen: true
)";
// The shell for those: its slot grants delegate.keys as well.
const char *const kKeyShellDoc = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
front: shell.front
main_window:
  bind: shell.settings.main_window
  show: color
  override: always
root:
  - mounts: shell.apps
    grants: [extend.tray, extend.settings, request.main_view, delegate.keys]
)";

struct Shell {
  fs::path dir;
  cvc::app app;
  FrontScene scene;
  std::unique_ptr<AppRuntime> art;
  RecordingBackend be;
  std::string scene_uri, plain_uri, picture_uri;
  // `gl`: a host with a scene adapter (arigl), else none (ari). `own_only`: that adapter draws
  // only the document's own scene (arigl --terminal).
  Shell(const std::string &name, bool gl = true, const std::string &doc = kShellDoc,
        bool own_only = false)
      : dir(cvc_test::own_temp_path(name)) {
    fs::remove_all(dir);
    scene.own_only = own_only;
    scene_uri = write_doc(dir, "scene.ari", kSceneApp).generic_string();
    plain_uri = write_doc(dir, "plain.ari", kPlainApp).generic_string();
    picture_uri = write_doc(dir, "pictures.ari", kPictureApp).generic_string();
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
  // ARIADNE_SHELL_SH20.md: a key-taking scene application named `as` opened in slot `as`.
  bool open_keys(const std::string &as) {
    std::string doc = kKeyApp;
    doc.replace(doc.find("{who}"), 5, as);
    const std::string uri = write_doc(dir, "keys_" + as + ".ari", doc).generic_string();
    return open(as, uri) && until([&] { return scene_of(as) == "1"; });
  }
  std::string focus() { return peek(app, "ui.shell.ariadne.focus"); }
  std::string focus_on() { return peek(app, "ui.shell.ariadne.focus_on"); }
  std::string typed(const std::string &as) { return peek(app, sub(as) + ".typed"); }
  std::string attention(const std::string &as) {
    return peek(app, "ui.shell.ariadne.apps." + as + ".attention");
  }
  bool marked(const std::string &title) {
    return std::find(be.marked.begin(), be.marked.end(), title) != be.marked.end();
  }
  // A click on window `title`, as arigl posts one: the backend reports it focused, and the press
  // goes marked ui (ImGui took it).
  void click_window(const std::string &title) {
    be.focus = title;
    InputEvent p;
    p.kind = InputEvent::Kind::MouseButtonDown;
    p.ui = true;
    rt().post_input(p);
    frame();
    frame();
  }
  // A press on the main view: unmarked, over no window.
  void press_main(int frames = 2) {
    InputEvent p;
    p.kind = InputEvent::Kind::MouseButtonDown;
    rt().post_input(p);
    for (int i = 0; i < frames; ++i)
      frame();
  }
  void key(const std::string &k) {
    InputEvent down;
    down.kind = InputEvent::Kind::KeyDown;
    down.key = k;
    rt().post_input(down);
    InputEvent up = down;
    up.kind = InputEvent::Kind::KeyUp;
    rt().post_input(up);
  }
  // A program of the shell's started and left running (one that waits on a dialog).
  void start(const std::string &program) { art->run_program(program, nullptr); }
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

// Putting an application in front gives it the keyboard focus (ariadne.focus) and the Settings'
// scene (ariadne.scene_focus) at once (ARIADNE_SHELL_SH20.md F1), and so does a press on the main
// view; a window of an application with a scene, taking the focus, takes the Settings' scene, and
// a press the host's UI took with no window reported moves neither (F3).
TEST(AriadneMainView, APressOnTheMainViewFocusesTheFrontApplication) {
  Shell s("ariadne_main_view_focus");
  ASSERT_TRUE(s.open_scene("a"));
  ASSERT_TRUE(s.open_scene("b"));
  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.scene_focus"), "includes.a");
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "includes.a");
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
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "includes.b");
}

// ---- ARIADNE_SHELL_SH20.md: the focus follows the front ----------------------------------------

// F1 the user's act puts it in front and gives it the focus on the main view: the backend is told
// no window keeps it, and a key reaches its on_key:.
TEST(AriadneMainView, ShowInTheMainViewGivesItTheFocus) {
  Shell s("ariadne_main_view_sh20_show", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open_keys("b"));
  s.click_window("b");
  ASSERT_EQ(s.focus(), "includes.b");
  s.be.log.clear();
  s.be.click = "Show in the main view";
  s.be.click_in = "a";
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
  s.frame();
  EXPECT_EQ(s.focus(), "includes.a");
  EXPECT_EQ(s.focus_on(), "main");
  EXPECT_TRUE(s.be.logged("main")) << "the backend was told no window keeps it";
  s.key("K");
  ASSERT_TRUE(s.until([&] { return s.typed("a") == "K"; })) << s.typed("a");
  EXPECT_EQ(s.typed("b"), "");
}

// F1 the document's (app-view AS "main") is the user's: the focus, with no press.
TEST(AriadneMainView, TheShellsAppViewGivesItTheFocus) {
  Shell s("ariadne_main_view_sh20_app_view", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  s.frame();
  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  s.frame();
  EXPECT_EQ(s.focus(), "includes.a");
  EXPECT_EQ(s.focus_on(), "main");
}

// F1 Allow on the notice is the user's act; override never then sends it back to its window,
// which keeps the focus (F4b).
TEST(AriadneMainView, AllowOnTheNoticeGivesItTheFocus) {
  // The notice is in the bell's menu: the shell takes notifications, and has a bar for the bell.
  Shell s("ariadne_main_view_sh20_allow", true,
          std::string(kKeyShellDoc) +
              "notifications: true\nmenubar:\n  - menu: Shell\n    items:\n"
              "      - menu_item: About\n        on: (state-set \"about\" \"1\")\n");
  put(s.app, "ui.shell.shell.settings.main_window.override", "ask");
  ASSERT_TRUE(s.open_keys("a"));
  EXPECT_EQ(s.ask("a"), "asked");
  s.be.click = "asks to take over the main window";
  ASSERT_TRUE(s.until([&] { return s.front() == "a"; }));
  ASSERT_TRUE(s.until([&] { return s.focus() == "includes.a"; })) << s.focus();
  EXPECT_EQ(s.focus_on(), "main");
  put(s.app, "ui.shell.shell.settings.main_window.override", "never");
  ASSERT_TRUE(s.until([&] { return s.front().empty() && s.scene_of("a") == "1"; }));
  s.frame();
  EXPECT_EQ(s.focus(), "includes.a");
  EXPECT_EQ(s.focus_on(), "window");
}

// F2 a request granted without the user takes no focus from another application: the front
// changes, the focus stays, and it asks for attention until the user's next act.
TEST(AriadneMainView, ARequestGrantedWithoutTheUserAsksForAttention) {
  Shell s("ariadne_main_view_sh20_attention", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open_keys("b"));
  s.click_window("b");
  s.key("X"); // input since a opened
  s.frame();
  ASSERT_EQ(s.focus(), "includes.b");
  EXPECT_EQ(s.ask("a"), "granted");
  ASSERT_TRUE(s.until([&] { return s.attention("a") == "1"; })) << s.attention("a");
  s.frame();
  EXPECT_EQ(s.front(), "a");
  EXPECT_EQ(s.focus(), "includes.b");
  EXPECT_EQ(peek(s.app, s.sub("a") + ".ariadne.focused"), "0");
  EXPECT_EQ(peek(s.app, s.sub("b") + ".ariadne.focused"), "1");
  EXPECT_TRUE(s.marked("a")) << "its menu is marked";
  EXPECT_FALSE(s.marked("b"));
  s.press_main(3);
  EXPECT_EQ(s.focus(), "includes.a");
  EXPECT_EQ(s.attention("a"), "0");
  EXPECT_FALSE(s.marked("a"));
}

// F2 (c) a gamepad's button is the user's input too: an application the user has left alone since
// takes no focus from the one played with the gamepad. One pressed while another program's window
// has the system's focus is not.
TEST(AriadneMainView, AGamepadsButtonIsInputToo) {
  for (const bool behind : {false, true}) {
    Shell s("ariadne_main_view_sh20_pad", true, kKeyShellDoc);
    ASSERT_TRUE(s.open_keys("b"));
    ASSERT_TRUE(s.open_keys("a"));
    ASSERT_EQ(s.run("(app-focus \"b\")"), "");
    s.frame();
    ASSERT_EQ(s.focus(), "includes.b");
    if (behind)
      s.rt().post_focus_lost();
    s.rt().post_pad_press("A");
    if (behind)
      s.rt().post_focus_gained();
    s.frame();
    EXPECT_EQ(s.ask("a"), "granted");
    ASSERT_TRUE(s.until([&] { return s.front() == "a"; }));
    s.frame();
    EXPECT_EQ(s.focus(), behind ? "includes.a" : "includes.b") << behind;
    EXPECT_EQ(s.attention("a"), behind ? "0" : "1") << behind;
  }
}

// A host that says only that its window lost the focus: a key down there says it is back, and the
// gamepad's buttons count again.
TEST(AriadneMainView, AKeyDownSaysTheWindowHasTheFocusAgain) {
  for (const bool key : {false, true}) {
    Shell s("ariadne_main_view_sh20_pad_key", true, kKeyShellDoc);
    ASSERT_TRUE(s.open_keys("b"));
    s.rt().post_focus_lost();
    if (key)
      s.key("x");
    s.frame();
    ASSERT_TRUE(s.open_keys("a"));
    ASSERT_EQ(s.run("(app-focus \"b\")"), "");
    s.frame();
    ASSERT_EQ(s.focus(), "includes.b");
    s.rt().post_pad_press("A");
    s.frame();
    EXPECT_EQ(s.ask("a"), "granted");
    ASSERT_TRUE(s.until([&] { return s.front() == "a"; }));
    s.frame();
    EXPECT_EQ(s.focus(), key ? "includes.b" : "includes.a") << key;
  }
}

// F2 (b) a request within a second of its own input (a click in it) takes the focus.
TEST(AriadneMainView, ARequestRightAfterItsOwnInputTakesTheFocus) {
  Shell s("ariadne_main_view_sh20_own_input", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open_keys("b"));
  s.rt().set_frame_clock(50.0);
  s.be.press = "Go"; // a click on a's button runs its program: its own input
  ASSERT_TRUE(s.until([&] { return peek(s.app, s.sub("a") + ".went") == "1"; }));
  s.click_window("b");
  ASSERT_EQ(s.focus(), "includes.b");
  s.rt().set_frame_clock(50.5);
  EXPECT_EQ(s.ask("a"), "granted");
  ASSERT_TRUE(s.until([&] { return s.focus() == "includes.a"; })) << s.focus();
  EXPECT_EQ(s.focus_on(), "main");
  EXPECT_EQ(s.attention("a"), "0");
  s.rt().set_frame_clock(std::nullopt);
}

// F4b Escape held sends it back to its window, which takes the focus as its scene's window comes
// back; F6 a hold the host's focus loss ended sends nothing back.
TEST(AriadneMainView, EscapeHeldKeepsTheFocusInItsWindow) {
  Shell s("ariadne_main_view_sh20_escape", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
  ASSERT_EQ(s.focus(), "includes.a");
  InputEvent down;
  down.kind = InputEvent::Kind::KeyDown;
  down.key = "Escape";
  InputEvent up = down;
  up.kind = InputEvent::Kind::KeyUp;
  const auto at = [&](double t) {
    s.rt().set_frame_clock(t);
    s.frame();
  };
  s.be.log.clear();
  s.rt().post_input(down);
  at(10.0);
  at(10.5);
  at(11.1);
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "1"; }));
  s.frame();
  EXPECT_EQ(s.front(), "");
  EXPECT_TRUE(s.be.logged("focus:a")) << "its scene's window, raised with the focus";
  EXPECT_EQ(s.focus(), "includes.a");
  EXPECT_EQ(s.focus_on(), "window");
  s.rt().post_input(up);
  at(12.0);

  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
  s.rt().post_input(down);
  at(20.0);
  s.rt().post_focus_lost();
  for (double t = 20.1; t < 21.3; t += 0.1)
    at(t);
  EXPECT_EQ(s.front(), "a") << "the focus loss ended the hold";
  s.rt().set_frame_clock(std::nullopt);
}

// F1 Show in a window and (app-view AS "window") keep the focus in its window.
TEST(AriadneMainView, ShowInAWindowKeepsTheFocusInItsWindow) {
  Shell s("ariadne_main_view_sh20_window", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open_keys("b"));
  for (const bool by_menu : {true, false}) {
    ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
    ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
    s.click_window("b");
    ASSERT_EQ(s.focus(), "includes.b");
    if (by_menu) {
      s.be.click = "Show in a window";
      s.be.click_in = "a";
      s.frame();
    } else {
      ASSERT_EQ(s.run("(app-view \"a\" \"window\")"), "");
    }
    ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "1"; }));
    s.frame();
    s.frame();
    EXPECT_EQ(s.focus(), "includes.a") << (by_menu ? "the menu" : "app-view");
    EXPECT_EQ(s.focus_on(), "window");
  }
}

// F4c the application in front quits: the focus goes back to the window that had it, and no frame
// after names the quit application.
TEST(AriadneMainView, QuitInFrontPassesTheFocusOn) {
  Shell s("ariadne_main_view_sh20_quit", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open_keys("b"));
  s.click_window("b");
  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  ASSERT_TRUE(s.until([&] { return s.focus() == "includes.a"; }));
  s.be.click = "Quit a";
  for (int i = 0; i < 6; ++i) {
    s.frame();
    if (s.be.click.empty())
      EXPECT_NE(s.focus(), "includes.a") << "frame " << i;
  }
  EXPECT_TRUE(s.be.click.empty()) << "Quit a was clicked";
  EXPECT_EQ(s.focus(), "includes.b");
}

// F3 a press on the main view wins over a window the backend still reports focused that frame.
TEST(AriadneMainView, APressOnTheMainViewWinsOverAStaleWindowFocus) {
  Shell s("ariadne_main_view_sh20_stale", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open_keys("b"));
  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
  s.click_window("b");
  ASSERT_EQ(s.focus(), "includes.b");
  s.be.log.clear();
  s.be.focus = "b"; // still reported
  s.press_main(1);
  EXPECT_EQ(s.focus(), "includes.a");
  EXPECT_TRUE(s.be.logged("main"));
  s.frame();
  EXPECT_EQ(s.focus(), "includes.a");
}

// F3 a press on the main view and a click on a window in one frame: the later one wins.
TEST(AriadneMainView, APressAndAClickInOneFrameTheLaterWins) {
  Shell s("ariadne_main_view_sh20_order", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open_keys("b"));
  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
  InputEvent main;
  main.kind = InputEvent::Kind::MouseButtonDown;
  InputEvent ui = main;
  ui.ui = true;
  s.be.focus = "b";
  s.rt().post_input(main);
  s.rt().post_input(ui);
  s.frame();
  s.frame();
  EXPECT_EQ(s.focus(), "includes.b") << "the click came last";
  s.be.focus = "b";
  s.rt().post_input(ui);
  s.rt().post_input(main);
  s.frame();
  s.frame();
  EXPECT_EQ(s.focus(), "includes.a") << "the press on the main view came last";
}

// F3 after a press on the main view, a click back on the window that had the focus takes it again.
TEST(AriadneMainView, AClickBackOnTheSameWindowTakesTheFocusFromTheMainView) {
  Shell s("ariadne_main_view_sh20_back", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open_keys("b"));
  s.click_window("b");
  ASSERT_EQ(s.focus(), "includes.b");
  s.press_main();
  EXPECT_EQ(s.focus(), "");
  EXPECT_EQ(s.focus_on(), "main");
  s.click_window("b");
  EXPECT_EQ(s.focus(), "includes.b");
  EXPECT_EQ(s.focus_on(), "window");
}

// F5 an activation while a modal prompt shows waits for it to close.
TEST(AriadneMainView, AnActivationWhileAModalPromptShowsWaitsForIt) {
  Shell s("ariadne_main_view_sh20_modal_wait", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  s.start("(state-set \"answer\" (message-box \"Sure?\"))");
  ASSERT_TRUE(s.until([&] { return s.be.has_window("Message"); }));
  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  s.frame();
  EXPECT_EQ(s.focus(), "") << "the prompt's";
  s.be.press = "OK";
  ASSERT_TRUE(s.until([&] { return peek(s.app, "ui.shell.answer") == "OK"; }));
  ASSERT_TRUE(s.until([&] { return s.focus() == "includes.a"; })) << s.focus();
  EXPECT_EQ(s.focus_on(), "main");
}

// F5 a modal prompt gives the focus back to the window that had it when it closes.
TEST(AriadneMainView, AModalPromptGivesTheFocusBackWhenItCloses) {
  Shell s("ariadne_main_view_sh20_modal_back", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open_keys("b"));
  s.click_window("b");
  ASSERT_EQ(s.focus(), "includes.b");
  s.start("(state-set \"answer\" (message-box \"Sure?\"))");
  ASSERT_TRUE(s.until([&] { return s.be.has_window("Message"); }));
  s.frame();
  EXPECT_EQ(s.focus(), "");
  s.be.log.clear();
  s.be.press = "OK";
  ASSERT_TRUE(s.until([&] { return peek(s.app, "ui.shell.answer") == "OK"; }));
  ASSERT_TRUE(s.until([&] { return s.focus() == "includes.b"; })) << s.focus();
  s.frame();
  EXPECT_TRUE(s.be.logged("focus:b")) << "its window raised with the focus";
}

// F2 an application's own raise of its window, with no input of its own, lifts it without the
// focus and asks for attention; the shell's (app-focus) then gives it the focus.
TEST(AriadneMainView, AnApplicationsOwnRaiseAsksForAttention) {
  Shell s("ariadne_main_view_sh20_own_raise", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open_keys("b"));
  s.click_window("b");
  s.key("X");
  s.frame();
  s.be.log.clear();
  ASSERT_EQ(s.run_in("a", "(state-set \"tree.ariadne_scene.raise\" \"1\")"), "");
  s.frame();
  EXPECT_TRUE(s.be.logged("lift:a")) << "lifted, without the focus";
  EXPECT_FALSE(s.be.logged("focus:a"));
  EXPECT_EQ(s.focus(), "includes.b");
  ASSERT_TRUE(s.until([&] { return s.attention("a") == "1"; }));
  ASSERT_EQ(s.run("(app-focus \"a\")"), "");
  s.frame(); // the request is taken in this drain, and its window drawn with the focus in the next
  s.frame();
  EXPECT_EQ(s.focus(), "includes.a");
  EXPECT_TRUE(s.be.logged("focus:a"));
}

// F2 a modal: window of an application without the focus waits for it: not drawn, blocking
// nothing; (app-focus) draws it, with the focus.
TEST(AriadneMainView, AModalWindowOfAnApplicationWithoutTheFocusWaits) {
  Shell s("ariadne_main_view_sh20_held_modal", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open_keys("b"));
  s.click_window("b");
  s.key("X");
  s.frame();
  ASSERT_EQ(s.run_in("a", "(state-set \"ask\" \"1\")"), "");
  s.frame();
  s.frame();
  EXPECT_FALSE(s.be.has_window("Confirm")) << "held";
  EXPECT_EQ(s.focus(), "includes.b");
  EXPECT_EQ(s.attention("a"), "1");
  s.key("Y");
  ASSERT_TRUE(s.until([&] { return s.typed("b") == "XY"; }))
      << "b is not blocked: " << s.typed("b");
  ASSERT_EQ(s.run("(app-focus \"a\")"), "");
  s.frame();
  s.frame();
  EXPECT_TRUE(s.be.has_window("Confirm"));
  EXPECT_EQ(s.focus(), "includes.a");
}

// F0 (app-focus "") gives the main view the focus with no application: no key reaches the front.
TEST(AriadneMainView, AppFocusEmptyHoldsTheMainViewForNoApplication) {
  Shell s("ariadne_main_view_sh20_none", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  ASSERT_TRUE(s.until([&] { return s.focus() == "includes.a"; }));
  ASSERT_EQ(s.run("(app-focus \"\")"), "");
  s.frame();
  EXPECT_EQ(s.focus(), "");
  EXPECT_EQ(s.focus_on(), "main");
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.focused"), "1");
  EXPECT_EQ(peek(s.app, s.sub("a") + ".ariadne.focused"), "0");
  s.key("K");
  for (int i = 0; i < 5; ++i)
    s.frame();
  EXPECT_EQ(s.typed("a"), "");
}

// F1 the Windows menu's Main view gives the main view the focus, for the front application.
TEST(AriadneMainView, TheMainViewItemGivesItTheFocus) {
  Shell s("ariadne_main_view_sh20_item", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open_keys("b"));
  ASSERT_EQ(s.run("(app-view \"a\" \"main\")"), "");
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
  s.click_window("b");
  ASSERT_EQ(s.focus(), "includes.b");
  s.frame();
  EXPECT_TRUE(s.be.has_item("Main view"));
  s.be.click = "Main view";
  s.frame();
  s.frame();
  EXPECT_EQ(s.focus(), "includes.a");
  EXPECT_EQ(s.focus_on(), "main");
}

// F4 a picture shown full screen draws no window: its application keeps the focus throughout.
TEST(AriadneMainView, APictureFullScreenKeepsItsApplicationsFocus) {
  Shell s("ariadne_main_view_sh20_fullscreen", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open("b", s.picture_uri));
  ASSERT_TRUE(s.until([&] { return s.be.has_window("Pictures"); }));
  s.click_window("Pictures");
  ASSERT_EQ(s.focus(), "includes.b");
  s.be.picture = true;
  ASSERT_TRUE(s.until([&] { return s.be.in_view || !s.be.has_window("Pictures"); }));
  for (int i = 0; i < 3; ++i) {
    s.frame();
    EXPECT_EQ(s.focus(), "includes.b") << "full screen, frame " << i;
  }
  s.be.leave = true;
  ASSERT_TRUE(s.until([&] { return s.be.has_window("Pictures"); }));
  s.frame();
  EXPECT_EQ(s.focus(), "includes.b");
}

// F2 applies as a window opens: an application's modal window showing stays under a modal prompt
// the shell opens over it (spec §10.3 modal:), and asks for no attention; it has the focus again
// when the prompt closes.
TEST(AriadneMainView, AModalWindowShowingStaysUnderAPrompt) {
  Shell s("ariadne_main_view_sh20_modal_under", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  s.click_window("a");
  ASSERT_EQ(s.focus(), "includes.a");
  ASSERT_EQ(s.run_in("a", "(state-set \"ask\" \"1\")"), "");
  ASSERT_TRUE(s.until([&] { return s.be.has_window("Confirm"); }));
  s.start("(state-set \"answer\" (message-box \"Sure?\"))");
  ASSERT_TRUE(s.until([&] { return s.be.has_window("Message"); }));
  for (int i = 0; i < 5; ++i) {
    s.frame();
    EXPECT_TRUE(s.be.has_window("Confirm")) << "under the prompt, frame " << i;
  }
  EXPECT_NE(s.attention("a"), "1");
  s.be.press = "OK";
  ASSERT_TRUE(s.until([&] { return peek(s.app, "ui.shell.answer") == "OK"; }));
  ASSERT_TRUE(s.until([&] { return s.focus() == "includes.a"; })) << s.focus();
  EXPECT_TRUE(s.be.has_window("Confirm"));
}

// F2 an application's scene window coming back as it leaves the front (Escape held) is not a
// window it opens: it comes back behind, and asks for no attention.
TEST(AriadneMainView, TheSceneWindowComingBackAsksForNoAttention) {
  Shell s("ariadne_main_view_sh20_scene_back", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open_keys("b"));
  s.click_window("b");
  s.key("X"); // input since a opened
  s.frame();
  EXPECT_EQ(s.ask("a"), "granted");
  ASSERT_TRUE(s.until([&] { return s.attention("a") == "1"; }));
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "main"; }));
  InputEvent down;
  down.kind = InputEvent::Kind::KeyDown;
  down.key = "Escape";
  InputEvent up = down;
  up.kind = InputEvent::Kind::KeyUp;
  s.be.log.clear();
  s.rt().post_input(down);
  for (const double t : {10.0, 10.5, 11.1}) {
    s.rt().set_frame_clock(t);
    s.frame();
  }
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "1"; }));
  for (int i = 0; i < 3; ++i)
    s.frame();
  EXPECT_EQ(s.front(), "");
  EXPECT_TRUE(s.be.logged("unfocused:a")) << "back behind";
  EXPECT_EQ(s.focus(), "includes.b");
  EXPECT_EQ(s.attention("a"), "0");
  EXPECT_FALSE(s.marked("a"));
  s.rt().post_input(up);
  s.rt().set_frame_clock(std::nullopt);
}

// F2 a load: with no menubar: of its own is no application (§5.25) but a module, part of the
// application that loads it: its modal window, opened by that application's program while it has
// the focus, shows.
TEST(AriadneMainView, ALoadedComponentIsPartOfItsApplication) {
  Shell s("ariadne_main_view_sh20_component", true, kKeyShellDoc);
  write_doc(s.dir, "part.ari", R"(meta: { name: Part, min_libcvc: "0.0.0" }
windows:
  - window: Part sure
    id: sure
    modal: true
    visible_when: (= (state-get "ask") "1")
    children:
      - text: Sure?
)");
  std::string doc = kKeyApp;
  doc.replace(doc.find("{who}"), 5, "a");
  doc += "  - load: part.ari\n    as: n\n";
  ASSERT_TRUE(s.open("a", write_doc(s.dir, "keys_a.ari", doc).generic_string()));
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "1"; }));
  s.click_window("a");
  ASSERT_EQ(s.focus(), "includes.a");
  ASSERT_EQ(s.run_in("a", "(state-set \"includes.n.ask\" \"1\")"), "");
  ASSERT_TRUE(s.until([&] { return s.be.has_window("Part sure"); }, 10));
  EXPECT_NE(s.attention("a"), "1");
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.apps.a_n.attention"), "");
}

// F2 a component's window opened while another application has the focus asks for attention for
// the application that loads it, and a click on that window gives that application the focus and
// clears its mark: the windows, the marks and the focus name the same application.
TEST(AriadneMainView, AComponentsWindowClickedClearsItsApplicationsMark) {
  Shell s("ariadne_main_view_sh20_component_mark", true, kKeyShellDoc);
  write_doc(s.dir, "part.ari", R"(meta: { name: Part, min_libcvc: "0.0.0" }
windows:
  - window: Part plain
    id: plain
    visible_when: (= (state-get "ask") "1")
    children:
      - text: plain
)");
  std::string doc = kKeyApp;
  doc.replace(doc.find("{who}"), 5, "a");
  doc += "  - load: part.ari\n    as: n\n";
  ASSERT_TRUE(s.open("a", write_doc(s.dir, "keys_a.ari", doc).generic_string()));
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "1"; }));
  ASSERT_TRUE(s.open_keys("b"));
  s.click_window("b");
  s.key("X"); // input since a opened: a may not take the focus
  s.frame();
  ASSERT_EQ(s.focus(), "includes.b");
  ASSERT_EQ(s.run_in("a", "(state-set \"includes.n.ask\" \"1\")"), "");
  ASSERT_TRUE(s.until([&] { return s.be.has_window("Part plain"); }, 10));
  ASSERT_TRUE(s.until([&] { return s.attention("a") == "1"; })) << "a's, not its component's";
  s.click_window("Part plain");
  EXPECT_EQ(s.focus(), "includes.a");
  EXPECT_EQ(s.focus_on(), "window");
  EXPECT_TRUE(s.until([&] { return s.attention("a") == "0"; })) << s.attention("a");
  EXPECT_FALSE(s.marked("a"));
}

// F1 a load:'s scene window that takes the focus takes the Settings' scene (ariadne.scene_focus)
// for that load:, though the focus rules count a load: with no menubar: as part of what loads it.
TEST(AriadneMainView, ALoadsSceneWindowTakesTheSettingsScene) {
  const std::string doc =
      std::string(kShellDoc) + "  - load: scene.ari\n    as: st\n    args: { who: st }\n";
  Shell s("ariadne_main_view_sh20_load_scene", true, doc);
  ASSERT_TRUE(s.until([&] { return s.scene_of("st") == "1"; }));
  ASSERT_TRUE(s.open_scene("a"));
  s.click_window("a");
  ASSERT_EQ(peek(s.app, "ui.shell.ariadne.scene_focus"), "includes.a");
  s.click_window("st");
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.scene_focus"), "includes.st");
  EXPECT_EQ(s.focus(), "") << "the document's: st is part of it";
}

// F2 a document's own load: with no menubar: is the document's: its request for the main view,
// granted while another application's window has the focus, is never held and marks nothing, so a
// press on the main view and a window closing later both leave the focus with it in front.
TEST(AriadneMainView, ADocumentsOwnLoadInFrontKeepsTheFocus) {
  const std::string doc = std::string(kShellDoc) +
                          "  - load: scene.ari\n    as: st\n    args: { who: st }\n"
                          "    grants: [request.main_view]\n";
  Shell s("ariadne_main_view_sh20_load_front", true, doc);
  ASSERT_TRUE(s.until([&] { return s.scene_of("st") == "1"; }));
  ASSERT_TRUE(s.open("a", s.picture_uri));
  ASSERT_TRUE(s.until([&] { return s.be.has_window("Pictures"); }));
  s.click_window("Pictures"); // 1. a's window has the focus
  ASSERT_EQ(s.focus(), "includes.a");
  EXPECT_EQ(s.ask("st"), "granted"); // 2. st's own request
  ASSERT_TRUE(s.until([&] { return s.front() == "st"; }));
  s.frame();
  EXPECT_EQ(s.focus(), "includes.st") << "the document's: not held";
  s.press_main(); // 3. a press on the main view
  EXPECT_EQ(s.focus(), "includes.st");
  s.click_window("Pictures"); // 4. a window takes the focus, then closes
  ASSERT_EQ(s.focus(), "includes.a");
  s.be.focus.clear();
  put(s.app, "ui.shell.includes.a.tree.pics.open", "0");
  ASSERT_TRUE(s.until([&] { return !s.be.has_window("Pictures"); }));
  for (int i = 0; i < 3; ++i)
    s.frame();
  EXPECT_EQ(s.focus(), "includes.st") << "the main view, with st in front";
  EXPECT_EQ(s.focus_on(), "main");
}

// F2 a load: holding delegate.keys with no menubar: takes the keys while it has the focus, but for
// F2 it is part of the application that loads it, which has the menu its mark would show on: its
// modal window, opened by that application's program while it has the focus, shows and takes it.
TEST(AriadneMainView, AKeyTakingLoadIsItsLoadersForF2) {
  Shell s("ariadne_main_view_sh20_keys_load", true, kKeyShellDoc);
  write_doc(s.dir, "editor.ari", R"(meta: { name: Editor, min_libcvc: "0.0.0" }
requires: [delegate.keys]
on_key: |
  (if (= (get-attr event "kind") "key_down") (state-set "typed" (get-attr event "key")) #f)
windows:
  - window: Editor
    id: editor
    modal: true
    visible_when: (= (state-get "open") "1")
    children:
      - text: editing
)");
  std::string doc = kKeyApp;
  doc.replace(doc.find("{who}"), 5, "a");
  doc += "  - load: editor.ari\n    as: ed\n    grants: [delegate.keys]\n";
  ASSERT_TRUE(s.open("a", write_doc(s.dir, "keys_a.ari", doc).generic_string()));
  ASSERT_TRUE(s.until([&] { return s.scene_of("a") == "1"; }));
  s.click_window("a");
  s.key("X"); // input since it opened
  s.frame();
  ASSERT_EQ(s.focus(), "includes.a");
  ASSERT_EQ(s.run_in("a", "(state-set \"includes.ed.open\" \"1\")"), "");
  ASSERT_TRUE(s.until([&] { return s.be.has_window("Editor"); }, 10)) << "held back";
  EXPECT_NE(s.attention("a"), "1");
  ASSERT_TRUE(s.until([&] { return s.focus() == "includes.a.includes.ed"; })) << s.focus();
  s.key("K");
  EXPECT_TRUE(s.until([&] { return peek(s.app, s.sub("a") + ".includes.ed.typed") == "K"; }))
      << "the keys are its own";
}

// F0 after a picture's full screen the window that takes the focus again comes back under the
// opening sheet, which is still asking: the sheet is lifted back over it in the same frame.
TEST(AriadneMainView, TheSheetStaysOverAWindowComingBackFromFullScreen) {
  Shell s("ariadne_main_view_sh20_fullscreen_sheet", true,
          R"(meta: { name: Shell, min_libcvc: "0.0.0" }
front: shell.front
main_window:
  bind: shell.settings.main_window
  show: color
  override: always
root:
  - mounts: shell.apps
    grants:
      grant: [extend.tray, extend.settings, request.main_view, delegate.keys]
      ask: [delegate.pointer]
    opening: { bind: shell.settings.opening }
)");
  // Its windows carry the badge of a document from a file (SH14) after their titles.
  const auto title = [&](const std::string &starts) {
    for (const std::string &w : s.be.windows)
      if (w.rfind(starts, 0) == 0)
        return w;
    return std::string();
  };
  ASSERT_TRUE(s.open("a", s.picture_uri));
  ASSERT_TRUE(s.until([&] { return !title("Pictures").empty(); }));
  const std::string pictures = title("Pictures");
  const std::string pointer =
      write_doc(s.dir, "pointer.ari", R"(meta: { name: Pointer, min_libcvc: "0.0.0" }
requires: [delegate.pointer]
root:
  - text: pointer
)")
          .generic_string();
  put(s.app, "ui.shell.shell.apps.p.uri", pointer);
  ASSERT_TRUE(s.until([&] { return !title("Open Pointer?").empty(); }));
  const std::string sheet = title("Open Pointer?");
  s.click_window(pictures);
  ASSERT_EQ(s.focus(), "includes.a");
  ASSERT_TRUE(s.until([&] { return s.be.logged("lift:" + sheet); })) << "lifted over it";
  s.be.focus_appearing = true; // as ImGui focuses a window that appears
  s.be.picture = true;
  ASSERT_TRUE(s.until([&] { return !s.be.has_window(pictures); })) << "full screen";
  s.frame();
  s.be.log.clear();
  s.be.leave = true;
  ASSERT_TRUE(s.until([&] { return s.be.has_window(pictures); })) << "back";
  const auto at = [&](const std::string &e) {
    return std::find(s.be.log.begin(), s.be.log.end(), e) - s.be.log.begin();
  };
  const auto n = static_cast<std::ptrdiff_t>(s.be.log.size());
  ASSERT_LT(at("focus:" + pictures), n) << "it takes the focus again";
  EXPECT_LT(at("focus:" + pictures), at("lift:" + sheet)) << "and the sheet comes back over it";
  EXPECT_LT(at("lift:" + sheet), n);
  EXPECT_LT(at("unfocused:" + sheet), n) << "without the focus";
  for (int i = 0; i < 3; ++i)
    s.frame();
  EXPECT_EQ(s.focus(), "includes.a") << "the window keeps the focus";
  EXPECT_EQ(s.focus_on(), "window");
  EXPECT_EQ(peek(s.app, "ui.shell.shell.apps.p.status"), "asking");
}

// F4 the windows come back after a picture's full screen as they were: the window that had the
// focus has it again, and the main view keeps it, though the backend focuses each window as it
// appears (as ImGui does).
TEST(AriadneMainView, WindowsComingBackAfterFullScreenKeepTheFocus) {
  Shell s("ariadne_main_view_sh20_fullscreen_back", true, kKeyShellDoc);
  ASSERT_TRUE(s.open("a", s.picture_uri));
  ASSERT_TRUE(s.until([&] { return s.be.has_window("Pictures"); }));
  ASSERT_TRUE(s.open_keys("b"));
  s.be.focus_appearing = true;
  const auto full_screen_and_back = [&] {
    s.be.picture = true;
    EXPECT_TRUE(s.until([&] { return !s.be.has_window("Pictures"); })) << "full screen";
    s.frame();
    s.be.leave = true;
    EXPECT_TRUE(s.until([&] { return s.be.has_window("Pictures"); })) << "back";
    for (int i = 0; i < 3; ++i)
      s.frame();
  };
  for (const std::string title : {"Pictures", "b"}) {
    s.click_window(title);
    const std::string had = title == "b" ? "includes.b" : "includes.a";
    ASSERT_EQ(s.focus(), had);
    full_screen_and_back();
    EXPECT_EQ(s.focus(), had) << title;
    EXPECT_EQ(s.focus_on(), "window") << title;
  }
  s.press_main();
  ASSERT_EQ(s.focus_on(), "main");
  full_screen_and_back();
  EXPECT_EQ(s.focus_on(), "main");
}

// F8 an application restarted without the focus has ariadne.focused 0 again, as its subtree is
// made again.
TEST(AriadneMainView, ARestartedApplicationIsWrittenUnfocused) {
  Shell s("ariadne_main_view_sh20_restart", true, kKeyShellDoc);
  ASSERT_TRUE(s.open_keys("a"));
  ASSERT_TRUE(s.open_keys("b"));
  s.click_window("b");
  ASSERT_EQ(peek(s.app, s.sub("a") + ".ariadne.focused"), "0");
  s.be.click = "Restart a";
  ASSERT_TRUE(s.until([&] { return s.be.click.empty(); }));
  EXPECT_TRUE(s.until([&] { return peek(s.app, s.sub("a") + ".ariadne.focused") == "0"; }))
      << "written again";
  EXPECT_EQ(s.focus(), "includes.b");
}
