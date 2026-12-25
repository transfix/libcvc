// A document's settings kept across runs (docs/roadmap/ARIADNE_SHELL.md 4.13, SH16): the format,
// the owner-only file and its refusals, and AppRuntime keeping a document's saved: keys and its
// applications' records (answers, budgets, pages, their own saved: keys) across a restart. GL-free:
// the runtime on a
// backend that draws nothing, as ari's terminal backends run it. The browser's store is
// ariadne_saved_settings_web_test (Emscripten, under node).
#include "temp_path.h"

#include <algorithm>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/host_cli.h>
#include <cvc/ariadne/saved_settings.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
// windows.h first
#include <aclapi.h>
#endif

using namespace cvc::ariadne;
namespace fs = std::filesystem;

namespace {

// A backend that draws nothing: the runtime runs every lane as on a terminal without a screen.
struct NullBackend : Backend {
  Capabilities capabilities() const override {
    Capabilities c;
    c.windows = true;
    c.menubar = true;
    c.color = true;
    c.terminal = true;
    return c;
  }
  bool begin_main_menu_bar() override { return false; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return false; }
  void end_menu() override {}
  bool begin_window(const char *, const char *, const Size &, float, bool *) override {
    return true;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *) override {}
  void text_value(const char *, const std::string &) override {}
  void separator() override {}
  bool button(const char *) override { return false; }
  bool menu_item_action(const char *) override { return false; }
  BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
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
};

fs::path write_doc(const fs::path &dir, const std::string &name, const std::string &text) {
  fs::create_directories(dir);
  const fs::path p = dir / name;
  std::ofstream(p, std::ios::binary) << text;
  return p;
}

std::string slurp(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::string peek(cvc::app &app, const std::string &path) {
  cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? n->value() : std::string();
}

void put(cvc::app &app, const std::string &path, const std::string &value) {
  cvc::state::instance(app)(path).value(value);
}

template <class Pred> bool pump_until(Runtime &rt, Pred pred, int budget_ms = 10000) {
  using namespace std::chrono;
  const auto deadline = steady_clock::now() + milliseconds(budget_ms);
  while (steady_clock::now() < deadline) {
    rt.render();
    rt.drain();
    if (pred())
      return true;
    std::this_thread::sleep_for(milliseconds(2));
  }
  return false;
}

// A directory of its own under the temp directory, emptied first and removed after.
struct TempDir {
  fs::path path;
  explicit TempDir(const std::string &name) : path(cvc_test::own_temp_path(name)) {
    std::error_code ec;
    fs::remove_all(path, ec);
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

// Let other users write `p`: group and others' write bits on POSIX, an Everyone entry in its
// access list on Windows.
bool let_others_write(const fs::path &p) {
#if defined(_WIN32)
  PACL old = nullptr;
  PSECURITY_DESCRIPTOR sd = nullptr;
  if (::GetNamedSecurityInfoW(p.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                              nullptr, &old, nullptr, &sd) != ERROR_SUCCESS)
    return false;
  BYTE sid[SECURITY_MAX_SID_SIZE];
  DWORD n = sizeof sid;
  if (!::CreateWellKnownSid(WinWorldSid, nullptr, sid, &n)) {
    ::LocalFree(sd);
    return false;
  }
  EXPLICIT_ACCESSW ea{};
  ea.grfAccessPermissions = FILE_GENERIC_WRITE;
  ea.grfAccessMode = GRANT_ACCESS;
  ea.grfInheritance = NO_INHERITANCE;
  ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
  ea.Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP;
  ea.Trustee.ptstrName = reinterpret_cast<LPWSTR>(sid);
  PACL acl = nullptr;
  DWORD rc = ::SetEntriesInAclW(1, &ea, old, &acl);
  if (rc == ERROR_SUCCESS)
    rc = ::SetNamedSecurityInfoW(const_cast<LPWSTR>(p.c_str()), SE_FILE_OBJECT,
                                 DACL_SECURITY_INFORMATION, nullptr, nullptr, acl, nullptr);
  ::LocalFree(acl);
  ::LocalFree(sd);
  return rc == ERROR_SUCCESS;
#else
  std::error_code ec;
  fs::permissions(p, fs::perms::group_write | fs::perms::others_write, fs::perm_options::add, ec);
  return !ec;
#endif
}

// A shell with what 4.13 keeps: its settings under shell.settings, a mounts: slot that grants the
// defaults and asks the user for request.main_view. Its init: records what it found, so a test sees
// that the kept settings were back before init: ran.
const char *const kShellDoc = R"(meta: { name: Test Shell, min_libcvc: "0.0.0" }
saved: [shell.settings]
state:
  shell.settings.theme: plain
init: |
  (state-set "seen.show" (state-get "shell.settings.main_window.show"))
  (state-set "seen.theme" (state-get "shell.settings.theme"))
root:
  - mounts: shell.apps
    grants: { grant: [extend.tray, extend.settings], ask: [request.main_view] }
)";

// An application with a settings page (4.14), a state: seed under it, and an optional ask; its
// init: records what its page's key held when it ran.
const char *const kRacerDoc = R"(meta: { name: Racer, min_libcvc: "0.0.0" }
requires:
  - {name: request.main_view, optional: true}
state:
  settings.hud: 0
init: |
  (state-set "hud_at_init" (state-get "settings.hud"))
contributes:
  settings:
    - page: Display
      children:
        - checkbox: Show the HUD
          bind: settings.hud
        - combo: Camera
          bind: settings.camera
          options: [chase, cockpit]
root:
  - text: racing
)";

// One run of the shell: an app, a runtime on a backend that draws nothing, keeping its settings in
// `store`.
struct ShellRun {
  cvc::app app;
  NullBackend be;
  AppRuntime art{app, "ui.shell"};
  std::vector<std::string> warnings;
  ShellRun(const fs::path &doc, std::shared_ptr<SettingsStore> store) {
    art.set_backend(be);
    art.set_settings_store(std::move(store));
    warnings = art.load(doc.string());
  }
  Runtime &rt() { return art.runtime(); }
  bool open(const std::string &as, const std::string &uri) {
    put(app, "ui.shell.shell.apps." + as + ".uri", uri);
    return pump_until(rt(),
                      [&] { return peek(app, "ui.shell.shell.apps." + as + ".status") == "open"; });
  }
  bool close(const std::string &as) {
    cvc::state::instance(app)("ui.shell.shell.apps").removeChild(as);
    return pump_until(rt(), [&] {
      const std::vector<Runtime::MountState> m = rt().mounts();
      return std::none_of(m.begin(), m.end(),
                          [&](const Runtime::MountState &s) { return s.as == as && s.mounted; });
    });
  }
  // The mount `as` as it stands, from the last mounts() this run asked for; null without one.
  std::vector<Runtime::MountState> seen;
  const Runtime::MountState *mount(const std::string &as) {
    seen = rt().mounts();
    for (const Runtime::MountState &m : seen)
      if (m.as == as)
        return &m;
    return nullptr;
  }
  std::string warned() const {
    std::string out;
    for (const std::string &w : warnings)
      out += w + "\n";
    return out;
  }
};

} // namespace

// ---- the format -------------------------------------------------------------------------------

TEST(SavedSettingsFormat, WhatIsKeptRoundTripsThroughTheText) {
  SavedSettings s;
  s.leaves["shell.settings.main_window.show"] = "gradient";
  s.leaves["shell.settings.main_window.gradient.angle"] = "135";
  s.leaves["shell.settings.note"] = "a \"quoted\"\nline\twith\\ escapes \xC3\xA9";
  SavedApp racer;
  racer.principal = "file:C:/apps";
  racer.uri = "C:/apps/racer.ari";
  racer.answers = {{"allowed", "request.main_view"}, {"remember", "1"}};
  racer.budget = {{"steps", "200000"}};
  racer.values = {{"settings.hud", "1"}};
  racer.leaves = {{"favorites.0", "https://hub.example"}, {"runs", "3"}};
  s.apps.push_back(racer);
  SavedApp feed;
  feed.principal = "remote:https://example.org";
  feed.uri = "https://example.org/feed.ari";
  feed.values = {{"settings.rows", "20"}};
  s.apps.push_back(feed);

  const std::string text = write_saved_settings(s);
  SavedSettings back;
  std::string why;
  ASSERT_TRUE(parse_saved_settings(text, back, &why)) << why << "\n" << text;
  EXPECT_TRUE(why.empty()) << why;
  EXPECT_EQ(back, s) << text;
  EXPECT_EQ(write_saved_settings(back), text) << "the same settings write the same text";
  ASSERT_NE(back.app("file:C:/apps", "C:/apps/racer.ari"), nullptr);
  EXPECT_EQ(back.app("file:C:/apps", "C:/apps/other.ari"), nullptr) << "found by both";
}

TEST(SavedSettingsFormat, OnlyPlainKeysAndStringsAreReadBack) {
  const std::string text = R"({"format": "cvc-saved-settings/1",
    "leaves": {"shell.settings.a": "1", "../etc": "x", "shell..b": "x", "/abs": "x",
               "shell.settings.n": 5, "shell.settings.c": "ok"},
    "apps": [{"principal": "local", "uri": "cvc://apps/a.ari", "values": {"settings.x": "1",
              "settings.{i}": "x"}, "leaves": {"x.k": "2", "../up": "x", "x.n": 3}},
             {"principal": "local", "values": {"settings.y": "1"}}]})";
  SavedSettings s;
  std::string why;
  ASSERT_TRUE(parse_saved_settings(text, s, &why));
  EXPECT_EQ(s.leaves.size(), 2u);
  EXPECT_EQ(s.leaves["shell.settings.a"], "1");
  EXPECT_EQ(s.leaves["shell.settings.c"], "ok");
  ASSERT_EQ(s.apps.size(), 1u) << "a record without its document is left out";
  EXPECT_EQ(s.apps[0].values.size(), 1u);
  ASSERT_EQ(s.apps[0].leaves.size(), 1u) << "its own keys: plain paths and strings alone";
  EXPECT_EQ(s.apps[0].leaves["x.k"], "2");
  EXPECT_NE(why.find("left out"), std::string::npos) << why;

  EXPECT_FALSE(parse_saved_settings("not json", s, &why));
  EXPECT_FALSE(parse_saved_settings(R"({"format": "cvc-saved-settings/2", "leaves": {}})", s, &why))
      << "a newer format is not read as this one";
  EXPECT_NE(why.find("format"), std::string::npos) << why;

  EXPECT_TRUE(saved_key_ok("shell.settings.main_window.gradient.colors.0"));
  for (const char *bad : {"", ".a", "a.", "a..b", "a/b", "a b", "a.{i}", "$x"})
    EXPECT_FALSE(saved_key_ok(bad)) << bad;
  EXPECT_EQ(settings_name("Test Shell"), "Test_Shell");
  EXPECT_EQ(settings_name("../x"), "_x");
  EXPECT_EQ(settings_name(""), "settings");
}

