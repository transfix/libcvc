// Asks and grants, input, signals and the command line of mounted documents
// (docs/roadmap/ARIADNE_SHELL.md 4.5, 4.6; SH7).
//
// A mounted document asks for what lies beyond its scope in its requires:, with the grant tokens
// (grants.h); the document that loads it grants them with grants: on its load: or mounts: slot.
// These tests check the arithmetic (grants.cpp), what the loader makes of a load:'s grants: and
// argv:, and what the Runtime does with them: a required token not granted refuses the mount, a
// key reaches only the focused granted application and none while a parent's field has the
// keyboard, a request to end reaches every granted application, a mount's argv is parsed against
// its args: and a bad one refused with its usage posted, and one document's tests pass alone and
// mounted. Each app keeps its own: two apps side by side do not see each other's focus.

#include "temp_path.h"

#include <algorithm>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/grants.h>
#include <cvc/ariadne/input.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/mount_scene.h> // a mount's datasets
#include <cvc/ariadne/principal.h>
#include <cvc/ariadne/requires.h> // is_optional_requirement_warning
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/core/notify.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h> // a channel's queue
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <vector>

using namespace cvc::ariadne;
using cvc_test::TempPath;
namespace fs = std::filesystem;

namespace {

// A backend that draws nothing and records the windows and fields the walk asks for. It can play
// the focus (the window titled `focused`, or whose backend id it is, when `reports` is on) and a
// text field holding the keyboard (the field whose state key is `typing_in`), as ImGui reports
// them. focus_next_window makes the next window begun the focused one and focus_main_view leaves
// none; each is logged by the window it applied to (ARIADNE_SHELL_SH20.md 5.7). It presses the
// button labelled `press`.
struct FocusBackend : Backend {
  bool reports = false;
  std::string press;
  std::vector<std::string> log; // "focus:T", "lift:T", "unfocused:T" by title; "main"
  bool focus_next = false, lift_next = false, unfocused_next = false;
  void focus_next_window() override { focus_next = true; }
  void raise_next_window() override { lift_next = true; }
  void next_window_unfocused() override { unfocused_next = true; }
  void focus_main_view() override {
    log.emplace_back("main");
    focused.clear();
  }
  bool logged(const std::string &e) const {
    return std::find(log.begin(), log.end(), e) != log.end();
  }
  std::string focused;   // the title (or backend id) of the window that has the focus
  std::string hovered;   // ... that the pointer is over
  std::string typing_in; // the state key of the text field being typed into
  std::vector<std::string> windows;
  bool last_focused = false, last_hovered = false, last_typing = false;

  Capabilities capabilities() const override {
    Capabilities c;
    c.windows = true;
    c.menubar = true;
    c.keyboard = true;
    c.mouse = true;
    return c;
  }
  bool reports_focus() const override { return reports; }
  bool window_focused() const override { return last_focused; }
  bool window_hovered() const override { return last_hovered; }
  bool item_has_keyboard() const override { return last_typing; }
  void begin_frame() override { windows.clear(); }
  bool begin_main_menu_bar() override { return true; }
  void end_main_menu_bar() override {}
  std::vector<std::string> menus;  // the menus begun: a tray icon is one, with no tray
  std::vector<std::string> marked; // those drawn with the attention mark (SH20 F2)
  bool begin_menu(const char *label) override {
    menus.emplace_back(label);
    return false;
  }
  bool begin_menu_with(const char *label, const MenuItemLook &look) override {
    if (look.attention)
      marked.emplace_back(label);
    return begin_menu(label);
  }
  bool began_menu_with(const std::string &part) const {
    return std::any_of(menus.begin(), menus.end(),
                       [&](const std::string &m) { return m.find(part) != std::string::npos; });
  }
  void end_menu() override {}
  bool begin_window(const char *title, const char *id, const Size &, float, bool *) override {
    windows.emplace_back(title);
    if (focus_next) {
      log.push_back(std::string("focus:") + title);
      focused = id ? id : title;
    }
    if (lift_next)
      log.push_back(std::string("lift:") + title);
    if (unfocused_next)
      log.push_back(std::string("unfocused:") + title);
    focus_next = lift_next = unfocused_next = false;
    last_focused = reports && !focused.empty() && (focused == title || (id && focused == id));
    last_hovered = hovered == title;
    return true;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  std::vector<std::string> texts; // "label: value" for each bound text drawn
  bool drew(const std::string &t) const {
    return std::find(texts.begin(), texts.end(), t) != texts.end();
  }
  void text_line(const char *t) override { texts.emplace_back(t); }
  void text_value(const char *l, const std::string &v) override {
    texts.push_back(std::string(l) + ": " + v);
  }
  void separator() override {}
  bool button(const char *label) override {
    if (press.empty() || press != label)
      return false;
    press.clear();
    return true;
  }
  bool menu_item_action(const char *) override { return false; }
  BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  BoolEdit checkbox(const char *, bool) override { return {}; }
  IntEdit slider_int(const char *, const char *, int, int, int) override { return {}; }
  DoubleEdit slider_double(const char *, const char *, double, double, double,
                           const char *) override {
    return {};
  }
  IndexEdit combo(const char *, int, const std::vector<std::string> &) override { return {}; }
  StringEdit input_text(const char *, const char *key, const std::string &current, bool) override {
    last_typing = !typing_in.empty() && typing_in == key;
    StringEdit e;
    e.value = current;
    return e;
  }
};

fs::path write_doc(const fs::path &dir, const std::string &name, const std::string &text) {
  fs::create_directories((dir / name).parent_path());
  const fs::path p = dir / name;
  std::ofstream(p, std::ios::binary) << text;
  return p;
}

// The value at `path`, or "" when there is none (it makes no node).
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

// Run `program` in the document's own scope, and wait for it to end: "" when it finished.
std::string run(Runtime &rt, const std::string &program) {
  bool ended = false;
  std::string how = "did not end";
  rt.run_program(program, [&](const std::string &h) {
    how = h;
    ended = true;
  });
  pump_until(rt, [&] { return ended; });
  return how;
}

void key(Runtime &rt, const std::string &name) {
  InputEvent down;
  down.kind = InputEvent::Kind::KeyDown;
  down.key = name;
  rt.post_input(down);
  InputEvent up = down;
  up.kind = InputEvent::Kind::KeyUp;
  rt.post_input(up);
}

bool posted(cvc::app &app, const std::string &needle) {
  for (const cvc::notification_entry &e : cvc::notifications(app))
    if (e.text.find(needle) != std::string::npos)
      return true;
  return false;
}

const Runtime::MountState *mount_named(const std::vector<Runtime::MountState> &all,
                                       const std::string &as) {
  for (const Runtime::MountState &m : all)
    if (m.as == as)
      return &m;
  return nullptr;
}

// An application that takes keys and signals: each key down it gets is appended to `keys`, each
// signal to `signals` (with a ';').
const char *const kTaker = R"(meta: { name: Taker, min_libcvc: "0.0.0" }
requires: [delegate.keys, delegate.signals]
on_key: |
  (if (= (get-attr event "kind") "key_down")
      (state-set "typed" (str-concat (if (is-null (state-get "typed")) "" (state-get "typed"))
                                    (get-attr event "key")))
      #f)
on_signal: |
  (state-set "signals" (str-concat (if (is-null (state-get "signals")) "" (state-get "signals"))
                                   (get-attr event "signal") ";"))
windows:
  - window: Taker
    id: taker
    children:
      - text: typed
        bind: typed
)";

// The same, asking for both only as optional.
const char *const kMaybeTaker = R"(meta: { name: Maybe, min_libcvc: "0.0.0" }
requires:
  - {name: delegate.keys, optional: true}
  - {name: delegate.signals, optional: true}
on_key: (state-set "typed" (get-attr event "key"))
on_signal: (state-set "signals" (get-attr event "signal"))
)";

std::vector<HostRequirement> asks(std::initializer_list<HostRequirement> l) { return l; }

} // namespace

// ── the arithmetic (grants.cpp) ──────────────────────────────────────────────────────────────────

TEST(AriadneGrants, TheTokensAndWhatADocumentAloneHolds) {
  EXPECT_TRUE(is_grant_token("delegate.keys"));
  EXPECT_TRUE(is_grant_token("net.origin"));
  EXPECT_TRUE(is_grant_token("access.settings.read"));
  EXPECT_FALSE(is_grant_token("gl.scene")) << "a host's capability, not a grant";
  EXPECT_FALSE(is_grant_token("delegate.nothing"));
  for (const char *t :
       {"delegate.keys", "delegate.pointer", "delegate.signals", "extend.menubar", "extend.tray",
        "extend.context_menu", "extend.settings", "net.origin", "proc.run"})
    EXPECT_TRUE(held_alone(t)) << t;
  for (const char *t : {"access.settings", "access.settings.read", "request.main_view",
                        "request.main_window", "request.open"})
    EXPECT_FALSE(held_alone(t)) << t << ": no one shares or opens for the outermost document";
  EXPECT_EQ(default_grants(), (std::vector<std::string>{"extend.tray", "extend.settings"}));
  for (const GrantToken &t : grant_tokens()) {
    EXPECT_NE(std::string(t.meaning), "") << t.name;
    EXPECT_NE(std::string(t.words), "") << t.name;
  }
}

TEST(AriadneGrants, AskedAndGrantedHolds) {
  GrantBuilder b;
  EXPECT_EQ(b.add("delegate.keys"), "");
  EXPECT_NE(b.add("delegate.nothing"), "") << "not a token";
  EXPECT_NE(b.add("delegate.keys", nullptr), "x") << "a bare token again is fine";
  const std::vector<std::string> sigs{"term", "SIGHUP"};
  EXPECT_EQ(b.add("delegate.signals", &sigs), "");
  const std::vector<std::string> more{"x"};
  EXPECT_NE(b.add("extend.tray", &more), "") << "only delegate.signals and net.origin take a list";
  const GrantSet g = b.take();
  EXPECT_TRUE(g.has("delegate.keys"));
  EXPECT_FALSE(g.every_signal);
  EXPECT_EQ(g.signals, (std::vector<std::string>{"SIGTERM", "SIGHUP"}));

  const MountGrants m = hold_grants(g, asks({{"delegate.keys"},
                                             {"delegate.signals"},
                                             {"delegate.pointer", true},
                                             {"access.settings"}}));
  EXPECT_TRUE(m.holds("delegate.keys"));
  EXPECT_TRUE(m.holds("delegate.signals"));
  EXPECT_FALSE(m.holds("delegate.pointer")) << "optional, not granted";
  EXPECT_FALSE(m.holds("extend.tray")) << "not granted (the list replaced the defaults)";
  EXPECT_EQ(m.refused, (std::vector<std::string>{"access.settings"})) << "required, not granted";
  EXPECT_TRUE(m.takes_signal("SIGTERM"));
  EXPECT_TRUE(m.takes_signal("term"));
  EXPECT_FALSE(m.takes_signal("SIGINT")) << "the list limits it";

  // A token it did not ask for is not given; the defaults are, as every mount has had them.
  const MountGrants d = hold_grants(deny_tokens(default_grant_set(), {"extend.settings"}), {});
  EXPECT_TRUE(d.holds("extend.tray"));
  EXPECT_FALSE(d.holds("extend.settings")) << "denied";
  GrantSet keys;
  keys.tokens = {"delegate.keys"};
  EXPECT_FALSE(hold_grants(keys, {}).holds("delegate.keys")) << "granted, never asked";
}

TEST(AriadneGrants, AGrantNeverWidensDownTheTree) {
  GrantBuilder outer_b;
  outer_b.add("delegate.keys");
  const std::vector<std::string> one{"SIGTERM"};
  outer_b.add("delegate.signals", &one);
  const std::vector<std::string> api{"https://api.example.org"};
  outer_b.add("net.origin", &api);
  const MountGrants outer =
      hold_grants(outer_b.take(), asks({{"delegate.keys"},
                                        {"delegate.signals"},
                                        {"net.origin", false, {"https://api.example.org"}}}));
  ASSERT_TRUE(outer.holds("net.origin"));

  GrantBuilder inner_b; // it grants its own mount more than it holds
  for (const char *t : {"delegate.keys", "delegate.pointer", "delegate.signals", "net.origin"})
    inner_b.add(t);
  const GrantSet bounded = bound_grants(inner_b.take(), &outer);
  EXPECT_TRUE(bounded.has("delegate.keys"));
  EXPECT_FALSE(bounded.has("delegate.pointer")) << "the outer does not hold it";
  EXPECT_FALSE(bounded.every_signal);
  EXPECT_EQ(bounded.signals, (std::vector<std::string>{"SIGTERM"}));
  EXPECT_FALSE(bounded.every_origin);
  EXPECT_EQ(bounded.origins, (std::vector<std::string>{"https://api.example.org"}));
  const MountGrants inner = hold_grants(
      bounded, asks({{"net.origin", false, {"https://api.example.org", "https://evil.example"}}}));
  EXPECT_EQ(inner.net_origins, (std::vector<std::string>{"https://api.example.org"}));
  EXPECT_EQ(inner.refused, (std::vector<std::string>{"net.origin https://evil.example"}));

  // Alone, the outermost document passes on every token it grants, the request.* and access.*
  // ones it does not hold itself included: it is the one that answers them (ARIADNE_SHELL.md 4.14).
  GrantBuilder top;
  top.add("delegate.keys");
  top.add("access.settings");
  top.add("request.main_view");
  const GrantSet from_top = bound_grants(top.take(), nullptr);
  EXPECT_TRUE(from_top.has("delegate.keys"));
  EXPECT_TRUE(from_top.has("access.settings"));
  EXPECT_TRUE(from_top.has("request.main_view"));
  // ... and a mount it gives request.main_view passes it on, one it does not give does not.
  const MountGrants holder = hold_grants(from_top, asks({{"request.main_view"}}));
  ASSERT_TRUE(holder.holds("request.main_view"));
  GrantBuilder down;
  down.add("request.main_view");
  down.add("access.settings");
  const GrantSet passed = bound_grants(down.take(), &holder);
  EXPECT_TRUE(passed.has("request.main_view"));
  EXPECT_FALSE(passed.has("access.settings")) << "it did not ask for it, so it does not hold it";
}

