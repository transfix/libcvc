// The look in the core (docs/roadmap/ARIADNE_THEMES.md section 4, TH2): a document's appearance:
// block, its bound leaves over its literal fields, the theme catalogue and its fallback, the look
// handed to the backend once a change, the mirror, --appearance, a theme document opened on its own
// (the appearance gallery), and two apps with different looks.
#include "temp_path.h"

#include <algorithm>
#include <atomic>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/appearance.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/saved_settings.h>
#include <cvc/ariadne/ui_theme.h>
#include <cvc/ariadne/uri.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

using namespace cvc::ariadne;
using cvc_test::TempPath;
namespace fs = std::filesystem;

namespace {

const fs::path kSource = CVC_APPEARANCE_TEST_SOURCE_DIR;

#define SKIP_WITHOUT_YAML()                                                                        \
  if (!have_yaml())                                                                                \
  GTEST_SKIP() << "libcvc built without yaml-cpp"

// A backend that draws nothing and records the looks it is handed, and the windows it is asked
// to draw.
struct LookBackend : Backend {
  int applied = 0; // apply_ui_look calls
  UiLook last;     // the last look handed over
  UiLookSupport support;
  std::vector<std::string> windows; // this frame's

  void apply_ui_look(const UiLook &look) override {
    ++applied;
    last = look;
  }
  UiLookSupport ui_look_support() const override { return support; }
  Capabilities capabilities() const override {
    Capabilities c;
    c.windows = true;
    c.menubar = true;
    c.color = true;
    return c;
  }
  void begin_frame() override { windows.clear(); }
  bool begin_main_menu_bar() override { return false; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return false; }
  void end_menu() override {}
  bool begin_window(const char *title, const char *, const Size &, float, bool *) override {
    windows.emplace_back(title);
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
  const fs::path p = dir / name;
  fs::create_directories(p.parent_path());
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

bool any_holds(const std::vector<std::string> &v, const std::string &part) {
  return std::any_of(v.begin(), v.end(),
                     [&](const std::string &s) { return s.find(part) != std::string::npos; });
}

std::string joined(const std::vector<std::string> &v) {
  std::string s;
  for (const std::string &x : v)
    s += "\n  " + x;
  return s;
}

// A theme document: `accent` in its dark variant, and a light one when `light` is given.
std::string theme_doc(const std::string &name, const std::string &accent,
                      const std::string &light = std::string(),
                      const std::string &default_variant = "dark") {
  std::string t = "meta: { name: " + name + ", min_libcvc: \"0.0.0\" }\ntheme:\n" +
                  "  default_variant: " + default_variant + "\n  variants:\n    dark:\n" +
                  "      colors: { background: \"#101418\", surface: \"#181e24\", text: " +
                  "\"#e6ebf0\", accent: \"" + accent + "\" }\n";
  if (!light.empty())
    t += "    light:\n      colors: { background: \"#e8ecf0\", surface: \"#fafbfc\", text: "
         "\"#101418\", accent: \"" +
         light + "\" }\n";
  return t;
}

// One document run on a LookBackend, its themes from `user` (and the built-ins) alone.
struct LookRun {
  cvc::app app;
  LookBackend be;
  AppRuntime art;
  std::vector<std::string> warns; // the load's

  LookRun(const fs::path &doc, const fs::path &user, std::shared_ptr<SettingsStore> store = nullptr,
          const std::string &appearance = std::string())
      : art(app, "ui.t") {
    art.add_component_path((kSource / "src" / "cvc" / "ariadne").string());
    art.set_backend(be);
    UiThemeFolders folders;
    folders.user = user.string();
    art.runtime().set_ui_theme_folders(folders);
    if (store)
      art.set_settings_store(store);
    if (!appearance.empty())
      art.set_appearance(appearance);
    warns = art.load(doc.string());
  }
  Runtime &rt() { return art.runtime(); }
  void frame() {
    rt().render();
    rt().drain();
  }
  std::string mirror(const std::string &leaf) {
    return peek(app, "ui.t.ariadne.appearance." + leaf);
  }
  std::vector<std::string> warnings() { return rt().take_reactive_warnings(); }
  std::string role(UiRole r) const { return be.last.role(r).hex(); }
};

const char *const kMeta = "meta: { name: Look, min_libcvc: \"0.0.0\" }\n";

} // namespace

// ---- 1. the block
// ---------------------------------------------------------------------------------

TEST(Appearance, ALiteralBlockResolves) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_literal");
  const fs::path doc =
      write_doc(dir, "doc.ari",
                std::string(kMeta) + "appearance:\n  theme: slate\n  mode: light\n"
                                     "  colors: { accent: \"#c03030\" }\n"
                                     "  metrics: { window_rounding: 2 }\nroot:\n  - text: hi\n");
  LookRun run(doc, dir / "themes");
  EXPECT_TRUE(run.warns.empty()) << joined(run.warns);
  run.frame();
  EXPECT_EQ(run.be.applied, 1);
  EXPECT_EQ(run.be.last.theme, "slate");
  EXPECT_EQ(run.be.last.variant, UiVariant::light);
  EXPECT_EQ(run.role(UiRole::accent), "#c03030") << "the block's override";
  ASSERT_TRUE(run.be.last.metrics.window_rounding);
  EXPECT_FLOAT_EQ(*run.be.last.metrics.window_rounding, 2.0f);
  EXPECT_EQ(run.mirror("theme"), "slate");
  EXPECT_EQ(run.mirror("variant"), "light");
  EXPECT_EQ(run.mirror("status"), "ready");
  EXPECT_EQ(run.rt().ui_look().theme, "slate");
}

TEST(Appearance, BoundLeavesWinOverLiteralFields) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_bound");
  const fs::path doc =
      write_doc(dir, "doc.ari",
                std::string(kMeta) + "appearance:\n  bind: shell.settings.appearance\n"
                                     "  theme: slate\n  mode: light\nroot:\n  - text: hi\n");
  LookRun run(doc, dir / "themes");
  run.frame();
  EXPECT_EQ(run.be.last.variant, UiVariant::light) << "the literal field";
  put(run.app, "ui.t.shell.settings.appearance.mode", "dark");
  put(run.app, "ui.t.shell.settings.appearance.colors.accent", "#20a040");
  run.frame();
  EXPECT_EQ(run.be.last.theme, "slate") << "no leaf: the literal field";
  EXPECT_EQ(run.be.last.variant, UiVariant::dark) << "the leaf wins";
  EXPECT_EQ(run.role(UiRole::accent), "#20a040");
  put(run.app, "ui.t.shell.settings.appearance.theme", "sand");
  run.frame();
  EXPECT_EQ(run.be.last.theme, "sand");
  // A leaf that is not a value warns and is left out.
  put(run.app, "ui.t.shell.settings.appearance.mode", "dusk");
  run.frame();
  EXPECT_EQ(run.be.last.variant, UiVariant::light) << "back to the literal field";
  EXPECT_TRUE(any_holds(run.warnings(), "mode 'dusk'"));
}

