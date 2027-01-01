// What a mounted document adds to the one that loads it, the settings that one shares, and the
// user's say over both (docs/roadmap/ARIADNE_SHELL.md 4.5, 4.7, 4.8; SH9).
//
// A document's `contributes:` adds items to the menus (`menus:`, by title, with extend.menubar)
// and right-click menus (`context_menus:`, by id, with extend.context_menu) of the document that
// loads it; alone, it adds them to its own. A document's `shares:` names the settings a mount
// holding access.settings reaches at host.settings.<name> (read-only with access.settings.read),
// never the key its main_window: reads `override` from. A mounts: slot's `grants: { ask }` puts
// tokens to the user in a dialog, and each application's Permissions... window withdraws what it
// holds, at the next frame. These tests check the loader, the arithmetic and the Runtime, on a
// backend that draws nothing (the terminals' own are ariadne_ftxui_test's).

#include "temp_path.h"

#include <algorithm>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/grants.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/scene_adapter.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace cvc::ariadne;
using cvc_test::TempPath;
namespace fs = std::filesystem;

namespace {

// A backend that draws nothing: every menu is open, and the log says what the walk drew, in order
// ("bar", "menu:<title>" ... "/menu", "item:<label>", "name:<label>" for a menu item drawn
// disabled, "---", "window:<title>", "text:<line>", "check:<label>=<0|1>", "button:<label>",
// "ctx:<id>" ... "/ctx"). `click` is a label to click once (a menu item, a button or a checkbox,
// as drawn); a right-click menu opens when `open_ctx` says yes to its id.
struct ShellBackend : Backend {
  std::vector<std::string> log;
  std::string click;
  std::string click_in; // ... only in the menu of this title ("" anywhere)
  std::vector<std::string> menus_open;
  std::function<bool(const std::string &, ContextMenuOver)> open_ctx;
  std::string shown_ctx;
  int disabled = 0;

  Capabilities capabilities() const override {
    Capabilities c;
    c.windows = true;
    c.menubar = true;
    c.context_menu = true;
    return c;
  }
  void begin_frame() override { log.clear(); }
  bool begin_main_menu_bar() override {
    log.emplace_back("bar");
    return true;
  }
  void end_main_menu_bar() override { log.emplace_back("/bar"); }
  bool begin_menu(const char *l) override {
    log.push_back(std::string("menu:") + l);
    menus_open.emplace_back(l);
    return true;
  }
  void end_menu() override {
    log.emplace_back("/menu");
    if (!menus_open.empty())
      menus_open.pop_back();
  }
  bool begin_window(const char *t, const char *, const Size &, float, bool *) override {
    log.push_back(std::string("window:") + t);
    return true;
  }
  void end_window() override { log.emplace_back("/window"); }
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *t) override { log.push_back(std::string("text:") + t); }
  void text_value(const char *l, const std::string &v) override {
    log.push_back(std::string("text:") + l + ": " + v);
  }
  void separator() override { log.emplace_back("---"); }
  void begin_disabled() override { ++disabled; }
  void end_disabled() override { --disabled; }
  bool take(const std::string &label) {
    if (click.empty() || click != label || disabled > 0)
      return false;
    if (!click_in.empty() && (menus_open.empty() || menus_open.back() != click_in))
      return false;
    click.clear();
    click_in.clear();
    return true;
  }
  bool button(const char *l) override {
    log.push_back(std::string("button:") + l);
    return take(l);
  }
  bool menu_item_action(const char *l) override {
    log.push_back(std::string(disabled > 0 ? "name:" : "item:") + l);
    return take(l);
  }
  // ARIADNE_SHELL.md 4.7 (SH19c) an item with its key: "item:<label> [<key>]", "[(<key>)]" shadowed
  bool menu_item_with(const char *l, const MenuItemLook &look) override {
    if (look.shortcut.empty())
      return menu_item_action(l);
    log.push_back(std::string("item:") + l + " [" +
                  (look.shortcut_shadowed ? "(" + look.shortcut + ")" : look.shortcut) + "]");
    return take(l);
  }
  BoolEdit menu_item_toggle(const char *l, bool cur) override {
    log.push_back(std::string("toggle:") + l);
    if (take(l))
      return {true, true, !cur};
    return {};
  }
  BoolEdit checkbox(const char *l, bool cur) override {
    log.push_back(std::string("check:") + l + (cur ? "=1" : "=0"));
    if (take(l))
      return {true, true, !cur};
    return {};
  }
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
  CustomEdit custom_widget(const char *type, const std::string &, const Widget &) override {
    log.push_back(std::string("custom:") + type);
    CustomEdit e;
    e.handled = true;
    return e;
  }
  bool begin_context_menu(const char *id, ContextMenuOver over, ContextMenuOpen &o) override {
    if (shown_ctx.empty() && open_ctx && open_ctx(id, over)) {
      shown_ctx = id;
      o.now = true;
      o.via = "pointer";
    }
    if (shown_ctx != id)
      return false;
    log.push_back(std::string("ctx:") + id);
    return true;
  }
  void end_context_menu() override { log.emplace_back("/ctx"); }