// ── proc.run (docs/roadmap/ARIADNE_STDIO.md 5.10, IO-9a) ────────────────────────────────────────

// An entry names a program, meaning every one of the host's lines for it, or one of the host's
// lines as written; its words are compared with one space between them.
TEST(AriadneGrants, ProcRunEntriesAreProgramsOrLines) {
  EXPECT_EQ(proc_entry("  git   log -n {int} "), "git log -n {int}");
  EXPECT_EQ(proc_entry("\tgit\n"), "git");
  EXPECT_EQ(proc_entry_program("git log -n {int}"), "git");
  EXPECT_EQ(proc_entry_program("C:/tools/x.exe a"), "C:/tools/x.exe");
  EXPECT_TRUE(proc_entry_covers("git", "git log -n {int}")) << "a program covers its lines";
  EXPECT_TRUE(proc_entry_covers("git", "git"));
  EXPECT_TRUE(proc_entry_covers("git log -n {int}", "git  log -n {int}"));
  EXPECT_FALSE(proc_entry_covers("git log -n {int}", "git")) << "a line does not cover its program";
  EXPECT_FALSE(proc_entry_covers("git log -n {int}", "git status"));
  EXPECT_FALSE(proc_entry_covers("gitk", "git status"));
  EXPECT_FALSE(proc_entry_covers("", "git"));
}

TEST(AriadneGrants, ProcRunIsATokenThatTakesAList) {
  EXPECT_TRUE(is_grant_token("proc.run"));
  GrantBuilder b;
  const std::vector<std::string> lines{"git", "convert  {path} -resize {int}x{int} {path}"};
  EXPECT_EQ(b.add("proc.run", &lines), "");
  const GrantSet g = b.take();
  EXPECT_TRUE(g.has("proc.run"));
  EXPECT_FALSE(g.every_program);
  EXPECT_EQ(g.programs,
            (std::vector<std::string>{"git", "convert {path} -resize {int}x{int} {path}"}));
  EXPECT_TRUE(g.covers_program("git status --short"));
  EXPECT_TRUE(g.covers_program("convert {path} -resize {int}x{int} {path}"));
  EXPECT_FALSE(g.covers_program("convert")) << "one of its lines is not the whole program";
  EXPECT_FALSE(g.covers_program("rm *"));
  GrantBuilder bare;
  bare.add("proc.run");
  EXPECT_TRUE(bare.take().every_program) << "a bare token covers what the document asks for";
  GrantBuilder bad;
  const std::vector<std::string> empty{"  "};
  EXPECT_NE(bad.add("proc.run", &empty), "") << "an empty entry";
  EXPECT_FALSE(bad.take().every_program) << "a list of nothing grants nothing";
  EXPECT_TRUE(bad.take().programs.empty());
}

// A mount holds the entries it asks for that its grant covers. A program it asks for, from a grant
// that lists only some of that program's lines, is narrowed to those lines.
TEST(AriadneGrants, AMountHoldsTheProgramsItAsksForAndIsGranted) {
  GrantBuilder b;
  const std::vector<std::string> lines{"git", "convert {path} -resize {int}x{int} {path}"};
  b.add("proc.run", &lines);
  const GrantSet granted = b.take();
  const MountGrants m = hold_grants(
      granted, asks({{"proc.run", false, {}, {"git status --short", "convert", "rm *"}}}));
  EXPECT_TRUE(m.holds("proc.run"));
  EXPECT_FALSE(m.every_program);
  EXPECT_EQ(m.proc_programs,
            (std::vector<std::string>{"git status --short",
                                      "convert {path} -resize {int}x{int} {path}"}));
  EXPECT_EQ(m.refused, (std::vector<std::string>{"proc.run rm *"}));

  const MountGrants optional = hold_grants(granted, asks({{"proc.run", true, {}, {"rm *"}}}));
  EXPECT_FALSE(optional.holds("proc.run"));
  EXPECT_TRUE(optional.refused.empty()) << "optional: left out, not refused";

  const MountGrants bare_ask = hold_grants(granted, asks({{"proc.run"}}));
  EXPECT_TRUE(bare_ask.holds("proc.run"));
  EXPECT_EQ(bare_ask.proc_programs, lines) << "a bare ask: what its grant lists";
  GrantBuilder all;
  all.add("proc.run");
  const MountGrants every = hold_grants(all.take(), asks({{"proc.run"}}));
  EXPECT_TRUE(every.every_program) << "a bare ask of a bare grant: whatever its parent may run";
  EXPECT_TRUE(every.proc_programs.empty());

  const MountGrants none = hold_grants(GrantSet{}, asks({{"proc.run", false, {}, {"git"}}}));
  EXPECT_FALSE(none.holds("proc.run"));
  EXPECT_EQ(none.refused, (std::vector<std::string>{"proc.run git"}));
  EXPECT_EQ(hold_grants(GrantSet{}, asks({{"proc.run"}})).refused,
            (std::vector<std::string>{"proc.run"}));
  EXPECT_FALSE(hold_grants(granted, asks({})).holds("proc.run")) << "not asked for, not held";

  const MountGrants back = withdraw_tokens(m, {"proc.run"});
  EXPECT_FALSE(back.holds("proc.run"));
  EXPECT_TRUE(back.proc_programs.empty()) << "its programs go with it";
}

TEST(AriadneGrants, AProcRunGrantNeverWidensDownTheTree) {
  GrantBuilder ob;
  const std::vector<std::string> outer_lines{"git log -n {int}"};
  ob.add("proc.run", &outer_lines);
  const MountGrants outer = hold_grants(ob.take(), asks({{"proc.run"}}));
  ASSERT_EQ(outer.proc_programs, outer_lines);

  GrantBuilder bare;
  bare.add("proc.run");
  const GrantSet b1 = bound_grants(bare.take(), &outer);
  EXPECT_FALSE(b1.every_program);
  EXPECT_EQ(b1.programs, outer_lines) << "a bare grant passes on what the outer holds";
  GrantBuilder wide;
  const std::vector<std::string> wider{"git", "make"};
  wide.add("proc.run", &wider);
  const GrantSet b2 = bound_grants(wide.take(), &outer);
  EXPECT_EQ(b2.programs, outer_lines) << "git narrowed to the outer's git line; make dropped";

  const MountGrants plain = hold_grants(GrantSet{}, asks({}));
  EXPECT_FALSE(bound_grants(wide.take(), &plain).has("proc.run")) << "it holds none to pass on";

  GrantBuilder ab;
  ab.add("proc.run");
  const MountGrants all = hold_grants(ab.take(), asks({{"proc.run"}}));
  EXPECT_EQ(bound_grants(wide.take(), &all).programs, wider) << "an outer that may run them all";
  EXPECT_TRUE(bound_grants(bare.take(), &all).every_program);
  EXPECT_EQ(bound_grants(wide.take(), nullptr).programs, wider) << "the outermost document";
}

TEST(AriadneGrants, PolicyOriginsAndSignalNames) {
  // As the network policy reads an origin (cvc::net::parse_origin_spec), which SH11's net host
  // reads net_origins with: one it would refuse is refused at grant time, with its reason.
  EXPECT_EQ(policy_origin("https://API.Example.org:443"), "https://api.example.org");
  EXPECT_EQ(policy_origin("http://localhost:8080"), "http://localhost:8080");
  EXPECT_EQ(policy_origin("http://example.org:80/"), "http://example.org")
      << "a trailing / is fine";
  EXPECT_EQ(policy_origin("https://[::1]:8443"), "https://[::1]:8443");
  std::string why;
  EXPECT_EQ(policy_origin("https://api.example.org/v1", &why), "") << "a path";
  EXPECT_NE(why.find("is a URL, not an origin"), std::string::npos) << why;
  EXPECT_EQ(policy_origin("ftp://example.org"), "");
  EXPECT_EQ(policy_origin("https://example.org:x"), "");
  EXPECT_EQ(policy_origin("example.org"), "");
  EXPECT_EQ(signal_name("term"), "SIGTERM");
  EXPECT_EQ(signal_name("SIGHUP"), "SIGHUP");
  EXPECT_EQ(signal_name("sigint"), "SIGINT");
}

// ── the loader: a load:'s grants:, deny:, argv: and its fragment's input ────────────────────────

// requires: {name: proc.run, programs: [...]} asks for programs, and grants: {proc.run: [...]}
// grants them (docs/roadmap/ARIADNE_STDIO.md 5.10); programs: on another name is warned of.
TEST(AriadneGrantsLoader, AProcRunAskAndItsGrant) {
  const TempPath dir("ariadne_grants_loader_proc");
  write_doc(dir, "tool.ari", R"(meta: { name: Tool, min_libcvc: "0.0.0" }
requires:
  - {name: proc.run, programs: ["git status --short", convert]}
  - {name: delegate.keys, optional: true, programs: [git]}
root:
  - text: tool
)");
  const fs::path doc = write_doc(dir, "doc.ari", R"(meta: { name: Doc, min_libcvc: "0.0.0" }
root:
  - load: tool.ari
    as: tool
    grants: [{proc.run: [git, "convert {path} -resize {int}x{int} {path}"]}]
  - load: tool.ari
    as: ungranted
    grants: []
)");
  cvc::app app;
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  std::map<std::string, const Widget *> mounts;
  for (const Widget &w : r.root.children)
    if (!w.scope.empty())
      mounts[w.scope] = &w;
  ASSERT_TRUE(mounts.count("includes.tool"));
  const Widget &tool = *mounts.at("includes.tool");
  ASSERT_TRUE(tool.grants);
  EXPECT_TRUE(tool.grants->holds("proc.run"));
  EXPECT_EQ(tool.grants->proc_programs,
            (std::vector<std::string>{"git status --short",
                                      "convert {path} -resize {int}x{int} {path}"}));
  const auto warned = [&](const std::string &needle) {
    return std::any_of(r.warnings.begin(), r.warnings.end(),
                       [&](const std::string &w) { return w.find(needle) != std::string::npos; });
  };
  EXPECT_TRUE(warned("'delegate.keys' takes no programs:"));
  ASSERT_TRUE(mounts.count("includes.ungranted"));
  const Widget &ungranted = *mounts.at("includes.ungranted");
  ASSERT_TRUE(ungranted.grants);
  EXPECT_FALSE(ungranted.grants->holds("proc.run"));
  EXPECT_EQ(ungranted.grants->refused,
            (std::vector<std::string>{"proc.run git status --short", "proc.run convert"}))
      << "required, and not granted: the Runtime refuses the mount, naming them";
  fs::remove_all(dir);
}

TEST(AriadneGrantsLoader, ALoadsGrantsAreWhatItsFragmentHolds) {
  const TempPath dir("ariadne_grants_loader");
  write_doc(dir, "taker.ari", kTaker);
  write_doc(dir, "maybe.ari", kMaybeTaker);
  const fs::path doc = write_doc(dir, "doc.ari", R"(meta: { name: Doc, min_libcvc: "0.0.0" }
root:
  - load: taker.ari
    as: granted
    grants: [delegate.keys, {delegate.signals: [SIGTERM]}]
  - load: maybe.ari
    as: defaults
  - load: maybe.ari
    as: denied
    deny: extend.tray
)");
  cvc::app app;
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  std::map<std::string, const Widget *> mounts;
  for (const Widget &w : r.root.children)
    if (!w.scope.empty())
      mounts[w.scope] = &w;
  ASSERT_EQ(mounts.size(), 3u);
  const Widget &granted = *mounts.at("includes.granted");
  ASSERT_TRUE(granted.grants);
  EXPECT_TRUE(granted.grants->holds("delegate.keys"));
  EXPECT_TRUE(granted.grants->holds("delegate.signals"));
  EXPECT_TRUE(granted.grants->takes_signal("SIGTERM"));
  EXPECT_FALSE(granted.grants->takes_signal("SIGINT"));
  EXPECT_FALSE(granted.grants->holds("extend.tray")) << "its grants: replaced the defaults";
  EXPECT_NE(granted.grants->on_key.find("key_down"), std::string::npos) << "its on_key: is kept";
  EXPECT_NE(granted.grants->on_signal.find("signals"), std::string::npos);

  const Widget &defaults = *mounts.at("includes.defaults");
  ASSERT_TRUE(defaults.grants);
  EXPECT_FALSE(defaults.grants->holds("delegate.keys")) << "optional, and not granted";
  EXPECT_TRUE(defaults.grants->holds("extend.tray"));
  EXPECT_TRUE(defaults.grants->holds("extend.settings"));
  EXPECT_TRUE(defaults.grants->on_key.empty()) << "ignored: it does not hold delegate.keys";
  const auto warned = [&](const std::string &needle) {
    return std::any_of(r.warnings.begin(), r.warnings.end(),
                       [&](const std::string &w) { return w.find(needle) != std::string::npos; });
  };
  EXPECT_TRUE(warned("on_key: is ignored — it does not hold delegate.keys"));
  EXPECT_FALSE(mounts.at("includes.denied")->grants->holds("extend.tray")) << "deny:";
  EXPECT_TRUE(mounts.at("includes.denied")->grants->holds("extend.settings"));
  fs::remove_all(dir);
}

