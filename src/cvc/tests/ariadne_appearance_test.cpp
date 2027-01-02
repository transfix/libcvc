// The look in the core (docs/roadmap/ARIADNE_THEMES.md section 4, TH2): a document's appearance:
// block, its bound leaves over its literal fields, the theme catalogue and its fallback, the look
// handed to the backend once a change, the mirror, --appearance, a theme document opened on its own
// (the appearance gallery), and two apps with different looks. And the Appearance section of the
// shell's Settings window (section 6, TH5), its installer and what an application may change.
#include "temp_path.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/appearance.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/saved_settings.h>
#include <cvc/ariadne/ui_theme.h>
#include <cvc/ariadne/uri.h>
#include <cvc/core/app.h>
#include <cvc/core/notify.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace cvc::ariadne;
using cvc_test::TempPath;
namespace fs = std::filesystem;

namespace {

const fs::path kSource = CVC_APPEARANCE_TEST_SOURCE_DIR;

#define SKIP_WITHOUT_YAML()                                                                        \
  if (!have_yaml())                                                                                \
  GTEST_SKIP() << "libcvc built without yaml-cpp"

// A backend that draws nothing and records the looks it is handed, and what it is asked to draw.
// What a user does at the next frame is set in it: each is done once.
struct LookBackend : Backend {
  int applied = 0; // apply_ui_look calls
  UiLook last;     // the last look handed over
  UiLookSupport support;
  std::vector<std::string> windows; // this frame's
  std::vector<std::string> texts, buttons, chosen, radios, sliders, colors; // ... and each kind's
  std::string press;                                // the button pressed, by its label
  std::map<std::string, int> choose;                // a radio's or a combo's option
  std::map<std::string, double> slide;              // a slider's value, let go
  std::map<std::string, std::string> type;          // a text field's text, committed
  std::map<std::string, std::array<float, 3>> pick; // a colour picker's colour