TEST(Appearance, AMountedDocumentsBlockWarnsAndChangesNothing) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_mounted");
  write_doc(dir, "inner.ari",
            "meta: { name: Inner, min_libcvc: \"0.0.0\" }\nappearance: { theme: sand }\n"
            "root:\n  - text: inner\n");
  const fs::path doc = write_doc(
      dir, "outer.ari", std::string(kMeta) + "root:\n  - load: inner.ari\n    as: inner\n");
  LookRun run(doc, dir / "themes");
  EXPECT_TRUE(any_holds(run.warns, "the fragment's appearance: is ignored")) << joined(run.warns);
  run.frame();
  EXPECT_EQ(run.be.last.theme, "default");
  EXPECT_EQ(run.mirror("theme"), "") << "no block, no host override: nothing mirrored";
}

TEST(Appearance, ALiteralThemeByUri) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_uri");
  write_doc(dir, "look.ari", theme_doc("Look", "#d0a020"));
  const fs::path doc =
      write_doc(dir, "doc.ari",
                std::string(kMeta) + "appearance:\n  bind: shell.settings.appearance\n"
                                     "  theme: ./look.ari\nroot:\n  - text: hi\n");
  LookRun run(doc, dir / "themes");
  EXPECT_TRUE(run.warns.empty()) << joined(run.warns);
  run.frame();
  EXPECT_EQ(run.be.last.theme, "look") << "no theme chosen: the document's own";
  EXPECT_EQ(run.role(UiRole::accent), "#d0a020");
  EXPECT_EQ(run.mirror("status"), "ready");
  put(run.app, "ui.t.shell.settings.appearance.theme", "sand");
  run.frame();
  EXPECT_EQ(run.be.last.theme, "sand") << "the user's choice wins";
  // The user's leaf is an installed id; a path there is refused.
  put(run.app, "ui.t.shell.settings.appearance.theme", "./look.ari");
  run.frame();
  EXPECT_EQ(run.be.last.theme, "default");
  EXPECT_EQ(run.mirror("status"), "failed");
  EXPECT_NE(run.mirror("error").find("not an installed theme"), std::string::npos)
      << run.mirror("error");

  // An http(s) URI in the block is refused when the document is read.
  const fs::path web =
      write_doc(dir, "web.ari",
                std::string(kMeta) + "appearance: { theme: \"https://example.org/look.ari\" }\n"
                                     "root:\n  - text: hi\n");
  LookRun run2(web, dir / "themes");
  EXPECT_TRUE(any_holds(run2.warns, "https://example.org/look.ari")) << joined(run2.warns);
  run2.frame();
  EXPECT_EQ(run2.be.last.theme, "default");
}