// ---- the file ---------------------------------------------------------------------------------

TEST(SavedSettingsFile, TheFileIsOwnerOnlyAndReplacedWhole) {
  TempDir dir("ariadne_saved_settings_file");
  const std::shared_ptr<SettingsStore> store = file_settings_store(dir.path.string());
  ASSERT_TRUE(store);
  std::string error;
  EXPECT_FALSE(store->read("Shell", &error).has_value()) << "nothing kept yet";
  EXPECT_TRUE(error.empty()) << error;
  ASSERT_TRUE(store->write("Shell", "first", &error)) << error;
  ASSERT_TRUE(store->write("Shell", "second", &error)) << error;
  EXPECT_EQ(store->read("Shell", &error).value_or("<none>"), "second");
  const fs::path file = dir.path / "Shell.settings";
  EXPECT_EQ(store->where("Shell"), file.string());
  ASSERT_TRUE(fs::exists(file));
  for (const fs::directory_entry &e : fs::directory_iterator(dir.path))
    EXPECT_EQ(e.path().filename(), "Shell.settings") << "no temporary file is left beside it";
#if !defined(_WIN32)
  EXPECT_EQ(fs::status(file).permissions() & fs::perms::all,
            fs::perms::owner_read | fs::perms::owner_write);
#endif
  EXPECT_FALSE(default_settings_dir().empty()) << "the user's config directory";
  EXPECT_EQ(fs::path(default_settings_dir()).filename(), "shell");
  EXPECT_EQ(browser_settings_store(), nullptr) << "no localStorage natively";
}

// A file another user can write is refused: neither read nor written over.
TEST(SavedSettingsFile, AFileOthersCanWriteIsRefused) {
  TempDir dir("ariadne_saved_settings_refused");
  const std::shared_ptr<SettingsStore> store = file_settings_store(dir.path.string());
  std::string error;
  ASSERT_TRUE(store->write("Shell", "{}", &error)) << error;
  const fs::path file = dir.path / "Shell.settings";
  ASSERT_TRUE(let_others_write(file));
  EXPECT_FALSE(store->read("Shell", &error).has_value());
  EXPECT_NE(error.find("written by"), std::string::npos) << error;

  // Through the runtime: the document loads, the warning names the file, nothing is read from it
  // and nothing is written over it. The file is named by the document's meta.name.
  SavedSettings kept;
  kept.leaves["shell.settings.main_window.show"] = "gradient";
  ASSERT_TRUE(store->write("Test Shell", write_saved_settings(kept), &error)) << error;
  const fs::path mine = dir.path / "Test_Shell.settings";
  ASSERT_TRUE(let_others_write(mine));
  const std::string kept_text = slurp(mine);
  const std::string before = slurp(file);
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  {
    ShellRun run(doc, file_settings_store(dir.path.string()));
    EXPECT_NE(run.warned().find("neither read from it nor saved over it"), std::string::npos)
        << run.warned();
    EXPECT_NE(run.warned().find("Test_Shell.settings"), std::string::npos) << run.warned();
    EXPECT_EQ(peek(run.app, "ui.shell.shell.settings.main_window.show"), "")
        << "not read from a file others can write";
    EXPECT_EQ(run.art.settings_location(), "") << "nothing is kept this run";
    put(run.app, "ui.shell.shell.settings.main_window.show", "color");
    EXPECT_EQ(run.art.save_settings(), "");
  }
  EXPECT_EQ(slurp(mine), kept_text) << "nor written over";
  EXPECT_EQ(slurp(file), before);
}