  bool saw(const std::vector<std::string> &v, const std::string &label) const {
    return std::find(v.begin(), v.end(), label) != v.end();
  }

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
  void begin_frame() override {
    for (std::vector<std::string> *v :
         {&windows, &texts, &buttons, &chosen, &radios, &sliders, &colors})
      v->clear();
  }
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
  void text_line(const char *text) override { texts.emplace_back(text); }
  void text_value(const char *label, const std::string &value) override {
    texts.push_back(*label ? std::string(label) + ": " + value : value);
  }
  void separator() override {}
  bool button(const char *label) override {
    buttons.emplace_back(label);
    if (press != label)
      return false;
    press.clear();
    return true;
  }
  bool button_with(const char *label, const ButtonLook &look) override {
    if (look.selected)
      chosen.emplace_back(label);
    return button(label);
  }
  ColorEdit color(const char *label, const float rgb[3]) override {
    colors.emplace_back(label);
    ColorEdit e;
    e.drawn = true;
    std::copy(rgb, rgb + 3, e.rgb);
    if (const auto it = pick.find(label); it != pick.end()) {
      e.changed = e.committed = true;
      std::copy(it->second.begin(), it->second.end(), e.rgb);
      pick.erase(it);
    }
    return e;
  }
  bool menu_item_action(const char *) override { return false; }
  BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  BoolEdit checkbox(const char *, bool) override { return {}; }
  IntEdit slider_int(const char *label, const char *, int, int, int) override {
    sliders.emplace_back(label);
    IntEdit e;
    if (const auto it = slide.find(label); it != slide.end()) {
      e.changed = e.committed = true;
      e.value = static_cast<int>(it->second);
      slide.erase(it);
    }
    return e;
  }
  DoubleEdit slider_double(const char *label, const char *, double, double, double,
                           const char *) override {
    sliders.emplace_back(label);
    DoubleEdit e;
    if (const auto it = slide.find(label); it != slide.end()) {
      e.changed = e.committed = true;
      e.value = it->second;
      slide.erase(it);
    }
    return e;
  }
  IndexEdit combo(const char *label, int, const std::vector<std::string> &) override {
    radios.emplace_back(label);
    IndexEdit e;
    if (const auto it = choose.find(label); it != choose.end()) {
      e.changed = e.committed = true;
      e.index = it->second;
      choose.erase(it);
    }
    return e;
  }
  StringEdit input_text(const char *label, const char *, const std::string &current,
                        bool) override {
    StringEdit e;
    e.value = current;
    if (const auto it = type.find(label); it != type.end()) {
      e.changed = e.committed = true;
      e.value = it->second;
      type.erase(it);
    }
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
  EXPECT_EQ(run.mirror("themes.4.swatch.warning").size(), 7u) << "one it leaves to be worked out";
  EXPECT_EQ(run.mirror("contrast.text_on_surface.under"), "") << "as readable as it should be";
  EXPECT_EQ(run.mirror("metrics.window_rounding"), "") << "the theme leaves it to the host";
  EXPECT_EQ(run.mirror("installs"), "yes") << "there is a themes folder";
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

// ---- 10. the shell's Appearance section (section 6, TH5) ----------------------------------------

namespace {

const std::string kSettings = "ui.t.shell.settings.appearance.";

// components/shell.ari itself, its themes from `user` and the built-ins, its Settings window open.
struct ShellRun {
  cvc::app app;
  LookBackend be;
  AppRuntime art;

  ShellRun(const fs::path &user, std::shared_ptr<SettingsStore> store = nullptr)
      : art(app, "ui.t") {
    art.add_component_path((kSource / "src" / "cvc" / "ariadne").string());
    be.support.colors = UiLookSupport::Colors::all;
    be.support.metrics = UiLookSupport::Metrics::all;
    art.set_backend(be);
    UiThemeFolders folders;
    folders.user = user.string();
    art.runtime().set_ui_theme_folders(folders);
    if (store)
      art.set_settings_store(std::move(store));
    art.set_document_args(
        {"--catalog",
         (kSource / "examples" / "ariadne" / "documents" / "shell_apps.json").string()},
        "ari run shell.ari", true);
    for (const std::string &w :
         art.load((kSource / "src" / "cvc" / "ariadne" / "components" / "shell.ari").string()))
      ADD_FAILURE() << "load warning: " << w;
  }
  void frame() {
    art.runtime().render();
    art.runtime().drain();
  }
  void frames(int n) {
    for (int i = 0; i < n; ++i)
      frame();
  }
  template <class Pred> bool until(Pred done) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < end) {
      frame();
      if (done())
        return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  }
  // Press a button once it is there, then let what it runs settle.
  void press(const std::string &label) {
    EXPECT_TRUE(until([&] { return be.saw(be.buttons, label); }))
        << "no button " << label << joined(be.buttons);
    be.press = label;
    EXPECT_TRUE(until([&] { return be.press.empty(); }));
    frames(6);
  }
  std::string at(const std::string &path) { return peek(app, "ui.t." + path); }
  std::string chosen(const std::string &leaf) { return peek(app, kSettings + leaf); }
  std::string mirror(const std::string &leaf) { return at("ariadne.appearance." + leaf); }
  std::string role(UiRole r) const { return be.last.role(r).hex(); }
  bool says(const std::string &part) { return any_holds(be.texts, part); }
  // What the installer said, and what went wrong if it said nothing.
  std::string result() {
    std::string all = at("shell.appearance.result");
    for (const std::string &w : art.runtime().take_reactive_warnings())
      all += "\n  " + w;
    for (const cvc::notification_entry &e : cvc::notifications(app))
      all += "\n  " + e.text;
    return all;
  }
};

} // namespace

// A row per theme; picking one writes theme and the UI takes it, and Revert goes back to the one
// the section showed when it was opened.
TEST(AppearanceSection, PickingAThemeDrawsItAndRevertGoesBack) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_section_pick");
  write_doc(dir / "themes", "harbour.ari", theme_doc("Harbour", "#2f8fbf"));
  ShellRun run(dir / "themes");
  ASSERT_TRUE(run.until([&] { return run.be.saw(run.be.buttons, "Harbour"); }))
      << joined(run.be.buttons);
  for (const char *name : {"Default", "High contrast", "Slate", "Sand", "Harbour"})
    EXPECT_TRUE(run.be.saw(run.be.buttons, name)) << name;
  EXPECT_EQ(run.be.chosen, (std::vector<std::string>{"Default"})) << "the one in use";
  EXPECT_FALSE(run.be.saw(run.be.buttons, "Revert")) << "nothing to go back from";
  EXPECT_EQ(run.chosen("theme"), "") << "looking at it chooses nothing";
  EXPECT_EQ(run.chosen("mode"), "");
  EXPECT_EQ(run.chosen("terminal"), "");
  EXPECT_EQ(run.chosen("scale"), "");