// ---- 2. once a change
// ------------------------------------------------------------------------------

TEST(Appearance, TheLookIsHandedOverOnceAChange) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_once");
  const fs::path doc =
      write_doc(dir, "doc.ari",
                std::string(kMeta) + "appearance:\n  bind: shell.settings.appearance\n"
                                     "root:\n  - text: hi\n");
  LookRun run(doc, dir / "themes");
  for (int i = 0; i < 5; ++i)
    run.frame();
  EXPECT_EQ(run.be.applied, 1) << "once, at the first frame, never once a frame";
  put(run.app, "ui.t.shell.settings.appearance.mode", "light");
  run.frame();
  EXPECT_EQ(run.be.applied, 2) << "a write under the bound subtree: read at the next frame";
  EXPECT_EQ(run.be.last.variant, UiVariant::light);
  for (int i = 0; i < 3; ++i)
    run.frame();
  EXPECT_EQ(run.be.applied, 2);
  put(run.app, "ui.t.shell.settings.other", "x");
  put(run.app, "ui.t.elsewhere.mode", "dark");
  run.frame();
  EXPECT_EQ(run.be.applied, 2) << "a write elsewhere changes nothing";
  // A write under the subtree that leaves the look as it was is not handed over again.
  put(run.app, "ui.t.shell.settings.appearance.mode", "light");
  put(run.app, "ui.t.shell.settings.appearance.x-note", "kept");
  run.frame();
  EXPECT_EQ(run.be.applied, 2);
}

// ---- 3. the system's mode
// ------------------------------------------------------------------------