  bool saw(const std::string &s) const { return std::find(log.begin(), log.end(), s) != log.end(); }
  // The entries straight inside the menu at `path` (titles from the bar down), in order: items,
  // names, separators and submenu titles ("menu:<title>"); empty when there is no such menu.
  std::vector<std::string> menu(const std::vector<std::string> &path) const {
    std::vector<std::string> out, at;
    bool found = false;
    for (const std::string &e : log) {
      if (e.rfind("menu:", 0) == 0) {
        if (found && at.size() == path.size())
          out.push_back(e);
        at.push_back(e.substr(5));
        if (!found && at == path)
          found = true;
        continue;
      }
      if (e == "/menu") {
        if (found && at == path)
          return out;
        if (!at.empty())
          at.pop_back();
        continue;
      }
      if (found && at == path)
        out.push_back(e);
    }
    return out;
  }
  // The entries of the open right-click menu.
  std::vector<std::string> ctx_items() const {
    std::vector<std::string> out;
    bool in = false;
    for (const std::string &e : log) {
      if (e.rfind("ctx:", 0) == 0) {
        in = true;
        continue;
      }
      if (e == "/ctx")
        return out;
      if (in)
        out.push_back(e);
    }
    return out;
  }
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

template <class Pred> bool pump_until(Runtime &rt, Pred pred, int budget_ms = 5000) {
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + milliseconds(budget_ms);
  while (steady_clock::now() < deadline) {
    rt.render();
    rt.drain();
    if (pred())
      return true;
    std::this_thread::sleep_for(milliseconds(2));
  }
  return pred();
}

void pump(Runtime &rt, int frames = 3) {
  for (int i = 0; i < frames; ++i) {
    rt.render();
    rt.drain();
  }
}

// Run `program` as a program of the mount at `scope`, pumping frames until it ends: "", or why it
// failed or did not end.
std::string run_in(Runtime &rt, const std::string &scope, const std::string &program) {
  bool ended = false;
  std::string how = "unset";
  LaneProcess p;
  p.program = program;
  p.name = "sh9";
  p.scope = scope;
  p.done = [&](const std::string &h) {
    ended = true;
    how = h;
  };
  rt.start_process(std::move(p));
  return pump_until(rt, [&] { return ended; }) ? how : "timed out";
}

bool has(const std::vector<std::string> &v, const std::string &x) {
  return std::find(v.begin(), v.end(), x) != v.end();
}

std::string joined(const std::vector<std::string> &v) {
  std::string out;
  for (const std::string &s : v)
    out += s + " | ";
  return out;
}

bool warned(const std::vector<std::string> &warnings, const std::string &needle) {
  return std::any_of(warnings.begin(), warnings.end(),
                     [&](const std::string &w) { return w.find(needle) != std::string::npos; });
}

// An application that adds an item to File, one to a menu the shell has not got, and one to the
// `scene` and `tools` right-click menus; each item notes where it ran.
const char *const kLab = R"(meta: { name: FE Lab, min_libcvc: "0.0.0" }
requires:
  - {name: extend.menubar, optional: true}
  - {name: extend.context_menu, optional: true}
contributes:
  menus:
    File:
      - { menu_item: Export STL..., on: (state-set "exported" "yes") }
    Mesh:
      - { menu_item: Mesh stats, on: (state-set "stats" "yes") }
  context_menus:
    tools:
      - { menu_item: Smooth, on: (state-set "smoothed" (get-attr event "id")) }
root:
  - text: lab
)";

// The shell: a File menu of its own, a group with a `tools` right-click menu, and a slot.
const char *const kShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
menubar:
  - menu: File
    items:
      - { menu_item: Open, on: (state-set "opened" "yes") }
root:
  - group:
    id: card
    context_menu:
      id: tools
      items:
        - { menu_item: Inspect, on: (state-set "inspected" "yes") }
    children:
      - text: a card
  - mounts: apps
    grants: [extend.tray, extend.menubar, extend.context_menu]
)";

// A host with gl.scene that realizes an application's scene and draws nothing: only an application
// with a scene this host draws can be in front (ARIADNE_SHELL.md 4.4, SH6).
struct DrawsScenes : SceneAdapter {
  bool draws_mounts() const override { return true; }
  void realize(const Scene &, const std::string &, std::vector<std::string> *) override {}
  bool realize_mount(const std::string &, const Scene &, const std::vector<Scene> &,
                     const std::string &, std::vector<std::string> *) override {
    return true;
  }
  bool show_front(const std::string &) override { return true; }
  void sync_visibility(cvc::app &) override {}
  void tick() override {}
};

struct Shell {
  fs::path dir;
  cvc::app app;
  AppRuntime art;
  ShellBackend be;
  explicit Shell(const std::string &name, const char *shell = kShell, SceneAdapter *scene = nullptr)
      : art(app, "ui.shell", scene) {
    dir = cvc_test::own_temp_path("ariadne_contributes_" + name);
    fs::remove_all(dir);
    write_doc(dir, "lab.ari", kLab);
    art.set_backend(be);
    art.load(write_doc(dir, "shell.ari", shell).string());
  }
  ~Shell() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  Runtime &rt() { return art.runtime(); }
  std::string uri(const std::string &doc) const { return (dir / doc).generic_string(); }
  void open(const std::string &as, const std::string &doc) {
    put(app, "ui.shell.apps." + as + ".uri", uri(doc));
    ASSERT_TRUE(pump_until(rt(), [&] {
      const std::string s = peek(app, "ui.shell.apps." + as + ".status");
      return s == "open" || s == "refused" || s == "asking";
    })) << as;
    pump(rt(), 2);
  }
  // Click `label` (in the menu titled `in`, when given) in the next frame, then let what it runs
  // finish.
  void click(const std::string &label, const std::string &in = std::string()) {
    be.click = label;
    be.click_in = in;
    rt().render();
    rt().drain();
    pump(rt(), 3);
  }
};

} // namespace

// ── the loader: contributes:, shares:, grants: { ask } ──────────────────────────────────────────

TEST(AriadneContributesLoader, ADocumentsContributesIsItsMenusAndRightClickMenus) {
  cvc::app app;
  const LoadResult r = load_string(app, R"(meta: { name: Lab, min_libcvc: "0.0.0" }
contributes:
  menus:
    File:
      - { menu_item: Export STL..., on: (export) }
      - separator
    Empty: []
  context_menus:
    scene:
      - { menu_item: Smooth this mesh, on: (smooth) }
  settings:
    - { page: Lab, root: settings }
  colors: nope
root:
  - text: lab
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_TRUE(r.root.contributes);
  const Contributions &c = *r.root.contributes;
  ASSERT_EQ(c.menus.size(), 1u) << "an empty list adds nothing";
  EXPECT_EQ(c.menus[0].name, "File");
  ASSERT_EQ(c.menus[0].items.size(), 2u);
  EXPECT_EQ(c.menus[0].items[0].label, "Export STL...");
  EXPECT_EQ(c.menus[0].items[0].on, "(export)");
  ASSERT_EQ(c.context_menus.size(), 1u);
  EXPECT_EQ(c.context_menus[0].name, "scene");
  EXPECT_EQ(c.context_menus[0].items[0].label, "Smooth this mesh");
  ASSERT_EQ(c.pages.size(), 1u) << "SH18's settings: beside them";
  EXPECT_EQ(c.pages[0].title, "Lab");
  EXPECT_TRUE(warned(r.warnings, "contributes: has no key 'colors'"));
}

TEST(AriadneContributesLoader, AFragmentsContributesAndSharesAreOnItsMount) {
  const TempPath dir("ariadne_contributes_fragment");
  write_doc(dir, "lab.ari", kLab);
  write_doc(dir, "middle.ari", R"(meta: { name: Middle, min_libcvc: "0.0.0" }
shares:
  settings:
    theme: settings.theme
root:
  - load: lab.ari
)");
  const fs::path doc = write_doc(dir, "doc.ari", R"(meta: { name: Doc, min_libcvc: "0.0.0" }
root:
  - load: middle.ari
)");
  cvc::app app;
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.root.children.size(), 1u);
  const Widget &middle = r.root.children[0];
  ASSERT_TRUE(middle.shares);
  ASSERT_EQ(middle.shares->settings.size(), 1u);
  EXPECT_EQ(middle.shares->settings[0].first, "theme");
  EXPECT_EQ(middle.shares->settings[0].second, "settings.theme");
  EXPECT_FALSE(middle.contributes);
  const Widget *lab = nullptr;
  std::vector<const Widget *> todo{&middle};
  while (!todo.empty() && !lab) {
    const Widget *w = todo.back();
    todo.pop_back();
    for (const Widget &c : w->children) {
      if (c.scope == "includes.lab")
        lab = &c;
      todo.push_back(&c);
    }
  }
  ASSERT_TRUE(lab);
  ASSERT_TRUE(lab->contributes);
  EXPECT_EQ(lab->contributes->menus.size(), 2u);
  fs::remove_all(dir);
}