  run.press("Slate");
  EXPECT_EQ(run.chosen("theme"), "slate");
  EXPECT_EQ(run.be.last.theme, "slate");
  EXPECT_EQ(run.be.chosen, (std::vector<std::string>{"Slate"}));
  EXPECT_TRUE(run.be.saw(run.be.radios, "Mode")) << "it has both variants";
  run.press("Harbour");
  EXPECT_EQ(run.be.last.theme, "harbour");
  EXPECT_FALSE(run.be.saw(run.be.radios, "Mode")) << "it has only a dark one";
  run.press("Revert");
  EXPECT_EQ(run.chosen("theme"), "") << "none was chosen when it was opened";
  EXPECT_EQ(run.be.last.theme, "default");
  EXPECT_FALSE(run.be.saw(run.be.buttons, "Revert"));

  // Closed and opened again, it goes back to the theme in use then.
  run.press("Sand");
  put(run.app, "ui.t.tree.settings.open", "0");
  run.frames(4);
  put(run.app, "ui.t.tree.settings.open", "1");
  run.frames(4);
  EXPECT_FALSE(run.be.saw(run.be.buttons, "Revert"));
  run.press("Slate");
  run.press("Revert");
  EXPECT_EQ(run.chosen("theme"), "sand");
  EXPECT_EQ(run.be.last.theme, "sand");
}

TEST(AppearanceSection, ModeSizeAndTerminalWriteTheirLeaves) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_section_mode");
  ShellRun run(dir / "themes");
  ASSERT_TRUE(run.until([&] { return run.be.saw(run.be.radios, "Mode"); }));
  EXPECT_FALSE(run.says("This host cannot tell")) << "only where the system's mode is followed";
  run.be.choose["Mode"] = 1;
  run.frames(6);
  EXPECT_EQ(run.chosen("mode"), "light");
  EXPECT_EQ(run.be.last.variant, UiVariant::light);
  run.be.choose["Mode"] = 2;
  run.frames(6);
  EXPECT_EQ(run.chosen("mode"), "system");
  EXPECT_TRUE(run.says("This host cannot tell")) << joined(run.be.texts);
  run.art.runtime().set_system_appearance("light");
  run.frames(6);
  EXPECT_TRUE(run.says("The system is light.")) << joined(run.be.texts);

  run.be.slide["UI size (%)"] = 150;
  run.frames(6);
  EXPECT_EQ(std::stod(run.chosen("scale")), 1.5);
  EXPECT_FLOAT_EQ(run.be.last.scale, 1.5f);
  EXPECT_EQ(run.at("shell.appearance.size"), "150");
  run.press("Reset"); // the size's own, the only one there is
  EXPECT_EQ(run.chosen("scale"), "");
  EXPECT_FLOAT_EQ(run.be.last.scale, 1.0f);
  EXPECT_FALSE(run.be.last.scale_chosen);

  run.be.choose["In a terminal"] = 1;
  run.frames(6);
  EXPECT_EQ(run.chosen("terminal"), "theme");
  EXPECT_TRUE(run.be.last.terminal_theme);
}