// ---- across a restart -------------------------------------------------------------------------

// The row's test: the settings survive a restart. The second run reads them back after the
// document's state: seeds and before its init:, and a change saved in one run is the next run's.
TEST(SavedSettingsRuntime, SettingsSurviveARestart) {
  TempDir dir("ariadne_saved_settings_restart");
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  const fs::path file = dir.path / "Test_Shell.settings";
  {
    ShellRun run(doc, file_settings_store(dir.path.string()));
    EXPECT_EQ(run.warned(), "");
    EXPECT_EQ(run.art.settings_location(), file.string());
    EXPECT_EQ(peek(run.app, "ui.shell.seen.theme"), "plain") << "its seed, nothing kept yet";
    run.rt().render();
    run.art.drain(); // nothing changed by the user: the seed is what is kept
    put(run.app, "ui.shell.shell.settings.main_window.show", "gradient");
    put(run.app, "ui.shell.shell.settings.main_window.gradient.angle", "135");
    put(run.app, "ui.shell.shell.settings.theme", "dark");
    put(run.app, "ui.shell.elsewhere", "not kept");
    // Written at the next drain (at most four times a second), or when the runtime goes.
  }
  ASSERT_TRUE(fs::exists(file));
  const std::string text = slurp(file);
  EXPECT_NE(text.find("\"shell.settings.main_window.show\": \"gradient\""), std::string::npos)
      << text;
  EXPECT_EQ(text.find("elsewhere"), std::string::npos) << "only what saved: names";
  {
    ShellRun run(doc, file_settings_store(dir.path.string()));
    EXPECT_EQ(run.warned(), "");
    EXPECT_EQ(peek(run.app, "ui.shell.shell.settings.main_window.show"), "gradient");
    EXPECT_EQ(peek(run.app, "ui.shell.shell.settings.main_window.gradient.angle"), "135");
    EXPECT_EQ(peek(run.app, "ui.shell.seen.show"), "gradient") << "back before its init: ran";
    EXPECT_EQ(peek(run.app, "ui.shell.seen.theme"), "dark") << "over its state: seed";
    EXPECT_EQ(peek(run.app, "ui.shell.elsewhere"), "");
    put(run.app, "ui.shell.shell.settings.main_window.show", "color");
    EXPECT_EQ(run.art.save_settings(), "");
    EXPECT_NE(slurp(file).find("\"color\""), std::string::npos) << "saved on demand";
  }
  {
    ShellRun run(doc, file_settings_store(dir.path.string()));
    EXPECT_EQ(peek(run.app, "ui.shell.shell.settings.main_window.show"), "color");
  }
}

// drain() writes what changed without being asked, at most four times a second.
TEST(SavedSettingsRuntime, DrainWritesWhatChanged) {
  TempDir dir("ariadne_saved_settings_drain");
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  const fs::path file = dir.path / "Test_Shell.settings";
  ShellRun run(doc, file_settings_store(dir.path.string()));
  run.art.drain();
  ASSERT_TRUE(fs::exists(file)) << "the seed is kept at the first drain";
  put(run.app, "ui.shell.shell.settings.main_window.show", "image");
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (slurp(file).find("\"image\"") == std::string::npos &&
         std::chrono::steady_clock::now() < deadline) {
    run.art.drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  EXPECT_NE(slurp(file).find("\"image\""), std::string::npos) << slurp(file);
}

// A host's --set before the load wins over what was kept (where the document seeds nothing: its
// state: seeds go over --set as they always have, and what was kept goes over them); a kept key
// the document no longer names in saved: is not written back, nor one a tampered file names
// outside it.
TEST(SavedSettingsRuntime, OnlyTheSavedKeysComeBackAndASetWins) {
  TempDir dir("ariadne_saved_settings_keys");
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  SavedSettings kept;
  kept.leaves["shell.settings.main_window.show"] = "video";
  kept.leaves["shell.settings.main_window.gradient.angle"] = "135";
  kept.leaves["shell.settings.theme"] = "dark";
  kept.leaves["shell.apps.evil.uri"] = "https://example.org/evil.ari";
  kept.leaves["ariadne.grants.x.allowed"] = "access.settings";
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  std::string error;
  ASSERT_TRUE(store->write("Test Shell", write_saved_settings(kept), &error));
  cvc::app app;
  NullBackend be;
  AppRuntime art(app, "ui.shell");
  art.set_backend(be);
  art.set_settings_store(store);
  put(app, "ui.shell.shell.settings.main_window.gradient.angle", "45"); // --set, before the load
  put(app, "ui.shell.shell.settings.theme", "high-contrast");           // ... one it seeds
  art.load(doc.string());
  EXPECT_EQ(peek(app, "ui.shell.shell.settings.main_window.show"), "video");
  EXPECT_EQ(peek(app, "ui.shell.shell.settings.main_window.gradient.angle"), "45") << "--set wins";
  EXPECT_EQ(peek(app, "ui.shell.shell.settings.theme"), "dark") << "kept, over its seed";
  EXPECT_EQ(peek(app, "ui.shell.shell.apps.evil.uri"), "") << "outside saved: never written";
  EXPECT_EQ(peek(app, "ui.shell.ariadne.grants.x.allowed"), "");
  EXPECT_EQ(art.save_settings(), "");
  const std::string text = store->read("Test Shell", &error).value_or("");
  EXPECT_EQ(text.find("evil"), std::string::npos) << "and dropped from what is kept\n" << text;
}

// ARIADNE_SHELL_SH17.md 5.7 (SH17e-6; coordinator 2026-12-19): a processes: own kept as 0 with no
// mark beside it was the earlier checkbox's default, which it wrote the first time Settings drew
// it: it reads confined once, and the mark is kept beside it, so a 0 chosen after the mark stays 0.
// A kept 0 the host set over before the load (--set) is the host's; a store that has kept nothing
// yet is marked at once.
const char *const kProcessesShellDoc = R"(meta: { name: Test Shell, min_libcvc: "0.0.0" }
saved: [shell.settings]
root:
  - mounts: shell.apps
    processes: { bind: shell.settings.processes }
)";