// 4.14: `override` is the user's answer to applications, never shared. An entry at or above the
// key main_window: reads it from is refused; so are a bad name and a key that is not the
// document's own.
TEST(AriadneContributesLoader, SharesRefusesTheOverrideKeyAndWhatIsNotItsOwn) {
  cvc::app app;
  const LoadResult r = load_string(app, R"(meta: { name: Shell, min_libcvc: "0.0.0" }
main_window:
  bind: shell.settings.main_window
shares:
  settings:
    theme: shell.settings.theme
    kind: shell.settings.main_window.kind
    override: shell.settings.main_window.override
    change: shell.settings.main_window.change
    window: shell.settings.main_window
    everything: shell.settings
    bad.name: shell.x
    absolute: /elsewhere.key
    computed: (state-get "k")
    theme_again: shell.settings.theme
root:
  - text: shell
)");
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_TRUE(r.root.shares);
  std::vector<std::string> names;
  for (const auto &s : r.root.shares->settings)
    names.push_back(s.first);
  EXPECT_EQ(names, (std::vector<std::string>{"theme", "kind", "theme_again"}))
      << "beside override, kind is not above it";
  EXPECT_EQ(r.root.shares->settings[0].second, "shell.settings.theme");
  for (const char *refused : {"'override'", "'change'", "'window'", "'everything'"})
    EXPECT_TRUE(warned(r.warnings, std::string("shares: settings: ") + refused + " (")) << refused;
  EXPECT_TRUE(warned(r.warnings, "which main_window: reads override from"));
  // ARIADNE_SHELL_SH18b.md test 11: change, the user's answer to applications that ask to change
  // the main window's look, is guarded as override is.
  EXPECT_TRUE(warned(r.warnings, "which main_window: reads change from"));
  EXPECT_TRUE(warned(r.warnings, "'bad.name' is not a name"));
  EXPECT_TRUE(warned(r.warnings, "'absolute' needs a key of the document's own"));
  EXPECT_TRUE(warned(r.warnings, "'computed' needs a key of the document's own"));

  // ARIADNE_CANVAS.md 5.1 canvas.bind decides what the document's own canvas handlers act on: an
  // entry naming it or a key above it is refused; one beside it (its view) is shared.
  const LoadResult c = load_string(app, R"(meta: { name: Shell, min_libcvc: "0.0.0" }
main_window:
  bind: desk.mw
shares:
  settings:
    list: desk.mw.canvas.bind
    canvas: desk.mw.canvas
    view: desk.mw.canvas.view
root:
  - text: shell
)");
  ASSERT_TRUE(c.ok) << c.error;
  ASSERT_TRUE(c.root.shares);
  ASSERT_EQ(c.root.shares->settings.size(), 1u);
  EXPECT_EQ(c.root.shares->settings[0].first, "view");
  for (const char *refused : {"'list'", "'canvas'"})
    EXPECT_TRUE(warned(c.warnings, std::string("shares: settings: ") + refused + " (")) << refused;
  EXPECT_TRUE(warned(c.warnings, "which main_window: reads canvas.bind from"));

  // Without a main_window: bind, there is no override key to guard.
  const LoadResult free = load_string(app, R"(meta: { name: Doc, min_libcvc: "0.0.0" }
shares:
  settings:
    window: shell.settings.main_window
root:
  - text: doc
)");
  ASSERT_TRUE(free.ok) << free.error;
  ASSERT_TRUE(free.root.shares);
  EXPECT_EQ(free.root.shares->settings.size(), 1u);
}

TEST(AriadneContributesLoader, AMountsSlotAsksAndALoadDoesNot) {
  const TempPath dir("ariadne_contributes_ask_loader");
  write_doc(dir, "lab.ari", kLab);
  const fs::path doc = write_doc(dir, "doc.ari", R"(meta: { name: Doc, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    grants: { grant: [extend.tray, {access.settings: [theme]}], ask: [delegate.keys, extend.tray, nope] }
  - mounts: more
    grants: { ask: [extend.menubar], also: x }
  - load: lab.ari
    grants: { grant: [extend.menubar], ask: [extend.context_menu] }
)");
  cvc::app app;
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_GE(r.root.children.size(), 3u);
  const Widget &apps = r.root.children[0];
  ASSERT_TRUE(apps.mounts && apps.mounts->grants);
  const GrantSet &g = *apps.mounts->grants;
  EXPECT_TRUE(g.has("extend.tray"));
  EXPECT_TRUE(g.has("access.settings"));
  EXPECT_TRUE(g.covers_setting("theme"));
  EXPECT_FALSE(g.covers_setting("bell"));
  EXPECT_TRUE(g.asks("delegate.keys"));
  EXPECT_FALSE(g.asks("extend.tray")) << "granted outright: nothing to ask";
  EXPECT_TRUE(warned(r.warnings, "grants: ask: 'nope' is not a grant token"));

  const Widget &more = r.root.children[1];
  ASSERT_TRUE(more.mounts && more.mounts->grants);
  EXPECT_TRUE(more.mounts->grants->has("extend.tray")) << "no grant: the defaults";
  EXPECT_TRUE(more.mounts->grants->has("extend.settings"));
  EXPECT_TRUE(more.mounts->grants->asks("extend.menubar"));
  EXPECT_TRUE(warned(r.warnings, "grants: has no key 'also'"));

  const Widget &lab = r.root.children[2];
  ASSERT_TRUE(lab.grants);
  EXPECT_TRUE(lab.grants->holds("extend.menubar"));
  EXPECT_FALSE(lab.grants->holds("extend.context_menu")) << "a load: asks no one";
  EXPECT_TRUE(warned(r.warnings, "only a mounts: slot does"));
  fs::remove_all(dir);
}

