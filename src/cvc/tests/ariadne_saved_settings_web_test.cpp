// The shell's settings in the browser (docs/roadmap/ARIADNE_SHELL.md 4.13, SH16): kept in the
// page's localStorage, and read back by the next load of the page; a mounted application's own
// saved: keys with them (transfix/libcvc#2030).
//
// Emscripten only, under node (ci.yml's wasm-guests job). A reload is two node processes on one
// --localstorage-file (node's Web Storage, --experimental-webstorage): the first runs
// SavedSettingsWeb.FirstLoad*, the second SavedSettingsWeb.AReload*, which finds what the first
// kept. That is localStorage's API and its persistence across processes, with the wasm file
// system fresh each time; it is not a browser, so a browser's own quota and its clearing of a
// site's data are not tested here.
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/saved_settings.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <emscripten.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace cvc::ariadne;
namespace fs = std::filesystem;

namespace {

EM_JS(int, test_has_local_storage, (), {
  try {
    return (typeof localStorage == "object" && localStorage) ? 1 : 0;
  } catch (e) {
    return 0;
  }
});

struct NullBackend : Backend {
  Capabilities capabilities() const override {
    Capabilities c;
    c.windows = true;
    c.menubar = true;
    c.color = true;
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

const char *const kShellDoc = R"(meta: { name: Web Shell, min_libcvc: "0.0.0" }
saved: [shell.settings]
init: |
  (state-set "seen.show" (state-get "shell.settings.main_window.show"))
root:
  - text: the shell
)";

// The page's document, written afresh into this process's wasm file system (it starts empty).
fs::path page_doc() {
  const fs::path dir = fs::temp_directory_path() / "saved_settings_web";
  fs::create_directories(dir);
  const fs::path p = dir / "shell.ari";
  std::ofstream(p, std::ios::binary | std::ios::trunc) << kShellDoc;
  return p;
}

std::string peek(cvc::app &app, const std::string &path) {
  cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? n->value() : std::string();
}

void put(cvc::app &app, const std::string &path, const std::string &value) {
  cvc::state::instance(app)(path).value(value);
}

// transfix/libcvc#2030 the page's document as a shell that mounts an application, and the
// application, which keeps favorites of its own and records in its init: what it found there.
const char *const kAppsShellDoc = R"(meta: { name: Web Apps Shell, min_libcvc: "0.0.0" }
saved: [shell.settings]
root:
  - mounts: shell.apps
)";
const char *const kFavoritesDoc = R"(meta: { name: Favorites, min_libcvc: "0.0.0" }
saved: [favorites]
init: |
  (state-set "seen.favorite" (state-get "favorites.0"))
root:
  - text: ""
    bind: favorites.0
)";

// Both written afresh into this process's wasm file system; the shell's path.
fs::path apps_page_doc() {
  const fs::path dir = fs::temp_directory_path() / "saved_settings_web_apps";
  fs::create_directories(dir);
  std::ofstream(dir / "favorites.ari", std::ios::binary | std::ios::trunc) << kFavoritesDoc;
  const fs::path p = dir / "shell.ari";
  std::ofstream(p, std::ios::binary | std::ios::trunc) << kAppsShellDoc;
  return p;
}

// Open the application at shell.apps.fav, a frame at a time, until it is open.
bool open_favorites(AppRuntime &art, cvc::app &app, const fs::path &shell) {
  put(app, "ui.shell.shell.apps.fav.uri", (shell.parent_path() / "favorites.ari").string());
  for (int i = 0; i < 2000; ++i) {
    art.runtime().render();
    art.drain();
    if (peek(app, "ui.shell.shell.apps.fav.status") == "open")
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return false;
}

} // namespace

TEST(SavedSettingsWeb, TheStoreIsThePagesLocalStorage) {
  ASSERT_EQ(test_has_local_storage(), 1)
      << "no localStorage: run under node with --experimental-webstorage "
         "--localstorage-file=FILE (node 22.4 or later)";
  const std::shared_ptr<SettingsStore> store = default_settings_store();
  ASSERT_TRUE(store);
  EXPECT_EQ(store->where("Web Shell"), "localStorage['cvc.settings.Web_Shell']");
  EXPECT_EQ(file_settings_store(), nullptr) << "a browser has no config directory";
  std::string error;
  ASSERT_TRUE(store->write("probe", "kept \xC3\xA9", &error)) << error;
  EXPECT_EQ(store->read("probe", &error).value_or("<none>"), "kept \xC3\xA9");
  EXPECT_FALSE(store->read("never-written", &error).has_value());
}

