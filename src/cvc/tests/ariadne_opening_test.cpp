// Opening documents from files and the network (docs/roadmap/ARIADNE_SHELL.md 4.12, 4.13; SH14).
//
// A mounts: slot with `opening:` opens a document from a file or a link (a file: or remote:
// principal) as a browser opens a page: at once, sandboxed, with a badge in its windows' titles
// and its menu. Its sheet comes first, before any of its programs runs, only when it asks for more
// than the sandbox gives (a token the slot puts to the user, a host verb) or when the shell asks
// before every one. Cancel runs nothing. The settings narrow what opens: only the catalog's
// applications, nothing unsigned; a publisher the user trusts opens without the sheet until its
// asks grow. A mounted document holding request.open asks its shell to open a document beside it,
// with (app-open URI (dict "from" TEXT)), taken only within a second of its own input.
//
// The runtime is tested GL-free, on AppRuntime with a backend that draws nothing, and the sheet in
// FTXUI and tvision's hosted mode.

#include "local_http_server.h"

#include <algorithm>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/aria.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/doc_link.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/input.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/net_host.h>
#include <cvc/ariadne/principal.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/net/http_client.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace cvc::ariadne;
namespace fs = std::filesystem;
using cvc_test::LocalHttpServer;

namespace {

// A backend that draws nothing; the log says what the walk drew ("window:<title>", "text:<line>",
// "button:<label>", "item:<label>", "name:<label>" for a disabled item). `click` is a button's
// label to click once, as drawn. `raised` keeps, across frames, each window the walk brought to
// the front, as "<frame>:<how>:<title>": `focus` with the keys (focus_next_window), `lift`
// without them (raise_next_window, which it says it has while `lifts`).
struct LogBackend : Backend {
  std::vector<std::string> log, raised;
  std::string click, raise_next;
  int disabled = 0, frame = 0;
  bool lifts = true;
  // ARIADNE_SHELL_SH20.md 5.7: when `reports`, the window titled `focused` says it has the focus,
  // as ImGui's do; focus_next_window makes the next window begun that one, focus_main_view none
  // (logged "main").
  bool reports = false, focused_now = false;
  std::string focused;
  bool reports_focus() const override { return reports; }
  bool window_focused() const override { return focused_now; }
  void focus_main_view() override {
    log.emplace_back("main");
    focused.clear();
  }
  Capabilities capabilities() const override {
    Capabilities c;
    c.windows = true;
    c.menubar = true;
    c.raise_behind = lifts;
    return c;
  }
  void begin_frame() override {
    log.clear();
    ++frame;
  }
  bool begin_main_menu_bar() override { return true; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *l) override {
    log.push_back(std::string("menu:") + l);
    return true;
  }
  void end_menu() override { log.emplace_back("/menu"); }
  bool begin_window(const char *t, const char *, const Size &, float, bool *) override {
    log.push_back(std::string("window:") + t);
    if (!raise_next.empty())
      raised.push_back(std::to_string(frame) + ":" + raise_next + ":" + t);
    if (raise_next == "focus")
      focused = t;
    raise_next.clear();
    focused_now = reports && !focused.empty() && focused == t;
    return true;
  }
  void end_window() override { log.emplace_back("/window"); }
  void focus_next_window() override { raise_next = "focus"; }
  void raise_next_window() override { raise_next = "lift"; }
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *t) override { log.push_back(std::string("text:") + t); }
  void text_value(const char *l, const std::string &v) override {
    log.push_back(std::string("text:") + l + ": " + v);
  }
  void separator() override {}
  void begin_disabled() override { ++disabled; }
  void end_disabled() override { --disabled; }
  bool button(const char *l) override {
    log.push_back(std::string("button:") + l);
    if (click.empty() || click != l || disabled > 0)
      return false;
    click.clear();
    return true;
  }
  bool menu_item_action(const char *l) override {
    log.push_back(std::string(disabled > 0 ? "name:" : "item:") + l);
    return false;
  }
  BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  BoolEdit checkbox(const char *l, bool cur) override {
    log.push_back(std::string("check:") + l + (cur ? "=1" : "=0"));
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
  CustomEdit custom_widget(const char *, const std::string &, const Widget &) override {
    CustomEdit e;
    e.handled = true;
    return e;
  }
  bool saw(const std::string &s) const { return std::find(log.begin(), log.end(), s) != log.end(); }
  // An entry of the log that starts with `s`, or "".
  std::string starting(const std::string &s) const {
    for (const std::string &e : log)
      if (e.rfind(s, 0) == 0)
        return e;
    return std::string();
  }
  std::string all() const {
    std::string out;
    for (const std::string &e : log)
      out += e + "\n";
    return out;
  }
  // The raises since `mark` (an earlier raised.size()), each "<how>:<title>" on a line of its own,
  // a frame's in the order the walk met them, and "|" between frames.
  std::string raised_since(std::size_t mark) const {
    std::string out, at;
    for (std::size_t i = mark; i < raised.size(); ++i) {
      const std::size_t colon = raised[i].find(':');
      const std::string f = raised[i].substr(0, colon);
      if (!out.empty())
        out += f == at ? "\n" : "\n|\n";
      at = f;
      out += raised[i].substr(colon + 1);
    }
    return out;
  }
};

std::string peek(cvc::app &app, const std::string &path) {
  const cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? const_cast<cvc::state *>(n)->value() : std::string();
}
void put(cvc::app &app, const std::string &path, const std::string &value) {
  cvc::state::instance(app)(path).value(value);
}
bool contains(const std::string &s, const std::string &part) {
  return s.find(part) != std::string::npos;
}

template <class Pred> bool pump_until(Runtime &rt, Pred pred, int budget_ms = 8000) {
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

// Run `program` in the mount at `scope` as a host's program (no input of the user's before it),
// until it ends: "", or why it failed.
std::string run_in(Runtime &rt, const std::string &scope, const std::string &program) {
  bool ended = false;
  std::string how = "unset";
  LaneProcess p;
  p.program = program;
  p.name = "sh14";
  p.scope = scope;
  p.done = [&](const std::string &h) {
    ended = true;
    how = h;
  };
  rt.start_process(std::move(p));
  return pump_until(rt, [&] { return ended; }) ? how : "timed out";
}

struct TempDir {
  fs::path path;
  explicit TempDir(const std::string &name)
      : path(fs::temp_directory_path() / (name + "-" + std::to_string(std::random_device{}()) +
                                          "-" + std::to_string(std::random_device{}()))) {
    fs::remove_all(path);
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

fs::path write_doc(const fs::path &dir, const std::string &name, const std::string &text) {
  fs::create_directories((dir / name).parent_path());
  const fs::path p = dir / name;
  std::ofstream(p, std::ios::binary) << text;
  return p;
}

// A document that asks for nothing beyond the sandbox.
const char *const kPlain = R"(meta: { name: Plain, description: A plain page, min_libcvc: "0.0.0" }
init: (state-set "inits" "1")
windows:
  - window: Plain
    children:
      - text: plain body
)";
// ... one that asks for keys, which it does not open without (the slot puts them to the user).
const char *const kKeys = R"(meta: { name: Keys, min_libcvc: "0.0.0" }
requires: [delegate.keys]
init: (state-set "inits" "1")
root:
  - text: keys
)";
// ... one that would like keys, and opens without them.
const char *const kMaybe = R"(meta: { name: Maybe, min_libcvc: "0.0.0" }
requires: [{name: delegate.keys, optional: true}]
init: (state-set "inits" "1")
root:
  - text: maybe
)";
// ... one that calls a host verb a sandboxed document may not call without a grant.
const char *const kVerb = R"(meta: { name: Lister, min_libcvc: "0.0.0" }
requires: [notify-list]
init: (state-set "inits" "1")
root:
  - text: lister
)";

// The shell: a slot whose opening: settings are at settings.opening, which grants request.open
// and puts keys and network origins to the user.
const char *const kShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    grants:
      grant: [extend.tray, extend.settings, request.open]
      ask: [delegate.keys, net.origin]
    opening: { bind: settings.opening }
)";

// The requester: a catalog application (local) asking for request.open, with buttons that ask its
// shell to open what `link` names, and the answer kept at opened, kind and why.
const char *const kFeed = R"(meta: { name: Feed, min_libcvc: "0.0.0" }
requires: [{name: request.open, optional: true}]
init: (state-set "holds" (if (has? "request.open") "yes" "no"))
functions: |
  (defun ask (uri)
    (set r (app-open uri (dict "from" "posted by @bob")))
    (state-set "opened" (if (get-attr r "opened") "yes" "no"))
    (state-set "front" (if (get-attr r "front") "yes" "no"))
    (state-set "kind" (get-attr r "kind"))
    (state-set "why" (get-attr r "error")))
  (defun info (uri)
    (set r (app-info uri))
    (state-set "info.ok" (if (get-attr r "ok") "yes" "no"))
    (state-set "info.name" (get-attr r "name"))
    (state-set "info.kind" (get-attr r "kind")))