TEST(Appearance, ModeSystemFollowsTheHost) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_system");
  // A theme whose own variant is light, so the host's "" is told apart from dark.
  write_doc(dir / "themes", "dawn.ari", theme_doc("Dawn", "#3060c0", "#2050a0", "light"));
  const fs::path doc = write_doc(dir, "doc.ari",
                                 std::string(kMeta) + "appearance: { theme: dawn, mode: system }\n"
                                                      "root:\n  - text: hi\n");
  LookRun run(doc, dir / "themes");
  run.frame();
  EXPECT_EQ(run.be.last.theme, "dawn");
  EXPECT_EQ(run.be.last.variant, UiVariant::light) << "the host can't tell: the theme's own";
  EXPECT_EQ(run.mirror("system"), "");
  run.rt().set_system_appearance("dark");
  run.frame();
  EXPECT_EQ(run.be.last.variant, UiVariant::dark);
  EXPECT_EQ(run.mirror("system"), "dark");
  EXPECT_EQ(run.mirror("variant"), "dark");
  run.rt().set_system_appearance("light");
  run.frame();
  EXPECT_EQ(run.be.last.variant, UiVariant::light);
  run.rt().set_system_appearance("dark");
  run.frame();
  run.rt().set_system_appearance("");
  run.frame();
  EXPECT_EQ(run.be.last.variant, UiVariant::light) << "\"\": the theme's default_variant";
  EXPECT_EQ(run.mirror("system"), "");
}

TEST(Appearance, NoModeTakesTheThemesOwnVariant) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_nomode");
  write_doc(dir / "themes", "dawn.ari", theme_doc("Dawn", "#3060c0", "#2050a0", "light"));
  const fs::path doc = write_doc(dir, "doc.ari",
                                 std::string(kMeta) + "appearance: { bind: s.look, theme: dawn }\n"
                                                      "root:\n  - text: hi\n");
  LookRun run(doc, dir / "themes");
  run.frame();
  EXPECT_EQ(run.be.last.variant, UiVariant::light);
  put(run.app, "ui.t.s.look.mode", "dark");
  run.frame();
  EXPECT_EQ(run.be.last.variant, UiVariant::dark);
  put(run.app, "ui.t.s.look.mode", "");
  run.frame();
  EXPECT_EQ(run.be.last.variant, UiVariant::light) << "\"\": the theme's default_variant";
}

// ---- 4. a theme that is not installed -----------------------------------------------------------

TEST(Appearance, AThemeNotInstalledIsDrawnAsDefault) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_missing");
  const fs::path doc =
      write_doc(dir, "doc.ari",
                std::string(kMeta) + "appearance: { bind: shell.settings.appearance }\n"
                                     "root:\n  - text: hi\n");
  LookRun run(doc, dir / "themes");
  put(run.app, "ui.t.shell.settings.appearance.theme", "harbour");
  run.frame();
  EXPECT_EQ(run.be.last.theme, "default");
  EXPECT_EQ(run.mirror("theme"), "default");
  EXPECT_EQ(run.mirror("status"), "failed");
  EXPECT_NE(run.mirror("error").find("harbour is not installed"), std::string::npos)
      << run.mirror("error");
  EXPECT_TRUE(any_holds(run.warnings(), "harbour is not installed"));
  // Installed, and the catalogue read again: it comes back.
  write_doc(dir / "themes", "harbour.ari", theme_doc("Harbour", "#2f8fbf"));
  run.rt().refresh_ui_themes();
  run.frame();
  EXPECT_EQ(run.be.last.theme, "harbour");
  EXPECT_EQ(run.role(UiRole::accent), "#2f8fbf");
  EXPECT_EQ(run.mirror("status"), "ready");
  EXPECT_EQ(run.mirror("error"), "");
}

// ---- 5. the mirror and the catalogue
// --------------------------------------------------------------