TEST(AriadneGrantsLoader, AnOutOfTheWayGrantsListWarns) {
  const TempPath dir("ariadne_grants_loader_warn");
  write_doc(dir, "maybe.ari", kMaybeTaker);
  const fs::path doc = write_doc(dir, "doc.ari", R"(meta: { name: Doc, min_libcvc: "0.0.0" }
root:
  - load: maybe.ari
    grants: [delegate.kees, {extend.tray: [x]}, {net.origin: [ftp://nope]}]
)");
  cvc::app app;
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  std::string all;
  for (const std::string &w : r.warnings)
    all += w + "\n";
  EXPECT_NE(all.find("'delegate.kees' is not a grant token"), std::string::npos) << all;
  EXPECT_NE(all.find("takes no list"), std::string::npos) << all;
  EXPECT_NE(all.find("'ftp://nope' is not an origin"), std::string::npos) << all;
  fs::remove_all(dir);
}

TEST(AriadneGrantsLoader, NetOriginAsksAreHeldWhereGranted) {
  const TempPath dir("ariadne_grants_loader_net");
  write_doc(dir, "client.ari", R"(meta: { name: Client, min_libcvc: "0.0.0" }
requires:
  - {name: net.origin, origins: ["https://API.example.org:443", "https://cdn.example.org/"]}
)");
  const fs::path doc = write_doc(dir, "doc.ari", R"(meta: { name: Doc, min_libcvc: "0.0.0" }
root:
  - load: client.ari
    as: every
    grants: [net.origin]
)");
  cvc::app app;
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  const Widget &m = r.root.children.at(0);
  ASSERT_TRUE(m.grants);
  EXPECT_TRUE(m.grants->holds("net.origin"));
  EXPECT_EQ(m.grants->net_origins,
            (std::vector<std::string>{"https://api.example.org", "https://cdn.example.org"}));
  ASSERT_EQ(m.requirements.size(), 1u);
  EXPECT_EQ(m.requirements[0].origins.size(), 2u);
  fs::remove_all(dir);
}

// docs/roadmap/ARIADNE_SHELL.md 4.6: a load:'s argv: is parsed by its fragment's args: block, and a
// bad one leaves the mount out, with its usage; a mounts: entry's (load_mount) is refused.
TEST(AriadneGrantsLoader, ArgvIsParsedAndABadOneRefusedWithItsUsage) {
  const TempPath dir("ariadne_grants_loader_argv");
  write_doc(dir, "greeter.ari",
            R"(meta: { name: Greeter, description: Says hello, min_libcvc: "0.0.0" }
args:
  greeting: { type: string, default: hello, help: What it says }
  loud: bool
  name: { type: string, required: true }
)");
  const fs::path doc = write_doc(dir, "doc.ari", R"(meta: { name: Doc, min_libcvc: "0.0.0" }
root:
  - load: greeter.ari
    as: good
    argv: [--name, Ada, --loud]
  - load: greeter.ari
    as: bad
    argv: [--nope]
)");
  cvc::app app;
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  const Widget *good = nullptr;
  for (const Widget &w : r.root.children)
    if (w.scope == "includes.good")
      good = &w;
  ASSERT_NE(good, nullptr);
  ASSERT_TRUE(good->command_line);
  EXPECT_TRUE(good->command_line->has_args_block);
  EXPECT_EQ(good->command_line->argv, (std::vector<std::string>{"--name", "Ada", "--loud"}));
  EXPECT_TRUE(good->command_line->parsed.errors.empty());
  std::map<std::string, std::string> values(good->command_line->parsed.values.begin(),
                                            good->command_line->parsed.values.end());
  EXPECT_EQ(values["name"], "Ada");
  EXPECT_EQ(values["greeting"], "hello");
  EXPECT_EQ(values["loud"], "true");
  std::string all;
  for (const std::string &w : r.warnings)
    all += w + "\n";
  EXPECT_NE(all.find("'greeter.ari' is not mounted"), std::string::npos) << all;
  EXPECT_NE(all.find("usage:"), std::string::npos) << "with its usage\n" << all;
  for (const Widget &w : r.root.children)
    EXPECT_NE(w.scope, "includes.bad") << "the bad one is left out";

  MountRequest rq;
  rq.uri = "greeter.ari";
  rq.as = "g";
  rq.base_dir = dir.string();
  const MountResult none = load_mount(app, rq); // no argv: its required name is missing
  EXPECT_FALSE(none.ok);
  EXPECT_NE(none.error.find("name"), std::string::npos) << none.error;
  EXPECT_NE(none.error.find("usage:"), std::string::npos) << none.error;
  rq.has_argv = true;
  rq.argv = {"--name", "Grace"};
  const MountResult ok = load_mount(app, rq);
  ASSERT_TRUE(ok.ok) << ok.error;
  ASSERT_TRUE(ok.wrapper.command_line);
  EXPECT_TRUE(ok.wrapper.command_line->parsed.errors.empty());
  fs::remove_all(dir);
}

// docs/roadmap/ARIADNE_SHELL.md 4.6: a fragment's dataset whose uri: is { arg: <name> } takes that
// argument of its own command line, as the outermost document's takes its own. A relative value
// resolves where it was written: one the argv passes in the directory of the document that passes
// it, an args: default in the fragment's. One not given with no default, one its args: block does
// not declare, and every one in a fragment with no args: block are left out, each with a warning.
// A mounts: entry's alike, its argv relative to the slot's document.
TEST(AriadneGrantsLoader, AFragmentsArgDatasetTakesItsOwnCommandLine) {
  const TempPath dir("ariadne_grants_loader_arg_data");
  write_doc(dir, "app/viewer.ari", R"(meta: { name: Viewer, min_libcvc: "0.0.0" }
args:
  model: string
  table: { type: string, default: t.json }
  extra: string
data:
  m: { uri: { arg: model }, as: json }
  t: { uri: { arg: table }, as: json }
  x: { uri: { arg: extra }, as: json }
  u: { uri: { arg: nowhere }, as: json }
  w: { uri: w.json, as: json }
)");
  write_doc(dir, "plain.ari", R"(meta: { name: Plain, min_libcvc: "0.0.0" }
data:
  p: { uri: { arg: model }, as: json }
)");
  const fs::path doc = write_doc(dir, "doc.ari", R"(meta: { name: Doc, min_libcvc: "0.0.0" }
root:
  - load: app/viewer.ari
    as: given
    argv: [--model, data/m.json]
  - load: app/viewer.ari
    as: bare
  - load: plain.ari
    as: plain
    argv: [--model, m.json]
)");
  const fs::path root = dir;
  const fs::path app_dir = root / "app";
  cvc::app app;
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  std::string all;
  for (const std::string &w : r.warnings)
    all += w + "\n";
  const auto mount = [&](const std::string &as) -> const MountScene * {
    for (const Widget &w : r.root.children)
      if (w.scope == "includes." + as)
        return w.mount_scene.get();
    return nullptr;
  };
  const auto names = [](const MountScene &ms) {
    std::string out;
    for (const DataSpec &d : ms.data)
      out += (out.empty() ? "" : " ") + d.name;
    return out;
  };
  const auto find = [](const MountScene &ms, const std::string &name) -> const DataSpec * {
    for (const DataSpec &d : ms.data)
      if (d.name == name)
        return &d;
    return nullptr;
  };

  const MountScene *given = mount("given");
  ASSERT_NE(given, nullptr);
  EXPECT_EQ(names(*given), "m t w") << all;
  const DataSpec *m = find(*given, "m");
  ASSERT_NE(m, nullptr);
  EXPECT_EQ(m->uri, "data/m.json");
  EXPECT_TRUE(fs::equivalent(m->base, root)) << "the argv's: the passing document's dir";
  const DataSpec *t = find(*given, "t");
  ASSERT_NE(t, nullptr);
  EXPECT_EQ(t->uri, "t.json");
  EXPECT_TRUE(fs::equivalent(t->base, app_dir)) << "a default is the fragment's own";
  EXPECT_TRUE(fs::equivalent(find(*given, "w")->base, app_dir));
  EXPECT_NE(all.find("data.x: its uri is the argument 'extra', which was not given"),
            std::string::npos)
      << all;
  EXPECT_NE(all.find("data.u: its uri is the argument 'nowhere', which its args: block does not "
                     "declare"),
            std::string::npos)
      << all;

  const MountScene *bare = mount("bare");
  ASSERT_NE(bare, nullptr);
  EXPECT_EQ(names(*bare), "t w") << "no argv: only the default's";
  EXPECT_TRUE(fs::equivalent(find(*bare, "t")->base, app_dir));
  EXPECT_NE(all.find("data.m: its uri is the argument 'model', which was not given"),
            std::string::npos)
      << all;

  EXPECT_EQ(mount("plain"), nullptr) << "its one dataset left out, it carries nothing";
  EXPECT_NE(all.find("data.p: its uri is the argument 'model', which no args: block declares"),
            std::string::npos)
      << all;

  MountRequest rq;
  rq.uri = "app/viewer.ari";
  rq.as = "v";
  rq.base_dir = dir.string();
  rq.has_argv = true;
  rq.argv = {"--model=other.json", "--table", "/abs/t.json"};
  const MountResult opened = load_mount(app, rq);
  ASSERT_TRUE(opened.ok) << opened.error;
  ASSERT_NE(opened.wrapper.mount_scene, nullptr);
  const MountScene &ms = *opened.wrapper.mount_scene;
  EXPECT_EQ(names(ms), "m t w");
  EXPECT_EQ(find(ms, "m")->uri, "other.json");
  EXPECT_TRUE(fs::equivalent(find(ms, "m")->base, root)) << "the slot's document's dir";
  EXPECT_EQ(find(ms, "t")->uri, "/abs/t.json") << "given, so not the default";
  EXPECT_TRUE(fs::equivalent(find(ms, "t")->base, root));
  fs::remove_all(dir);
}

// ── the Runtime ──────────────────────────────────────────────────────────────────────────────────

// A required token not granted refuses the mount, naming it, with the refusal in the feed; granted,
// it opens and its entry lists what it holds. A static load: of it fails the document's load.
TEST(AriadneGrantsRuntime, ARequiredTokenNotGrantedRefusesTheMount) {
  const TempPath dir("ariadne_grants_refuse");
  const fs::path taker = write_doc(dir, "taker.ari", kTaker);
  const fs::path stingy =
      write_doc(dir, "stingy.ari", R"(meta: { name: Stingy, min_libcvc: "0.0.0" }
root:
  - mounts: apps
)");
  {
    cvc::app app;
    AppRuntime art(app, "ui.shell");
    FocusBackend be;
    art.set_backend(be);
    art.load(stingy.string());
    Runtime &rt = art.runtime();
    put(app, "ui.shell.apps.t.uri", taker.generic_string());
    ASSERT_TRUE(pump_until(rt, [&] { return !peek(app, "ui.shell.apps.t.status").empty(); }));
    EXPECT_EQ(peek(app, "ui.shell.apps.t.status"), "refused");
    const std::string error = peek(app, "ui.shell.apps.t.error");
    EXPECT_NE(error.find("not granted"), std::string::npos) << error;
    EXPECT_NE(error.find("delegate.keys"), std::string::npos) << error;
    EXPECT_NE(error.find("delegate.signals"), std::string::npos) << error;
    EXPECT_TRUE(posted(app, "Not opened")) << "the refusal is in the feed";
    // An entry's own grants pick from the slot's: they cannot add what the slot does not grant.
    put(app, "ui.shell.apps.u.grants", "delegate.keys,delegate.signals");
    put(app, "ui.shell.apps.u.uri", taker.generic_string());
    ASSERT_TRUE(pump_until(rt, [&] { return !peek(app, "ui.shell.apps.u.status").empty(); }));
    EXPECT_EQ(peek(app, "ui.shell.apps.u.status"), "refused");
  }
  const fs::path generous =
      write_doc(dir, "generous.ari", R"(meta: { name: Generous, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    grants: [delegate.keys, delegate.signals, extend.tray]
)");
  {
    cvc::app app;
    AppRuntime art(app, "ui.shell");
    FocusBackend be;
    art.set_backend(be);
    art.load(generous.string());
    Runtime &rt = art.runtime();
    put(app, "ui.shell.apps.t.uri", taker.generic_string());
    ASSERT_TRUE(pump_until(rt, [&] { return peek(app, "ui.shell.apps.t.status") == "open"; }))
        << peek(app, "ui.shell.apps.t.error");
    EXPECT_EQ(peek(app, "ui.shell.apps.t.holds"), "delegate.keys,delegate.signals,extend.tray");
    const std::vector<Runtime::MountState> all = rt.mounts();
    const Runtime::MountState *m = mount_named(all, "t");
    ASSERT_NE(m, nullptr);
    EXPECT_EQ(m->grants,
              (std::vector<std::string>{"delegate.keys", "delegate.signals", "extend.tray"}));
    // ... and an entry that picks less holds less: delegate.signals alone is not enough.
    put(app, "ui.shell.apps.v.grants", "delegate.signals");
    put(app, "ui.shell.apps.v.uri", taker.generic_string());
    ASSERT_TRUE(pump_until(rt, [&] { return !peek(app, "ui.shell.apps.v.status").empty(); }));
    EXPECT_EQ(peek(app, "ui.shell.apps.v.status"), "refused");
    EXPECT_NE(peek(app, "ui.shell.apps.v.error").find("delegate.keys"), std::string::npos);
  }
  // A static load: that does not grant it fails the document's load, as a missing entry does.
  const fs::path loads = write_doc(dir, "loads.ari", R"(meta: { name: Loads, min_libcvc: "0.0.0" }
root:
  - load: taker.ari
)");
  {
    cvc::app app;
    AppRuntime art(app, "ui.doc");
    FocusBackend be;
    art.set_backend(be);
    try {
      art.load(loads.string());
      ADD_FAILURE() << "loaded";
    } catch (const std::exception &e) {
      EXPECT_NE(std::string(e.what()).find("it requires what it is not granted: delegate.keys"),
                std::string::npos)
          << e.what();
    }
  }
  fs::remove_all(dir);
}

namespace {
// A shell with a field, a key binding of its own on Q, and a slot that grants keys and signals.
const char *const kShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
keys:
  quit_app: { label: Shell key, key: Q, on: (state-set "shell_q" "1") }
root:
  - mounts: apps
    grants: [delegate.keys, delegate.signals]
  - input_text: Search
    bind: search
)";

struct ShellFixture {
  fs::path dir;
  cvc::app app;
  AppRuntime art{app, "ui.shell"};
  FocusBackend be;
  explicit ShellFixture(const std::string &name, const std::string &shell = kShell) {
    dir = cvc_test::own_temp_path(name);
    fs::remove_all(dir);
    const fs::path taker = write_doc(dir, "taker.ari", kTaker);
    const fs::path maybe = write_doc(dir, "maybe.ari", kMaybeTaker);
    const fs::path doc = write_doc(dir, "shell.ari", shell);
    art.set_backend(be);
    art.load(doc.string());
    put(app, "ui.shell.apps.a.uri", taker.generic_string());
    put(app, "ui.shell.apps.b.uri", taker.generic_string());
    put(app, "ui.shell.apps.c.grants", ""); // it picks nothing of the slot's
    put(app, "ui.shell.apps.c.uri", maybe.generic_string());
  }
  ~ShellFixture() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  Runtime &rt() { return art.runtime(); }
  std::string keys(const std::string &as) {
    return peek(app, "ui.shell.includes." + as + ".typed");
  }
  std::string signals(const std::string &as) {
    return peek(app, "ui.shell.includes." + as + ".signals");
  }
  bool all_open() {
    for (const char *as : {"a", "b", "c"})
      if (peek(app, std::string("ui.shell.apps.") + as + ".status") != "open")
        return false;
    return true;
  }
};
} // namespace

// docs/roadmap/ARIADNE_SHELL.md 4.6: a key goes to at most one application, the focused one that
// holds delegate.keys; the document's own bindings match first, and while a text field outside the
// application has the keyboard no key reaches it.
TEST(AriadneGrantsRuntime, AKeyReachesOnlyTheFocusedGrantedApplication) {
  ShellFixture s("ariadne_grants_keys");
  Runtime &rt = s.rt();
  ASSERT_TRUE(pump_until(rt, [&] { return s.all_open(); })) << peek(s.app, "ui.shell.apps.c.error");
  EXPECT_EQ(peek(s.app, "ui.shell.apps.c.holds"), "") << "it picked nothing";

  // No application has the focus: no key reaches one.
  key(rt, "K");
  pump(rt);
  EXPECT_EQ(s.keys("a") + s.keys("b") + s.keys("c"), "");

  ASSERT_EQ(run(rt, R"((app-focus "a"))"), "");
  pump(rt);
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "includes.a");
  key(rt, "K");
  ASSERT_TRUE(pump_until(rt, [&] { return s.keys("a") == "K"; })) << s.keys("a");
  EXPECT_EQ(s.keys("b"), "");

  ASSERT_EQ(run(rt, R"((app-focus "b"))"), "");
  key(rt, "J");
  ASSERT_TRUE(pump_until(rt, [&] { return s.keys("b") == "J"; }));
  EXPECT_EQ(s.keys("a"), "K") << "only the focused one";

  // An application that does not hold delegate.keys gets none, focused or not.
  ASSERT_EQ(run(rt, R"((app-focus "c"))"), "");
  key(rt, "Z");
  pump(rt, 5);
  EXPECT_EQ(s.keys("c"), "");

  // The shell's own binding has Q: it never reaches the application.
  ASSERT_EQ(run(rt, R"((app-focus "b"))"), "");
  key(rt, "Q");
  ASSERT_TRUE(pump_until(rt, [&] { return peek(s.app, "ui.shell.shell_q") == "1"; }));
  pump(rt);
  EXPECT_EQ(s.keys("b"), "J");

  // The shell's search field has the keyboard: no key reaches the application.
  s.be.typing_in = "ui.shell.search";
  pump(rt, 1);
  key(rt, "X");
  pump(rt, 5);
  EXPECT_EQ(s.keys("b"), "J") << "typed into the shell's field, not the application";
  s.be.typing_in.clear();
  pump(rt, 1);
  key(rt, "Y");
  ASSERT_TRUE(pump_until(rt, [&] { return s.keys("b") == "JY"; })) << s.keys("b");
  EXPECT_EQ(s.keys("a"), "K");
}

// The focus follows the window that has it, when the backend says which (ImGui does): an
// application's window, or the shell's own window or a press on the main view, which take it off
// every application.
TEST(AriadneGrantsRuntime, TheFocusFollowsTheFocusedWindow) {
  ShellFixture s("ariadne_grants_window_focus", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
windows:
  - window: Shell window
    id: shellwin
    children:
      - text: The shell's own
root:
  - mounts: apps
    grants: [delegate.keys, delegate.signals]
)");
  Runtime &rt = s.rt();
  s.be.reports = true;
  ASSERT_TRUE(pump_until(rt, [&] { return s.all_open(); }));
  s.be.focused = "Shell window";
  pump(rt, 2);
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "");
  s.be.focused = "taker@ui.shell.includes.a"; // both are titled Taker: a's by its backend id
  pump(rt, 2);
  const std::string focus = peek(s.app, "ui.shell.ariadne.focus");
  EXPECT_EQ(focus, "includes.a");
  key(rt, "W");
  const std::string as = focus.substr(focus.rfind('.') + 1);
  ASSERT_TRUE(pump_until(rt, [&] { return s.keys(as) == "W"; })) << focus;
  // (app-focus) moves it until the window focus moves again.
  const std::string other = as == "a" ? "b" : "a";
  ASSERT_EQ(run(rt, "(app-focus \"" + other + "\")"), "");
  key(rt, "E");
  ASSERT_TRUE(pump_until(rt, [&] { return s.keys(other) == "E"; }));
  s.be.focused.clear(); // a press on the main view: it has the focus
  InputEvent press;
  press.kind = InputEvent::Kind::MouseButtonDown;
  rt.post_input(press);
  pump(rt, 2);
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "");
  key(rt, "R");
  pump(rt, 5);
  EXPECT_EQ(s.keys(as), "W");
  EXPECT_EQ(s.keys(other), "E");
}