// The scene window the loader builds for a mount opens the shell's `scene` right-click menu.
TEST(AriadneContributesLoader, TheSceneWindowsViewIsTheSceneMenu) {
  const TempPath dir("ariadne_contributes_scene_window");
  write_doc(dir, "viewer.ari", R"(meta: { name: Viewer, min_libcvc: "0.0.0" }
scene:
  nodes:
    - { node: box, source: { primitive: cube } }
root:
  - text: viewer
)");
  const fs::path doc = write_doc(dir, "doc.ari", R"(meta: { name: Doc, min_libcvc: "0.0.0" }
root:
  - load: viewer.ari
)");
  cvc::app app;
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *view = nullptr;
  std::vector<const Widget *> todo{&r.root};
  while (!todo.empty() && !view) {
    const Widget *w = todo.back();
    todo.pop_back();
    if (w->kind == Kind::Custom && w->custom_type == "viewport")
      view = w;
    for (const Widget &c : w->children)
      todo.push_back(&c);
  }
  ASSERT_TRUE(view) << "the mount's scene window";
  EXPECT_TRUE(view->context_menu);
  EXPECT_EQ(view->context_menu_id, "scene");
  EXPECT_TRUE(view->context_items.empty()) << "only what the application adds";
  fs::remove_all(dir);
}

// ── the arithmetic: asking, answering, withdrawing, access.* ────────────────────────────────────

TEST(AriadneContributesGrants, AskedTokensWaitForTheUser) {
  GrantBuilder b;
  b.add("extend.tray");
  b.ask("delegate.keys");
  b.ask("extend.menubar");
  b.ask("access.settings");
  const GrantSet slot = b.take();
  const std::vector<HostRequirement> asks{{"delegate.keys", false, {}},
                                          {"extend.menubar", true, {}},
                                          {"access.settings.read", true, {}},
                                          {"extend.tray", true, {}}};
  const MountGrants before = hold_grants(slot, asks);
  EXPECT_TRUE(before.refused.empty()) << "put to the user, not refused";
  EXPECT_EQ(before.asking,
            (std::vector<std::string>{"delegate.keys", "extend.menubar", "access.settings.read"}));
  EXPECT_EQ(before.waiting, (std::vector<std::string>{"delegate.keys"})) << "the required one";
  EXPECT_TRUE(before.holds("extend.tray"));
  EXPECT_FALSE(before.holds("delegate.keys"));

  const GrantSet answered = answer_asks(slot, {"delegate.keys"}, {"extend.menubar"});
  EXPECT_TRUE(answered.has("delegate.keys"));
  EXPECT_FALSE(answered.has("extend.menubar"));
  EXPECT_FALSE(answered.asks("extend.menubar")) << "denied: not asked again";
  EXPECT_TRUE(answered.asks("access.settings")) << "unanswered: still asked";
  const MountGrants after = hold_grants(answered, asks);
  EXPECT_TRUE(after.holds("delegate.keys"));
  EXPECT_TRUE(after.waiting.empty());
  EXPECT_EQ(after.asking, (std::vector<std::string>{"access.settings.read"}));

  // A denied required token refuses the mount, as one not granted does.
  const MountGrants denied = hold_grants(answer_asks(slot, {}, {"delegate.keys"}), asks);
  EXPECT_EQ(denied.refused, (std::vector<std::string>{"delegate.keys"}));

  // An entry's own grants pick from what its slot asks as from what it grants; deny: takes both.
  const GrantSet picked = pick_tokens(slot, {"delegate.keys"});
  EXPECT_TRUE(picked.asks("delegate.keys"));
  EXPECT_FALSE(picked.asks("extend.menubar"));
  EXPECT_FALSE(deny_tokens(slot, {"delegate.keys"}).asks("delegate.keys"));
}

TEST(AriadneContributesGrants, AccessSettingsCoversNamesTheOutermostDocumentGrants) {
  GrantBuilder b;
  EXPECT_EQ(b.add("access.settings", nullptr), "");
  const std::vector<std::string> names{"theme"};
  EXPECT_EQ(b.add("access.settings.read", &names), "");
  const std::vector<std::string> list{"x"};
  EXPECT_NE(b.add("extend.menubar", &list).find("takes no list"), std::string::npos);
  const GrantSet g = b.take();
  EXPECT_TRUE(g.every_setting) << "a bare token covers every name";

  GrantBuilder narrow;
  narrow.add("access.settings", &names);
  const GrantSet n = narrow.take();
  EXPECT_TRUE(n.covers_setting("theme"));
  EXPECT_FALSE(n.covers_setting("bell"));
  // The outermost document holds no access.* token, yet grants it: it shares the settings. A mount
  // grants it on only when it holds it, and the read list is the write list when it reads through
  // access.settings.
  const GrantSet top = bound_grants(n, nullptr);
  EXPECT_TRUE(top.has("access.settings"));
  const MountGrants held =
      hold_grants(top, {{"access.settings", true, {}}, {"access.settings.read", true, {}}});
  EXPECT_TRUE(held.writes_setting("theme"));
  EXPECT_FALSE(held.reaches_setting("bell"));
  MountGrants plain;
  plain.held = {"extend.tray"};
  EXPECT_FALSE(bound_grants(n, &plain).has("access.settings")) << "a grant never widens down";
  EXPECT_TRUE(bound_grants(n, &held).has("access.settings"));
}

TEST(AriadneContributesGrants, AWithdrawnTokenTakesWhatItRanForWithIt) {
  MountGrants g;
  g.held = {"delegate.keys",   "delegate.pointer",     "delegate.signals", "net.origin",
            "access.settings", "access.settings.read", "extend.tray"};
  g.on_key = "(k)";
  g.keys = {KeyBinding{}};
  g.on_pointer = "(p)";
  g.on_signal = "(s)";
  g.every_signal = false;
  g.signals = {"SIGTERM"};
  g.net_origins = {"https://api.example.org"};
  const MountGrants w = withdraw_tokens(g, {"delegate.keys", "delegate.pointer", "delegate.signals",
                                            "net.origin", "access.settings"});
  EXPECT_FALSE(w.holds("delegate.keys"));
  EXPECT_TRUE(w.on_key.empty());
  EXPECT_TRUE(w.keys.empty());
  EXPECT_TRUE(w.on_pointer.empty());
  EXPECT_TRUE(w.on_signal.empty());
  EXPECT_FALSE(w.takes_signal("SIGTERM"));
  EXPECT_TRUE(w.net_origins.empty());
  EXPECT_TRUE(w.holds("access.settings.read")) << "it asked for reading too";
  EXPECT_TRUE(w.holds("extend.tray"));
}