TEST(Appearance, TheMirrorAndTheCatalogue) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_mirror");
  const fs::path themes = dir / "themes";
  write_doc(themes, "harbour.ari", theme_doc("Harbour", "#2f8fbf"));
  write_doc(themes, "reef/theme.ari", theme_doc("Reef", "#e0607a", "#b03050"));
  write_doc(themes, "notes.ari", "meta: { name: Notes }\nroot:\n  - text: not a theme\n");
  const fs::path doc = write_doc(
      dir, "doc.ari", std::string(kMeta) + "appearance: { theme: harbour }\nroot:\n  - text: hi\n");
  LookRun run(doc, themes);
  run.be.support.colors = UiLookSupport::Colors::all;
  run.be.support.metrics = UiLookSupport::Metrics::frames;
  run.frame();
  EXPECT_TRUE(any_holds(run.warnings(), "notes.ari skipped"));

  EXPECT_EQ(run.mirror("theme"), "harbour");
  EXPECT_EQ(run.mirror("variant"), "dark");
  EXPECT_EQ(run.mirror("system"), "");
  EXPECT_EQ(run.mirror("status"), "ready");
  EXPECT_EQ(run.mirror("error"), "");
  EXPECT_EQ(run.mirror("terminal"), "own");
  EXPECT_EQ(run.mirror("roles.accent"), "#2f8fbf");
  EXPECT_EQ(run.mirror("roles.background"), "#101418");
  for (const std::string role : {"text", "muted", "focus", "selection", "c7", "on_error"})
    EXPECT_EQ(run.mirror("roles." + role).size(), 7u) << role << ": #rrggbb, composited";
  EXPECT_GT(std::stod(run.mirror("contrast.text_on_surface")), 4.5);
  EXPECT_FALSE(run.mirror("contrast.focus_against_surface").empty());
  EXPECT_EQ(run.mirror("honours.colors"), "all");
  EXPECT_EQ(run.mirror("honours.metrics"), "frames");
  EXPECT_EQ(run.mirror("honours.fonts"), "no");
  EXPECT_EQ(run.mirror("honours.main_window"), "no");

  // The built-ins first, then the user's: a lone <id>.ari and an <id>/theme.ari; not notes.
  ASSERT_EQ(run.mirror("themes.count"), "6");
  std::vector<std::string> ids;
  for (int i = 0; i < 6; ++i)
    ids.push_back(run.mirror("themes." + std::to_string(i) + ".id"));
  EXPECT_EQ(ids, (std::vector<std::string>{"default", "high_contrast", "slate", "sand", "harbour",
                                           "reef"}))
      << joined(ids);
  EXPECT_EQ(run.mirror("themes.0.source"), "builtin");
  EXPECT_EQ(run.mirror("themes.4.source"), "user");
  EXPECT_EQ(run.mirror("themes.4.name"), "Harbour");
  EXPECT_EQ(run.mirror("themes.4.variants"), "dark");
  EXPECT_EQ(run.mirror("themes.4.swatch.accent"), "#2f8fbf");
  EXPECT_EQ(run.mirror("themes.5.variants"), "dark,light");

  // A theme taken away: the catalogue read again, its leaves emptied.
  fs::remove_all(themes / "reef");
  run.rt().refresh_ui_themes();
  run.frame();
  EXPECT_EQ(run.mirror("themes.count"), "5");
  EXPECT_EQ(run.mirror("themes.5.id"), "");
}

// The catalogue alone: the search order, the first found wins, and a built-in's id is reserved.
TEST(Appearance, TheCatalogueSearchOrder) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_catalogue");
  write_doc(dir / "path", "harbour.ari", theme_doc("Harbour on the path", "#111111"));
  write_doc(dir / "user", "harbour.ari", theme_doc("Harbour of the user", "#222222"));
  write_doc(dir / "user", "slate.ari", theme_doc("Not Slate", "#333333"));
  cvc::app app;
  register_cvc_uri_handler(app, {(kSource / "src" / "cvc" / "ariadne").string()});
  UiThemeFolders f;
  f.path = {(dir / "path").string()};
  f.user = (dir / "user").string();
  const UiThemeCatalogue cat = scan_ui_themes(app, f);
  const UiThemeEntry *h = cat.find("harbour");
  ASSERT_NE(h, nullptr);
  EXPECT_EQ(h->name, "Harbour on the path") << "the first found wins";
  EXPECT_EQ(h->source, "path");
  const UiThemeEntry *s = cat.find("slate");
  ASSERT_NE(s, nullptr);
  EXPECT_EQ(s->source, "builtin") << "a built-in's id is reserved";
  EXPECT_TRUE(any_holds(cat.warnings, "slate.ari skipped")) << joined(cat.warnings);
}