// A colour and a size of the user's own; Reset deletes one, Reset all every one.
TEST(AppearanceSection, ResetDeletesOneOverrideAndResetAllEveryOne) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_section_reset");
  ShellRun run(dir / "themes");
  run.press("Slate");
  const std::string accent = run.role(UiRole::accent), link = run.role(UiRole::link);
  EXPECT_FALSE(run.be.saw(run.be.colors, "Accent")) << "closed until Customise";
  put(run.app, "ui.t.shell.appearance.customise", "1");
  run.frames(4);
  ASSERT_TRUE(run.be.saw(run.be.colors, "Accent")) << joined(run.be.colors);
  for (const char *label : {"Background", "Windows", "Raised", "Text", "Muted text", "Selection",
                            "Focus", "Links", "Warning", "Error"})
    EXPECT_TRUE(run.be.saw(run.be.colors, label)) << label;
  EXPECT_FALSE(run.be.saw(run.be.buttons, "Reset")) << "nothing of the user's own";
  EXPECT_EQ(run.at("shell.appearance.colors.accent"), accent) << "it shows the theme's";

  run.be.pick["Accent"] = {0.75f, 0.25f, 0.0f};
  run.frames(6);
  EXPECT_EQ(run.role(UiRole::accent), "#bf4000");
  EXPECT_EQ(std::count(run.be.buttons.begin(), run.be.buttons.end(), "Reset"), 1);
  run.press("Reset");
  EXPECT_EQ(run.chosen("colors.accent"), "");
  EXPECT_EQ(run.role(UiRole::accent), accent);
  EXPECT_FALSE(run.be.saw(run.be.buttons, "Reset"));

  run.be.pick["Accent"] = {0.75f, 0.25f, 0.0f};
  run.be.pick["Links"] = {0.5f, 0.75f, 1.0f};
  run.be.slide["Window corners"] = 9;
  run.be.slide["Spacing, down"] = 11;
  run.frames(8);
  EXPECT_NE(run.role(UiRole::link), link);
  ASSERT_TRUE(run.be.last.metrics.window_rounding);
  EXPECT_FLOAT_EQ(*run.be.last.metrics.window_rounding, 9.0f);
  ASSERT_TRUE(run.be.last.metrics.spacing);
  EXPECT_FLOAT_EQ((*run.be.last.metrics.spacing)[1], 11.0f);
  EXPECT_EQ(run.mirror("metrics.window_rounding"), "9");
  EXPECT_EQ(std::count(run.be.buttons.begin(), run.be.buttons.end(), "Reset"), 4);
  run.press("Reset all");
  EXPECT_FALSE(run.be.saw(run.be.buttons, "Reset")) << joined(run.be.buttons);
  EXPECT_EQ(run.role(UiRole::accent), accent);
  EXPECT_EQ(run.role(UiRole::link), link);
  EXPECT_EQ(run.chosen("metrics.window_rounding"), "");
  EXPECT_EQ(run.chosen("theme"), "slate") << "the theme stays";
}

TEST(AppearanceSection, ContrastAndWhatTheHostShows) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_section_contrast");
  ShellRun run(dir / "themes");
  run.press("Slate");
  const std::string ratio = run.mirror("contrast.text_on_surface");
  EXPECT_TRUE(run.be.saw(run.be.texts, "Text on windows: " + ratio + ":1")) << joined(run.be.texts);
  EXPECT_FALSE(run.says("(too low: under "));
  // Muted text of the user's own at 3.x:1: drawn (it is over the floor), and marked.
  put(run.app, kSettings + "colors.muted", "#6c747c");
  run.frames(6);
  EXPECT_EQ(run.role(UiRole::muted), "#6c747c");
  EXPECT_TRUE(run.says("(too low: under 4.5:1)")) << joined(run.be.texts);
  // At under 3:1 the floor keeps the theme's own, and the section says so.
  put(run.app, kSettings + "colors.muted", "#20262c");
  run.frames(6);
  EXPECT_NE(run.role(UiRole::muted), "#20262c");
  EXPECT_TRUE(run.says("is under 3:1 on surface")) << joined(run.be.texts);

  // A terminal of 16 colours: the nearest are used, and it has no size nor metrics of its own.
  EXPECT_TRUE(run.be.saw(run.be.sliders, "UI size (%)"));
  run.be.support.colors = UiLookSupport::Colors::ansi;
  run.be.support.metrics = UiLookSupport::Metrics::none;
  put(run.app, kSettings + "colors.muted", "");
  run.frames(6);
  EXPECT_TRUE(run.says("This terminal shows 16 colours")) << joined(run.be.texts);
  EXPECT_FALSE(run.be.saw(run.be.sliders, "UI size (%)"));
}

// What was picked is kept: the shell started again has the same look; a theme gone since shows as
// default, says why, and stays chosen.
TEST(AppearanceSection, TheLookIsKeptAcrossRuns) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_section_saved");
  write_doc(dir / "themes", "harbour.ari", theme_doc("Harbour", "#2f8fbf", "#1f6f9f"));
  const std::shared_ptr<SettingsStore> store = memory_settings_store();
  UiLook before;
  {
    ShellRun run(dir / "themes", store);
    run.press("Harbour");
    run.be.choose["Mode"] = 1;
    run.frames(6);
    put(run.app, "ui.t.shell.appearance.customise", "1");
    run.frames(4);
    run.be.pick["Links"] = {0.0f, 0.25f, 0.75f};
    run.frames(6);
    EXPECT_EQ(run.be.last.variant, UiVariant::light);
    before = run.be.last;
    EXPECT_EQ(run.art.save_settings(), "");
  }
  std::string error;
  const std::string kept = store->read("Shell", &error).value_or("");
  EXPECT_EQ(kept.find("shell.appearance."), std::string::npos) << "what it shows is not kept";
  {
    ShellRun run(dir / "themes", store);
    run.frames(6);
    EXPECT_TRUE(run.be.last == before);
    EXPECT_FALSE(run.be.saw(run.be.buttons, "Revert")) << "opened on the kept theme";
  }
  fs::remove(dir / "themes" / "harbour.ari");
  ShellRun run(dir / "themes", store);
  run.frames(6);
  EXPECT_EQ(run.be.last.theme, "default");
  EXPECT_TRUE(run.says("harbour is not installed")) << joined(run.be.texts);
  EXPECT_EQ(run.chosen("theme"), "harbour") << "still the user's choice";
}