// ── the Runtime ─────────────────────────────────────────────────────────────────────────────────

// SH9: an item an application adds to File runs in the application's scope, after the shell's
// own items, under a separator and the application's name. A menu the shell has not got goes in
// the application's own menu, and Permissions... sits there before Restart, Quit and Close.
TEST(AriadneContributesRuntime, AnItemAddedToFileRunsInTheApplicationsScope) {
  Shell s("file");
  s.open("lab", "lab.ari");
  ASSERT_EQ(peek(s.app, "ui.shell.apps.lab.status"), "open")
      << peek(s.app, "ui.shell.apps.lab.error");
  s.rt().render();
  const std::vector<std::string> file = s.be.menu({"File"});
  ASSERT_EQ(file,
            (std::vector<std::string>{"item:Open", "---", "name:FE Lab", "item:Export STL..."}))
      << joined(s.be.log);
  EXPECT_TRUE(s.be.menu({"Mesh"}).empty()) << "the shell has no Mesh menu of its own";
  const std::vector<std::string> own = s.be.menu({"FE Lab"});
  ASSERT_FALSE(own.empty()) << joined(s.be.log);
  EXPECT_EQ(own[0], "menu:Mesh") << joined(own);
  EXPECT_EQ(s.be.menu({"FE Lab", "Mesh"}), (std::vector<std::string>{"item:Mesh stats"}));
  const auto at = [&](const std::string &e) { return std::find(own.begin(), own.end(), e); };
  ASSERT_NE(at("item:Permissions..."), own.end()) << joined(own);
  EXPECT_LT(at("item:Permissions..."), at("item:Restart FE Lab"));
  EXPECT_LT(at("item:Restart FE Lab"), at("item:Close FE Lab"));

  s.click("Export STL...");
  EXPECT_EQ(peek(s.app, "ui.shell.includes.lab.exported"), "yes") << "the application's scope";
  EXPECT_EQ(peek(s.app, "ui.shell.exported"), "") << "never the shell's";
  s.click("Open");
  EXPECT_EQ(peek(s.app, "ui.shell.opened"), "yes");
  s.click("Mesh stats");
  EXPECT_EQ(peek(s.app, "ui.shell.includes.lab.stats"), "yes");
}

// ... and an item added to a right-click menu by id runs there too, with the menu's event.
TEST(AriadneContributesRuntime, AnItemAddedToARightClickMenuRunsWithItsEvent) {
  Shell s("context");
  s.open("lab", "lab.ari");
  s.be.open_ctx = [](const std::string &, ContextMenuOver over) {
    return over == ContextMenuOver::Item;
  };
  s.rt().render();
  s.rt().render();
  EXPECT_EQ(s.be.ctx_items(),
            (std::vector<std::string>{"item:Inspect", "---", "name:FE Lab", "item:Smooth"}))
      << joined(s.be.log);
  s.click("Smooth");
  EXPECT_EQ(peek(s.app, "ui.shell.includes.lab.smoothed"), "card") << "the card's event";
}

// SH9: a token withdrawn in Permissions... comes off at the next frame: the application's items
// leave the shell's menus (its menus stay in its own application menu), its right-click items go,
// and the mirror says what it holds. Ticked again, they come back.
TEST(AriadneContributesRuntime, AWithdrawnTokenTakesItsItemsAwayAtTheNextFrame) {
  Shell s("withdraw");
  s.open("lab", "lab.ari");
  s.rt().render();
  ASSERT_TRUE(has(s.be.menu({"File"}), "item:Export STL...")) << joined(s.be.log);
  EXPECT_NE(peek(s.app, "ui.shell.ariadne.apps.lab.grants").find("extend.menubar"),
            std::string::npos);
  EXPECT_NE(peek(s.app, "ui.shell.ariadne.apps.lab.asked").find("extend.menubar"),
            std::string::npos);

  s.click("Permissions...");
  s.rt().render();
  ASSERT_TRUE(s.be.saw("window:FE Lab: Permissions")) << joined(s.be.log);
  const std::string menubar = "add items to the shell's menus (extend.menubar)";
  const std::string context = "add items to the shell's right-click menus (extend.context_menu)";
  ASSERT_TRUE(s.be.saw("check:" + menubar + "=1")) << joined(s.be.log);
  EXPECT_TRUE(s.be.saw("check:" + context + "=1"));
  EXPECT_TRUE(s.be.saw("check:show icons in the shell's tray (extend.tray)=1"))
      << "a default it holds without asking";

  s.click(menubar);
  s.rt().render();
  EXPECT_FALSE(has(s.be.menu({"File"}), "item:Export STL...")) << joined(s.be.log);
  EXPECT_FALSE(has(s.be.menu({"File"}), "name:FE Lab"));
  EXPECT_EQ(s.be.menu({"FE Lab", "File"}), (std::vector<std::string>{"item:Export STL..."}))
      << "without extend.menubar its menus stay in its own menu\n"
      << joined(s.be.log);
  EXPECT_TRUE(s.be.saw("check:" + menubar + "=0"));
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.apps.lab.grants").find("extend.menubar"),
            std::string::npos);
  EXPECT_NE(peek(s.app, "ui.shell.ariadne.grants.lab.denied").find("extend.menubar"),
            std::string::npos)
      << "kept for the run, per application";
  EXPECT_EQ(peek(s.app, "ui.shell.apps.lab.status"), "open") << "withdrawn, not reopened";

  s.click(context);
  s.be.open_ctx = [](const std::string &, ContextMenuOver over) {
    return over == ContextMenuOver::Item;
  };
  s.rt().render();
  s.rt().render();
  EXPECT_EQ(s.be.ctx_items(), (std::vector<std::string>{"item:Inspect"})) << joined(s.be.log);

  s.click(menubar);
  s.rt().render();
  EXPECT_TRUE(has(s.be.menu({"File"}), "item:Export STL...")) << joined(s.be.log);
}