// docs/roadmap/ARIADNE_SHELL.md 4.6: without an on_signal: of its own, the shell passes a request
// to end on to every application that holds delegate.signals (and the host's default still ends
// it), an interrupt to the focused one only, which takes it over.
TEST(AriadneGrantsRuntime, SigtermReachesEveryGrantedApplication) {
  ShellFixture s("ariadne_grants_signals");
  Runtime &rt = s.rt();
  ASSERT_TRUE(pump_until(rt, [&] { return s.all_open(); }));
  EXPECT_FALSE(rt.post_signal("SIGTERM", "os")) << "the host's default still ends the shell";
  ASSERT_TRUE(
      pump_until(rt, [&] { return s.signals("a") == "SIGTERM;" && s.signals("b") == "SIGTERM;"; }))
      << s.signals("a") << " / " << s.signals("b");
  EXPECT_EQ(s.signals("c"), "") << "it does not hold delegate.signals";

  EXPECT_FALSE(rt.post_signal("SIGINT", "terminal")) << "no application has the focus";
  ASSERT_EQ(run(rt, R"((app-focus "a"))"), "");
  pump(rt, 1); // the next drain takes the request
  EXPECT_TRUE(rt.post_signal("SIGINT", "terminal")) << "the focused application takes it over";
  ASSERT_TRUE(pump_until(rt, [&] { return s.signals("a") == "SIGTERM;SIGINT;"; }));
  EXPECT_EQ(s.signals("b"), "SIGTERM;") << "an interrupt is the focused one's alone";
}

// A slot that grants only some signals passes on only those; a shell with an on_signal: of its own
// passes them on itself, with (app-signal AS NAME).
TEST(AriadneGrantsRuntime, ASignalListLimitsWhatIsPassedOn) {
  ShellFixture s("ariadne_grants_signal_list", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    grants: [delegate.keys, {delegate.signals: [SIGTERM]}]
)");
  Runtime &rt = s.rt();
  ASSERT_TRUE(pump_until(rt, [&] { return s.all_open(); }));
  rt.post_signal("SIGHUP", "os");
  pump(rt, 5);
  EXPECT_EQ(s.signals("a"), "") << "SIGHUP is not in the slot's list";
  rt.post_signal("SIGTERM", "os");
  ASSERT_TRUE(pump_until(rt, [&] { return s.signals("a") == "SIGTERM;"; }));

  ShellFixture t("ariadne_grants_app_signal", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
on_signal: (state-set "shell_got" (get-attr event "signal"))
root:
  - mounts: apps
    grants: [delegate.keys, delegate.signals]
)");
  Runtime &rt2 = t.rt();
  ASSERT_TRUE(pump_until(rt2, [&] { return t.all_open(); }));
  EXPECT_TRUE(rt2.post_signal("SIGTERM", "os")) << "the shell's own handler takes it over";
  ASSERT_TRUE(pump_until(rt2, [&] { return peek(t.app, "ui.shell.shell_got") == "SIGTERM"; }));
  pump(rt2, 3);
  EXPECT_EQ(t.signals("a"), "") << "the shell passes signals on itself";
  ASSERT_EQ(run(rt2, R"((app-signal "a" "SIGHUP"))"), "");
  ASSERT_TRUE(pump_until(rt2, [&] { return t.signals("a") == "SIGHUP;"; }));
  EXPECT_EQ(t.signals("b"), "");
}

// docs/roadmap/ARIADNE_SHELL.md 4.6: an entry's argv is parsed by the document's args: and argv and
// args.* are published under its sub-prefix before its init: runs; a bad one refuses the mount and
// posts its usage to the feed.
TEST(AriadneGrantsRuntime, ArgvIsParsedAndABadOneRefusedWithTheUsagePosted) {
  const TempPath dir("ariadne_grants_argv");
  const fs::path greeter =
      write_doc(dir, "greeter.ari", R"(meta: { name: Greeter, min_libcvc: "0.0.0" }
args:
  greeting: { type: string, default: hello, help: What it says }
  loud: bool
init: (state-set "said" (state-get "args.greeting"))
)");
  const fs::path shell = write_doc(dir, "shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
)");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  FocusBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  put(app, "ui.shell.apps.d.argv", "--greeting hi --loud");
  put(app, "ui.shell.apps.d.uri", greeter.generic_string());
  put(app, "ui.shell.apps.n.uri", greeter.generic_string()); // no argv: its defaults
  ASSERT_TRUE(pump_until(rt, [&] {
    return peek(app, "ui.shell.includes.d.said") == "hi" &&
           peek(app, "ui.shell.includes.n.said") == "hello";
  })) << peek(app, "ui.shell.apps.d.error");
  EXPECT_EQ(peek(app, "ui.shell.includes.d.args.loud"), "true");
  EXPECT_EQ(peek(app, "ui.shell.includes.d.argv"), "--greeting hi --loud");
  EXPECT_EQ(peek(app, "ui.shell.includes.n.args.loud"), "") << "a bool not given has no default";

  put(app, "ui.shell.apps.e.argv", "--nope");
  put(app, "ui.shell.apps.e.uri", greeter.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return !peek(app, "ui.shell.apps.e.status").empty(); }));
  EXPECT_EQ(peek(app, "ui.shell.apps.e.status"), "refused");
  const std::string error = peek(app, "ui.shell.apps.e.error");
  EXPECT_NE(error.find("--nope"), std::string::npos) << error;
  EXPECT_NE(error.find("usage:"), std::string::npos) << error;
  EXPECT_TRUE(posted(app, "usage:")) << "the usage is in the feed";
  EXPECT_EQ(peek(app, "ui.shell.includes.e.said"), "") << "nothing of it ran";

  // Another argv is another run: closed, opened again, its init: run again.
  put(app, "ui.shell.apps.d.argv", "--greeting bonjour");
  ASSERT_TRUE(pump_until(rt, [&] { return peek(app, "ui.shell.includes.d.said") == "bonjour"; }));
  fs::remove_all(dir);
}

// ARIADNE.md §5.7, §5.24 an optional requires: entry the host lacks, the mounted document's or
// one of its modules', is a note: kept in mounts() (ari test --mounted reports it), not posted to
// the feed, which a document listing many (nicotina's e2ee-* verbs on a page with no key store)
// would fill each time it opens. Its load's other warnings are posted as before.
TEST(AriadneGrantsRuntime, AnAbsentOptionalEntryIsANoteNotANotification) {
  const TempPath dir("ariadne_grants_optional_note");
  write_doc(dir, "part.ari", R"(meta: { name: Part, min_libcvc: "0.0.0" }
requires:
  - {name: no-such-part-verb, optional: true}
root:
  - text: part
)");
  const fs::path copes = write_doc(dir, "copes.ari", R"(meta: { name: Copes, min_libcvc: "0.0.0" }
requires:
  - {name: no-such-verb, optional: true}
init: (state-set "ran" (if (has? "no-such-verb") "with" "without"))
root:
  - load: part.ari
    as: part
    grants: [delegate.kees]
)");
  const fs::path shell = write_doc(dir, "shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
)");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  FocusBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  put(app, "ui.shell.apps.c.uri", copes.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return peek(app, "ui.shell.includes.c.ran") == "without"; }))
      << peek(app, "ui.shell.apps.c.error");
  const std::vector<Runtime::MountState> all = rt.mounts();
  const Runtime::MountState *m = mount_named(all, "c");
  ASSERT_NE(m, nullptr);
  std::string warned;
  int notes = 0;
  for (const std::string &w : m->warnings) {
    warned += w + "\n";
    notes += is_optional_requirement_warning(w) ? 1 : 0;
  }
  EXPECT_EQ(notes, 2) << warned;
  EXPECT_NE(warned.find("optional requirement no-such-verb "), std::string::npos) << warned;
  EXPECT_NE(warned.find("optional requirement no-such-part-verb (module "), std::string::npos)
      << warned;
  EXPECT_FALSE(posted(app, "optional requirement")) << "a note, not a notification";
  EXPECT_FALSE(posted(app, "is not available on this host"));
  EXPECT_TRUE(posted(app, "'delegate.kees' is not a grant token")) << "a fault is posted";
  fs::remove_all(dir);
}