// ---- 11. what an application may change (Q9) ----------------------------------------------------

// One the user allows access.settings changes the shell's colours; the contrast floor holds
// against it, and it reaches nothing else of the look. One that did not ask cannot.
TEST(AppearanceSection, AnApplicationChangesColoursOnlyWhenAllowed) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_section_app");
  const auto app_doc = [](const std::string &name, const std::string &requires_) {
    return "meta: { name: " + name + ", min_libcvc: \"0.0.0\" }\n" + requires_ +
           "init: |\n"
           "  (state-set \"host.settings.appearance_colors.accent\" \"#c04010\")\n"
           "  (state-set \"host.settings.appearance_colors.text\" \"#181e24\")\n"
           "  (state-set \"host.settings.appearance_theme\" \"sand\")\n"
           "on_tick: |\n"
           "  (if (= (state-get \"again\") \"1\")\n"
           "    (state-set \"host.settings.appearance_colors.accent\" \"#a03070\") nil)\n"
           "root:\n  - text: hi\n";
  };
  const fs::path painter =
      write_doc(dir, "painter.ari", app_doc("Painter", "requires: [access.settings]\n"));
  const fs::path plain = write_doc(dir, "plain.ari", app_doc("Plain", ""));
  ShellRun run(dir / "themes");
  run.press("Slate");
  const std::string accent = run.role(UiRole::accent), text = run.role(UiRole::text);
  const auto open = [&](const std::string &as, const fs::path &doc) {
    put(run.app, "ui.t.shell.apps." + as + ".catalog", "1");
    put(run.app, "ui.t.shell.apps." + as + ".uri", doc.generic_string());
  };
  open("plain", plain);
  ASSERT_TRUE(run.until([&] { return run.at("shell.apps.plain.status") == "open"; }))
      << run.at("shell.apps.plain.error");
  run.frames(6);
  EXPECT_EQ(run.role(UiRole::accent), accent) << "it holds nothing of the shell's";
  EXPECT_EQ(run.chosen("colors.accent"), "");

  open("painter", painter);
  ASSERT_TRUE(run.until([&] { return run.at("shell.apps.painter.status") == "asking"; }))
      << run.at("shell.apps.painter.status") << run.at("shell.apps.painter.error");
  EXPECT_EQ(run.at("shell.apps.painter.asking"), "access.settings");
  EXPECT_EQ(run.role(UiRole::accent), accent) << "not before it is allowed";
  run.press("Allow");
  ASSERT_TRUE(run.until([&] { return run.at("shell.apps.painter.status") == "open"; }));
  ASSERT_TRUE(run.until([&] { return run.role(UiRole::accent) == "#c04010"; }))
      << run.role(UiRole::accent) << " " << run.chosen("colors.accent") << " "
      << run.at("includes.painter.host.settings.appearance_colors.accent") << run.result();
  EXPECT_EQ(run.role(UiRole::text), text) << "the floor: text the colour of windows is not drawn";
  EXPECT_EQ(run.be.last.theme, "slate") << "the theme is not shared";
  ASSERT_TRUE(run.until([&] { return run.at("shell.appearance.apps") == "Painter"; }))
      << run.at("shell.appearance.apps");

  // Reset all puts the theme's own back, whoever changed them.
  put(run.app, "ui.t.shell.appearance.customise", "1");
  run.press("Reset all");
  EXPECT_EQ(run.role(UiRole::accent), accent);
  EXPECT_EQ(run.chosen("colors.accent"), "");
  EXPECT_EQ(run.chosen("colors.text"), "");
  // ... and the application still reaches them.
  put(run.app, "ui.t.includes.painter.again", "1");
  EXPECT_TRUE(run.until([&] { return run.role(UiRole::accent) == "#a03070"; }))
      << run.role(UiRole::accent) << run.result();
}