// The first load of the page: the user changes the shell's settings, and they are kept.
TEST(SavedSettingsWeb, FirstLoadKeepsTheSettings) {
  ASSERT_EQ(test_has_local_storage(), 1);
  cvc::app app;
  NullBackend be;
  {
    AppRuntime art(app, "ui.shell");
    art.set_backend(be);
    art.set_settings_store(default_settings_store());
    for (const std::string &w : art.load(page_doc().string()))
      ADD_FAILURE() << "load warning: " << w;
    EXPECT_EQ(art.settings_location(), "localStorage['cvc.settings.Web_Shell']");
    put(app, "ui.shell.shell.settings.main_window.show", "gradient");
    put(app, "ui.shell.shell.settings.main_window.gradient.angle", "45");
    EXPECT_EQ(art.save_settings(), "");
  }
  std::string error;
  const std::string text = default_settings_store()->read("Web Shell", &error).value_or("");
  EXPECT_NE(text.find("\"shell.settings.main_window.show\": \"gradient\""), std::string::npos)
      << text;
}

// The page loaded again (another node process on the same localStorage): the settings are back
// before the document's init: runs.
TEST(SavedSettingsWeb, AReloadReadsThemBack) {
  ASSERT_EQ(test_has_local_storage(), 1);
  cvc::app app;
  NullBackend be;
  AppRuntime art(app, "ui.shell");
  art.set_backend(be);
  art.set_settings_store(default_settings_store());
  for (const std::string &w : art.load(page_doc().string()))
    ADD_FAILURE() << "load warning: " << w;
  EXPECT_EQ(peek(app, "ui.shell.shell.settings.main_window.show"), "gradient")
      << "run SavedSettingsWeb.FirstLoad* first, on the same --localstorage-file";
  EXPECT_EQ(peek(app, "ui.shell.shell.settings.main_window.gradient.angle"), "45");
  EXPECT_EQ(peek(app, "ui.shell.seen.show"), "gradient") << "back before its init: ran";
}

// The first load: a mounted application keeps a favorite of its own, in the record the shell's
// localStorage entry keeps for it.
TEST(SavedSettingsWeb, FirstLoadKeepsAMountedApplicationsKeys) {
  ASSERT_EQ(test_has_local_storage(), 1);
  cvc::app app;
  NullBackend be;
  {
    AppRuntime art(app, "ui.shell");
    art.set_backend(be);
    art.set_settings_store(default_settings_store());
    const fs::path shell = apps_page_doc();
    for (const std::string &w : art.load(shell.string()))
      ADD_FAILURE() << "load warning: " << w;
    EXPECT_TRUE(art.runtime().has("saved.mounted"));
    ASSERT_TRUE(open_favorites(art, app, shell))
        << peek(app, "ui.shell.shell.apps.fav.status") << " "
        << peek(app, "ui.shell.shell.apps.fav.error");
    EXPECT_EQ(peek(app, "ui.shell.includes.fav.seen.favorite"), "") << "nothing kept yet";
    put(app, "ui.shell.includes.fav.favorites.0", "https://hub.example");
    EXPECT_EQ(art.save_settings(), "");
  }
  std::string error;
  const std::string text = default_settings_store()->read("Web Apps Shell", &error).value_or("");
  SavedSettings s;
  ASSERT_TRUE(parse_saved_settings(text, s)) << text;
  ASSERT_EQ(s.apps.size(), 1u) << text;
  EXPECT_EQ(s.apps[0].leaves["favorites.0"], "https://hub.example") << text;
  EXPECT_EQ(s.leaves.count("favorites.0"), 0u) << "the shell's own leaves do not hold it";
}

// The page loaded again: the application has its favorite back as it opens, before its init:.
TEST(SavedSettingsWeb, AReloadGivesAMountedApplicationItsKeys) {
  ASSERT_EQ(test_has_local_storage(), 1);
  cvc::app app;
  NullBackend be;
  AppRuntime art(app, "ui.shell");
  art.set_backend(be);
  art.set_settings_store(default_settings_store());
  const fs::path shell = apps_page_doc();
  for (const std::string &w : art.load(shell.string()))
    ADD_FAILURE() << "load warning: " << w;
  ASSERT_TRUE(open_favorites(art, app, shell));
  EXPECT_EQ(peek(app, "ui.shell.includes.fav.seen.favorite"), "https://hub.example")
      << "run SavedSettingsWeb.FirstLoad* first, on the same --localstorage-file";
}