// SH9: a document running alone adds the same items to its own menus: its File gets them after its
// own (no name: they are its own), a menu it has not got is added to its bar, and its `scene`
// right-click items are the main view's menu, which opens without a context_menu: of its own.
TEST(AriadneContributesRuntime, ADocumentAloneAddsTheSameItemsToItsOwnMenus) {
  const TempPath dir("ariadne_contributes_alone");
  const fs::path doc = write_doc(dir, "lab.ari", R"(meta: { name: FE Lab, min_libcvc: "0.0.0" }
requires: [extend.menubar, extend.context_menu]
menubar:
  - menu: File
    items:
      - { menu_item: New, on: (state-set "new" "yes") }
contributes:
  menus:
    File:
      - { menu_item: Export STL..., on: (state-set "exported" "yes") }
    Mesh:
      - { menu_item: Mesh stats, on: (state-set "stats" "yes") }
  context_menus:
    scene:
      - { menu_item: Smooth this mesh, on: (state-set "smoothed" (get-attr event "on")) }
root:
  - text: lab
)");
  cvc::app app;
  AppRuntime art(app, "ui.lab");
  ShellBackend be;
  art.set_backend(be);
  art.load(doc.string());
  Runtime &rt = art.runtime();
  be.open_ctx = [](const std::string &, ContextMenuOver over) {
    return over == ContextMenuOver::Main;
  };
  pump(rt, 2);
  rt.render();
  EXPECT_EQ(be.menu({"File"}), (std::vector<std::string>{"item:New", "---", "item:Export STL..."}))
      << joined(be.log);
  EXPECT_EQ(be.menu({"Mesh"}), (std::vector<std::string>{"item:Mesh stats"})) << joined(be.log);
  EXPECT_EQ(be.ctx_items(), (std::vector<std::string>{"item:Smooth this mesh"})) << joined(be.log);
  be.click = "Export STL...";
  pump(rt, 3);
  EXPECT_EQ(peek(app, "ui.lab.exported"), "yes");
  be.click = "Smooth this mesh";
  pump(rt, 3);
  EXPECT_EQ(peek(app, "ui.lab.smoothed"), "main");
  fs::remove_all(dir);
}

// SH9: an application holding access.settings writes the shell's key through host.settings.<name>;
// with access.settings.read it reads it and its write does not reach the shell. A grant that
// narrows the names leaves the others out, and a withdrawn access.settings cuts the hole at the
// next frame.
TEST(AriadneContributesRuntime, AccessSettingsWritesTheShellsKeyAndReadCannot) {
  const char *const shell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
shares:
  settings:
    theme: settings.theme
    bell: settings.bell
state:
  settings.theme: dark
  settings.bell: "on"
root:
  - mounts: apps
    grants: [{access.settings: [theme]}, access.settings.read]
)";
  // The writer is granted access.settings for theme alone; the reader reads every name.
  Shell s("access", shell);
  write_doc(s.dir, "reader.ari", R"(meta: { name: Reader, min_libcvc: "0.0.0" }
requires: [{name: access.settings.read, optional: true}]
init: |
  (state-set "seen" (state-get "host.settings.theme"))
  (state-set "host.settings.theme" "blue")
root:
  - text: reader
)");
  write_doc(s.dir, "writer.ari", R"(meta: { name: Writer, min_libcvc: "0.0.0" }
requires: [{name: access.settings, optional: true}]
init: |
  (state-set "host.settings.theme" "light")
  (state-set "host.settings.bell" "off")
root:
  - text: writer
)");
  ASSERT_EQ(peek(s.app, "ui.shell.settings.theme"), "dark");
  put(s.app, "ui.shell.apps.reader.grants", "access.settings.read");
  s.open("reader", "reader.ari");
  ASSERT_EQ(peek(s.app, "ui.shell.apps.reader.status"), "open")
      << peek(s.app, "ui.shell.apps.reader.error");
  EXPECT_EQ(peek(s.app, "ui.shell.includes.reader.seen"), "dark") << "it reads the shell's key";
  EXPECT_EQ(peek(s.app, "ui.shell.settings.theme"), "dark") << "and cannot write it";

  put(s.app, "ui.shell.apps.writer.grants", "access.settings");
  s.open("writer", "writer.ari");
  ASSERT_EQ(peek(s.app, "ui.shell.apps.writer.status"), "open")
      << peek(s.app, "ui.shell.apps.writer.error");
  EXPECT_EQ(peek(s.app, "ui.shell.settings.theme"), "light") << "access.settings writes it";
  EXPECT_EQ(peek(s.app, "ui.shell.settings.bell"), "on") << "bell is not among its names";

  // Withdrawn: the hole is cut at the next frame, so a write stays the application's own.
  put(s.app, "ui.shell.includes.writer.host.settings.theme", "sepia");
  EXPECT_EQ(peek(s.app, "ui.shell.settings.theme"), "sepia") << "the hole writes through";
  put(s.app, "ui.shell.ariadne.grants.writer.denied", "access.settings");
  pump(s.rt(), 2);
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.apps.writer.grants").find("access.settings"),
            std::string::npos);
  put(s.app, "ui.shell.includes.writer.host.settings.theme", "neon");
  EXPECT_EQ(peek(s.app, "ui.shell.settings.theme"), "sepia") << "not reachable once withdrawn";
}