// (has? NAME) answers a grant token per mount: a mounted application's programs, its init:, its
// reactive expressions see what it holds; the document's own see what it would hold alone.
TEST(AriadneGrantsRuntime, HasAnswersEachMountsGrants) {
  const TempPath dir("ariadne_grants_has");
  const fs::path asker = write_doc(dir, "asker.ari", R"(meta: { name: Asker, min_libcvc: "0.0.0" }
requires:
  - {name: delegate.keys, optional: true}
  - {name: request.open, optional: true}
init: (state-set "init_keys" (if (has? "delegate.keys") "yes" "no"))
on_tick: (state-set "tick_keys" (if (has? "delegate.keys") "yes" "no"))
root:
  - text: shown
    bind: '(if (has? "delegate.keys") "keys yes" "keys no")'
)");
  const fs::path shell = write_doc(dir, "shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
requires: [{name: access.settings, optional: true}]
init: |
  (state-set "own" (str-concat (if (has? "delegate.keys") "y" "n")
                               (if (has? "access.settings") "y" "n")))
root:
  - mounts: apps
    grants: [delegate.keys]
)");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  FocusBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  EXPECT_EQ(peek(app, "ui.shell.own"), "yn") << "alone: delegate.* yes, access.* no";
  put(app, "ui.shell.apps.yes.uri", asker.generic_string());
  put(app, "ui.shell.apps.no.grants", "extend.tray");
  put(app, "ui.shell.apps.no.uri", asker.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] {
    return peek(app, "ui.shell.includes.yes.tick_keys") == "yes" &&
           peek(app, "ui.shell.includes.no.tick_keys") == "no";
  }));
  EXPECT_EQ(peek(app, "ui.shell.includes.yes.init_keys"), "yes");
  EXPECT_EQ(peek(app, "ui.shell.includes.no.init_keys"), "no");
  // The read lane answers per scope too: each mount's bound expression its own.
  be.texts.clear();
  pump(rt, 1);
  EXPECT_TRUE(be.drew("shown: keys yes")) << "the granted one";
  EXPECT_TRUE(be.drew("shown: keys no")) << "the one that picked extend.tray alone";
  EXPECT_EQ(run(rt, R"((state-set "doc_keys" (if (has? "delegate.keys") "y" "n")))"), "");
  EXPECT_EQ(peek(app, "ui.shell.doc_keys"), "y");
  fs::remove_all(dir);
}

// 4.12 the net.origin form of requires:: the origins a mount asks for and its slot grants are what
// it holds, on its entry and recorded with its principal, where SH11's net host reads them
// (ScopePrincipal::net_origins); a reload that asks for fewer records fewer.
TEST(AriadneGrantsRuntime, AMountHoldsTheOriginsItsSlotGrants) {
  const TempPath dir("ariadne_grants_origins");
  const fs::path client =
      write_doc(dir, "client.ari", R"(meta: { name: Client, min_libcvc: "0.0.0" }
requires:
  - {name: net.origin, origins: [https://api.example.org, "https://cdn.example.org:443"]}
)");
  const fs::path optional =
      write_doc(dir, "optional.ari", R"(meta: { name: Optional, min_libcvc: "0.0.0" }
requires:
  - {name: net.origin, optional: true, origins: [https://api.example.org, https://other.example]}
)");
  const fs::path shell = write_doc(dir, "shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    grants: [{net.origin: [https://api.example.org, https://cdn.example.org]}]
)");
  cvc::app app;
  AppRuntime art(app, "ui.shell");
  FocusBackend be;
  art.set_backend(be);
  art.load(shell.string());
  Runtime &rt = art.runtime();
  put(app, "ui.shell.apps.c.uri", client.generic_string());
  put(app, "ui.shell.apps.o.uri", optional.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] {
    return peek(app, "ui.shell.apps.c.status") == "open" &&
           peek(app, "ui.shell.apps.o.status") == "open";
  })) << peek(app, "ui.shell.apps.c.error");
  EXPECT_EQ(peek(app, "ui.shell.apps.c.net_origins"),
            "https://api.example.org,https://cdn.example.org");
  EXPECT_EQ(peek(app, "ui.shell.apps.o.net_origins"), "https://api.example.org")
      << "optional: what was granted of it";
  const std::vector<Runtime::MountState> all = rt.mounts();
  const Runtime::MountState *m = mount_named(all, "c");
  ASSERT_NE(m, nullptr);
  EXPECT_EQ(m->net_origins.size(), 2u);
  EXPECT_EQ(scope_principal(app, "ui.shell.includes.c").net_origins,
            (std::vector<std::string>{"https://api.example.org", "https://cdn.example.org"}));
  EXPECT_EQ(scope_principal(app, "ui.shell.includes.o").net_origins,
            (std::vector<std::string>{"https://api.example.org"}));

  // A slot that grants one of them fewer refuses a document that requires both.
  const fs::path narrow =
      write_doc(dir, "narrow.ari", R"(meta: { name: Narrow, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    grants: [{net.origin: [https://api.example.org]}]
)");
  cvc::app app2;
  AppRuntime art2(app2, "ui.shell");
  FocusBackend be2;
  art2.set_backend(be2);
  art2.load(narrow.string());
  put(app2, "ui.shell.apps.c.uri", client.generic_string());
  ASSERT_TRUE(
      pump_until(art2.runtime(), [&] { return !peek(app2, "ui.shell.apps.c.status").empty(); }));
  EXPECT_EQ(peek(app2, "ui.shell.apps.c.status"), "refused");
  EXPECT_NE(peek(app2, "ui.shell.apps.c.error").find("net.origin https://cdn.example.org"),
            std::string::npos)
      << peek(app2, "ui.shell.apps.c.error");

  // An origin the net host could not read (a path after it) would leave every request failing,
  // silently: the mount is refused at grant time instead, with the parse's reason.
  const fs::path pathy = write_doc(dir, "pathy.ari", R"(meta: { name: Pathy, min_libcvc: "0.0.0" }
requires:
  - {name: net.origin, origins: [https://api.example.org/v1]}
)");
  put(app, "ui.shell.apps.p.uri", pathy.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return !peek(app, "ui.shell.apps.p.status").empty(); }));
  EXPECT_EQ(peek(app, "ui.shell.apps.p.status"), "refused");
  EXPECT_NE(peek(app, "ui.shell.apps.p.error").find("is a URL, not an origin"), std::string::npos)
      << peek(app, "ui.shell.apps.p.error");

  // A reload that asks for fewer holds, and records, fewer.
  std::ofstream(client, std::ios::binary | std::ios::trunc)
      << R"(meta: { name: Client, min_libcvc: "0.0.0" }
requires:
  - {name: net.origin, origins: [https://api.example.org]}
)";
  fs::last_write_time(client, fs::last_write_time(client) + std::chrono::seconds(5));
  EXPECT_TRUE(art.reload_if_changed());
  ASSERT_TRUE(pump_until(rt, [&] {
    return peek(app, "ui.shell.apps.c.net_origins") == "https://api.example.org";
  })) << peek(app, "ui.shell.apps.c.net_origins");
  EXPECT_EQ(scope_principal(app, "ui.shell.includes.c").net_origins,
            (std::vector<std::string>{"https://api.example.org"}));
  fs::remove_all(dir);
}

// A static load: granted delegate.keys takes keys too, focused by (app-focus) with its id, and its
// keys: bindings run in its scope at their own keys.
TEST(AriadneGrantsRuntime, AStaticLoadTakesKeysWhenGranted) {
  const TempPath dir("ariadne_grants_static");
  write_doc(dir, "taker.ari", std::string(kTaker) + R"(keys:
  bump: { label: Bump, key: B, on: (state-set "bumped" "1") }
)");
  const fs::path doc = write_doc(dir, "doc.ari", R"(meta: { name: Doc, min_libcvc: "0.0.0" }
root:
  - load: taker.ari
    as: t
    grants: [delegate.keys, delegate.signals]
)");
  cvc::app app;
  AppRuntime art(app, "ui.doc");
  FocusBackend be;
  art.set_backend(be);
  art.load(doc.string());
  Runtime &rt = art.runtime();
  pump(rt, 2);
  EXPECT_EQ(peek(app, "ui.doc.includes.t.keys.bump"), "B") << "its binding's default, its own";
  ASSERT_EQ(run(rt, R"((app-focus "t"))"), "");
  key(rt, "B");
  ASSERT_TRUE(pump_until(rt, [&] { return peek(app, "ui.doc.includes.t.bumped") == "1"; }));
  EXPECT_EQ(peek(app, "ui.doc.includes.t.typed"), "B") << "its on_key: saw it too";
  EXPECT_FALSE(rt.post_signal("SIGTERM", "os"));
  ASSERT_TRUE(pump_until(rt, [&] { return peek(app, "ui.doc.includes.t.signals") == "SIGTERM;"; }));
  fs::remove_all(dir);
}

// extend.tray: a loaded application's tray icons join the document's tray when it holds it, which
// it is granted by default; deny: takes it away.
TEST(AriadneGrantsRuntime, ALoadedApplicationsTrayIconsNeedExtendTray) {
  const TempPath dir("ariadne_grants_tray");
  for (const char *n : {"TrayA", "TrayB"})
    write_doc(dir, std::string(n) + ".ari",
              std::string("meta: { name: ") + n + ", min_libcvc: \"0.0.0\" }\n" +
                  "menubar:\n  - menu: " + n + " things\n    items:\n      - menu_item: Hi\n" +
                  "  - tray_icon: " + n + "Icon\n");
  const fs::path doc = write_doc(dir, "doc.ari", R"(meta: { name: Doc, min_libcvc: "0.0.0" }
menubar:
  - menu: File
    items:
      - menu_item: New
root:
  - load: TrayA.ari
  - load: TrayB.ari
    deny: extend.tray
)");
  cvc::app app;
  AppRuntime art(app, "ui.doc");
  FocusBackend be;
  art.set_backend(be);
  art.load(doc.string());
  pump(art.runtime(), 2);
  EXPECT_TRUE(be.began_menu_with("TrayAIcon")) << "granted by default";
  EXPECT_FALSE(be.began_menu_with("TrayBIcon")) << "denied";
  EXPECT_TRUE(be.began_menu_with("TrayB")) << "its own application menu needs no token";
  fs::remove_all(dir);
}

// One document's tests pass alone and mounted (what `ari test` and `ari test --mounted` run, here
// with this backend in place of FTXUI's): it holds the same tokens, its args take the same
// defaults, its init: reads them the same.
TEST(AriadneGrantsRuntime, ADocumentsTestsPassAloneAndMounted) {
  const fs::path here = fs::path(__FILE__).parent_path();
  const fs::path doc = here.parent_path().parent_path() / "ari" / "tests" / "grants_component.ari";
  ASSERT_TRUE(fs::exists(doc)) << doc.string();
  const auto run_all =
      [](Runtime &rt, const std::vector<TestSpec> &tests,
         const std::function<void(const std::string &, std::function<void(const std::string &)>)>
             &start) {
        std::vector<std::string> failures;
        for (const TestSpec &t : tests) {
          bool ended = false;
          std::string how;
          start(t.program, [&](const std::string &h) {
            how = h;
            ended = true;
          });
          if (!pump_until(rt, [&] { return ended; }))
            failures.push_back(t.name + ": did not end");
          else if (!how.empty())
            failures.push_back(t.name + ": " + how);
        }
        return failures;
      };
  { // alone
    cvc::app app;
    AppRuntime art(app, "ui.docs.ari");
    FocusBackend be;
    art.set_backend(be);
    art.set_document_args({}, "ari test", /*validate=*/false);
    const std::vector<std::string> warnings = art.load(doc.string());
    EXPECT_TRUE(warnings.empty()) << warnings.front();
    Runtime &rt = art.runtime();
    pump(rt, 2);
    ASSERT_EQ(art.tests().size(), 2u);
    const std::vector<std::string> failed =
        run_all(rt, art.tests(),
                [&](const std::string &p, auto done) { rt.run_program(p, std::move(done)); });
    EXPECT_TRUE(failed.empty()) << "alone: " << failed.front();
  }
  { // mounted, as ari test --mounted makes it
    const TempPath dir("ariadne_grants_mounted");
    std::string grants;
    for (const GrantToken &t : grant_tokens())
      if (held_alone(t.name))
        grants += std::string(grants.empty() ? "" : ", ") + t.name;
    const fs::path shell = write_doc(dir, "shell.ari",
                                     "meta: { name: ari test --mounted, min_libcvc: \"0.0.0\" }\n"
                                     "root:\n  - mounts: ari_test.apps\n    grants: [" +
                                         grants + "]\n");
    cvc::app app;
    AppRuntime art(app, "ui.docs.ari");
    FocusBackend be;
    art.set_backend(be);
    put(app, "ui.docs.ari.ari_test.apps.doc.uri", doc.generic_string());
    art.load(shell.string());
    Runtime &rt = art.runtime();
    ASSERT_TRUE(pump_until(rt, [&] {
      const std::vector<Runtime::MountState> all = rt.mounts();
      const Runtime::MountState *m = mount_named(all, "doc");
      return m && (m->mounted || !m->refused.empty());
    }));
    const Runtime::MountState m = *mount_named(rt.mounts(), "doc");
    ASSERT_TRUE(m.mounted) << m.refused;
    EXPECT_TRUE(m.warnings.empty()) << m.warnings.front();
    ASSERT_EQ(m.tests.size(), 2u);
    const std::vector<std::string> failed =
        run_all(rt, m.tests, [&](const std::string &p, auto done) {
          EXPECT_TRUE(rt.run_program_in_mount("doc", p, std::move(done)));
        });
    EXPECT_TRUE(failed.empty()) << "mounted: " << failed.front();
    fs::remove_all(dir);
  }
}

// No singletons: two apps side by side, each with its shell and applications, keep their own focus,
// grants and input. A key and a signal posted to one never reach the other's applications.
TEST(AriadneGrantsRuntime, TwoAppsKeepTheirOwnFocusAndInput) {
  ShellFixture one("ariadne_grants_two_1");
  ShellFixture two("ariadne_grants_two_2");
  ASSERT_TRUE(pump_until(one.rt(), [&] { return one.all_open(); }));
  ASSERT_TRUE(pump_until(two.rt(), [&] { return two.all_open(); }));
  ASSERT_EQ(run(one.rt(), R"((app-focus "a"))"), "");
  ASSERT_EQ(run(two.rt(), R"((app-focus "b"))"), "");
  key(one.rt(), "1");
  key(two.rt(), "2");
  ASSERT_TRUE(pump_until(one.rt(), [&] { return one.keys("a") == "1"; }));
  ASSERT_TRUE(pump_until(two.rt(), [&] { return two.keys("b") == "2"; }));
  pump(one.rt());
  pump(two.rt());
  EXPECT_EQ(one.keys("b"), "");
  EXPECT_EQ(two.keys("a"), "");
  EXPECT_EQ(peek(one.app, "ui.shell.ariadne.focus"), "includes.a");
  EXPECT_EQ(peek(two.app, "ui.shell.ariadne.focus"), "includes.b");
  one.rt().post_signal("SIGTERM", "os");
  ASSERT_TRUE(pump_until(one.rt(), [&] { return one.signals("a") == "SIGTERM;"; }));
  pump(two.rt(), 5);
  EXPECT_EQ(two.signals("a") + two.signals("b"), "") << "the other app's applications";
}

// ---- ARIADNE_SHELL_SH20.md: the focus follows the front -----------------------------------------

namespace {
// Run `program` in application `as`'s own scope, to its end: "" when it finished.
std::string run_in(Runtime &rt, const std::string &as, const std::string &program) {
  bool ended = false;
  std::string how = "did not end";
  LaneProcess p;
  p.program = program;
  p.name = "sh20";
  p.scope = "ui.shell.includes." + as;
  p.done = [&](const std::string &h) {
    how = h;
    ended = true;
  };
  rt.start_process(std::move(p));
  pump_until(rt, [&] { return ended; });
  return how;
}

bool drew_window(const FocusBackend &be, const std::string &title) {
  return std::find(be.windows.begin(), be.windows.end(), title) != be.windows.end();
}

// An application with a modal: window of its own, open as it opens, that takes keys.
const char *const kModalTaker = R"(meta: { name: Modal, min_libcvc: "0.0.0" }
requires: [delegate.keys, delegate.signals]
on_key: |
  (if (= (get-attr event "kind") "key_down")
      (state-set "typed" (str-concat (if (is-null (state-get "typed")) "" (state-get "typed"))
                                    (get-attr event "key")))
      #f)
windows:
  - window: Ask
    id: ask
    modal: true
    children:
      - text: Sure?
)";

// A shell and an application whose on_key: record every key event, "kind:key;".
const char *const kSeeingShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
on_key: |
  (state-set "seen" (str-concat (if (is-null (state-get "seen")) "" (state-get "seen"))
                                (get-attr event "kind") ":" (get-attr event "key") ";"))
root:
  - mounts: apps
    grants: [delegate.keys, delegate.signals]
)";
const char *const kSeeingApp = R"(meta: { name: Seeing, min_libcvc: "0.0.0" }
requires: [delegate.keys]
on_key: |
  (state-set "seen" (str-concat (if (is-null (state-get "seen")) "" (state-get "seen"))
                                (get-attr event "kind") ":" (get-attr event "key") ";"))
windows:
  - window: Seeing
    id: seeing
    children:
      - text: seeing
)";
} // namespace

// F3 a menu (the host's UI) taking the backend focus moves none: the focused window is still
// drawn, so its application keeps the focus; a key the host's UI took reaches it only while one of
// its windows has the backend focus.
TEST(AriadneGrantsRuntime, AMenuTakesNoFocus) {
  ShellFixture s("ariadne_grants_sh20_menu");
  Runtime &rt = s.rt();
  s.be.reports = true;
  ASSERT_TRUE(pump_until(rt, [&] { return s.all_open(); }));
  s.be.focused = "taker@ui.shell.includes.a";
  pump(rt, 2);
  ASSERT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "includes.a");
  s.be.focused.clear(); // a menu has the backend focus: no window reports it, with no press
  pump(rt, 2);
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "includes.a");
  key(rt, "K");
  ASSERT_TRUE(pump_until(rt, [&] { return s.keys("a") == "K"; })) << s.keys("a");
  InputEvent ui;
  ui.kind = InputEvent::Kind::KeyDown;
  ui.key = "U";
  ui.ui = true;
  rt.post_input(ui);
  ui.kind = InputEvent::Kind::KeyUp;
  rt.post_input(ui);
  pump(rt, 5);
  EXPECT_EQ(s.keys("a"), "K") << "the host's UI took it, and no window of a's has the focus";
}