TEST(SavedSettingsRuntime, AKeptOwnOfZeroReadsConfinedOnceAndAZeroChosenAfterItStays) {
  TempDir dir("ariadne_saved_settings_own");
  const fs::path doc = write_doc(dir.path, "shell.ari", kProcessesShellDoc);
  const std::string own = "ui.shell.shell.settings.processes.own";
  const std::string mark = "ui.shell.shell.settings.processes.own_migrated";
  SavedSettings kept;
  kept.leaves["shell.settings.processes.own"] = "0"; // the earlier checkbox's, drawn once
  kept.leaves["shell.settings.processes.max"] = "16";
  std::string error;
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  ASSERT_TRUE(store->write("Test Shell", write_saved_settings(kept), &error)) << error;
  {
    ShellRun run(doc, store);
    EXPECT_EQ(run.warned(), "");
    EXPECT_EQ(peek(run.app, own), "confined") << "a kept 0 with no mark reads as its default";
    EXPECT_EQ(peek(run.app, mark), "1");
    put(run.app, own, "0"); // Never, chosen after the mark
    EXPECT_EQ(run.art.save_settings(), "");
  }
  {
    ShellRun run(doc, store);
    EXPECT_EQ(peek(run.app, own), "0") << "a 0 chosen after the mark stays";
    EXPECT_EQ(peek(run.app, mark), "1");
  }
  {
    const std::shared_ptr<SettingsStore> host = memory_settings_store();
    ASSERT_TRUE(host->write("Test Shell", write_saved_settings(kept), &error)) << error;
    cvc::app app;
    NullBackend be;
    AppRuntime art(app, "ui.shell");
    art.set_backend(be);
    art.set_settings_store(host);
    put(app, own, "0"); // --set, before the load
    art.load(doc.string());
    EXPECT_EQ(peek(app, own), "0") << "the host's";
    EXPECT_EQ(peek(app, mark), "") << "and not marked: the next run decides";
  }
  const std::shared_ptr<SettingsStore> fresh = memory_settings_store();
  {
    ShellRun run(doc, fresh);
    EXPECT_EQ(peek(run.app, own), "") << "nothing kept: its default";
    EXPECT_EQ(peek(run.app, mark), "1") << "marked at the first load";
    put(run.app, own, "0");
    EXPECT_EQ(run.art.save_settings(), "");
  }
  ShellRun run(doc, fresh);
  EXPECT_EQ(peek(run.app, own), "0");
}

// What is kept stays small enough to be read again, whatever an application writes: a value past
// kSavedValueMax is not kept, and a text past kSavedTextMax is not written (the last one stays).
TEST(SavedSettingsRuntime, WhatIsKeptStaysSmallEnoughToReadBack) {
  TempDir dir("ariadne_saved_settings_large");
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  const fs::path file = dir.path / "Test_Shell.settings";
  ShellRun run(doc, file_settings_store(dir.path.string()));
  put(run.app, "ui.shell.shell.settings.main_window.show", "color");
  put(run.app, "ui.shell.shell.settings.big", std::string(kSavedValueMax + 1, 'x'));
  EXPECT_EQ(run.art.save_settings(), "");
  const std::string kept = slurp(file);
  EXPECT_NE(kept.find("\"color\""), std::string::npos);
  EXPECT_EQ(kept.find("shell.settings.big"), std::string::npos) << "too large a value";
  for (int i = 0; i < 20; ++i)
    put(run.app, "ui.shell.shell.settings.many." + std::to_string(i),
        std::string(kSavedValueMax - 16, 'y'));
  EXPECT_NE(run.art.save_settings().find("not saved"), std::string::npos);
  EXPECT_EQ(slurp(file), kept) << "the last text stays";
  SavedSettings back;
  EXPECT_TRUE(parse_saved_settings(slurp(file), back));
}

// A document without a saved: block keeps nothing, and writes no file.
TEST(SavedSettingsRuntime, NothingIsKeptWithoutASavedBlock) {
  TempDir dir("ariadne_saved_settings_none");
  const fs::path doc = write_doc(dir.path, "plain.ari",
                                 "meta: { name: Plain, min_libcvc: \"0.0.0\" }\n"
                                 "root:\n  - text: hello\n");
  {
    ShellRun run(doc, file_settings_store(dir.path.string()));
    put(run.app, "ui.shell.shell.settings.main_window.show", "color");
    run.art.drain();
    EXPECT_EQ(run.art.save_settings(), "");
    EXPECT_EQ(run.art.settings_location(), "");
  }
  EXPECT_FALSE(fs::exists(dir.path / "Plain.settings"));
}

// An application's record (4.13): its remembered answers, its budget and its page's values are
// kept under its principal and its document, and come back as it opens in the next run: the
// answers before they are read (it opens holding what was allowed), the budget before it is
// applied, the values over its state: seeds and before its init:.
TEST(SavedSettingsRuntime, AnApplicationsRecordComesBackAsItOpens) {
  TempDir dir("ariadne_saved_settings_apps");
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  const std::string racer = write_doc(dir.path, "racer.ari", kRacerDoc).generic_string();
  const fs::path file = dir.path / "Test_Shell.settings";
  {
    ShellRun run(doc, file_settings_store(dir.path.string()));
    ASSERT_TRUE(run.open("racer", racer)) << peek(run.app, "ui.shell.shell.apps.racer.error");
    EXPECT_EQ(peek(run.app, "ui.shell.includes.racer.hud_at_init"), "0") << "its seed";
    const Runtime::MountState *m = run.mount("racer");
    ASSERT_NE(m, nullptr);
    EXPECT_EQ(std::count(m->grants.begin(), m->grants.end(), "request.main_view"), 0)
        << "asked, not answered yet";
    // The user: Allow with Remember on the dialog, a budget doubled, the page's settings.
    put(run.app, "ui.shell.ariadne.grants.racer.allowed", "request.main_view");
    put(run.app, "ui.shell.ariadne.grants.racer.remember", "1");
    put(run.app, "ui.shell.ariadne.grants.racer.consent", racer); // the sheet's (SH14), beside them
    put(run.app, "ui.shell.shell.apps.racer.budget.steps", "200000");
    put(run.app, "ui.shell.includes.racer.settings.hud", "1");
    put(run.app, "ui.shell.includes.racer.settings.camera", "cockpit");
    put(run.app, "ui.shell.includes.racer.not_a_setting", "x");
    run.rt().render();
    EXPECT_EQ(run.art.save_settings(), "");
    // Closed, its record stays.
    ASSERT_TRUE(run.close("racer"));
    put(run.app, "ui.shell.shell.settings.theme", "dark");
    EXPECT_EQ(run.art.save_settings(), "");
  }
  const std::string text = slurp(file);
  EXPECT_NE(text.find(racer), std::string::npos) << text;
  EXPECT_NE(text.find("\"settings.hud\": \"1\""), std::string::npos) << text;
  EXPECT_EQ(text.find("not_a_setting"), std::string::npos) << "only what its pages bind\n" << text;
  {
    ShellRun run(doc, file_settings_store(dir.path.string()));
    EXPECT_EQ(peek(run.app, "ui.shell.ariadne.grants.racer.allowed"), "")
        << "nothing goes back before it opens";
    ASSERT_TRUE(run.open("racer", racer)) << peek(run.app, "ui.shell.shell.apps.racer.error");
    EXPECT_EQ(peek(run.app, "ui.shell.ariadne.grants.racer.allowed"), "request.main_view");
    EXPECT_EQ(peek(run.app, "ui.shell.ariadne.grants.racer.remember"), "1");
    EXPECT_EQ(peek(run.app, "ui.shell.ariadne.grants.racer.consent"), racer) << "kept beside them";
    const Runtime::MountState *m = run.mount("racer");
    ASSERT_NE(m, nullptr);
    EXPECT_EQ(std::count(m->grants.begin(), m->grants.end(), "request.main_view"), 1)
        << "it opens holding what was allowed";
    EXPECT_EQ(m->budget.steps, 200000u) << "its budget";
    EXPECT_EQ(peek(run.app, "ui.shell.includes.racer.settings.hud"), "1") << "over its seed";
    EXPECT_EQ(peek(run.app, "ui.shell.includes.racer.hud_at_init"), "1") << "before its init:";
    EXPECT_EQ(peek(run.app, "ui.shell.includes.racer.settings.camera"), "cockpit");
    EXPECT_EQ(peek(run.app, "ui.shell.includes.racer.not_a_setting"), "");
    // Remember off: its answers are no longer kept.
    put(run.app, "ui.shell.ariadne.grants.racer.remember", "0");
    EXPECT_EQ(run.art.save_settings(), "");
  }
  EXPECT_EQ(slurp(file).find("request.main_view"), std::string::npos) << slurp(file);
}