windows:
  - window: Feed
    children:
      - button: Open the link
        on: (ask (state-get "link"))
      - button: Read the link
        on: (info (state-get "link"))
      - button: Open it later
        on: (begin (sleep 1.3) (ask (state-get "link")))
      - button: Open it soon
        on: (begin (sleep 0.3) (ask (state-get "link")))
)";

struct Opening {
  TempDir dir;
  cvc::app app;
  AppRuntime art{app, "ui.shell"};
  LogBackend be;
  explicit Opening(const std::string &name, const char *shell = kShell, bool net = false)
      : dir(name) {
    write_doc(dir.path, "plain.ari", kPlain);
    write_doc(dir.path, "keys.ari", kKeys);
    write_doc(dir.path, "maybe.ari", kMaybe);
    write_doc(dir.path, "lister.ari", kVerb);
    write_doc(dir.path, "feed.ari", kFeed);
    write_doc(dir.path, "notes.txt", "not a document\n");
    if (net) {
      NetHostConfig c;
      c.enabled = true;
      EXPECT_EQ(art.enable_net(c), "");
    }
    art.set_doc_cache((dir.path / "cache").string());
    art.set_backend(be);
    art.load(write_doc(dir.path, "shell.ari", shell).string());
  }
  Runtime &rt() { return art.runtime(); }
  std::string uri(const std::string &doc) const { return (dir.path / doc).generic_string(); }
  std::string entry(const std::string &as, const std::string &key) {
    return peek(app, "ui.shell.apps." + as + "." + key);
  }
  std::string in(const std::string &as, const std::string &key) {
    return peek(app, "ui.shell.includes." + as + "." + key);
  }
  void setting(const std::string &leaf, const std::string &value) {
    put(app, "ui.shell.settings.opening." + leaf, value);
  }
  // Write the entry and pump until it settles: open, refused or asking.
  std::string open(const std::string &as, const std::string &uri_, bool catalog = false) {
    if (catalog)
      put(app, "ui.shell.apps." + as + ".catalog", "1");
    put(app, "ui.shell.apps." + as + ".uri", uri_);
    pump_until(rt(), [&] {
      const std::string s = entry(as, "status");
      return s == "open" || s == "refused" || s == "asking";
    });
    pump(rt(), 2);
    return entry(as, "status");
  }
  // Click `label` in the next frame, then let what it runs finish.
  void click(const std::string &label) {
    be.click = label;
    rt().render();
    rt().drain();
    pump(rt(), 3);
  }
  bool sheet_up() {
    rt().render();
    return !be.starting("window:Open ").empty();
  }
};

} // namespace

// ── the loader ──────────────────────────────────────────────────────────────────────────────────

TEST(AriadneOpeningLoader, ASlotsOpeningIsReadAndABadOneWarns) {
  cvc::app app;
  const LoadResult r = load_string(app, R"(meta: { name: S, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    opening: { bind: s.opening, open: catalog, ask: true, refuse_unsigned: false }
  - mounts: more
    opening: { open: everything, ask: maybe, colour: blue }
)");
  ASSERT_TRUE(r.ok) << r.error;
  std::vector<const Widget *> slots;
  std::vector<const Widget *> todo{&r.root};
  while (!todo.empty()) {
    const Widget *w = todo.back();
    todo.pop_back();
    if (w->kind == Kind::Mounts)
      slots.push_back(w);
    for (const Widget &c : w->children)
      todo.push_back(&c);
  }
  ASSERT_EQ(slots.size(), 2u);
  const auto by = [&](const std::string &key) -> const OpeningSpec * {
    for (const Widget *w : slots)
      if (w->bind == key)
        return w->mounts && w->mounts->opening ? w->mounts->opening.get() : nullptr;
    return nullptr;
  };
  const OpeningSpec *a = by("apps");
  ASSERT_NE(a, nullptr);
  EXPECT_EQ(a->bind, "s.opening");
  EXPECT_EQ(a->open, "catalog");
  EXPECT_TRUE(a->ask);
  EXPECT_FALSE(a->refuse_unsigned);
  const OpeningSpec *b = by("more");
  ASSERT_NE(b, nullptr) << "a bad block still opens with the defaults";
  EXPECT_EQ(b->open, "any");
  EXPECT_FALSE(b->ask);
  std::string warnings;
  for (const std::string &w : r.warnings)
    warnings += w + "\n";
  EXPECT_TRUE(contains(warnings, "opening: open: is any or catalog")) << warnings;
  EXPECT_TRUE(contains(warnings, "opening: ask: is true or false")) << warnings;
  EXPECT_TRUE(contains(warnings, "'colour' is not one of")) << warnings;
}

// ── the sheet ───────────────────────────────────────────────────────────────────────────────────

TEST(AriadneOpening, ADocumentThatAsksForNothingOpensWithNoSheet) {
  Opening s("sh14_nothing");
  ASSERT_EQ(s.open("plain", s.uri("plain.ari")), "open") << s.entry("plain", "error");
  EXPECT_EQ(s.in("plain", "inits"), "1") << "its init: ran as it opened";
  EXPECT_FALSE(s.sheet_up()) << s.be.all();
  EXPECT_TRUE(contains(s.entry("plain", "principal"), "file:")) << "sandboxed";
  // Its badge: where it comes from and how far it is trusted, in its window's title.
  const std::string badge = s.entry("plain", "badge");
  EXPECT_TRUE(contains(badge, "a file in ")) << badge;
  EXPECT_TRUE(contains(badge, "unsigned")) << badge;
  s.rt().render();
  EXPECT_TRUE(s.be.saw("window:Plain [" + badge + "]")) << s.be.all();
}

TEST(AriadneOpening, OneThatAsksShowsTheSheetBeforeAnyOfItsProgramsRuns) {
  Opening s("sh14_asks");
  ASSERT_EQ(s.open("keys", s.uri("keys.ari")), "asking") << s.entry("keys", "error");
  EXPECT_EQ(s.in("keys", "inits"), "") << "held back: its init: has not run";
  EXPECT_TRUE(s.rt().mounts().empty() || !s.rt().mounts().front().mounted);
  EXPECT_EQ(s.entry("keys", "asking"), "delegate.keys");
  ASSERT_TRUE(s.sheet_up()) << s.be.all();
  EXPECT_TRUE(s.be.saw("window:Open Keys?")) << s.be.all();
  EXPECT_TRUE(s.be.saw("text:In its own words: \"Keys\"")) << s.be.all();
  EXPECT_TRUE(contains(s.be.starting("text:From: a file in "), "From: a file in ")) << s.be.all();
  EXPECT_TRUE(s.be.saw("text:Unsigned: no one vouches for it")) << s.be.all();
  EXPECT_TRUE(contains(s.be.starting("text:- "), "(it does not open without this)")) << s.be.all();
  EXPECT_TRUE(s.be.saw("button:Allow"));
  EXPECT_TRUE(s.be.saw("button:Cancel"));
  EXPECT_FALSE(s.be.saw("button:Open without them")) << "it requires what it asks for";
  EXPECT_FALSE(s.be.saw("button:Always trust this publisher")) << "unsigned";
  // Allow: it opens with what it asked for, and its init: runs now.
  s.click("Allow");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.entry("keys", "status") == "open"; }))
      << s.entry("keys", "error");
  EXPECT_EQ(s.in("keys", "inits"), "1");
  EXPECT_TRUE(contains(s.entry("keys", "holds"), "delegate.keys")) << s.entry("keys", "holds");
  EXPECT_FALSE(s.sheet_up());
}

TEST(AriadneOpening, AHostVerbItAsksForIsOnTheSheetAndAllowedByIt) {
  Opening s("sh14_verb");
  ASSERT_EQ(s.open("lister", s.uri("lister.ari")), "asking") << s.entry("lister", "error");
  EXPECT_EQ(s.entry("lister", "asking"), "verb:notify-list");
  ASSERT_TRUE(s.sheet_up());
  EXPECT_TRUE(s.be.saw("text:- call (notify-list) (it does not open without this)")) << s.be.all();
  s.click("Allow");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.entry("lister", "status") == "open"; }))
      << s.entry("lister", "error");
  EXPECT_EQ(run_in(s.rt(), "ui.shell.includes.lister", "(notify-list)"), "")
      << "the sheet granted it by name";
}