// F5 while a modal prompt shows no application gets a key or an interrupt; when it closes the
// focus goes back.
TEST(AriadneGrantsRuntime, NoKeyReachesAnApplicationWhileAModalPromptShows) {
  ShellFixture s("ariadne_grants_sh20_modal_keys");
  Runtime &rt = s.rt();
  ASSERT_TRUE(pump_until(rt, [&] { return s.all_open(); }));
  ASSERT_EQ(run(rt, R"((app-focus "a"))"), "");
  pump(rt);
  ASSERT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "includes.a");
  rt.run_program(R"((state-set "answer" (message-box "Sure?")))", nullptr);
  ASSERT_TRUE(pump_until(rt, [&] { return drew_window(s.be, "Message"); }));
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "") << "the prompt's: the document's";
  key(rt, "W");
  rt.post_signal("SIGINT", "test");
  pump(rt, 5);
  EXPECT_EQ(s.keys("a"), "");
  s.be.press = "OK";
  ASSERT_TRUE(pump_until(rt, [&] { return peek(s.app, "ui.shell.answer") == "OK"; }));
  ASSERT_TRUE(
      pump_until(rt, [&] { return peek(s.app, "ui.shell.ariadne.focus") == "includes.a"; }));
  key(rt, "E");
  ASSERT_TRUE(pump_until(rt, [&] { return s.keys("a") == "E"; })) << s.keys("a");
  EXPECT_EQ(s.signals("a"), "") << "no interrupt reached it";
}

// F5 the application whose own modal: window is the top prompt is focused and gets the keys, and
// activating it focuses that window.
TEST(AriadneGrantsRuntime, TheOwnerOfTheTopModalWindowGetsTheKeys) {
  ShellFixture s("ariadne_grants_sh20_modal_owner");
  Runtime &rt = s.rt();
  put(s.app, "ui.shell.apps.m.uri", write_doc(s.dir, "modal.ari", kModalTaker).generic_string());
  ASSERT_TRUE(pump_until(rt, [&] {
    return s.all_open() && peek(s.app, "ui.shell.apps.m.status") == "open" &&
           drew_window(s.be, "Ask");
  }));
  pump(rt);
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "includes.m");
  key(rt, "K");
  ASSERT_TRUE(pump_until(rt, [&] { return s.keys("m") == "K"; })) << s.keys("m");
  s.be.log.clear();
  ASSERT_EQ(run(rt, R"((app-focus "m"))"), "");
  pump(rt);
  EXPECT_TRUE(s.be.logged("focus:Ask"));
}

// F5 (app-focus) behind a modal prompt lifts its windows without the focus, and gives it the focus
// when the prompt closes.
TEST(AriadneGrantsRuntime, AppFocusBehindAModalPromptWaitsForIt) {
  ShellFixture s("ariadne_grants_sh20_modal_app_focus");
  Runtime &rt = s.rt();
  ASSERT_TRUE(pump_until(rt, [&] { return s.all_open(); }));
  rt.run_program(R"((state-set "answer" (message-box "Sure?")))", nullptr);
  ASSERT_TRUE(pump_until(rt, [&] { return drew_window(s.be, "Message"); }));
  s.be.log.clear();
  ASSERT_EQ(run(rt, R"((app-focus "b"))"), "");
  pump(rt);
  EXPECT_TRUE(s.be.logged("lift:Taker"));
  EXPECT_FALSE(s.be.logged("focus:Taker"));
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "");
  s.be.press = "OK";
  ASSERT_TRUE(pump_until(rt, [&] { return peek(s.app, "ui.shell.answer") == "OK"; }));
  ASSERT_TRUE(pump_until(rt, [&] { return peek(s.app, "ui.shell.ariadne.focus") == "includes.b"; }))
      << peek(s.app, "ui.shell.ariadne.focus");
}

// F4c the focused application quits from its own program, no other window open: the focus is the
// document's, never a quit application's.
TEST(AriadneGrantsRuntime, AQuitApplicationIsNotFocused) {
  ShellFixture s("ariadne_grants_sh20_quit");
  Runtime &rt = s.rt();
  ASSERT_TRUE(pump_until(rt, [&] { return s.all_open(); }));
  put(s.app, "ui.shell.includes.b.tree.taker.open", "0");
  ASSERT_EQ(run(rt, R"((app-focus "a"))"), "");
  pump(rt);
  ASSERT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "includes.a");
  // Its program's (quit), as the host's quit verb passes it on (app_runtime.cpp): this fixture
  // sets no quit verb, so it is called here.
  ASSERT_TRUE(rt.quit_mounted("ui.shell.includes.a"));
  pump(rt, 6);
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "");
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.apps.a.running"), "0");
}

// F6 the host's window losing the system's focus lets every held key go: the document's on_key:
// and the application its press went to see the release.
TEST(AriadneGrantsRuntime, FocusLostReleasesHeldKeys) {
  ShellFixture s("ariadne_grants_sh20_focus_lost", kSeeingShell);
  Runtime &rt = s.rt();
  put(s.app, "ui.shell.apps.d.uri", write_doc(s.dir, "seeing.ari", kSeeingApp).generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return peek(s.app, "ui.shell.apps.d.status") == "open"; }));
  ASSERT_EQ(run(rt, R"((app-focus "d"))"), "");
  pump(rt);
  InputEvent down;
  down.kind = InputEvent::Kind::KeyDown;
  down.key = "W";
  rt.post_input(down);
  ASSERT_TRUE(pump_until(rt,
                         [&] {
                           return peek(s.app, "ui.shell.includes.d.seen") == "key_down:W;" &&
                                  peek(s.app, "ui.shell.seen") == "key_down:W;";
                         }))
      << peek(s.app, "ui.shell.includes.d.seen") << " / " << peek(s.app, "ui.shell.seen");
  rt.post_focus_lost();
  ASSERT_TRUE(pump_until(rt,
                         [&] {
                           return peek(s.app, "ui.shell.includes.d.seen") ==
                                      "key_down:W;key_up:W;" &&
                                  peek(s.app, "ui.shell.seen") == "key_down:W;key_up:W;";
                         }))
      << peek(s.app, "ui.shell.includes.d.seen") << " / " << peek(s.app, "ui.shell.seen");
}

namespace {
// An application that ticks and takes keys, with a window of its own.
const char *const kTicker = R"(meta: { name: Ticker, min_libcvc: "0.0.0" }
requires: [delegate.keys]
on_key: (state-set "last" (get-attr event "key"))
on_tick: (state-set "ticks" (+ 1 (if (is-null (state-get "ticks")) 0 (state-get "ticks"))))
windows:
  - window: Ticker
    id: ticker
    children:
      - text: ticking
)";
} // namespace

// F7 (13.6) a mount's ariadne.input.keys is the keys held while it takes keys now: the focused
// application's; one the focus moves to gets them at once, the one it left [] once; a modal prompt
// takes them from every application.
TEST(AriadneGrantsRuntime, AMountSeesHeldKeysOnlyWithTheFocus) {
  ShellFixture s("ariadne_grants_sh20_mount_keys");
  Runtime &rt = s.rt();
  const std::string ticker = write_doc(s.dir, "ticker.ari", kTicker).generic_string();
  put(s.app, "ui.shell.apps.t1.uri", ticker);
  put(s.app, "ui.shell.apps.t2.uri", ticker);
  const auto keys = [&](const std::string &as) {
    return peek(s.app, "ui.shell.includes." + as + ".ariadne.input.keys");
  };
  ASSERT_TRUE(pump_until(rt, [&] {
    return !peek(s.app, "ui.shell.includes.t1.ticks").empty() &&
           !peek(s.app, "ui.shell.includes.t2.ticks").empty();
  }));
  ASSERT_EQ(run(rt, R"((app-focus "t1"))"), "");
  pump(rt);
  ASSERT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "includes.t1");
  InputEvent left;
  left.kind = InputEvent::Kind::KeyDown;
  left.key = "Left";
  rt.post_input(left);
  pump(rt, 2);
  EXPECT_EQ(keys("t1"), R"(["Left"])");
  EXPECT_EQ(keys("t2"), "") << "never written";
  ASSERT_EQ(run(rt, R"((app-focus "t2"))"), "");
  pump(rt, 2);
  EXPECT_EQ(keys("t2"), R"(["Left"])") << "at once, Left still held";
  EXPECT_EQ(keys("t1"), "[]");
  rt.run_program(R"((state-set "answer" (message-box "Sure?")))", nullptr);
  ASSERT_TRUE(pump_until(rt, [&] { return drew_window(s.be, "Message"); }));
  pump(rt, 2);
  EXPECT_EQ(keys("t2"), "[]") << "the prompt takes them";
  EXPECT_EQ(keys("t1"), "[]");
}