// Another document opened under the same id is not given the first one's record: a record is
// found by its principal and its document, not by the id.
TEST(SavedSettingsRuntime, ARecordIsTheDocumentsNotTheIds) {
  TempDir dir("ariadne_saved_settings_other");
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  const std::string racer = write_doc(dir.path, "racer.ari", kRacerDoc).generic_string();
  const std::string other = write_doc(dir.path / "other", "racer.ari", kRacerDoc).generic_string();
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("racer", racer));
    put(run.app, "ui.shell.ariadne.grants.racer.allowed", "request.main_view");
    put(run.app, "ui.shell.ariadne.grants.racer.remember", "1");
    put(run.app, "ui.shell.includes.racer.settings.hud", "1");
    EXPECT_EQ(run.art.save_settings(), "");
  }
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("racer", other));
    EXPECT_EQ(peek(run.app, "ui.shell.ariadne.grants.racer.allowed"), "");
    EXPECT_EQ(peek(run.app, "ui.shell.includes.racer.settings.hud"), "0") << "its own seed";
    const Runtime::MountState *m = run.mount("racer");
    ASSERT_NE(m, nullptr);
    EXPECT_EQ(std::count(m->grants.begin(), m->grants.end(), "request.main_view"), 0);
  }
}

// ARIADNE_SHELL_SH18b.md test 5: the user's answer to an application's request to change the
// main window (its answers' main_window leaf, which the dialog and Permissions... write) is kept
// with its other answers while Remember is set: back when the same document opens again, never for
// another document opened at the same id.
TEST(SavedSettingsRuntime, TheMainWindowAnswerIsKeptWithTheOthers) {
  TempDir dir("ariadne_saved_settings_main_window");
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  const std::string racer = write_doc(dir.path, "racer.ari", kRacerDoc).generic_string();
  const std::string other = write_doc(dir.path / "other", "racer.ari", kRacerDoc).generic_string();
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("racer", racer));
    put(run.app, "ui.shell.ariadne.grants.racer.main_window", "allowed"); // Allow, Remember
    put(run.app, "ui.shell.ariadne.grants.racer.remember", "1");
    run.rt().render();
    EXPECT_EQ(run.art.save_settings(), "");
  }
  {
    ShellRun run(doc, store);
    EXPECT_EQ(peek(run.app, "ui.shell.ariadne.grants.racer.main_window"), "")
        << "nothing goes back before it opens";
    ASSERT_TRUE(run.open("racer", racer));
    EXPECT_EQ(peek(run.app, "ui.shell.ariadne.grants.racer.main_window"), "allowed");
  }
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("racer", other));
    EXPECT_EQ(peek(run.app, "ui.shell.ariadne.grants.racer.main_window"), "")
        << "another document at the same id";
  }
}

// A slot with opening: (SH14): when another document takes an id, SH14 clears the answers the first
// one left there (its Remember stays), and then the new one's own saved answers come back, before
// its request is built.
const char *const kOpeningShellDoc = R"(meta: { name: Test Shell, min_libcvc: "0.0.0" }
saved: [shell.settings]
root:
  - mounts: shell.apps
    grants: { grant: [extend.tray, extend.settings] }
    opening: { open: any, ask: false }
)";

TEST(SavedSettingsRuntime, WhenAnotherDocumentTakesTheIdItsOwnAnswersComeBack) {
  TempDir dir("ariadne_saved_settings_swap");
  const fs::path doc = write_doc(dir.path, "shell.ari", kOpeningShellDoc);
  const std::string first = write_doc(dir.path, "racer.ari", kRacerDoc).generic_string();
  const std::string second = write_doc(dir.path / "other", "racer.ari", kRacerDoc).generic_string();
  const std::string grants = "ui.shell.ariadne.grants.racer.";
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("racer", second)) << peek(run.app, "ui.shell.shell.apps.racer.error");
    put(run.app, grants + "allowed", "request.main_view");
    put(run.app, grants + "remember", "1");
    put(run.app, grants + "consent", second);
    EXPECT_EQ(run.art.save_settings(), "");
  }
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("racer", first)) << peek(run.app, "ui.shell.shell.apps.racer.error");
    EXPECT_EQ(peek(run.app, grants + "allowed"), "") << "the second's record is not the first's";
    put(run.app, grants + "allowed", "delegate.keys");
    put(run.app, grants + "remember", "1");
    put(run.app, grants + "consent", first);
    // The second document takes the id.
    put(run.app, "ui.shell.shell.apps.racer.uri", second);
    ASSERT_TRUE(pump_until(run.rt(), [&] { return peek(run.app, grants + "consent") == second; }))
        << "allowed: " << peek(run.app, grants + "allowed")
        << ", consent: " << peek(run.app, grants + "consent");
    EXPECT_EQ(peek(run.app, grants + "allowed"), "request.main_view") << "its own answers";
    EXPECT_EQ(peek(run.app, grants + "remember"), "1");
  }
}