TEST(AriadneOpening, CancelRunsNothing) {
  Opening s("sh14_cancel");
  ASSERT_EQ(s.open("keys", s.uri("keys.ari")), "asking");
  ASSERT_TRUE(s.sheet_up());
  s.click("Cancel");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.rt().mounts().empty(); }));
  EXPECT_EQ(cvc::state::instance(s.app).findDescendant("ui.shell.apps.keys"), nullptr)
      << "its entry went";
  EXPECT_EQ(s.in("keys", "inits"), "") << "nothing of it ran";
  EXPECT_FALSE(s.sheet_up());
}

TEST(AriadneOpening, OpenWithoutThemWhenEverythingItAsksForIsOptional) {
  Opening s("sh14_without");
  ASSERT_EQ(s.open("maybe", s.uri("maybe.ari")), "asking");
  EXPECT_EQ(s.in("maybe", "inits"), "") << "the sheet comes before its init:, optional asks too";
  ASSERT_TRUE(s.sheet_up());
  EXPECT_TRUE(s.be.saw("button:Open without them")) << s.be.all();
  s.click("Open without them");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.entry("maybe", "status") == "open"; }))
      << s.entry("maybe", "error");
  EXPECT_EQ(s.in("maybe", "inits"), "1");
  EXPECT_FALSE(contains(s.entry("maybe", "holds"), "delegate.keys"));
  // Closed and opened again: answered, no sheet.
  cvc::state::instance(s.app)("ui.shell.apps").removeChild("maybe");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.rt().mounts().empty(); }));
  EXPECT_EQ(s.open("maybe", s.uri("maybe.ari")), "open");
  EXPECT_FALSE(s.sheet_up());
}

TEST(AriadneOpening, AskBeforeOpeningPutsTheSheetBeforeEveryOne) {
  Opening s("sh14_ask_first");
  s.setting("ask", "1");
  ASSERT_EQ(s.open("plain", s.uri("plain.ari")), "asking");
  EXPECT_EQ(s.in("plain", "inits"), "");
  ASSERT_TRUE(s.sheet_up());
  EXPECT_TRUE(s.be.saw("text:It asks for nothing beyond what every document from a file or the "
                       "network gets."))
      << s.be.all();
  EXPECT_FALSE(s.be.saw("button:Open without them"));
  s.click("Allow");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.entry("plain", "status") == "open"; }));
  EXPECT_EQ(s.in("plain", "inits"), "1");
  // A catalog application is not asked.
  EXPECT_EQ(s.open("cat", s.uri("feed.ari"), true), "open") << s.entry("cat", "error");
  EXPECT_EQ(s.entry("cat", "principal"), "local");
  EXPECT_EQ(s.entry("cat", "badge"), "") << "the catalog's carry no badge";
}

TEST(AriadneOpening, RefuseUnsignedAndOnlyCatalogApplicationsEachRefuse) {
  Opening s("sh14_refuse");
  s.setting("refuse_unsigned", "1");
  EXPECT_EQ(s.open("plain", s.uri("plain.ari")), "refused");
  EXPECT_TRUE(contains(s.entry("plain", "error"), "it is unsigned, and the shell refuses unsigned"))
      << s.entry("plain", "error");
  EXPECT_EQ(s.in("plain", "inits"), "") << "nothing of it ran";
  EXPECT_FALSE(s.sheet_up());
  cvc::state::instance(s.app)("ui.shell.apps").removeChild("plain");
  pump(s.rt());
  s.setting("refuse_unsigned", "0");
  s.setting("open", "catalog");
  EXPECT_EQ(s.open("plain2", s.uri("plain.ari")), "refused");
  EXPECT_TRUE(contains(s.entry("plain2", "error"), "not one of this shell's catalog applications"))
      << s.entry("plain2", "error");
  EXPECT_EQ(s.in("plain2", "inits"), "");
  // ... and the catalog's still open.
  EXPECT_EQ(s.open("cat", s.uri("feed.ari"), true), "open") << s.entry("cat", "error");
  // Back to any file or link: it opens, marked unsigned.
  cvc::state::instance(s.app)("ui.shell.apps").removeChild("plain2");
  pump(s.rt());
  s.setting("open", "any");
  EXPECT_EQ(s.open("plain3", s.uri("plain.ari")), "open") << s.entry("plain3", "error");
  EXPECT_TRUE(contains(s.entry("plain3", "badge"), "unsigned"));
}

// A slot without opening: opens as before SH14: no sheet, no badge.
TEST(AriadneOpening, ASlotWithoutOpeningOpensAsBefore) {
  Opening s("sh14_no_opening", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    grants: { grant: [extend.tray, extend.settings], ask: [delegate.keys] }
)");
  EXPECT_EQ(s.open("maybe", s.uri("maybe.ari")), "open") << "SH9's ask: an optional ask opens";
  EXPECT_EQ(s.entry("maybe", "badge"), "");
  s.rt().render();
  EXPECT_TRUE(s.be.saw("window:Maybe asks")) << "SH9's dialog, not the sheet\n" << s.be.all();
  EXPECT_FALSE(s.sheet_up());
}

// ── request.open ────────────────────────────────────────────────────────────────────────────────

TEST(AriadneOpeningRequest, TheOpenedApplicationIsTheRequestersSibling) {
  Opening s("sh14_request");
  ASSERT_EQ(s.open("feed", s.uri("feed.ari"), true), "open") << s.entry("feed", "error");
  EXPECT_EQ(s.in("feed", "holds"), "yes") << "(has? \"request.open\")";
  put(s.app, "ui.shell.includes.feed.link", s.uri("plain.ari"));
  s.click("Open the link");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "kind").empty(); }))
      << s.in("feed", "why");
  EXPECT_EQ(s.in("feed", "opened"), "yes") << s.in("feed", "why");
  EXPECT_EQ(s.in("feed", "front"), "no") << "a new entry: the shell raised nothing";
  EXPECT_EQ(s.in("feed", "kind"), "ari");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.entry("plain", "status") == "open"; }))
      << s.entry("plain", "status") << " " << s.entry("plain", "error");
  // In the shell's own slot, beside the feed: neither is inside the other.
  EXPECT_EQ(s.entry("plain", "uri"), s.uri("plain.ari"));
  EXPECT_EQ(s.entry("plain", "requested_by"), "Feed");
  EXPECT_EQ(s.entry("plain", "from"), "posted by @bob");
  bool feed = false, plain = false;
  for (const Runtime::MountState &m : s.rt().mounts()) {
    feed = feed || m.scope == "ui.shell.includes.feed";
    plain = plain || m.scope == "ui.shell.includes.plain";
  }
  EXPECT_TRUE(feed && plain) << "siblings under the shell";
  EXPECT_TRUE(contains(s.entry("plain", "principal"), "file:")) << "sandboxed as its own";
  EXPECT_TRUE(contains(s.entry("plain", "badge"), "opened from Feed")) << s.entry("plain", "badge");
  // Neither reaches the other's state: each writes under its own prefix.
  EXPECT_EQ(run_in(s.rt(), "ui.shell.includes.plain", "(state-set \"opened\" \"mine\")"), "");
  EXPECT_EQ(s.in("feed", "opened"), "yes");
  EXPECT_EQ(s.in("plain", "opened"), "mine");
  // Asking for one that is open already opens nothing more: it comes to the front.
  put(s.app, "ui.shell.includes.feed.front", "");
  s.click("Open the link");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "front").empty(); }));
  EXPECT_EQ(s.in("feed", "front"), "yes");
  pump(s.rt(), 5);
  int entries = 0;
  for (const std::string &c : cvc::state::instance(s.app)("ui.shell.apps").childNames())
    entries += peek(s.app, "ui.shell.apps." + c + ".uri") == s.uri("plain.ari") ? 1 : 0;
  EXPECT_EQ(entries, 1);
}

TEST(AriadneOpeningRequest, ARequestWithNoInputBeforeItIsDropped) {
  Opening s("sh14_dropped");
  ASSERT_EQ(s.open("feed", s.uri("feed.ari"), true), "open");
  const std::string program = "(begin (set r (app-open \"" + s.uri("plain.ari") +
                              "\")) (state-set \"opened\" (if (get-attr r \"opened\") \"yes\" "
                              "\"no\")) (state-set \"why\" (get-attr r \"error\")))";
  EXPECT_EQ(run_in(s.rt(), "ui.shell.includes.feed", program), "");
  EXPECT_EQ(s.in("feed", "opened"), "no");
  EXPECT_TRUE(contains(s.in("feed", "why"), "dropped")) << s.in("feed", "why");
  pump(s.rt(), 5);
  EXPECT_EQ(s.rt().mounts().size(), 1u) << "nothing opened";
  // Its own input more than a second before the call is too long ago: the second counts to when
  // app-open is called.
  cvc::state::instance(s.app)("ariadne.limits.action_max_time").value(30.0);
  put(s.app, "ui.shell.includes.feed.link", s.uri("plain.ari"));
  put(s.app, "ui.shell.includes.feed.why", "");
  s.click("Open it later");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "why").empty(); }, 10000));
  EXPECT_EQ(s.in("feed", "opened"), "no");
  EXPECT_TRUE(contains(s.in("feed", "why"), "dropped")) << s.in("feed", "why");
  pump(s.rt(), 5);
  EXPECT_EQ(s.rt().mounts().size(), 1u) << "nothing opened";
}