// ---- 6. --appearance
// ------------------------------------------------------------------------------

TEST(Appearance, AppearanceDefaultIgnoresTheUsersOverridesAndSavesNothing) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_host_default");
  const fs::path doc = write_doc(dir, "doc.ari",
                                 "meta: { name: Saved Look, min_libcvc: \"0.0.0\" }\n"
                                 "saved: [shell.settings]\n"
                                 "appearance: { bind: shell.settings.appearance }\n"
                                 "root:\n  - text: hi\n");
  SavedSettings kept;
  kept.leaves["shell.settings.appearance.theme"] = "sand";
  kept.leaves["shell.settings.appearance.colors.accent"] = "#ff0000";
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  std::string error;
  ASSERT_TRUE(store->write("Saved Look", write_saved_settings(kept), &error)) << error;
  const std::string before = store->read("Saved Look", &error).value_or("");

  LookRun run(doc, dir / "themes", store, "default");
  run.frame();
  const UiLook want = resolve_ui_look(default_ui_theme(), UiMode::dark, {}, {});
  EXPECT_EQ(run.be.last.theme, "default");
  EXPECT_EQ(run.role(UiRole::accent), want.role(UiRole::accent).hex()) << "not the user's red";
  EXPECT_EQ(run.mirror("theme"), "default");
  EXPECT_EQ(peek(run.app, "ui.t.shell.settings.appearance.theme"), "sand") << "left as it is";
  EXPECT_EQ(run.art.save_settings(), "");
  EXPECT_EQ(store->read("Saved Look", &error).value_or(""), before) << "nothing saved";
}

TEST(Appearance, AppearanceByPathDrawsAnyDocumentInThatTheme) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_host_path");
  const fs::path look = write_doc(dir, "look/harbour.ari", theme_doc("Harbour", "#2f8fbf"));
  const fs::path doc = write_doc(dir, "doc.ari",
                                 "meta: { name: Plain, min_libcvc: \"0.0.0\" }\n"
                                 "saved: [shell.settings]\nroot:\n  - text: hi\n");
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  LookRun run(doc, dir / "themes", store, look.string());
  EXPECT_TRUE(run.warns.empty()) << joined(run.warns);
  run.frame();
  EXPECT_EQ(run.be.last.theme, "harbour");
  EXPECT_EQ(run.role(UiRole::accent), "#2f8fbf");
  EXPECT_EQ(run.mirror("theme"), "harbour") << "a host that set the look mirrors it";
  EXPECT_EQ(run.mirror("status"), "ready");
  EXPECT_EQ(run.art.save_settings(), "");
  std::string error;
  const std::string text = store->read("Plain", &error).value_or("");
  EXPECT_EQ(text.find("appearance"), std::string::npos) << text;

  // An installed id, and one that is not.
  LookRun sand(doc, dir / "themes", nullptr, "sand");
  sand.frame();
  EXPECT_EQ(sand.be.last.theme, "sand");
  LookRun none(doc, dir / "themes", nullptr, "harbour");
  none.frame();
  EXPECT_EQ(none.be.last.theme, "default");
  EXPECT_EQ(none.mirror("status"), "failed");
}

// ---- 7. a theme document on its own
// --------------------------------------------------------------