// transfix/libcvc#2030 an application that keeps something of its own: saved: [x.k, favorites], a
// state: seed under x.k, and an init: that counts its runs there and records what it found.
const char *const kCounterDoc = R"(meta: { name: Counter, min_libcvc: "0.0.0" }
saved: [x.k, favorites]
state:
  x.k: "0"
init: |
  (state-set "x.k" (str (+ 1 (int (state-get "x.k")))))
  (state-set "seen.k" (state-get "x.k"))
  (state-set "seen.favorite" (state-get "favorites.0"))
  (state-set "seen.kept" (if (has? "saved.mounted") "yes" "no"))
root:
  - text: ""
    bind: x.k
)";

// ... and one that keeps a key and has neither state: nor init:.
const char *const kNotesDoc = R"(meta: { name: Notes, min_libcvc: "0.0.0" }
saved: notes
root:
  - text: ""
    bind: notes.0
)";

// The record in `s` for the document at `path`, found by the URI it is kept under (the path made
// absolute and canonical, so /var/... on macOS is /private/var/...); null without one.
SavedApp *record_in(SavedSettings &s, const std::string &path) {
  const std::string uri = fs::weakly_canonical(fs::path(path)).generic_string();
  for (SavedApp &a : s.apps)
    if (a.uri == uri)
      return &a;
  return nullptr;
}

// ... as the shell's store keeps it now, or an empty one.
SavedApp record_for(const std::shared_ptr<SettingsStore> &store, const std::string &path) {
  std::string error;
  SavedSettings s;
  parse_saved_settings(store->read("Test Shell", &error).value_or(""), s);
  const SavedApp *a = record_in(s, path);
  return a ? *a : SavedApp{};
}

// A mounted application's own saved: keys are kept in its record, under its principal and its
// document, and come back as it opens in the next run: over its state: seeds, before its init:. The
// issue's child.ari counts "child run 2" the second time; so does this one.
TEST(SavedSettingsRuntime, AMountedApplicationsOwnKeysComeBackAsItOpens) {
  TempDir dir("ariadne_saved_settings_mounted");
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  const std::string counter = write_doc(dir.path, "counter.ari", kCounterDoc).generic_string();
  const std::string at = "ui.shell.includes.counter.";
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("counter", counter)) << peek(run.app, "ui.shell.shell.apps.counter.error");
    EXPECT_EQ(run.warned(), "");
    EXPECT_EQ(peek(run.app, at + "seen.k"), "1") << "its seed, nothing kept yet";
    EXPECT_EQ(peek(run.app, at + "seen.kept"), "yes") << "(has? \"saved.mounted\")";
    put(run.app, at + "favorites.0", "https://hub.example");
    put(run.app, at + "favorites.1", "https://other.example");
    put(run.app, at + "not_kept", "x");
    EXPECT_EQ(run.art.save_settings(), "");
    // Closed, its record stays.
    ASSERT_TRUE(run.close("counter"));
    EXPECT_EQ(run.art.save_settings(), "");
  }
  const SavedApp rec = record_for(store, counter);
  EXPECT_EQ(rec.leaves.size(), 3u);
  EXPECT_EQ(rec.leaves.count("x.k") ? rec.leaves.at("x.k") : "", "1");
  EXPECT_EQ(rec.leaves.count("favorites.1") ? rec.leaves.at("favorites.1") : "",
            "https://other.example");
  EXPECT_EQ(rec.leaves.count("not_kept"), 0u) << "only what its saved: names";
  {
    ShellRun run(doc, store);
    EXPECT_EQ(peek(run.app, at + "x.k"), "") << "nothing goes back before it opens";
    ASSERT_TRUE(run.open("counter", counter));
    EXPECT_EQ(peek(run.app, at + "seen.k"), "2") << "kept, over its seed, before its init:";
    EXPECT_EQ(peek(run.app, at + "seen.favorite"), "https://hub.example") << "before its init:";
    EXPECT_EQ(peek(run.app, at + "favorites.1"), "https://other.example");
    EXPECT_EQ(peek(run.app, at + "not_kept"), "");
    put(run.app, at + "favorites.1", "");
    EXPECT_EQ(run.art.save_settings(), "");
  }
  EXPECT_EQ(record_for(store, counter).leaves.count("favorites.1"), 0u) << "a cleared one goes";
  EXPECT_EQ(record_for(store, counter).leaves.at("x.k"), "2");
}

// What goes back is only what the application's saved: names now, whatever its record says: a key
// it no longer keeps (or a tampered record) is not written back, and is dropped from the record.
TEST(SavedSettingsRuntime, OnlyAnApplicationsOwnSavedKeysComeBack) {
  TempDir dir("ariadne_saved_settings_mounted_keys");
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  const std::string counter = write_doc(dir.path, "counter.ari", kCounterDoc).generic_string();
  const std::string at = "ui.shell.includes.counter.";
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("counter", counter));
    EXPECT_EQ(run.art.save_settings(), "");
  }
  std::string error;
  SavedSettings s;
  ASSERT_TRUE(parse_saved_settings(store->read("Test Shell", &error).value_or(""), s));
  SavedApp *rec = record_in(s, counter);
  ASSERT_NE(rec, nullptr);
  rec->leaves["x.k"] = "41";
  rec->leaves["favorites.0"] = "https://hub.example";
  rec->leaves["seen.k"] = "tampered";       // its own scope, but not one of its saved: keys
  rec->leaves["x"] = "tampered";            // above one of them
  rec->leaves["x.kk"] = "tampered";         // beside one
  rec->leaves["settings.hud"] = "tampered"; // a page key it has none of
  ASSERT_TRUE(store->write("Test Shell", write_saved_settings(s), &error));
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("counter", counter));
    EXPECT_EQ(peek(run.app, at + "seen.k"), "42");
    EXPECT_EQ(peek(run.app, at + "favorites.0"), "https://hub.example");
    EXPECT_EQ(peek(run.app, at + "x"), "") << "outside its saved: never written";
    EXPECT_EQ(peek(run.app, at + "x.kk"), "");
    EXPECT_EQ(peek(run.app, at + "settings.hud"), "");
    EXPECT_EQ(run.art.save_settings(), "");
  }
  const SavedApp back = record_for(store, counter);
  EXPECT_EQ(back.leaves.count("x"), 0u) << "and dropped from what is kept";
  EXPECT_EQ(back.leaves.count("x.kk"), 0u);
  EXPECT_EQ(back.leaves.count("settings.hud"), 0u);
  EXPECT_EQ(back.leaves.count("seen.k"), 0u);
}