TEST(AriadneOpeningRequest, ALinkThatIsNotADocumentComesBackAsOtherAndNothingOpens) {
  Opening s("sh14_other");
  ASSERT_EQ(s.open("feed", s.uri("feed.ari"), true), "open");
  put(s.app, "ui.shell.includes.feed.link", s.uri("notes.txt"));
  s.click("Open the link");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "kind").empty(); }));
  EXPECT_EQ(s.in("feed", "kind"), "other");
  EXPECT_EQ(s.in("feed", "opened"), "no");
  pump(s.rt(), 5);
  EXPECT_EQ(s.rt().mounts().size(), 1u);
  // app-info reads a document's meta: without running any of it.
  put(s.app, "ui.shell.includes.feed.link", s.uri("plain.ari"));
  s.click("Read the link");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "info.ok").empty(); }));
  EXPECT_EQ(s.in("feed", "info.ok"), "yes");
  EXPECT_EQ(s.in("feed", "info.name"), "Plain");
  EXPECT_EQ(s.in("feed", "info.kind"), "ari");
  EXPECT_EQ(s.rt().mounts().size(), 1u) << "nothing opened, nothing run";
}

TEST(AriadneOpeningRequest, WithoutTheTokenItIsAPermissionError) {
  Opening s("sh14_no_token", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    opening: { bind: settings.opening }
)");
  ASSERT_EQ(s.open("feed", s.uri("feed.ari"), true), "open");
  EXPECT_EQ(s.in("feed", "holds"), "no");
  const std::string how =
      run_in(s.rt(), "ui.shell.includes.feed", "(app-open \"" + s.uri("plain.ari") + "\")");
  EXPECT_TRUE(contains(how, "PermissionError")) << how;
  EXPECT_TRUE(contains(how, "request.open")) << how;
}

TEST(AriadneOpeningRequest, ADocumentOutsideTheRequestersReachIsRefused) {
  Opening s("sh14_reach");
  // A sandboxed requester (a file: document) asks for a file outside its own directory.
  write_doc(s.dir.path, "inner/feed.ari", kFeed);
  ASSERT_EQ(s.open("feed", s.uri("inner/feed.ari")), "open") << s.entry("feed", "error");
  put(s.app, "ui.shell.includes.feed.link", s.uri("plain.ari"));
  s.click("Open the link");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "opened").empty(); }));
  EXPECT_EQ(s.in("feed", "opened"), "no");
  EXPECT_TRUE(contains(s.in("feed", "why"), "outside its own directory")) << s.in("feed", "why");
  // ... one in its own directory opens, beside it.
  write_doc(s.dir.path, "inner/near.ari", kPlain);
  put(s.app, "ui.shell.includes.feed.link", "near.ari");
  put(s.app, "ui.shell.includes.feed.opened", "");
  s.click("Open the link");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "opened").empty(); }));
  EXPECT_EQ(s.in("feed", "opened"), "yes") << s.in("feed", "why");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.entry("near", "status") == "open"; }))
      << s.entry("near", "error");
}

// nicotina's shape (SH15): an application whose document loads the part that asks to open links
// (main.ari loading nicotina.ari, granting it request.open). On its own its document is the
// outermost and grants any token, but there is no mounts: slot around to open a document in, so
// the part does not hold request.open: (has? "request.open") is false and app-open raises naming
// the token, and it copies its links. Mounted in a shell that grants the token, the part holds it,
// and its request opens the document in the shell's slot, beside the application.
TEST(AriadneOpeningRequest, ALoadedPartHoldsRequestOpenOnlyWithASlotAroundToOpenIn) {
  const char *const app = R"(meta: { name: App, min_libcvc: "0.0.0" }
requires: [{name: request.open, optional: true}]
root:
  - load: feed.ari
    as: feed
    grants: [extend.tray, extend.settings, request.open]
)";
  {
    TempDir dir("sh15_part_alone");
    write_doc(dir.path, "feed.ari", kFeed);
    write_doc(dir.path, "plain.ari", kPlain);
    cvc::app a;
    AppRuntime art(a, "ui.app");
    LogBackend be;
    art.set_backend(be);
    art.load(write_doc(dir.path, "app.ari", app).string());
    pump(art.runtime(), 3);
    EXPECT_EQ(peek(a, "ui.app.includes.feed.holds"), "no") << "no slot around: no request.open";
    put(a, "ui.app.includes.feed.link", (dir.path / "plain.ari").generic_string());
    be.click = "Open the link";
    pump(art.runtime(), 5);
    EXPECT_EQ(peek(a, "ui.app.includes.feed.opened"), "") << "app-open raised, naming the token";
    EXPECT_EQ(art.runtime().mounts().size(), 0u) << "nothing opened";
  }
  Opening s("sh15_part_in_shell");
  write_doc(s.dir.path, "app.ari", app);
  ASSERT_EQ(s.open("app", s.uri("app.ari"), true), "open") << s.entry("app", "error");
  EXPECT_TRUE(contains(s.entry("app", "holds"), "request.open")) << s.entry("app", "holds");
  EXPECT_EQ(peek(s.app, "ui.shell.includes.app.includes.feed.holds"), "yes");
  put(s.app, "ui.shell.includes.app.includes.feed.link", s.uri("plain.ari"));
  s.click("Open the link");
  ASSERT_TRUE(pump_until(
      s.rt(), [&] { return !peek(s.app, "ui.shell.includes.app.includes.feed.opened").empty(); }));
  EXPECT_EQ(peek(s.app, "ui.shell.includes.app.includes.feed.opened"), "yes")
      << peek(s.app, "ui.shell.includes.app.includes.feed.why");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.entry("plain", "status") == "open"; }))
      << s.entry("plain", "error");
  EXPECT_EQ(s.entry("plain", "requested_by"), "Feed") << "the part that asked";
  bool beside = false;
  for (const Runtime::MountState &m : s.rt().mounts())
    beside = beside || m.scope == "ui.shell.includes.plain";
  EXPECT_TRUE(beside) << "in the shell's slot, beside the application, not inside it";
}

// ── request.open: one already open comes to the front (transfix/libcvc#2029) ───────────────────

namespace {
// The program a test runs in the feed's mount, as a host's: no input of the user's before it.
std::string ask_program(const std::string &uri) {
  return "(begin (set r (app-open \"" + uri +
         "\")) (state-set \"opened\" (if (get-attr r \"opened\") \"yes\" \"no\")) (state-set "
         "\"front\" (if (get-attr r \"front\") \"yes\" \"no\")) (state-set \"why\" (get-attr r "
         "\"error\")))";
}
std::string focus_of(Opening &s) { return peek(s.app, "ui.shell.ariadne.focus"); }
} // namespace