// Opening a theme document runs the appearance gallery in that theme: nothing of the theme's is
// mounted (its meta: and theme: are read, never run), and nothing is saved.
TEST(Appearance, AThemeDocumentOnItsOwnRunsTheGallery) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_gallery");
  const fs::path look = write_doc(dir, "harbour.ari", theme_doc("Harbour", "#2f8fbf", "#1f6f9f"));
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  LookRun run(look, dir / "themes", store);
  EXPECT_TRUE(run.warns.empty()) << joined(run.warns);
  run.frame();
  EXPECT_EQ(run.be.last.theme, "harbour");
  EXPECT_EQ(run.role(UiRole::accent), "#2f8fbf");
  EXPECT_EQ(run.be.windows, (std::vector<std::string>{"Appearance"})) << "the gallery alone";
  EXPECT_EQ(run.mirror("theme"), "harbour");
  EXPECT_EQ(run.mirror("roles.accent"), "#2f8fbf");
  EXPECT_FALSE(run.mirror("contrast.text_on_surface").empty());
  EXPECT_EQ(run.rt().front_scope(), "") << "nothing mounted";
  EXPECT_EQ(run.art.save_settings(), "");
  std::string error;
  EXPECT_FALSE(store->read("Harbour", &error).has_value()) << "nothing saved";
  EXPECT_FALSE(store->read("Appearance gallery", &error).has_value()) << "nothing saved";
  // A built-in's own file is that built-in (its id is reserved: no other file may take it).
  const fs::path slate = kSource / "src" / "cvc" / "ariadne" / "themes" / "slate.ari";
  LookRun builtin(slate, dir / "themes");
  EXPECT_TRUE(builtin.warns.empty()) << joined(builtin.warns);
  builtin.frame();
  EXPECT_EQ(builtin.be.last.theme, "slate");
  EXPECT_EQ(builtin.mirror("status"), "ready") << builtin.mirror("error");
  // A copy of it elsewhere takes a built-in's id: refused, drawn as default.
  const fs::path copy = dir / "copy" / "slate.ari";
  fs::create_directories(copy.parent_path());
  fs::copy_file(slate, copy);
  LookRun copied(copy, dir / "themes");
  copied.frame();
  EXPECT_EQ(copied.be.last.theme, "default");
  EXPECT_EQ(copied.mirror("status"), "failed");
  // A dsl: line is no block (`ari fmt --to clew` writes one): still a theme document.
  const fs::path clew = write_doc(dir, "harbour_clew.ari",
                                  "dsl: clew\n" + theme_doc("Harbour", "#2f8fbf", "#1f6f9f"));
  LookRun converted(clew, dir / "themes");
  EXPECT_TRUE(converted.warns.empty()) << joined(converted.warns);
  converted.frame();
  EXPECT_EQ(converted.be.last.theme, "harbour_clew");
  EXPECT_EQ(converted.role(UiRole::accent), "#2f8fbf");
  EXPECT_EQ(converted.be.windows, (std::vector<std::string>{"Appearance"})) << "the gallery";
  // A document that only looks like one (it has more than meta: and theme:) is run as itself.
  const fs::path doc =
      write_doc(dir, "mood.ari",
                std::string(kMeta) + "theme: { mood: calm }\nwindows:\n  - window: Mood\n"
                                     "    children:\n      - text: calm\n");
  LookRun plain(doc, dir / "themes");
  plain.frame();
  EXPECT_EQ(plain.be.windows, (std::vector<std::string>{"Mood"}));
  EXPECT_EQ(plain.be.last.theme, "default");
}

// The gallery on its own, in an installed theme (ari run
// cvc://components/appearance_gallery.ari --appearance sand).
TEST(Appearance, TheGalleryRunsInAnInstalledTheme) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_gallery_sand");
  const fs::path gallery =
      kSource / "src" / "cvc" / "ariadne" / "components" / "appearance_gallery.ari";
  LookRun run(gallery, dir / "themes", nullptr, "sand");
  EXPECT_TRUE(run.warns.empty()) << joined(run.warns);
  run.frame();
  EXPECT_EQ(run.be.last.theme, "sand");
  EXPECT_EQ(run.be.windows, (std::vector<std::string>{"Appearance"}));
  EXPECT_EQ(run.mirror("theme"), "sand");
  EXPECT_EQ(run.mirror("roles.accent"), run.role(UiRole::accent).substr(0, 7));
}

// ---- 8. two apps
// -----------------------------------------------------------------------------------