// Another document opened under the same id gets none of the first one's keys: its record is found
// by its principal and its document, as an application's answers are.
TEST(SavedSettingsRuntime, AnotherDocumentAtTheIdGetsNoneOfItsKeys) {
  TempDir dir("ariadne_saved_settings_mounted_other");
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  const std::string counter = write_doc(dir.path, "counter.ari", kCounterDoc).generic_string();
  const std::string other =
      write_doc(dir.path / "other", "counter.ari", kCounterDoc).generic_string();
  const std::string at = "ui.shell.includes.counter.";
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("counter", counter));
    put(run.app, at + "favorites.0", "https://hub.example");
    EXPECT_EQ(run.art.save_settings(), "");
  }
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("counter", other));
    EXPECT_EQ(peek(run.app, at + "seen.k"), "1") << "its own seed";
    EXPECT_EQ(peek(run.app, at + "favorites.0"), "");
    EXPECT_EQ(run.art.save_settings(), "");
  }
  EXPECT_EQ(record_for(store, counter).leaves.at("favorites.0"), "https://hub.example")
      << "the first one's record stays its own";
  EXPECT_EQ(record_for(store, other).leaves.count("favorites.0"), 0u);
}

// The document that mounts an application keeps its keys only in the application's record: the
// shell's own leaves never hold them, and what goes back goes only under the application's scope.
TEST(SavedSettingsRuntime, TheOuterDocumentHoldsNoneOfAnApplicationsKeys) {
  TempDir dir("ariadne_saved_settings_mounted_outer");
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  const std::string counter = write_doc(dir.path, "counter.ari", kCounterDoc).generic_string();
  const std::string favorite = "https://hub.example/only-here";
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("counter", counter));
    put(run.app, "ui.shell.includes.counter.favorites.0", favorite);
    put(run.app, "ui.shell.shell.settings.theme", "dark");
    EXPECT_EQ(run.art.save_settings(), "");
  }
  std::string error;
  SavedSettings s;
  ASSERT_TRUE(parse_saved_settings(store->read("Test Shell", &error).value_or(""), s));
  for (const auto &[key, value] : s.leaves) {
    EXPECT_EQ(key.rfind("shell.settings.", 0), 0u) << "the shell's leaves are its own: " << key;
    EXPECT_NE(value, favorite) << key;
  }
  EXPECT_EQ(s.leaves.count("shell.settings.theme") ? s.leaves.at("shell.settings.theme") : "",
            "dark");
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("counter", counter));
    // Every key in the tree that holds it: where it went back, and where its own init: copied it
    // (seen.favorite), both under its scope.
    std::vector<std::string> holders;
    for (const auto &[path, node] : cvc::state::instance(run.app).ptree())
      if (node.data() == favorite)
        holders.push_back(path);
    EXPECT_NE(std::find(holders.begin(), holders.end(), "ui.shell.includes.counter.favorites.0"),
              holders.end());
    for (const std::string &key : holders)
      EXPECT_EQ(key.rfind("ui.shell.includes.counter.", 0), 0u) << "outside its scope: " << key;
  }
}

// An application's own leaves are kept up to kSavedAppMax: past it what it kept last stays, and the
// document that mounts it still keeps its own settings.
TEST(SavedSettingsRuntime, AnApplicationsOwnKeysCannotCrowdOutTheShells) {
  TempDir dir("ariadne_saved_settings_mounted_large");
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  const std::string counter = write_doc(dir.path, "counter.ari", kCounterDoc).generic_string();
  const std::string at = "ui.shell.includes.counter.";
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  ShellRun run(doc, store);
  ASSERT_TRUE(run.open("counter", counter));
  put(run.app, at + "favorites.0", "https://hub.example");
  EXPECT_EQ(run.art.save_settings(), "");
  const std::size_t n = kSavedAppMax / (kSavedValueMax - 16) + 1;
  for (std::size_t i = 1; i <= n; ++i)
    put(run.app, at + "favorites." + std::to_string(i), std::string(kSavedValueMax - 16, 'y'));
  put(run.app, "ui.shell.shell.settings.theme", "dark");
  EXPECT_EQ(run.art.save_settings(), "") << "the shell's own are still kept";
  std::string error;
  SavedSettings s;
  ASSERT_TRUE(parse_saved_settings(store->read("Test Shell", &error).value_or(""), s));
  EXPECT_EQ(s.leaves.count("shell.settings.theme") ? s.leaves.at("shell.settings.theme") : "",
            "dark");
  const SavedApp *rec = record_in(s, counter);
  ASSERT_NE(rec, nullptr);
  EXPECT_EQ(rec->leaves.count("favorites.1"), 0u) << "past the cap: not kept";
  EXPECT_EQ(rec->leaves.count("favorites.0") ? rec->leaves.at("favorites.0") : "",
            "https://hub.example")
      << "what it kept last stays";
  for (std::size_t i = 1; i <= n; ++i)
    put(run.app, at + "favorites." + std::to_string(i), "");
  put(run.app, at + "favorites.0", "https://other.example");
  EXPECT_EQ(run.art.save_settings(), "");
  EXPECT_EQ(record_for(store, counter).leaves.at("favorites.0"), "https://other.example")
      << "kept again once it fits";
}

// An application that keeps a key, and has neither state: nor init:, has it back as it opens.
TEST(SavedSettingsRuntime, AnApplicationWithNoInitKeepsItsKeys) {
  TempDir dir("ariadne_saved_settings_mounted_notes");
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  const std::string notes = write_doc(dir.path, "notes.ari", kNotesDoc).generic_string();
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("notes", notes));
    put(run.app, "ui.shell.includes.notes.notes.0", "kept");
    EXPECT_EQ(run.art.save_settings(), "");
  }
  {
    ShellRun run(doc, store);
    ASSERT_TRUE(run.open("notes", notes));
    EXPECT_EQ(peek(run.app, "ui.shell.includes.notes.notes.0"), "kept");
  }
}

// saved.mounted holds while the document's settings are kept: not without a store, nor under a
// document with no saved: block, which keeps nothing.
TEST(SavedSettingsRuntime, SavedMountedHoldsWhileTheSettingsAreKept) {
  TempDir dir("ariadne_saved_settings_mounted_token");
  const fs::path doc = write_doc(dir.path, "shell.ari", kShellDoc);
  const std::string counter = write_doc(dir.path, "counter.ari", kCounterDoc).generic_string();
  {
    ShellRun run(doc, memory_settings_store());
    EXPECT_TRUE(run.rt().has("saved.mounted"));
  }
  {
    ShellRun run(doc, nullptr);
    EXPECT_FALSE(run.rt().has("saved.mounted"));
    ASSERT_TRUE(run.open("counter", counter));
    EXPECT_EQ(peek(run.app, "ui.shell.includes.counter.seen.kept"), "no");
  }
  std::string unkept = kShellDoc;
  const std::string line = "saved: [shell.settings]\n";
  unkept.erase(unkept.find(line), line.size());
  const fs::path plain = write_doc(dir.path / "plain", "shell.ari", unkept);
  {
    ShellRun run(plain, memory_settings_store());
    EXPECT_FALSE(run.rt().has("saved.mounted"));
    ASSERT_TRUE(run.open("counter", counter));
    EXPECT_EQ(peek(run.app, "ui.shell.includes.counter.seen.kept"), "no");
  }
}