// Two catalog applications open at start, as sublevels and nicotina are: the feed asking for the
// other brings it to the front, as its Bring to front does. The keys go to it, its open windows
// are raised, and the answer says so; nothing more opens.
TEST(AriadneOpeningRequest, AnApplicationAlreadyOpenComesToTheFrontAndTheAnswerSaysSo) {
  Opening s("sh14_front");
  ASSERT_EQ(s.open("feed", s.uri("feed.ari"), true), "open") << s.entry("feed", "error");
  ASSERT_EQ(s.open("plain", s.uri("plain.ari"), true), "open") << s.entry("plain", "error");
  EXPECT_NE(focus_of(s), "includes.plain");
  put(s.app, "ui.shell.includes.feed.link", s.uri("plain.ari"));
  const std::size_t mark = s.be.raised.size();
  s.click("Open the link");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "front").empty(); }))
      << s.in("feed", "why");
  EXPECT_EQ(s.in("feed", "opened"), "yes") << s.in("feed", "why");
  EXPECT_EQ(s.in("feed", "front"), "yes");
  EXPECT_EQ(s.in("feed", "kind"), "ari");
  EXPECT_EQ(s.in("feed", "why"), "");
  pump(s.rt(), 3);
  EXPECT_EQ(s.be.raised_since(mark), "focus:Plain") << "its window, with the keys; not the feed's";
  EXPECT_EQ(focus_of(s), "includes.plain") << "the keys go to it";
  int entries = 0;
  for (const std::string &c : cvc::state::instance(s.app)("ui.shell.apps").childNames())
    entries += peek(s.app, "ui.shell.apps." + c + ".uri") == s.uri("plain.ari") ? 1 : 0;
  EXPECT_EQ(entries, 1) << "the entry open on it is the answer";
  EXPECT_EQ(s.entry("plain", "requested_by"), "") << "and it is left as it was";
  // With every window of it closed, nothing is raised, and the answer says so.
  put(s.app, "ui.shell.includes.plain.tree.Plain.open", "0");
  put(s.app, "ui.shell.includes.feed.front", "");
  pump(s.rt(), 2);
  const std::size_t closed = s.be.raised.size();
  s.click("Open the link");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "front").empty(); }));
  EXPECT_EQ(s.in("feed", "opened"), "yes");
  EXPECT_EQ(s.in("feed", "front"), "no");
  EXPECT_TRUE(contains(s.in("feed", "why"), "none of its windows is open")) << s.in("feed", "why");
  pump(s.rt(), 3);
  EXPECT_EQ(s.be.raised_since(closed), "");
}

// The input rule holds as for any request: one with no input of the requester's in the last
// second is dropped before the shell looks for a match, and nothing is raised.
TEST(AriadneOpeningRequest, ARequestWithNoInputInTheLastSecondRaisesNothing) {
  Opening s("sh14_front_dropped");
  ASSERT_EQ(s.open("feed", s.uri("feed.ari"), true), "open");
  ASSERT_EQ(s.open("plain", s.uri("plain.ari"), true), "open");
  const std::string focus = focus_of(s);
  const std::size_t mark = s.be.raised.size();
  EXPECT_EQ(run_in(s.rt(), "ui.shell.includes.feed", ask_program(s.uri("plain.ari"))), "");
  EXPECT_EQ(s.in("feed", "opened"), "no");
  EXPECT_EQ(s.in("feed", "front"), "no");
  EXPECT_TRUE(contains(s.in("feed", "why"), "dropped")) << s.in("feed", "why");
  pump(s.rt(), 5);
  EXPECT_EQ(s.be.raised_since(mark), "") << "nothing raised";
  EXPECT_EQ(focus_of(s), focus) << "the keys stay where they were";
}

// Only an entry of the requester's own slot (the first mounts: slot of the nearest document
// around it) is a match: one open on the same document in another slot is neither raised nor
// given the keys, and the request opens a new entry beside the requester, as before.
TEST(AriadneOpeningRequest, OnlyAnApplicationInTheRequestersSlotIsBroughtToTheFront) {
  Opening s("sh14_front_slot", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    grants:
      grant: [extend.tray, extend.settings, request.open]
      ask: [delegate.keys, net.origin]
    opening: { bind: settings.opening }
  - mounts: more
)");
  ASSERT_EQ(s.open("feed", s.uri("feed.ari"), true), "open") << s.entry("feed", "error");
  put(s.app, "ui.shell.more.other.uri", s.uri("plain.ari"));
  ASSERT_TRUE(pump_until(s.rt(), [&] {
    return peek(s.app, "ui.shell.more.other.status") == "open";
  })) << peek(s.app, "ui.shell.more.other.error");
  pump(s.rt(), 2);
  const std::string focus = focus_of(s);
  put(s.app, "ui.shell.includes.feed.link", s.uri("plain.ari"));
  const std::size_t mark = s.be.raised.size();
  s.click("Open the link");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "front").empty(); }));
  EXPECT_EQ(s.in("feed", "opened"), "yes") << s.in("feed", "why");
  EXPECT_EQ(s.in("feed", "front"), "no") << "a new entry, in its own slot";
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.entry("plain", "status") == "open"; }))
      << s.entry("plain", "error");
  pump(s.rt(), 3);
  EXPECT_EQ(s.be.raised_since(mark), "") << "the other slot's is not raised";
  EXPECT_EQ(focus_of(s), focus) << "nor given the keys";
}

// With the opening sheet showing, the match is raised behind it, without the keys: the sheet is
// raised again over it in the same frame, and keeps asking.
TEST(AriadneOpeningRequest, WithTheSheetShowingTheMatchIsRaisedBehindIt) {
  Opening s("sh14_front_sheet");
  ASSERT_EQ(s.open("feed", s.uri("feed.ari"), true), "open");
  ASSERT_EQ(s.open("plain", s.uri("plain.ari"), true), "open");
  ASSERT_EQ(s.open("keys", s.uri("keys.ari")), "asking") << s.entry("keys", "error");
  ASSERT_TRUE(s.sheet_up());
  const std::string sheet = s.be.starting("window:Open ").substr(std::string("window:").size());
  const std::string focus = focus_of(s);
  put(s.app, "ui.shell.includes.feed.link", s.uri("plain.ari"));
  const std::size_t mark = s.be.raised.size();
  s.click("Open the link");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "front").empty(); }));
  EXPECT_EQ(s.in("feed", "opened"), "yes") << s.in("feed", "why");
  EXPECT_EQ(s.in("feed", "front"), "yes") << "raised, behind the sheet";
  pump(s.rt(), 3);
  EXPECT_EQ(s.be.raised_since(mark), "lift:Plain\nlift:" + sheet)
      << "both without the keys, the sheet last: over it";
  EXPECT_EQ(focus_of(s), focus) << "the keys stay";
  EXPECT_TRUE(s.sheet_up());
  EXPECT_EQ(s.entry("keys", "status"), "asking");
}

// A host that cannot raise a window without the focus (tvision's hosted mode) raises nothing
// behind the sheet: the answer has front #f and says why, and the keys stay where they were.
TEST(AriadneOpeningRequest, WhereTheHostCannotRaiseBehindTheSheetTheAnswerSaysSo) {
  Opening s("sh14_front_no_lift");
  s.be.lifts = false;
  ASSERT_EQ(s.open("feed", s.uri("feed.ari"), true), "open");
  ASSERT_EQ(s.open("plain", s.uri("plain.ari"), true), "open");
  ASSERT_EQ(s.open("keys", s.uri("keys.ari")), "asking") << s.entry("keys", "error");
  ASSERT_TRUE(s.sheet_up());
  const std::string focus = focus_of(s);
  put(s.app, "ui.shell.includes.feed.link", s.uri("plain.ari"));
  const std::size_t mark = s.be.raised.size();
  s.click("Open the link");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "front").empty(); }));
  EXPECT_EQ(s.in("feed", "opened"), "yes") << "the entry open on it is still the answer";
  EXPECT_EQ(s.in("feed", "front"), "no");
  EXPECT_TRUE(contains(s.in("feed", "why"), "a sheet or prompt is showing")) << s.in("feed", "why");
  pump(s.rt(), 3);
  EXPECT_EQ(s.be.raised_since(mark), "") << "nothing raised";
  EXPECT_EQ(focus_of(s), focus) << "the keys stay";
  EXPECT_TRUE(s.sheet_up());
}

// With a prompt showing (a §5.32 message box, over every window), the match is raised behind it,
// without the keys; the prompt keeps them, and its answer still reaches its program.
TEST(AriadneOpeningRequest, WithAPromptShowingTheMatchIsRaisedBehindIt) {
  Opening s("sh14_front_prompt");
  ASSERT_EQ(s.open("feed", s.uri("feed.ari"), true), "open");
  ASSERT_EQ(s.open("plain", s.uri("plain.ari"), true), "open");
  cvc::state::instance(s.app)("ariadne.limits.action_max_time").value(30.0);
  const std::string focus = focus_of(s);
  put(s.app, "ui.shell.includes.feed.link", s.uri("plain.ari"));
  const std::size_t mark = s.be.raised.size();
  s.click("Open it soon"); // its input now; it asks 0.3 s later
  // Meanwhile a prompt of the shell's opens.
  bool answered = false;
  LaneProcess p;
  p.program = "(state-set \"answer\" (message-box \"Sure?\" (dict \"title\" \"Sure\")))";
  p.name = "prompt";
  p.done = [&](const std::string &) { answered = true; };
  s.rt().start_process(std::move(p));
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "front").empty(); }));
  EXPECT_EQ(s.in("feed", "opened"), "yes") << s.in("feed", "why");
  EXPECT_EQ(s.in("feed", "front"), "yes") << "raised, behind the prompt";
  pump(s.rt(), 3);
  EXPECT_TRUE(s.be.saw("window:Sure")) << "still showing\n" << s.be.all();
  EXPECT_EQ(s.be.raised_since(mark), "focus:Sure\n|\nlift:Plain")
      << "the prompt took the keys as it opened, and the match was raised without them";
  EXPECT_EQ(focus_of(s), "") << "the prompt's (ARIADNE_SHELL_SH20.md F0)";
  s.be.click = "OK";
  ASSERT_TRUE(pump_until(s.rt(), [&] { return answered; }));
  EXPECT_EQ(peek(s.app, "ui.shell.answer"), "OK");
  pump(s.rt(), 2);
  EXPECT_EQ(focus_of(s), focus) << "and back when it closes (F5)";
}