// ---- 12. installing a theme from a file (section 7.3) -------------------------------------------

namespace {
UiThemeInstall install(cvc::app &app, const fs::path &from, const fs::path &user,
                       bool replace = false) {
  UiThemeFolders f;
  f.user = user.string();
  return install_ui_theme(app, from.string(), f, replace);
}
// `theme_doc` with more of a theme: block at its end, or an icon (its thumbnail) in its meta:.
std::string with(const std::string &doc, const std::string &more) { return doc + more; }
std::string with_icon(std::string doc, const std::string &src) {
  const std::string end = "min_libcvc: \"0.0.0\"";
  return doc.replace(doc.find(end), end.size(), end + ", icons: [{ src: " + src + ", size: 64 }]");
}
// What is under `dir`, relative to it, in order.
std::vector<std::string> tree_of(const fs::path &dir) {
  std::vector<std::string> out;
  std::error_code ec;
  for (const fs::directory_entry &e : fs::recursive_directory_iterator(dir, ec))
    if (e.is_regular_file())
      out.push_back(e.path().lexically_relative(dir).generic_string());
  std::sort(out.begin(), out.end());
  return out;
}
} // namespace

TEST(AppearanceInstall, AGoodThemeIsCopiedWithTheMediaItNames) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_install_good");
  const fs::path user = dir / "config" / "themes";
  cvc::app app;
  register_cvc_uri_handler(app, {(kSource / "src" / "cvc" / "ariadne").string()});
  const fs::path lone = write_doc(dir, "from/harbour.ari", theme_doc("Harbour", "#2f8fbf"));
  const UiThemeInstall a = install(app, lone, user);
  EXPECT_TRUE(a.ok) << a.error;
  EXPECT_EQ(a.id, "harbour");
  EXPECT_EQ(a.name, "Harbour");
  EXPECT_TRUE(a.notes.empty()) << joined(a.notes);
  EXPECT_EQ(tree_of(user), (std::vector<std::string>{"harbour.ari"}));

  // One with a picture: a directory of its own, holding it and nothing else that was beside it.
  write_doc(dir, "from/reef/media/sea.png", "not really a picture");
  write_doc(dir, "from/reef/private.txt", "left where it is");
  write_doc(dir, "from/reef/theme.ari", with_icon(theme_doc("Reef", "#e0607a"), "media/sea.png"));
  const UiThemeInstall b = install(app, dir / "from" / "reef", user); // its directory will do
  EXPECT_TRUE(b.ok) << b.error;
  EXPECT_EQ(b.id, "reef");
  EXPECT_EQ(tree_of(user),
            (std::vector<std::string>{"harbour.ari", "reef/media/sea.png", "reef/theme.ari"}));
  EXPECT_EQ(tree_of(user.parent_path()).size(), 3u) << "nothing left half copied";
  UiThemeFolders f;
  f.user = user.string();
  const UiThemeCatalogue cat = scan_ui_themes(app, f);
  ASSERT_NE(cat.find("reef"), nullptr) << joined(cat.warnings);
  EXPECT_EQ(cat.find("reef")->source, "user");

  // One of its id there already: kept, unless it is to be replaced; the folder's goes.
  write_doc(dir, "from/reef/theme.ari", theme_doc("Reef", "#40c080"));
  const UiThemeInstall again = install(app, dir / "from" / "reef" / "theme.ari", user);
  EXPECT_FALSE(again.ok);
  EXPECT_TRUE(again.exists);
  EXPECT_NE(again.error.find("installed already"), std::string::npos) << again.error;
  EXPECT_EQ(tree_of(user).size(), 3u);
  const UiThemeInstall over = install(app, dir / "from" / "reef" / "theme.ari", user, true);
  EXPECT_TRUE(over.ok) << over.error;
  EXPECT_EQ(tree_of(user), (std::vector<std::string>{"harbour.ari", "reef.ari"}));
  // Itself, from where it is installed.
  EXPECT_FALSE(install(app, user / "reef.ari", user, true).ok);
  EXPECT_EQ(tree_of(user), (std::vector<std::string>{"harbour.ari", "reef.ari"}));
}