// 4.5 `grants: { ask }`: a required asked token holds the application back (status asking) until
// the user allows it in the dialog; an optional one opens it without, and allowing it later opens
// it again, resumed; a denied required one refuses it. The answers are kept per application.
TEST(AriadneContributesRuntime, TheUserIsAskedForWhatTheSlotAsks) {
  const char *const shell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
menubar:
  - menu: File
    items:
      - { menu_item: Open, on: (state-set "opened" "yes") }
root:
  - mounts: apps
    grants: { grant: [extend.tray], ask: [delegate.keys, extend.menubar] }
)";
  Shell s("ask", shell);
  write_doc(s.dir, "keys.ari", R"(meta: { name: Keys, min_libcvc: "0.0.0" }
requires: [delegate.keys]
init: (state-set "keys" (if (has? "delegate.keys") "yes" "no"))
root:
  - text: keys
)");
  s.open("keys", "keys.ari");
  EXPECT_EQ(peek(s.app, "ui.shell.apps.keys.status"), "asking");
  EXPECT_EQ(peek(s.app, "ui.shell.apps.keys.asking"), "delegate.keys");
  EXPECT_EQ(peek(s.app, "ui.shell.includes.keys.keys"), "") << "not run while it waits";
  s.rt().render();
  ASSERT_TRUE(s.be.saw("window:Keys asks")) << joined(s.be.log);
  EXPECT_TRUE(s.be.saw("text:- receive the keys you type while it has the focus"));
  EXPECT_TRUE(s.be.saw("check:Remember=0"));
  s.click("Remember");
  s.click("Allow");
  ASSERT_TRUE(pump_until(s.rt(), [&] {
    return peek(s.app, "ui.shell.apps.keys.status") == "open";
  })) << peek(s.app, "ui.shell.apps.keys.status");
  EXPECT_EQ(peek(s.app, "ui.shell.includes.keys.keys"), "yes");
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.grants.keys.allowed"), "delegate.keys");
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.grants.keys.remember"), "1");
  s.rt().render();
  EXPECT_FALSE(s.be.saw("window:Keys asks")) << "answered";

  // Optional: it opens without; denied, it stays as it is; allowed in Permissions..., it opens
  // again with it and its items join the shell's File.
  s.open("lab", "lab.ari");
  EXPECT_EQ(peek(s.app, "ui.shell.apps.lab.status"), "open");
  s.rt().render();
  ASSERT_TRUE(s.be.saw("window:FE Lab asks")) << joined(s.be.log);
  EXPECT_FALSE(has(s.be.menu({"File"}), "item:Export STL..."));
  s.click("Deny");
  s.rt().render();
  EXPECT_FALSE(s.be.saw("window:FE Lab asks"));
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.grants.lab.denied"), "extend.menubar");
  s.click("Permissions...", "FE Lab");
  s.rt().render();
  const std::string menubar = "add items to the shell's menus (extend.menubar)";
  ASSERT_TRUE(s.be.saw("check:" + menubar + "=0")) << joined(s.be.log);
  s.click(menubar);
  ASSERT_TRUE(pump_until(s.rt(), [&] {
    s.rt().render();
    return has(s.be.menu({"File"}), "item:Export STL...");
  })) << joined(s.be.log);
  EXPECT_EQ(peek(s.app, "ui.shell.apps.lab.status"), "open");

  // A required one denied: refused, naming it.
  s.open("nokeys", "keys.ari");
  EXPECT_EQ(peek(s.app, "ui.shell.apps.nokeys.status"), "asking");
  s.click("Deny");
  ASSERT_TRUE(pump_until(s.rt(), [&] {
    return peek(s.app, "ui.shell.apps.nokeys.status") == "refused";
  })) << peek(s.app, "ui.shell.apps.nokeys.status");
  EXPECT_NE(peek(s.app, "ui.shell.apps.nokeys.error").find("delegate.keys"), std::string::npos)
      << peek(s.app, "ui.shell.apps.nokeys.error");
}

// The scene window's view takes what its application adds to `scene`, with extend.context_menu;
// a view with nothing added opens no menu.
TEST(AriadneContributesRuntime, ASceneWindowTakesItsApplicationsSceneItems) {
  cvc::app app;
  Runtime rt(app, "ui");
  ShellBackend be;
  rt.set_backend(&be);
  Widget view = custom("viewport");
  Value::Entry flag;
  flag.first = "scene_window";
  flag.second.scalar = "true";
  view.props.kind = Value::Kind::Map;
  view.props.entries.push_back(flag);
  view.context_menu = true;
  view.context_menu_id = "scene";
  Widget mount = group({window("Viewer", {view})});
  mount.scope = "includes.viewer";
  mount.app_name = "Viewer";
  auto held = std::make_shared<MountGrants>();
  held->held = {"extend.context_menu"};
  mount.grants = held;
  auto adds = std::make_shared<Contributions>();
  adds->context_menus.push_back(
      {"scene", {menu_action("Smooth this mesh", "(state-set \"smoothed\" \"yes\")")}});
  mount.contributes = adds;
  Widget bare = group({window("Bare", {view})}); // a scene window with nothing added
  bare.scope = "includes.bare";
  bare.app_name = "Bare";
  rt.set_root(group({mount, bare}));
  be.open_ctx = [](const std::string &, ContextMenuOver over) {
    return over == ContextMenuOver::Item;
  };
  rt.render();
  rt.render();
  EXPECT_EQ(be.ctx_items(), (std::vector<std::string>{"name:Viewer", "item:Smooth this mesh"}))
      << joined(be.log);
  be.click = "Smooth this mesh";
  pump(rt, 3);
  EXPECT_EQ(peek(app, "ui.includes.viewer.smoothed"), "yes");
  int menus = 0;
  rt.render();
  for (const std::string &e : be.log)
    menus += e.rfind("ctx:", 0) == 0 ? 1 : 0;
  EXPECT_LE(menus, 1) << "the bare view opens none\n" << joined(be.log);
}

// SH18 reads request.main_view when a request is made (ARIADNE_SHELL.md 4.14), so withdrawing it in
// Permissions... reaches a program that was already running: its next request is refused. An
// application a request put in front goes back from the main view at the next frame.
TEST(AriadneContributesRuntime, WithdrawingRequestMainViewRefusesARunningProgramAndSendsItBack) {
  const char *const shell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
front: shell.front
main_window:
  bind: shell.settings.main_window
  show: color
menubar:
  - menu: File
    items:
      - { menu_item: Open, on: (state-set "opened" "yes") }
root:
  - mounts: apps
    grants: [extend.tray, request.main_view]
)";
  DrawsScenes scene; // SH6: only an application with a scene this host draws can be in front
  Shell s("main_view", shell, &scene);
  write_doc(s.dir, "racer.ari", R"(meta: { name: Racer, min_libcvc: "0.0.0" }
requires:
  - {name: request.main_view, optional: true}
scene:
  nodes:
    - { node: car, source: { primitive: cube } }
root:
  - text: racing
)");
  put(s.app, "ui.shell.shell.settings.main_window.override", "always");
  s.open("racer", "racer.ari");
  ASSERT_EQ(peek(s.app, "ui.shell.apps.racer.status"), "open");
  const std::string racer = "ui.shell.includes.racer";

  // In front by a request it was granted.
  ASSERT_EQ(run_in(s.rt(), racer, "(state-set \"first\" (app-request-view \"main\"))"), "");
  EXPECT_EQ(peek(s.app, racer + ".first"), "granted");
  EXPECT_EQ(peek(s.app, "ui.shell.shell.front"), "racer");

  // A program started while it holds the grant, which asks again later.
  bool ended = false;
  std::string how = "unset";
  LaneProcess p;
  p.program = "(begin (while (not (state-exists \"go\")) (sleep 0.01))"
              " (state-set \"answer\" (app-request-view \"main\")))";
  p.name = "sh9-waits";
  p.scope = racer;
  p.done = [&](const std::string &h) {
    ended = true;
    how = h;
  };
  s.rt().start_process(std::move(p));
  s.rt().render();
  ASSERT_FALSE(ended) << how;

  s.click("Permissions...", "Racer");
  s.rt().render();
  ASSERT_TRUE(s.be.saw("window:Racer: Permissions")) << joined(s.be.log);
  const std::string view = "ask to fill the main view (request.main_view)";
  ASSERT_TRUE(s.be.saw("check:" + view + "=1")) << joined(s.be.log);
  s.click(view);
  s.rt().render();
  EXPECT_TRUE(s.be.saw("check:" + view + "=0")) << joined(s.be.log);
  EXPECT_EQ(peek(s.app, "ui.shell.shell.front"), "") << "a request put it in front: it goes back";
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.apps.racer.grants").find("request.main_view"),
            std::string::npos);
  ASSERT_FALSE(ended) << "the withdrawal left the running program running; " << how;

  put(s.app, racer + ".go", "1");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return ended; }));
  EXPECT_EQ(how, "");
  EXPECT_EQ(peek(s.app, racer + ".answer"), "refused");
  EXPECT_EQ(peek(s.app, "ui.shell.shell.front"), "");
  EXPECT_EQ(peek(s.app, "ui.shell.apps.racer.status"), "open") << "withdrawn, not reopened";
}