// ARIADNE_SHELL_SH20.md F0 a click on the feed's window while the sheet shows gives the feed the
// focus, and the sheet is lifted back over it, without the focus, so it keeps asking.
TEST(AriadneOpeningRequest, AClickWhileTheSheetShowsMovesTheFocus) {
  Opening s("sh20_sheet_click");
  s.be.reports = true;
  ASSERT_EQ(s.open("feed", s.uri("feed.ari"), true), "open");
  ASSERT_EQ(s.open("keys", s.uri("keys.ari")), "asking") << s.entry("keys", "error");
  ASSERT_TRUE(s.sheet_up());
  const std::string sheet = s.be.starting("window:Open ").substr(std::string("window:").size());
  const std::size_t mark = s.be.raised.size();
  s.be.focused = "Feed";
  InputEvent click;
  click.kind = InputEvent::Kind::MouseButtonDown;
  click.ui = true;
  s.rt().post_input(click);
  pump(s.rt(), 3);
  EXPECT_EQ(focus_of(s), "includes.feed");
  EXPECT_NE(s.be.raised_since(mark).find("lift:" + sheet), std::string::npos)
      << s.be.raised_since(mark);
  EXPECT_TRUE(s.sheet_up());
  EXPECT_EQ(s.entry("keys", "status"), "asking");
}

// ── links: the badge, trusted publishers ────────────────────────────────────────────────────────

#define NEEDS_HTTP()                                                                               \
  if (!cvc::net::have_http_backend())                                                              \
  GTEST_SKIP() << "libcvc built without an HTTP backend"

namespace {
LocalHttpServer::Handler site(std::map<std::string, std::pair<std::string, std::string>> pages) {
  return [pages = std::move(pages)](const LocalHttpServer::Request &req) {
    const auto it = pages.find(req.target);
    if (it == pages.end())
      return LocalHttpServer::Reply{404, {}, ""};
    std::vector<std::string> headers;
    if (!it->second.first.empty())
      headers.push_back("Content-Type: " + it->second.first);
    return LocalHttpServer::Reply{200, headers, it->second.second};
  };
}
// An archive of one document, signed by `key` as `publisher` (unsigned when null).
std::string archive(const std::string &doc, const AriaSigningKey *key, const std::string &publisher,
                    std::string *manifest_sha = nullptr) {
  TempDir dir("sh14_pack");
  write_doc(dir.path, "main.ari", doc);
  AriaPackOptions o;
  o.key = key;
  o.publisher = publisher;
  const AriaPacked p = pack_aria(dir.path.string(), o);
  EXPECT_TRUE(p.ok) << p.error;
  if (manifest_sha)
    *manifest_sha = p.manifest_sha256;
  return p.archive;
}
const char *const kOrrery = R"(meta: { name: Orrery, min_libcvc: "0.0.0" }
requires: [{name: delegate.keys, optional: true}]
init: (state-set "inits" "1")
root:
  - text: planets
)";
const char *const kOrreryMore = R"(meta: { name: Orrery, min_libcvc: "0.0.0" }
requires: [{name: delegate.keys, optional: true}, {name: delegate.pointer, optional: true}]
init: (state-set "inits" "1")
root:
  - text: planets
)";
} // namespace

TEST(AriadneOpeningLinks, ATrustedPublisherOpensWithoutTheSheetUntilItsAsksGrow) {
  NEEDS_HTTP();
  if (!aria_signatures_available())
    GTEST_SKIP() << "libcvc built without Ed25519 signatures";
  AriaSigningKey key;
  ASSERT_TRUE(aria_new_signing_key(key));
  std::string pin;
  LocalHttpServer server(site({
      {"/orrery.aria", {kAriaMediaType, archive(kOrrery, &key, "alice", &pin)}},
      {"/orrery2.aria", {kAriaMediaType, archive(kOrrery, &key, "alice")}},
      {"/more.aria", {kAriaMediaType, archive(kOrreryMore, &key, "alice")}},
  }));
  const char *const shell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    grants: { grant: [extend.tray, extend.settings], ask: [delegate.keys, delegate.pointer] }
    opening: { bind: settings.opening }
)";
  Opening s("sh14_trust", shell, true);
  s.art.set_publisher_keys([&](const std::string &p) {
    return p == "alice" ? std::vector<PublisherKey>{{key.public_key, false}}
                        : std::vector<PublisherKey>{};
  });
  const std::string link = server.url("/orrery.aria") + "#sha256=" + pin;
  ASSERT_EQ(s.open("orrery", link), "asking") << s.entry("orrery", "error");
  ASSERT_TRUE(s.sheet_up());
  EXPECT_TRUE(s.be.saw("text:From: " + server.origin() + ", pinned by its link")) << s.be.all();
  EXPECT_TRUE(s.be.saw("text:Published by: alice (verified)")) << s.be.all();
  EXPECT_TRUE(s.be.saw("button:Always trust this publisher")) << s.be.all();
  s.click("Always trust this publisher");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.entry("orrery", "status") == "open"; }))
      << s.entry("orrery", "error");
  EXPECT_EQ(peek(s.app, "ui.shell.settings.opening.trusted.0.publisher"), "alice");
  EXPECT_FALSE(peek(s.app, "ui.shell.settings.opening.trusted.0.key").empty());
  EXPECT_EQ(peek(s.app, "ui.shell.settings.opening.trusted.0.asks"), "delegate.keys");
  const std::string badge = s.entry("orrery", "badge");
  EXPECT_TRUE(contains(badge, "127.0.0.1")) << badge;
  EXPECT_TRUE(contains(badge, "pinned")) << badge;
  EXPECT_TRUE(contains(badge, "signed by alice")) << badge;
  // Another document of hers, asking no more: no sheet.
  EXPECT_EQ(s.open("orrery2", server.url("/orrery2.aria")), "open") << s.entry("orrery2", "error");
  EXPECT_TRUE(contains(s.entry("orrery2", "holds"), "delegate.keys"));
  EXPECT_TRUE(contains(s.entry("orrery2", "badge"), "unpinned"));
  // One asking for more: the sheet again.
  EXPECT_EQ(s.open("more", server.url("/more.aria")), "asking") << s.entry("more", "error");
  EXPECT_TRUE(s.sheet_up());
  EXPECT_EQ(s.in("more", "inits"), "");
}

TEST(AriadneOpeningLinks, ARequestedLinkIsFetchedOnceAndOpensBesideTheRequester) {
  NEEDS_HTTP();
  LocalHttpServer server(site({
      {"/apps/plain.ari", {kAriMediaType, kPlain}},
      {"/page.html", {"text/html", "<html>a page</html>"}},
  }));
  Opening s("sh14_request_link", kShell, true);
  ASSERT_EQ(s.open("feed", s.uri("feed.ari"), true), "open");
  put(s.app, "ui.shell.includes.feed.link", server.url("/page.html"));
  s.click("Open the link");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "kind").empty(); }));
  EXPECT_EQ(s.in("feed", "kind"), "other") << "by its media type";
  EXPECT_EQ(s.in("feed", "opened"), "no");
  put(s.app, "ui.shell.includes.feed.kind", "");
  put(s.app, "ui.shell.includes.feed.link", server.url("/apps/plain.ari"));
  s.click("Open the link");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return !s.in("feed", "kind").empty(); }));
  EXPECT_EQ(s.in("feed", "kind"), "ari");
  EXPECT_EQ(s.in("feed", "opened"), "yes") << s.in("feed", "why");
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.entry("plain", "status") == "open"; }))
      << s.entry("plain", "error");
  EXPECT_EQ(s.entry("plain", "principal"), "remote:" + server.origin());
  int fetched = 0;
  for (const LocalHttpServer::Request &r : server.requests())
    fetched += r.target == "/apps/plain.ari" ? 1 : 0;
  EXPECT_EQ(fetched, 1) << "the shell's look at it is the fetch it opens from";
  EXPECT_TRUE(contains(s.entry("plain", "badge"), "opened from Feed"));
}

// ── two apps: nothing shared (no singletons) ────────────────────────────────────────────────────