TEST(AppearanceInstall, WhatIsRefusedAndWhatIsLeftOut) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_install_refused");
  const fs::path user = dir / "themes";
  cvc::app app;
  register_cvc_uri_handler(app, {(kSource / "src" / "cvc" / "ariadne").string()});
  const auto refused = [&](const fs::path &from, const std::string &why) {
    const UiThemeInstall r = install(app, from, user);
    EXPECT_FALSE(r.ok) << from;
    EXPECT_FALSE(r.exists) << from;
    EXPECT_NE(r.error.find(why), std::string::npos) << from << ": " << r.error;
    EXPECT_TRUE(tree_of(user).empty()) << from;
  };
  // Media outside its directory.
  write_doc(dir, "secret.png", "x");
  refused(write_doc(dir, "from/out/theme.ari",
                    with_icon(theme_doc("Out", "#e0607a"), "../../secret.png")),
          "secret.png");
  // Not a theme, not there, a built-in's id, no folder to install in.
  refused(write_doc(dir, "from/notes.ari", std::string(kMeta) + "root:\n  - text: hi\n"), "theme");
  refused(dir / "from" / "nowhere.ari", "nowhere.ari");
  refused(write_doc(dir, "from/slate.ari", theme_doc("Mine", "#e0607a")), "slate");
  EXPECT_FALSE(install_ui_theme(app, (dir / "from" / "notes.ari").string(), UiThemeFolders{}).ok);

  // Fonts: installed without them, and said so; the catalogue reads it without them too.
  write_doc(dir, "from/type/face.ttf", "not really a font");
  write_doc(
      dir, "from/type/theme.ari",
      with(theme_doc("Type", "#e0607a"), "  fonts: { ui: { files: { regular: face.ttf } } }\n"));
  const UiThemeInstall fonts = install(app, dir / "from" / "type", user);
  EXPECT_TRUE(fonts.ok) << fonts.error;
  EXPECT_TRUE(any_holds(fonts.notes, "font")) << joined(fonts.notes);
  EXPECT_EQ(tree_of(user), (std::vector<std::string>{"type.ari"}));
  UiThemeFolders f;
  f.user = user.string();
  const UiThemeCatalogue cat = scan_ui_themes(app, f);
  ASSERT_NE(cat.find("type"), nullptr) << joined(cat.warnings);
  EXPECT_EQ(cat.find("type")->read.theme.fonts.ui.regular, "");

  // Built on a theme that is not here: installed, and named.
  const UiThemeInstall child = install(
      app, write_doc(dir, "from/cove.ari", with(theme_doc("Cove", "#e0607a"), "  base: bay\n")),
      user);
  EXPECT_TRUE(child.ok) << child.error;
  EXPECT_EQ(child.missing_base, "bay");
  // ... and on one that is.
  const UiThemeInstall on = install(
      app, write_doc(dir, "from/dune.ari", with(theme_doc("Dune", "#e0607a"), "  base: sand\n")),
      user);
  EXPECT_TRUE(on.ok) << on.error;
  EXPECT_EQ(on.missing_base, "");
}

// The section's path field and Install, and Replace where one is there already.
TEST(AppearanceInstall, FromTheSection) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_install_section");
  const fs::path from = write_doc(dir, "from/harbour.ari", theme_doc("Harbour", "#2f8fbf"));
  ShellRun run(dir / "themes");
  ASSERT_TRUE(run.until([&] { return run.be.saw(run.be.buttons, "Install"); }))
      << joined(run.be.buttons);
  run.be.type["Theme document (a file)"] = "\"" + from.string() + "\""; // as Windows copies a path
  run.frames(4);
  run.press("Install");
  ASSERT_TRUE(run.until([&] { return run.be.saw(run.be.buttons, "Harbour"); })) << run.result();
  EXPECT_NE(run.result().find("Installed Harbour"), std::string::npos) << run.result();
  EXPECT_EQ(run.be.last.theme, "default") << "installed, not picked";
  EXPECT_EQ(run.at("shell.appearance.path"), "");
  run.press("Harbour");
  EXPECT_EQ(run.role(UiRole::accent), "#2f8fbf");

  write_doc(dir, "from/harbour.ari", theme_doc("Harbour", "#40c080"));
  run.be.type["Theme document (a file)"] = from.string();
  run.frames(4);
  run.press("Install");
  EXPECT_NE(run.result().find("installed already"), std::string::npos) << run.result();
  EXPECT_EQ(run.role(UiRole::accent), "#2f8fbf");
  run.press("Replace");
  ASSERT_TRUE(run.until([&] { return run.role(UiRole::accent) == "#40c080"; })) << run.result();
  EXPECT_FALSE(run.be.saw(run.be.buttons, "Replace"));

  run.be.type["Theme document (a file)"] =
      write_doc(dir, "from/notes.ari", std::string(kMeta) + "root:\n  - text: hi\n").string();
  run.frames(4);
  run.press("Install");
  EXPECT_NE(run.result().find("Not installed:"), std::string::npos) << run.result();
}