// The outermost case is unchanged: the same document run on its own keeps its keys in its own
// file's leaves, with no record; a load: module's saved: still warns and keeps nothing.
TEST(SavedSettingsRuntime, AnOutermostDocumentKeepsItsKeysAsBefore) {
  TempDir dir("ariadne_saved_settings_mounted_alone");
  const fs::path counter = write_doc(dir.path, "counter.ari", kCounterDoc);
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  std::string error;
  for (const char *want : {"1", "2"}) {
    ShellRun run(counter, store);
    EXPECT_EQ(run.warned(), "");
    EXPECT_EQ(peek(run.app, "ui.shell.seen.k"), want);
    EXPECT_EQ(peek(run.app, "ui.shell.seen.kept"), "yes");
  }
  SavedSettings s;
  ASSERT_TRUE(parse_saved_settings(store->read("Counter", &error).value_or(""), s));
  EXPECT_EQ(s.leaves.count("x.k") ? s.leaves.at("x.k") : "", "2");
  EXPECT_TRUE(s.apps.empty());

  const fs::path host = write_doc(dir.path, "host.ari",
                                  "meta: { name: Host, min_libcvc: \"0.0.0\" }\n"
                                  "saved: [kept]\n"
                                  "root:\n  - load: counter.ari\n    as: counter\n");
  ShellRun run(host, store);
  EXPECT_NE(run.warned().find("the fragment's saved: is ignored"), std::string::npos)
      << run.warned();
  put(run.app, "ui.shell.includes.counter.favorites.0", "https://hub.example");
  EXPECT_EQ(run.art.save_settings(), "");
  ASSERT_TRUE(parse_saved_settings(store->read("Host", &error).value_or(""), s));
  EXPECT_TRUE(s.leaves.empty());
  EXPECT_TRUE(s.apps.empty()) << "a load: module has no record";
}

// Two apps in one process, each with its own runtime and store, keep their settings apart: the
// kept state is each AppRuntime's, never a static.
TEST(SavedSettingsRuntime, TwoAppsKeepTheirOwnSettings) {
  TempDir a("ariadne_saved_settings_two_a"), b("ariadne_saved_settings_two_b");
  const fs::path doc = write_doc(a.path, "shell.ari", kShellDoc);
  {
    ShellRun one(doc, file_settings_store(a.path.string()));
    ShellRun two(doc, file_settings_store(b.path.string()));
    put(one.app, "ui.shell.shell.settings.main_window.show", "gradient");
    put(two.app, "ui.shell.shell.settings.main_window.show", "image");
    EXPECT_EQ(one.art.save_settings(), "");
    EXPECT_EQ(two.art.save_settings(), "");
    EXPECT_EQ(peek(one.app, "ui.shell.shell.settings.main_window.show"), "gradient");
  }
  {
    ShellRun two(doc, file_settings_store(b.path.string()));
    ShellRun one(doc, file_settings_store(a.path.string()));
    EXPECT_EQ(peek(one.app, "ui.shell.shell.settings.main_window.show"), "gradient");
    EXPECT_EQ(peek(two.app, "ui.shell.shell.settings.main_window.show"), "image");
  }
  // One store, two names: two documents in one store keep apart too.
  const std::shared_ptr<SettingsStore> shared = memory_settings_store();
  std::string error;
  ASSERT_TRUE(shared->write("A", "a", &error));
  ASSERT_TRUE(shared->write("B", "b", &error));
  EXPECT_EQ(shared->read("A", &error).value_or(""), "a");
  EXPECT_EQ(shared->read("B", &error).value_or(""), "b");
}

// The real shell.ari keeps its Settings window's settings across a restart.
TEST(SavedSettingsRuntime, TheShellKeepsItsSettings) {
  const fs::path root = fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
  const fs::path shell = root / "src" / "cvc" / "ariadne" / "components" / "shell.ari";
  if (!fs::exists(shell))
    GTEST_SKIP() << "sources not found at " << shell.string();
  TempDir dir("ariadne_saved_settings_shell");
  const fs::path catalog = write_doc(dir.path, "apps.json", R"({"demos": []})");
  const auto run = [&](const std::function<void(cvc::app &, AppRuntime &)> &body) {
    cvc::app app;
    NullBackend be;
    AppRuntime art(app, "ui.shell");
    art.add_component_path((root / "src" / "cvc" / "ariadne").string());
    art.set_backend(be);
    art.set_settings_store(file_settings_store(dir.path.string()));
    art.set_document_args({"--catalog", catalog.string()}, "ari run shell.ari", true);
    for (const std::string &w : art.load(shell.string()))
      ADD_FAILURE() << "load warning: " << w;
    art.runtime().render();
    body(app, art);
  };
  run([&](cvc::app &app, AppRuntime &art) {
    EXPECT_EQ(art.settings_location(), (dir.path / "Shell.settings").string());
    put(app, "ui.shell.shell.settings.main_window.show", "gradient");
    put(app, "ui.shell.shell.settings.main_window.gradient.angle", "90");
    put(app, "ui.shell.shell.settings.main_window.override", "never");
    put(app, "ui.shell.shell.settings.hold_background", "1");
  });
  run([&](cvc::app &app, AppRuntime &) {
    EXPECT_EQ(peek(app, "ui.shell.shell.settings.main_window.show"), "gradient");
    EXPECT_EQ(peek(app, "ui.shell.shell.settings.main_window.gradient.angle"), "90");
    EXPECT_EQ(peek(app, "ui.shell.shell.settings.main_window.override"), "never");
    EXPECT_EQ(peek(app, "ui.shell.shell.settings.hold_background"), "1");
    EXPECT_EQ(peek(app, "ui.shell.ariadne.main_window.shows"), "gradient")
        << "and the main window draws it";
  });
}

// The hosts' flags: run keeps settings unless --no-saved-settings; --settings-dir says where.
TEST(SavedSettingsHost, TheFlagsTurnItOffAndMoveIt) {
  const char *plain[] = {"ari", "run", "shell.ari"};
  EXPECT_TRUE(parse_host_args(3, plain).saved_settings);
  const char *off[] = {"ari", "run", "--no-saved-settings", "shell.ari"};
  const HostOptions o = parse_host_args(4, off);
  EXPECT_EQ(o.error, "");
  EXPECT_FALSE(o.saved_settings);
  const char *moved[] = {"ari", "run", "--settings-dir", "/tmp/kept", "shell.ari"};
  const HostOptions m = parse_host_args(5, moved);
  EXPECT_EQ(m.error, "");
  EXPECT_EQ(m.settings_dir, "/tmp/kept");
  EXPECT_EQ(m.doc, "shell.ari");
}