// CV10 5.4 a gamepad's readings reach the one scope that has the focus: the document itself while
// no application has it, else the focused application if it holds delegate.keys. The one that loses
// it gets {} once, and a modal prompt takes them from every application.
TEST(AriadneGrantsRuntime, OnlyTheFocusedScopeSeesTheGamepad) {
  ShellFixture s("ariadne_grants_bk2_pad");
  Runtime &rt = s.rt();
  const std::string ticker = write_doc(s.dir, "ticker.ari", kTicker).generic_string();
  std::string keyless = kTicker;
  keyless.erase(keyless.find("requires:"), keyless.find("on_tick:") - keyless.find("requires:"));
  put(s.app, "ui.shell.apps.t1.uri", ticker);
  put(s.app, "ui.shell.apps.t2.uri", ticker);
  put(s.app, "ui.shell.apps.t3.uri", write_doc(s.dir, "keyless.ari", keyless).generic_string());
  const auto pad = [&](const std::string &as) {
    const std::string at = as.empty() ? "ui.shell" : "ui.shell.includes." + as;
    const std::string first = peek(s.app, at + ".ariadne.input.pad");
    EXPECT_EQ(first, peek(s.app, at + ".ariadne.input.pads.0")) << as;
    return first;
  };
  ASSERT_TRUE(pump_until(rt, [&] {
    return !peek(s.app, "ui.shell.includes.t1.ticks").empty() &&
           !peek(s.app, "ui.shell.includes.t2.ticks").empty() &&
           !peek(s.app, "ui.shell.includes.t3.ticks").empty();
  }));
  const std::string held = R"({"LeftX":-1})";
  ASSERT_EQ(run(rt, R"((app-focus "t1"))"), "");
  pump(rt);
  ASSERT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "includes.t1");
  rt.post_pad(0, {{"LeftX", -1.0}});
  pump(rt, 2);
  EXPECT_EQ(pad("t1"), held);
  EXPECT_EQ(pad("t2"), "") << "never written";
  EXPECT_EQ(pad(""), "") << "the document gets none while an application has the focus";
  int cleared = 0;
  const auto watch = cvc::state::instance(s.app)("ui.shell.includes.t1.ariadne.input.pad")
                         .valueChanged.connect([&] { ++cleared; });
  ASSERT_EQ(run(rt, R"((app-focus "t2"))"), "");
  pump(rt, 4);
  EXPECT_EQ(pad("t2"), held) << "at once, the stick still held";
  EXPECT_EQ(pad("t1"), "{}");
  EXPECT_EQ(cleared, 1) << "{} once";
  watch.disconnect();
  // A modal prompt: from every application, and back when it is answered.
  rt.run_program(R"((state-set "answer" (message-box "Sure?")))", nullptr);
  ASSERT_TRUE(pump_until(rt, [&] { return drew_window(s.be, "Message"); }));
  pump(rt, 2);
  EXPECT_EQ(pad("t2"), "{}") << "the prompt takes them";
  EXPECT_EQ(pad("t1"), "{}");
  EXPECT_EQ(pad(""), held) << "the prompt is the document's own (SH20 F5)";
  s.be.press = "OK";
  ASSERT_TRUE(pump_until(rt, [&] { return peek(s.app, "ui.shell.answer") == "OK"; }));
  ASSERT_TRUE(pump_until(rt, [&] { return pad("t2") == held; })) << pad("t2");
  // An application that does not hold delegate.keys has the focus: nobody gets them.
  ASSERT_EQ(run(rt, R"((app-focus "t3"))"), "");
  pump(rt, 2);
  ASSERT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "includes.t3");
  EXPECT_EQ(pad("t2"), "{}");
  EXPECT_EQ(pad("t3"), "");
  EXPECT_EQ(pad(""), "{}") << "since the prompt went";
  // The focused application quits while the stick is held: whoever has the focus next gets them.
  ASSERT_EQ(run(rt, R"((app-focus "t2"))"), "");
  pump(rt, 2);
  EXPECT_EQ(pad("t2"), held);
  ASSERT_TRUE(rt.quit_mounted("ui.shell.includes.t2"));
  pump(rt, 6);
  const std::string next = peek(s.app, "ui.shell.ariadne.focus");
  EXPECT_NE(next, "includes.t2");
  EXPECT_EQ(pad("t2"), "{}") << "a quit application's state keeps no reading for its next run";
  for (const std::string as : {"t1", "t3", ""})
    EXPECT_EQ(pad(as) == held, as != "t3" && next == (as.empty() ? "" : "includes." + as))
        << as << ", focus " << next;
}

// The host's window losing the focus in the middle of a drag takes nothing from the application the
// button went down over: its release still goes there (spec 8.3, on_pointer:).
TEST(AriadneGrantsRuntime, ADragOutlivesTheHostWindowsFocus) {
  std::string shell = kShell;
  shell.replace(shell.find("delegate.keys"), 13, "delegate.pointer");
  ShellFixture s("ariadne_grants_bk2_drag", shell);
  Runtime &rt = s.rt();
  const fs::path drag = write_doc(s.dir, "drag.ari", R"(meta: { name: Drag, min_libcvc: "0.0.0" }
requires: [delegate.pointer]
on_pointer: (state-set "saw" (str-concat (if (is-null (state-get "saw")) "" (state-get "saw"))
                                         (get-attr event "kind") ";"))
windows:
  - window: Drag
    id: drag
    children:
      - text: dragging
)");
  put(s.app, "ui.shell.apps.d.uri", drag.generic_string());
  ASSERT_TRUE(pump_until(rt, [&] { return peek(s.app, "ui.shell.apps.d.status") == "open"; }))
      << peek(s.app, "ui.shell.apps.d.error");
  const auto button = [&](InputEvent::Kind kind) {
    InputEvent ev;
    ev.kind = kind;
    ev.button = 1;
    rt.post_input(ev);
    pump(rt, 3);
  };
  s.be.hovered = "Drag";
  pump(rt, 2);
  button(InputEvent::Kind::MouseButtonDown);
  ASSERT_EQ(peek(s.app, "ui.shell.includes.d.saw"), "mouse_button_down;");
  rt.post_focus_lost();
  s.be.hovered.clear(); // released over the main view, with nothing in front
  pump(rt, 2);
  button(InputEvent::Kind::MouseButtonUp);
  EXPECT_EQ(peek(s.app, "ui.shell.includes.d.saw"), "mouse_button_down;mouse_button_up;");
  button(InputEvent::Kind::MouseButtonDown); // a new press there is not its own
  EXPECT_EQ(peek(s.app, "ui.shell.includes.d.saw"), "mouse_button_down;mouse_button_up;");
}

// The document itself gets a gamepad's readings while no application has the focus, and {} once as
// one takes it, whether or not that one reads them.
TEST(AriadneGrantsRuntime, TheDocumentSeesTheGamepadWithTheFocus) {
  ShellFixture s("ariadne_grants_bk2_pad_doc");
  Runtime &rt = s.rt();
  ASSERT_TRUE(pump_until(rt, [&] { return s.all_open(); }));
  ASSERT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "");
  ASSERT_EQ(peek(s.app, "ui.shell.ariadne.focused"), "1");
  rt.post_pad(0, {{"A", 1.0}});
  pump(rt, 2);
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.input.pad"), R"({"A":1})");
  ASSERT_EQ(run(rt, R"((app-focus "a"))"), "");
  pump(rt, 2);
  ASSERT_EQ(peek(s.app, "ui.shell.ariadne.focus"), "includes.a");
  EXPECT_EQ(peek(s.app, "ui.shell.ariadne.input.pad"), "{}");
  EXPECT_EQ(peek(s.app, "ui.shell.includes.a.ariadne.input.pad"), "") << "it has no on_tick:";
}

// SH20's focus state is each runtime's: two shells on two threads, each focusing its own
// application (in both orders), never see the other's.
TEST(AriadneGrantsRuntime, TwoAppsKeepTheirOwnFocus) {
  for (const bool a_first : {true, false}) {
    const auto run_one = [](const std::string &name, const std::string &as, std::string *focus,
                            std::string *other) {
      ShellFixture s(name);
      Runtime &rt = s.rt();
      if (!pump_until(rt, [&] { return s.all_open(); }))
        return;
      run(rt, "(app-focus \"" + as + "\")");
      pump(rt);
      key(rt, "K");
      pump_until(rt, [&] { return !s.keys(as).empty(); });
      *focus = peek(s.app, "ui.shell.ariadne.focus") + "/" + s.keys(as);
      *other = s.keys(as == "a" ? "b" : "a");
    };
    std::string fa, oa, fb, ob;
    const std::string tag = a_first ? "1" : "2";
    std::thread first, second;
    if (a_first) {
      first = std::thread(run_one, "ariadne_grants_sh20_two_a" + tag, "a", &fa, &oa);
      second = std::thread(run_one, "ariadne_grants_sh20_two_b" + tag, "b", &fb, &ob);
    } else {
      first = std::thread(run_one, "ariadne_grants_sh20_two_b" + tag, "b", &fb, &ob);
      second = std::thread(run_one, "ariadne_grants_sh20_two_a" + tag, "a", &fa, &oa);
    }
    first.join();
    second.join();
    EXPECT_EQ(fa, "includes.a/K") << a_first;
    EXPECT_EQ(fb, "includes.b/K") << a_first;
    EXPECT_EQ(oa, "") << a_first;
    EXPECT_EQ(ob, "") << a_first;
  }
}

// ── what an application gives its modules, when its text changes (docs/ARIADNE.md §6.8, §7.4) ────

namespace {
// A module that draws what it was granted as `shared`, under its own label. Its init: counts its
// runs, so a test sees that it ran once.
std::string module_doc(const std::string &label, const std::string &more = std::string()) {
  return "meta: { name: " + label +
         ", min_libcvc: \"0.0.0\" }\n"
         "init: (state-set \"inits\" (str-concat (if (is-null (state-get \"inits\")) \"\" "
         "(state-get \"inits\")) \"x\"))\n"
         "root:\n  - text: " +
         label + "\n    bind: shared\n" + more;
}

// An application with two keys and a module, loaded with `grants` (its link: or channels:).
std::string giving(const std::string &module, const std::string &grants) {
  return "meta: { name: Giver, min_libcvc: \"0.0.0\" }\n"
         "state: { a: first, b: second }\n"
         "root:\n  - load: " +
         module + "\n    as: kid\n" + grants;
}

const char *const kToA = "    link: {shared: {to: a, mode: ro}}\n";
const char *const kToB = "    link: {shared: {to: b, mode: ro}}\n";

struct GivingShell {
  const TempPath dir;
  cvc::app app;
  AppRuntime art{app, "ui.shell"};
  FocusBackend be;
  explicit GivingShell(const std::string &name) : dir(name) {
    const fs::path shell =
        write_doc(dir, "shell.ari",
                  "meta: { name: Shell, min_libcvc: \"0.0.0\" }\nroot:\n  - mounts: apps\n");
    art.set_backend(be);
    art.load(shell.string());
  }
  ~GivingShell() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  Runtime &rt() { return art.runtime(); }
  static std::string at(const std::string &in) { return "ui.shell.includes." + in; }
  // The entry `as` shows `file`, once it is open.
  bool open(const std::string &as, const std::string &file) {
    const fs::path dir_path = dir;
    put(app, "ui.shell.apps." + as + ".uri", (dir_path / file).generic_string());
    return pump_until(rt(), [&] { return peek(app, "ui.shell.apps." + as + ".status") == "open"; });
  }
  bool close(const std::string &as) {
    put(app, "ui.shell.apps." + as + ".uri", "");
    return pump_until(rt(),
                      [&] { return peek(app, "ui.shell.apps." + as + ".status") == "closed"; });
  }
  // `file` changed on disk, as the host's watch sees it. Nothing is drawn yet.
  void rewrite(const std::string &file, const std::string &text) {
    const fs::path p = static_cast<fs::path>(dir) / file;
    const auto was = fs::last_write_time(p);
    std::ofstream(p, std::ios::binary | std::ios::trunc) << text;
    fs::last_write_time(p, was + std::chrono::seconds(5));
  }
  // ... and the one frame that reads it again: what is drawn in it is what its grants gave it.
  void reload_in_one_frame() {
    EXPECT_TRUE(art.reload_if_changed());
    be.texts.clear();
    pump(rt(), 1);
  }
  // Where the node at `path` links to, under the shell's includes, or "" when it is no link.
  std::string link_of(const std::string &in) {
    const cvc::state *n = cvc::state::instance(app).findDescendant(at(in));
    return n && n->isLink() ? n->linkTarget() : std::string();
  }
  // What a program of the module at `in` reads at `key`.
  std::string reads(const std::string &in, const std::string &key = "shared") {
    EXPECT_EQ(run_in(rt(), in,
                     "(state-set \"saw\" (if (is-null (state-get \"" + key +
                         "\")) \"\" (state-get \"" + key + "\")))"),
              "");
    return peek(app, at(in) + ".saw");
  }
  std::size_t queued(const std::string &channel) {
    return app.exec_scheduler().get_channel_stats(at(channel)).queued;
  }
};
} // namespace