// A theme document opened as an application is offered for installing and mounts nothing; one an
// application's own mounts: opens is refused, and no application calls the verb.
TEST(AppearanceInstall, OpeningAThemeInTheShellOffersIt) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_install_offer");
  const fs::path look = write_doc(dir, "from/harbour.ari", theme_doc("Harbour", "#2f8fbf"));
  ShellRun run(dir / "themes");
  put(run.app, "ui.t.tree.settings.open", "0");
  run.frames(6);
  EXPECT_FALSE(run.be.saw(run.be.windows, "Settings"));
  run.art.run_program("(app-open \"" + look.generic_string() + "\")", [](const std::string &) {});
  ASSERT_TRUE(run.until([&] { return run.be.saw(run.be.windows, "Settings"); }))
      << run.mirror("offer");
  EXPECT_TRUE(run.says("A theme was opened.")) << joined(run.be.texts);
  EXPECT_EQ(fs::path(run.at("shell.appearance.path")).filename(), "harbour.ari");
  EXPECT_EQ(run.mirror("offer"), "") << "taken";
  EXPECT_TRUE(run.art.runtime().mounts().empty()) << "nothing mounted";
  run.frames(4);
  const cvc::state *apps = cvc::state::instance(run.app).findDescendant("ui.t.shell.apps");
  EXPECT_TRUE(!apps || const_cast<cvc::state *>(apps)->childNames().empty()) << "its entry went";
  run.press("Install");
  ASSERT_TRUE(run.until([&] { return run.be.saw(run.be.buttons, "Harbour"); })) << run.result();
  EXPECT_FALSE(run.says("A theme was opened."));

  const fs::path sneaky =
      write_doc(dir, "sneaky.ari",
                "meta: { name: Sneaky, min_libcvc: \"0.0.0\" }\n"
                "on_tick: |\n"
                "  (state-set \"said\" (try (begin (appearance-install \"" +
                    look.generic_string() +
                    "\" #t) \"installed\") (catch (PermissionError e) \"refused\")))\n"
                    "root:\n  - text: hi\n  - mounts: apps\n");
  put(run.app, "ui.t.shell.apps.sneaky.catalog", "1");
  put(run.app, "ui.t.includes.sneaky.apps.look.uri", look.generic_string());
  put(run.app, "ui.t.shell.apps.sneaky.uri", sneaky.generic_string());
  ASSERT_TRUE(run.until([&] { return run.at("includes.sneaky.said") != ""; }))
      << run.at("shell.apps.sneaky.status") << run.at("shell.apps.sneaky.error") << run.result();
  EXPECT_EQ(run.at("includes.sneaky.said"), "refused");
  ASSERT_TRUE(run.until([&] { return run.at("includes.sneaky.apps.look.status") == "refused"; }))
      << run.at("includes.sneaky.apps.look.status");
  EXPECT_NE(run.at("includes.sneaky.apps.look.error").find("a theme, not an application"),
            std::string::npos)
      << run.at("includes.sneaky.apps.look.error");
}

// Two shells, each with its own themes folder: what one installs the other does not see.
TEST(AppearanceInstall, TwoAppsInstallApart) {
  SKIP_WITHOUT_YAML();
  const TempPath dir("ariadne_install_two");
  const fs::path from = write_doc(dir, "from/harbour.ari", theme_doc("Harbour", "#2f8fbf"));
  ShellRun a(dir / "a"), b(dir / "b");
  a.be.type["Theme document (a file)"] = from.string();
  a.frames(8);
  b.frames(8);
  a.press("Install");
  ASSERT_TRUE(a.until([&] { return a.be.saw(a.be.buttons, "Harbour"); })) << a.result();
  b.frames(8);
  EXPECT_FALSE(b.be.saw(b.be.buttons, "Harbour"));
  EXPECT_TRUE(tree_of(dir / "b").empty());
}