TEST(AriadneOpening, TwoAppsKeepTheirOwnSettingsSheetsAndInput) {
  Opening a("sh14_app_a"), b("sh14_app_b");
  a.setting("refuse_unsigned", "1");
  EXPECT_EQ(a.open("plain", a.uri("plain.ari")), "refused");
  EXPECT_EQ(b.open("plain", b.uri("plain.ari")), "open") << b.entry("plain", "error");
  a.setting("refuse_unsigned", "0");
  EXPECT_EQ(a.open("keys", a.uri("keys.ari")), "asking");
  EXPECT_TRUE(a.sheet_up());
  EXPECT_FALSE(b.sheet_up()) << "one app's sheet is not the other's";
  // Input in one app's requester does not let the other's ask.
  ASSERT_EQ(a.open("feed", a.uri("feed.ari"), true), "open");
  ASSERT_EQ(b.open("feed", b.uri("feed.ari"), true), "open");
  put(a.app, "ui.shell.includes.feed.link", a.uri("maybe.ari"));
  a.click("Open the link");
  ASSERT_TRUE(pump_until(a.rt(), [&] { return !a.in("feed", "opened").empty(); }));
  EXPECT_EQ(a.in("feed", "opened"), "yes") << a.in("feed", "why");
  const std::string program = "(begin (set r (app-open \"" + b.uri("maybe.ari") +
                              "\")) (state-set \"why\" (get-attr r \"error\")))";
  EXPECT_EQ(run_in(b.rt(), "ui.shell.includes.feed", program), "");
  EXPECT_TRUE(contains(b.in("feed", "why"), "dropped")) << b.in("feed", "why");
}

// ── the terminals: FTXUI and tvision's hosted mode ──────────────────────────────────────────────

namespace {
bool find_cell(const std::string &screen, const std::string &needle, int &x, int &y) {
  int row = 0;
  std::size_t start = 0;
  while (start < screen.size()) {
    const std::size_t nl = screen.find('\n', start);
    const std::string line =
        screen.substr(start, nl == std::string::npos ? std::string::npos : nl - start);
    const std::size_t at = line.find(needle);
    if (at != std::string::npos) {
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
std::string row_text(const TermRows &rows, std::size_t y) {
  std::string out;
  if (y < rows.size())
    for (const TermCell &c : rows[y])
      out += c.ch.empty() ? std::string(" ") : c.ch;
  return out;
}
} // namespace

// The real shell.ari on FTXUI: a document from a file that asks for keys shows its sheet, which a
// click answers; the shell's Settings window has its Opening documents page.
TEST(AriadneOpeningTerminal, TheSheetAndTheSettingsPageWorkInFtxui) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  const fs::path root = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
  const fs::path shell = root / "src" / "cvc" / "ariadne" / "components" / "shell.ari";
  if (!fs::exists(shell))
    GTEST_SKIP() << "sources not found at " << shell.string();
  TempDir dir("sh14_term");
  write_doc(dir.path, "plain.ari", kPlain);
  const fs::path keys = write_doc(dir.path, "keys.ari", kKeys);
  const fs::path catalog = write_doc(
      dir.path, "apps.json",
      R"({"demos": [{"slug": "plain", "title": "Plain", "desc": "a page", "doc": "plain.ari"}]})");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  art.add_component_path((root / "src" / "cvc" / "ariadne").string());
  FtxuiBackend be{FtxuiBackend::Options{}};
  art.set_backend(be);
  art.set_document_args({"--catalog", catalog.string(), "--open", keys.generic_string()},
                        "ari run shell.ari", true);
  for (const std::string &w : art.load(shell.string()))
    ADD_FAILURE() << "load warning: " << w;
  Runtime &rt = art.runtime();
  std::string screen;
  const auto draw = [&] { screen = be.render_to_string(rt, 120, 60); };
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + seconds(30);
  while (steady_clock::now() < deadline && screen.find("Open Keys?") == std::string::npos) {
    draw();
    rt.drain();
  }
  draw();
  ASSERT_NE(screen.find("Open Keys?"), std::string::npos) << screen;
  EXPECT_NE(screen.find("Unsigned: no one vouches for it"), std::string::npos) << screen;
  EXPECT_NE(screen.find("receive the keys you type"), std::string::npos) << "the token in words\n"
                                                                         << screen;
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(screen, "Allow", x, y)) << screen;
  be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Press, x, y));
  be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Release, x, y));
  const auto opened = [&] {
    for (const std::string &c : cvc::state::instance(app)("ui.shell.shell.apps").childNames())
      if (peek(app, "ui.shell.shell.apps." + c + ".status") == "open")
        return true;
    return false;
  };
  const auto until = steady_clock::now() + seconds(30);
  while (steady_clock::now() < until && !opened()) {
    draw();
    rt.drain();
  }
  ASSERT_TRUE(opened()) << screen;
  draw();
  EXPECT_EQ(screen.find("Open Keys?"), std::string::npos) << "answered\n" << screen;
  // The settings page, tall enough for all of it (80 x 110 cells, as a user's resize leaves it, on
  // a taller screen: the look's and the main window's sections come first), so no row scrolls out
  // of sight or loses its last column to the scrollbar.
  be.set_window_geometry("settings", 1, 2, 80, 110, /*user_sized=*/true);
  put(app, "ui.shell.tree.settings.open", "1");
  put(app, "ui.shell.tree.settings.raise", "1");
  be.render_to_string(rt, 120, 116);
  screen = be.render_to_string(rt, 120, 116);
  for (const char *want : {"Opening documents", "Open: < Any file or link >",
                           "Ask before opening documents from files or the network",
                           "Refuse unsigned documents", "Trusted publishers", "Sandboxed documents",
                           "Own process: < Where this computer can isolate it >",
                           "Refuse documents that would run not isolated"})
    EXPECT_NE(screen.find(want), std::string::npos) << "missing '" << want << "'\n" << screen;
}

// tvision drives FTXUI hosted: the sheet is a window the host frames, with its buttons.
TEST(AriadneOpeningTerminal, TheSheetIsAWindowTvisionFrames) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  TempDir dir("sh14_hosted");
  write_doc(dir.path, "keys.ari", kKeys);
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  FtxuiBackend::Options o;
  o.hosted = true;
  FtxuiBackend be(o);
  art.set_backend(be);
  art.load(write_doc(dir.path, "shell.ari", kShell).string());
  Runtime &rt = art.runtime();
  put(app, "ui.shell.apps.keys.uri", (dir.path / "keys.ari").generic_string());
  const auto framed = [&] {
    for (const FtxuiBackend::HostedWindow &w : be.hosted_windows())
      if (w.title == "Open Keys?")
        return w.id;
    return std::string();
  };
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + seconds(10);
  while (steady_clock::now() < deadline && framed().empty()) {
    be.render_to_string(rt, 100, 40);
    rt.drain();
  }
  const std::string id = framed();
  ASSERT_FALSE(id.empty());
  const TermRows rows = be.render_window(id, 80, 16);
  std::string body;
  int ax = -1, ay = -1;
  for (std::size_t r = 0; r < rows.size(); ++r) {
    const std::string line = row_text(rows, r);
    body += line + "\n";
    if (ax < 0 && line.find("Allow") != std::string::npos) {
      int col = 0;
      for (std::size_t i = 0; i < line.find("Allow"); ++i)
        if ((static_cast<unsigned char>(line[i]) & 0xC0) != 0x80)
          ++col;
      ax = col;
      ay = static_cast<int>(r);
    }
  }
  EXPECT_NE(body.find("It asks to:"), std::string::npos) << body;
  ASSERT_GE(ax, 0) << body;
  be.feed_window(rt, id, TermEvent::mouse_event(TermEvent::Mouse::Press, ax, ay));
  be.feed_window(rt, id, TermEvent::mouse_event(TermEvent::Mouse::Release, ax, ay));
  const auto until = steady_clock::now() + seconds(10);
  while (steady_clock::now() < until && peek(app, "ui.shell.apps.keys.status") != "open") {
    be.render_to_string(rt, 100, 40);
    rt.drain();
  }
  EXPECT_EQ(peek(app, "ui.shell.apps.keys.status"), "open")
      << peek(app, "ui.shell.apps.keys.error") << "\n"
      << body;
}