// ── SH19c: menus by id, groups and order, an item's key, ariadne.mounted ────────────────────────

namespace {
// A shell with a Help menu by id, its own key (Ctrl+Q), and a slot that grants delegate.keys.
const char *const kShellHelp = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
keys:
  quit: { label: Quit the shell, key: Ctrl+Q, on: (state-set "quit" "yes") }
menubar:
  - menu: Help
    id: help
    items:
      - { menu_item: Shell guide, on: (state-set "guide" "yes") }
root:
  - mounts: apps
    grants: [extend.tray, extend.menubar, delegate.keys]
)";
// An application adding to Help by its id, in two groups, with keys of its own on its items.
const char *const kHelpLab = R"(meta: { name: FE Lab, min_libcvc: "0.0.0" }
requires:
  - {name: extend.menubar, optional: true}
  - {name: delegate.keys, optional: true}
keys:
  go: { label: Go, key: Ctrl+G, on: (state-set "went" "yes") }
  stop: { label: Stop, key: Ctrl+Q, on: (state-set "stopped" "yes") }
  leave: { label: Leave, key: Escape, on: (state-set "left" "yes") }
contributes:
  menus:
    help:
      - { menu_item: Lab guide, on: (state-set "lab_guide" "yes"), section: b, order: 2 }
      - { menu_item: About FE Lab, on: (state-set "about" "yes"), section: a }
      - { menu_item: Lab notes, on: (state-set "notes" "yes"), section: b, order: 1 }
menubar:
  - menu: Run
    items:
      - { menu_item: Go, key: go }
      - { menu_item: Stop, key: stop }
      - { menu_item: Leave, key: leave }
root:
  - text: lab
)";
} // namespace

// ARIADNE_SHELL.md 4.7 (SH19c) a lower-case key under contributes: menus: names a menu's id: the
// application's items join the shell's Help after its own, under its name, sorted by section: then
// order:, and run in its scope.
TEST(AriadneContributesRuntime, SH19_AnItemAddedByIdJoinsItsMenuGroupedAndSorted) {
  Shell s("help_id", kShellHelp);
  write_doc(s.dir, "help_lab.ari", kHelpLab);
  s.open("lab", "help_lab.ari");
  ASSERT_EQ(peek(s.app, "ui.shell.apps.lab.status"), "open")
      << peek(s.app, "ui.shell.apps.lab.error");
  s.rt().render();
  EXPECT_EQ(s.be.menu({"Help"}),
            (std::vector<std::string>{"item:Shell guide", "---", "name:FE Lab", "item:About FE Lab",
                                      "item:Lab notes", "item:Lab guide"}))
      << joined(s.be.log);
  EXPECT_TRUE(s.be.menu({"FE Lab", "Help"}).empty()) << "it has a home: not in its own menu";
  s.click("Lab notes", "Help");
  EXPECT_EQ(peek(s.app, "ui.shell.includes.lab.notes"), "yes") << "the application's scope";

  // A shell with no menu of that id: the items go in the application's own menu, titled Help.
  Shell bare("help_none");
  write_doc(bare.dir, "help_lab.ari", kHelpLab);
  bare.open("lab", "help_lab.ari");
  bare.rt().render();
  const std::vector<std::string> own = bare.be.menu({"FE Lab", "Help"});
  EXPECT_TRUE(has(own, "item:About FE Lab")) << joined(bare.be.log);
}

// ARIADNE_SHELL.md 4.7 (SH19c) an item's key: shows its binding's key; a key the shell keeps
// (Ctrl+Q) or the backend keeps (Escape) shows shadowed, and opening warns once; an item with no
// on: runs its binding's. Without delegate.keys every key shows shadowed. ariadne.mounted is 1 in a
// mount and 0 in the outermost document.
TEST(AriadneContributesRuntime, SH19_AnItemShowsItsKeyAndTheShellsKeysWin) {
  Shell s("keys", kShellHelp);
  write_doc(s.dir, "help_lab.ari", kHelpLab);
  s.open("lab", "help_lab.ari");
  ASSERT_EQ(peek(s.app, "ui.shell.apps.lab.status"), "open")
      << peek(s.app, "ui.shell.apps.lab.error");
  s.rt().render();
  EXPECT_EQ(s.be.menu({"FE Lab", "Run"}),
            (std::vector<std::string>{"item:Go [Ctrl+G]", "item:Stop [(Ctrl+Q)]",
                                      "item:Leave [(Escape)]"}))
      << joined(s.be.log);
  const std::vector<std::string> warnings = s.rt().take_reactive_warnings();
  EXPECT_TRUE(warned(warnings, "its key 'Ctrl+Q' for 'stop' is the document's that loads it"))
      << joined(warnings);
  EXPECT_TRUE(warned(warnings, "its key 'Escape' for 'leave' is the host's")) << joined(warnings);
  s.click("Go", "Run");
  EXPECT_EQ(peek(s.app, "ui.shell.includes.lab.went"), "yes") << "its binding's on:, in its scope";
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.mounted"), "0");
  EXPECT_EQ(peek(s.app, "ui.shell.includes.lab.ariadne.mounted"), "1");
  // The host's libcvc version, for each document's About window.
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.libcvc"), cvc::ariadne::libcvc_version());
  EXPECT_EQ(peek(s.app, "ui.shell.includes.lab.ariadne.libcvc"), cvc::ariadne::libcvc_version());

  // Not granted delegate.keys: its keys never reach it, so each shows shadowed.
  Shell held("keys_none");
  write_doc(held.dir, "help_lab.ari", kHelpLab);
  held.open("lab", "help_lab.ari");
  held.rt().render();
  EXPECT_TRUE(has(held.be.menu({"FE Lab", "Run"}), "item:Go [(Ctrl+G)]")) << joined(held.be.log);
}