// An application's file changes: its module holds what the new text grants it from the frame that
// reads it, a target that moved and a grant that went. Its state stays and its init: ran once.
TEST(AriadneAppGrants, AReloadedApplicationsModuleHoldsTheNewTextsGrants) {
  GivingShell s("ariadne_app_grants_reload");
  write_doc(s.dir, "kid.ari", module_doc("Kid"));
  write_doc(s.dir, "a.ari", giving("kid.ari", kToA));
  ASSERT_TRUE(s.open("a", "a.ari")) << peek(s.app, "ui.shell.apps.a.error");
  pump(s.rt());
  ASSERT_TRUE(s.be.drew("Kid: first"));
  ASSERT_EQ(run_in(s.rt(), "a.includes.kid", "(state-set \"kept\" \"mine\")"), "");

  s.rewrite("a.ari", giving("kid.ari", kToB));
  s.reload_in_one_frame();
  EXPECT_TRUE(s.be.drew("Kid: second"));
  EXPECT_FALSE(s.be.drew("Kid: first")) << "the old grant was drawn after the reload";
  EXPECT_EQ(s.reads("a.includes.kid"), "second");

  s.rewrite("a.ari", giving("kid.ari", ""));
  s.reload_in_one_frame();
  EXPECT_FALSE(s.be.drew("Kid: first"));
  EXPECT_FALSE(s.be.drew("Kid: second")) << "a grant the new text has not is still live";
  EXPECT_EQ(s.link_of("a.includes.kid.shared"), "");
  EXPECT_EQ(s.reads("a.includes.kid"), "");

  s.rewrite("a.ari", giving("kid.ari", kToA)); // and given again
  s.reload_in_one_frame();
  EXPECT_TRUE(s.be.drew("Kid: first"));
  EXPECT_EQ(peek(s.app, s.at("a.includes.kid.kept")), "mine");
  EXPECT_EQ(peek(s.app, s.at("a.includes.kid.inits")), "x") << "a reload is no reopen";
}

// A grant made read-only by the new text takes no more writes.
TEST(AriadneAppGrants, AReloadThatMakesAGrantReadOnlyEndsItsWrites) {
  GivingShell s("ariadne_app_grants_mode");
  write_doc(s.dir, "kid.ari", module_doc("Kid"));
  write_doc(s.dir, "a.ari", giving("kid.ari", "    link: {shared: {to: a, mode: rw}}\n"));
  ASSERT_TRUE(s.open("a", "a.ari")) << peek(s.app, "ui.shell.apps.a.error");
  ASSERT_EQ(run_in(s.rt(), "a.includes.kid", "(state-set \"shared\" \"written\")"), "");
  ASSERT_EQ(peek(s.app, s.at("a.a")), "written");
  s.rewrite("a.ari", giving("kid.ari", kToA));
  s.reload_in_one_frame();
  EXPECT_EQ(s.link_of("a.includes.kid.shared"), s.at("a.a"));
  run_in(s.rt(), "a.includes.kid", "(state-set \"shared\" \"again\")");
  EXPECT_EQ(peek(s.app, s.at("a.a")), "written") << "written through a read-only grant";
}

// A module's own modules: what its text grants them, when that text or the application's changes.
TEST(AriadneAppGrants, AReloadReachesAModuleInsideAModule) {
  GivingShell s("ariadne_app_grants_nested");
  const auto mid = [](const std::string &link) {
    return module_doc("Mid", "  - load: leaf.ari\n    as: leaf\n" + link);
  };
  const std::string passed = "    link: {shared: {to: shared, mode: ro}}\n";
  write_doc(s.dir, "leaf.ari", module_doc("Leaf"));
  write_doc(s.dir, "mid.ari", mid(passed));
  write_doc(s.dir, "a.ari", giving("mid.ari", kToA));
  ASSERT_TRUE(s.open("a", "a.ari")) << peek(s.app, "ui.shell.apps.a.error");
  pump(s.rt());
  ASSERT_TRUE(s.be.drew("Mid: first"));
  ASSERT_TRUE(s.be.drew("Leaf: first"));

  s.rewrite("a.ari", giving("mid.ari", kToB)); // the outer grant moves: the inner one follows
  s.reload_in_one_frame();
  EXPECT_TRUE(s.be.drew("Mid: second"));
  EXPECT_TRUE(s.be.drew("Leaf: second"));
  EXPECT_FALSE(s.be.drew("Leaf: first"));

  s.rewrite("mid.ari", mid("")); // the module's own file: only what it gave goes
  s.reload_in_one_frame();
  EXPECT_TRUE(s.be.drew("Mid: second"));
  EXPECT_FALSE(s.be.drew("Leaf: second"));
  EXPECT_EQ(s.link_of("a.includes.kid.includes.leaf.shared"), "");
  EXPECT_EQ(s.reads("a.includes.kid.includes.leaf"), "");
  EXPECT_EQ(peek(s.app, s.at("a.includes.kid.includes.leaf.inits")), "x");
}

// Another application's grants stay, one whose id begins with the reloaded one's too.
TEST(AriadneAppGrants, AReloadLeavesAnotherApplicationsGrants) {
  GivingShell s("ariadne_app_grants_sibling");
  write_doc(s.dir, "kid.ari", module_doc("Kid"));
  write_doc(s.dir, "other.ari", module_doc("Other"));
  write_doc(s.dir, "a.ari", giving("kid.ari", kToA));
  write_doc(s.dir, "b.ari", giving("other.ari", "    link: {shared: {to: a, mode: rw}}\n"));
  ASSERT_TRUE(s.open("a", "a.ari")) << peek(s.app, "ui.shell.apps.a.error");
  ASSERT_TRUE(s.open("ab", "b.ari")) << peek(s.app, "ui.shell.apps.ab.error");
  pump(s.rt());
  ASSERT_TRUE(s.be.drew("Other: first"));
  s.rewrite("a.ari", giving("kid.ari", ""));
  s.reload_in_one_frame();
  EXPECT_FALSE(s.be.drew("Kid: first"));
  EXPECT_TRUE(s.be.drew("Other: first"));
  EXPECT_EQ(s.link_of("ab.includes.kid.shared"), s.at("ab.a"));
  EXPECT_EQ(run_in(s.rt(), "ab.includes.kid", "(state-set \"shared\" \"still\")"), "");
  EXPECT_EQ(peek(s.app, s.at("ab.a")), "still");
}

// A channels: grant likewise: the module's sends go where the new text says, and to its own
// channel once it grants none.
TEST(AriadneAppGrants, AReloadChangesAChannelGrant) {
  GivingShell s("ariadne_app_grants_channels");
  write_doc(s.dir, "kid.ari", module_doc("Kid"));
  write_doc(s.dir, "a.ari", giving("kid.ari", "    channels: {out: {to: jobs, mode: rw}}\n"));
  ASSERT_TRUE(s.open("a", "a.ari")) << peek(s.app, "ui.shell.apps.a.error");
  const auto send = [&] { return run_in(s.rt(), "a.includes.kid", "(msg-send \"out\" \"x\")"); };
  ASSERT_EQ(send(), "");
  ASSERT_EQ(s.queued("a.channels.jobs"), 1u);

  s.rewrite("a.ari", giving("kid.ari", "    channels: {out: {to: other, mode: rw}}\n"));
  s.reload_in_one_frame();
  EXPECT_EQ(send(), "");
  EXPECT_EQ(s.queued("a.channels.jobs"), 1u) << "sent on the channel the old text granted";
  EXPECT_EQ(s.queued("a.channels.other"), 1u);

  s.rewrite("a.ari", giving("kid.ari", ""));
  s.reload_in_one_frame();
  EXPECT_EQ(s.link_of("a.includes.kid.channels.out"), "");
  EXPECT_EQ(send(), "");
  EXPECT_EQ(s.queued("a.channels.jobs"), 1u);
  EXPECT_EQ(s.queued("a.channels.other"), 1u) << "sent on a channel no longer granted";
}

// Closed, its modules hold nothing. Opened again it resumes, with what its text grants by then.
TEST(AriadneAppGrants, AnApplicationOpenedAgainGrantsWhatItsTextSaysThen) {
  GivingShell s("ariadne_app_grants_reopen");
  write_doc(s.dir, "kid.ari", module_doc("Kid"));
  write_doc(s.dir, "a.ari", giving("kid.ari", kToA));
  ASSERT_TRUE(s.open("a", "a.ari")) << peek(s.app, "ui.shell.apps.a.error");
  pump(s.rt());
  ASSERT_TRUE(s.be.drew("Kid: first"));
  ASSERT_TRUE(s.close("a"));
  EXPECT_EQ(s.link_of("a.includes.kid.shared"), "") << "a closed application's grant is live";
  s.rewrite("a.ari", giving("kid.ari", ""));
  s.be.texts.clear();
  ASSERT_TRUE(s.open("a", "a.ari")) << peek(s.app, "ui.shell.apps.a.error");
  pump(s.rt());
  EXPECT_FALSE(s.be.drew("Kid: first"));
  EXPECT_EQ(s.reads("a.includes.kid"), "");
  EXPECT_EQ(peek(s.app, s.at("a.includes.kid.inits")), "x") << "it resumes";
}

// Another document opened in the same entry: its module has the same id, and none of the grants the
// first one's had.
TEST(AriadneAppGrants, AnotherApplicationInTheEntryInheritsNoGrant) {
  GivingShell s("ariadne_app_grants_entry");
  write_doc(s.dir, "kid.ari", module_doc("Kid"));
  write_doc(s.dir, "stranger.ari", module_doc("Stranger"));
  write_doc(s.dir, "a.ari", giving("kid.ari", kToA));
  write_doc(s.dir, "c.ari", giving("stranger.ari", ""));
  ASSERT_TRUE(s.open("a", "a.ari")) << peek(s.app, "ui.shell.apps.a.error");
  pump(s.rt());
  ASSERT_TRUE(s.be.drew("Kid: first"));
  s.be.texts.clear();
  const fs::path c = static_cast<fs::path>(s.dir) / "c.ari";
  put(s.app, "ui.shell.apps.a.uri", c.generic_string());
  ASSERT_TRUE(pump_until(s.rt(), [&] {
    return std::any_of(s.be.texts.begin(), s.be.texts.end(),
                       [](const std::string &t) { return t.rfind("Stranger:", 0) == 0; });
  }));
  EXPECT_FALSE(s.be.drew("Stranger: first")) << "it read through the first document's grant";
  EXPECT_EQ(s.link_of("a.includes.kid.shared"), "");
  EXPECT_EQ(s.reads("a.includes.kid"), "");
}

// An application inside the reloaded one closes and opens again with it (4.2): its modules hold
// what its own text grants by then.
TEST(AriadneAppGrants, AnApplicationInsideTheReloadedOneGrantsAfresh) {
  GivingShell s("ariadne_app_grants_inside");
  const auto outer = [](const std::string &title) {
    return "meta: { name: Outer, min_libcvc: \"0.0.0\" }\nroot:\n  - text: " + title +
           "\n  - mounts: sub\n";
  };
  write_doc(s.dir, "kid.ari", module_doc("Kid"));
  const fs::path inner = write_doc(s.dir, "inner.ari", giving("kid.ari", kToA));
  write_doc(s.dir, "outer.ari", outer("one"));
  ASSERT_TRUE(s.open("o", "outer.ari")) << peek(s.app, "ui.shell.apps.o.error");
  put(s.app, s.at("o.sub.i.uri"), inner.generic_string());
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.be.drew("Kid: first"); }));
  s.rewrite("outer.ari", outer("two"));
  s.rewrite("inner.ari", giving("kid.ari", ""));
  s.reload_in_one_frame();
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.be.drew("two"); }));
  EXPECT_FALSE(s.be.drew("Kid: first")) << "the grant the inner text no longer has is still live";
  EXPECT_EQ(s.link_of("o.includes.i.includes.kid.shared"), "");
  EXPECT_EQ(s.reads("o.includes.i.includes.kid"), "");
}

// ... and it opens again as the outer one's new text has its slot: an allow: that narrowed there
// refuses it, where the slot the old text had would have let it in.
TEST(AriadneAppGrants, AnApplicationInsideTheReloadedOneOpensByTheNewTextsSlot) {
  GivingShell s("ariadne_app_grants_inside_slot");
  const auto outer = [](const std::string &allow) {
    return "meta: { name: Outer, min_libcvc: \"0.0.0\" }\nroot:\n  - mounts: sub\n" + allow;
  };
  write_doc(s.dir, "kid.ari", module_doc("Kid"));
  const fs::path inner = write_doc(s.dir, "inner.ari", giving("kid.ari", kToA));
  write_doc(s.dir, "outer.ari", outer(""));
  ASSERT_TRUE(s.open("o", "outer.ari")) << peek(s.app, "ui.shell.apps.o.error");
  put(s.app, s.at("o.sub.i.uri"), inner.generic_string());
  ASSERT_TRUE(pump_until(s.rt(), [&] { return s.be.drew("Kid: first"); }));
  s.rewrite("outer.ari", outer("    allow: [elsewhere/]\n"));
  s.reload_in_one_frame();
  EXPECT_EQ(peek(s.app, s.at("o.sub.i.status")), "refused");
  EXPECT_NE(peek(s.app, s.at("o.sub.i.error")).find("allow:"), std::string::npos);
  EXPECT_FALSE(s.be.drew("Kid: first"));
}