// transfix/libcvc#2029 on the terminals: the feed asks for the other application while the sheet
// is showing. Both are the catalog's, at the same place and size; the feed is clicked (in front,
// with the focus), then the sheet, and the feed's request comes 0.3 s after its click.
namespace {
std::string placed(const char *doc, const char *window) {
  std::string s = doc;
  const std::string at = std::string("  - window: ") + window + "\n";
  const std::size_t i = s.find(at);
  if (i != std::string::npos)
    s.insert(i + at.size(), "    pos: [960, 320]\n    size: [256, 160]\n");
  return s;
}

// FTXUI, noting the title of the window each walk found with the focus.
struct FocusFtxui : FtxuiBackend {
  using FtxuiBackend::FtxuiBackend;
  std::string focused;
  void begin_frame() override {
    focused.clear();
    FtxuiBackend::begin_frame();
  }
  bool begin_window(const char *title, const char *id, const Size &size, float border,
                    bool *p_open) override {
    const bool shown = FtxuiBackend::begin_window(title, id, size, border, p_open);
    if (window_focused())
      focused = title;
    return shown;
  }
};

template <class Pred> bool term_until(Runtime &rt, Pred pred, const std::function<void()> &draw) {
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + seconds(10);
  while (steady_clock::now() < deadline && !pred()) {
    draw();
    rt.drain();
  }
  draw();
  return pred();
}

struct TermFront {
  TempDir dir;
  cvc::app app;
  AppRuntime art{app, "ui.shell"};
  explicit TermFront(const std::string &name, Backend &be) : dir(name) {
    write_doc(dir.path, "feed.ari", placed(kFeed, "Feed"));
    write_doc(dir.path, "plain.ari", placed(kPlain, "Plain"));
    write_doc(dir.path, "keys.ari", kKeys);
    art.set_backend(be);
    art.load(write_doc(dir.path, "shell.ari", kShell).string());
    cvc::state::instance(app)("ariadne.limits.action_max_time").value(30.0);
  }
  // The plain application, then the feed: the feed's window comes over it. Then the sheet, for a
  // document that asks for keys.
  bool open_all(const std::function<void()> &draw) {
    Runtime &rt = art.runtime();
    for (const char *as : {"plain", "feed"}) {
      put(app, std::string("ui.shell.apps.") + as + ".catalog", "1");
      put(app, std::string("ui.shell.apps.") + as + ".uri",
          (dir.path / (std::string(as) + ".ari")).generic_string());
      if (!term_until(rt, [&] { return open(as); }, draw))
        return false;
      draw();
    }
    put(app, "ui.shell.includes.feed.link", (dir.path / "plain.ari").generic_string());
    put(app, "ui.shell.apps.keys.uri", (dir.path / "keys.ari").generic_string());
    return term_until(rt, [&] { return peek(app, "ui.shell.apps.keys.status") == "asking"; }, draw);
  }
  std::string in(const std::string &key) { return peek(app, "ui.shell.includes.feed." + key); }
  bool open(const char *as) {
    return peek(app, std::string("ui.shell.apps.") + as + ".status") == "open";
  }
};
} // namespace

// FTXUI: the match is raised behind the sheet, over the feed, and the sheet keeps the focus.
TEST(AriadneOpeningTerminal, InFtxuiTheMatchIsRaisedBehindTheSheetWhichKeepsTheFocus) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  FocusFtxui be{FtxuiBackend::Options{}};
  TermFront t("sh14_front_ftxui", be);
  Runtime &rt = t.art.runtime();
  std::string screen;
  const auto draw = [&] { screen = be.render_to_string(rt, 160, 40); };
  ASSERT_TRUE(t.open_all(draw)) << screen;
  ASSERT_TRUE(term_until(
      rt, [&] { return screen.find("Open Keys?") != std::string::npos; }, draw))
      << screen;
  const auto press = [&](const std::string &label) {
    int x = 0, y = 0;
    if (!find_cell(screen, label, x, y))
      return false;
    be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Press, x, y));
    be.feed(rt, TermEvent::mouse_event(TermEvent::Mouse::Release, x, y));
    draw();
    return true;
  };
  // The feed's window, opened last, is over the plain one's.
  ASSERT_EQ(screen.find("plain body"), std::string::npos) << screen;
  ASSERT_TRUE(press("Open it soon")) << screen;
  ASSERT_NE(screen.find("Open it soon"), std::string::npos) << "the feed in front\n" << screen;
  ASSERT_TRUE(press("In its own words")) << screen;
  ASSERT_EQ(be.focused, "Open Keys?") << "the sheet has the focus\n" << screen;
  ASSERT_TRUE(term_until(rt, [&] { return !t.in("front").empty(); }, draw)) << screen;
  EXPECT_EQ(t.in("opened"), "yes") << t.in("why");
  EXPECT_EQ(t.in("front"), "yes") << t.in("why");
  draw();
  EXPECT_NE(screen.find("plain body"), std::string::npos) << "raised over the feed\n" << screen;
  EXPECT_EQ(screen.find("Open it soon"), std::string::npos) << screen;
  EXPECT_NE(screen.find("Open Keys?"), std::string::npos) << "the sheet still showing\n" << screen;
  EXPECT_EQ(be.focused, "Open Keys?") << "and it keeps the focus";
  // With the focus in the feed when the request comes, it stays there: nothing behind the sheet
  // takes it, the sheet included.
  // The shell gives the feed the focus (ARIADNE_SHELL_SH20.md F1): the feed's own raise would lift
  // it without the focus unless its last press was within the second (F2).
  bool focused = false;
  LaneProcess p;
  p.program = "(app-focus \"feed\")";
  p.name = "focus";
  p.done = [&](const std::string &) { focused = true; };
  rt.start_process(std::move(p));
  ASSERT_TRUE(term_until(rt, [&] { return focused; }, draw)) << screen;
  rt.drain(); // the request is taken in the drain after the program's end
  put(t.app, "ui.shell.includes.feed.front", "");
  draw();
  draw();
  ASSERT_EQ(be.focused, "Feed") << screen;
  ASSERT_TRUE(press("Open it soon")) << screen;
  ASSERT_TRUE(term_until(rt, [&] { return !t.in("front").empty(); }, draw)) << screen;
  EXPECT_EQ(t.in("front"), "yes") << t.in("why");
  draw();
  EXPECT_NE(screen.find("plain body"), std::string::npos) << "raised over the feed\n" << screen;
  EXPECT_EQ(be.focused, "Feed") << "the focus stays where it was";
}

// tvision (FTXUI hosted) raises a window only by selecting it, which would take the focus from
// the sheet: the match is not raised, and the answer has front #f and says why.
TEST(AriadneOpeningTerminal, InTvisionTheMatchIsNotRaisedBehindTheSheetAndTheAnswerSaysSo) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  FtxuiBackend::Options o;
  o.hosted = true;
  FtxuiBackend be(o);
  TermFront t("sh14_front_hosted", be);
  Runtime &rt = t.art.runtime();
  bool plain_raised = false;
  const auto draw = [&] {
    be.render_to_string(rt, 100, 40);
    for (const FtxuiBackend::HostedWindow &w : be.hosted_windows())
      plain_raised = plain_raised || (w.title == "Plain" && w.raise);
  };
  const auto window_id = [&](const std::string &title) {
    for (const FtxuiBackend::HostedWindow &w : be.hosted_windows())
      if (w.title == title)
        return w.id;
    return std::string();
  };
  ASSERT_TRUE(t.open_all(draw));
  ASSERT_TRUE(term_until(rt, [&] { return !window_id("Open Keys?").empty(); }, draw));
  const std::string feed = window_id("Feed");
  ASSERT_FALSE(feed.empty());
  const TermRows rows = be.render_window(feed, 40, 12);
  int bx = -1, by = -1;
  for (std::size_t r = 0; r < rows.size() && bx < 0; ++r) {
    const std::string line = row_text(rows, r);
    if (const std::size_t at = line.find("Open it soon"); at != std::string::npos) {
      bx = 0;
      for (std::size_t i = 0; i < at; ++i)
        if ((static_cast<unsigned char>(line[i]) & 0xC0) != 0x80)
          ++bx;
      by = static_cast<int>(r);
    }
  }
  ASSERT_GE(bx, 0);
  be.feed_window(rt, feed, TermEvent::mouse_event(TermEvent::Mouse::Press, bx, by));
  be.feed_window(rt, feed, TermEvent::mouse_event(TermEvent::Mouse::Release, bx, by));
  plain_raised = false;
  ASSERT_TRUE(term_until(rt, [&] { return !t.in("front").empty(); }, draw));
  EXPECT_EQ(t.in("opened"), "yes") << t.in("why");
  EXPECT_EQ(t.in("front"), "no");
  EXPECT_TRUE(contains(t.in("why"), "a sheet or prompt is showing")) << t.in("why");
  draw();
  draw();
  EXPECT_FALSE(plain_raised) << "the host was never told to raise it";
  EXPECT_FALSE(window_id("Open Keys?").empty()) << "the sheet still showing";
}