// Each app has its own look: two runs side by side, on threads, in both orders.
TEST(Appearance, TwoAppsWithDifferentThemes) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_appearance_two_apps");
  const fs::path a = write_doc(dir, "a.ari",
                               std::string(kMeta) + "appearance: { theme: slate, mode: light }\n"
                                                    "root:\n  - text: a\n");
  const fs::path b = write_doc(dir, "b.ari",
                               std::string(kMeta) + "appearance: { theme: sand }\n"
                                                    "root:\n  - text: b\n");
  for (int order = 0; order < 2; ++order) {
    SCOPED_TRACE(order == 0 ? "slate first" : "sand first");
    std::atomic<int> failures{0};
    std::string seen[2];
    const auto run_one = [&](int i, const fs::path &doc) {
      LookRun run(doc, dir / "themes");
      for (int f = 0; f < 20; ++f)
        run.frame();
      seen[i] = run.be.last.theme + "/" + run.mirror("theme") + "/" + run.mirror("variant");
      if (run.be.applied != 1)
        ++failures;
    };
    std::thread first(run_one, order, order == 0 ? a : b);
    std::thread second(run_one, 1 - order, order == 0 ? b : a);
    first.join();
    second.join();
    EXPECT_EQ(failures.load(), 0) << "each handed its look once";
    EXPECT_EQ(seen[0], "slate/slate/light");
    EXPECT_EQ(seen[1], "sand/sand/dark");
  }
}

// ---- 9. the schema
// ----------------------------------------------------------------------------------

// The spec's entry (docs/ARIADNE_SPEC.md §8.4) and $defs/appearance agree: a full block is valid,
// and each mistake is found where it is.
TEST(Appearance, TheSchemaChecksTheBlock) {
  SKIP_WITHOUT_YAML();
  if (!have_jsonschema())
    GTEST_SKIP() << "libcvc built without json-schema-validator";
  cvc::app app;
  const ValidationResult ok = validate_string(
      app, std::string(kMeta) +
               "appearance:\n  bind: shell.settings.appearance\n  theme: ./look.ari\n"
               "  mode: system\n  terminal: theme\n  scale: 1.25\n"
               "  colors: { accent: \"#c03030\", c3: \"#808000\" }\n"
               "  metrics: { window_rounding: 4, spacing: [8, 4] }\n"
               "  fonts: { ui: { family: Inter, size: 14, weight: 500 }, mono: { file: m.ttf } }\n"
               "  x-note: kept\nroot:\n  - text: hi\n");
  ASSERT_TRUE(ok.checked) << ok.error;
  std::string issues;
  for (const SchemaIssue &i : ok.issues)
    issues += "\n  " + i.text();
  EXPECT_TRUE(ok.ok()) << issues;
  struct Mistake {
    const char *block, *pointer;
  };
  const Mistake mistakes[] = {
      {"{ mode: dusk }", "/appearance/mode"},
      {"{ terminal: both }", "/appearance/terminal"},
      {"{ scale: 9 }", "/appearance/scale"},
      {"{ colors: { tint: \"#ffffff\" } }", "/appearance/colors"},
      {"{ fonts: { title: { size: 12 } } }", "/appearance/fonts"},
      {"{ colour: dark }", "/appearance"},
  };
  for (const Mistake &m : mistakes) {
    const ValidationResult v =
        validate_string(app, std::string(kMeta) + "appearance: " + m.block + "\nroot: []\n");
    ASSERT_TRUE(v.checked) << m.block << ": " << v.error;
    EXPECT_TRUE(
        std::any_of(v.issues.begin(), v.issues.end(),
                    [&](const SchemaIssue &i) { return i.pointer.rfind(m.pointer, 0) == 0; }))
        << m.block << ": nothing at " << m.pointer;
  }
  // The spec has its entry, beside main_window:'s.
  std::ifstream in(kSource / "docs" / "ARIADNE_SPEC.md", std::ios::binary);
  const std::string spec((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  const auto at = spec.find("#### `appearance:`");
  ASSERT_NE(at, std::string::npos);
  EXPECT_NE(spec.find("**Schema:** `$defs/appearance`", at), std::string::npos);
}
