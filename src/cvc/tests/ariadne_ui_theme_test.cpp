// UI themes, the model (docs/roadmap/ARIADNE_THEMES.md, TH1; inc/cvc/ariadne/ui_theme.h): theme
// documents read and never run, their caps, bases, derivation, resolving, contrast (section 9)
// and the terminal mappings, and two apps resolving themes on two threads.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/fmt.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/term_appearance.h>
#include <cvc/ariadne/ui_theme.h>
#include <cvc/ariadne/uri.h>
#include <cvc/core/app.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace cvc::ariadne;
namespace fs = std::filesystem;

namespace cvc {
namespace ariadne {
// gtest prints these by name.
void PrintTo(const UiColor &c, std::ostream *os) { *os << c.hex(); }
void PrintTo(const TermColor &c, std::ostream *os) {
  if (c.kind == TermColor::Kind::terminal)
    *os << "terminal's own";
  else if (c.kind == TermColor::Kind::index)
    *os << "index " << c.index;
  else
    *os << c.rgb.hex();
}
} // namespace ariadne
} // namespace cvc

namespace {

const fs::path kSource = CVC_UI_THEME_TEST_SOURCE_DIR;
const fs::path kThemes = kSource / "src/cvc/ariadne/themes";

#define SKIP_WITHOUT_YAML()                                                                        \
  if (!have_yaml())                                                                                \
  GTEST_SKIP() << "libcvc built without yaml-cpp: it reads no theme documents"

std::string read_file(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

UiColor hex(const char *s) {
  UiColor c;
  EXPECT_TRUE(parse_ui_color(s, c)) << s;
  return c;
}

bool has(const std::vector<std::string> &warnings, const std::string &needle) {
  return std::any_of(warnings.begin(), warnings.end(),
                     [&](const std::string &w) { return w.find(needle) != std::string::npos; });
}

std::string all(const std::vector<std::string> &warnings) {
  std::string s;
  for (const std::string &w : warnings)
    s += "\n  " + w;
  return s;
}

// A theme document's text: `meta:` and the `theme:` block given.
std::string doc(const std::string &theme,
                const std::string &meta = "{ name: T, min_libcvc: 4.0.0 }") {
  return "meta: " + meta + "\ntheme:\n" + theme;
}

// The four required roles, dark, as a theme: block's variants.
const std::string kFour = R"(  variants:
    dark:
      colors: { background: "#0f1419", surface: "#171e26", text: "#d9e1ea", accent: "#6aaef0" }
)";

// Themes served from memory as cvc://themes/<id>.ari, each read counted; the built-in `default`
// is among them, from the source tree. A base is looked up among them.
struct MemoryThemes {
  std::map<std::string, std::string> docs; // id -> text
  std::atomic<int> reads{0};
};

std::shared_ptr<MemoryThemes> serve(cvc::app &app) {
  auto m = std::make_shared<MemoryThemes>();
  m->docs["default"] = read_file(kThemes / "default.ari");
  register_uri_handler(app, "cvc", UriLocalHandler([m](const Uri &u, const std::string &) {
                         ++m->reads;
                         UriResult r;
                         const std::string id = fs::path(u.path).stem().string();
                         const auto it = m->docs.find(id);
                         if (u.path.rfind("themes/", 0) != 0 || it == m->docs.end()) {
                           r.error = "no such theme: " + u.raw;
                           return r;
                         }
                         r.ok = true;
                         r.content = it->second;
                         r.canonical = u.raw;
                         return r;
                       }));
  return m;
}

UiThemeLookup lookup_in(const std::shared_ptr<MemoryThemes> &m) {
  return [m](const std::string &id) -> std::optional<UiThemeSource> {
    if (!m->docs.count(id))
      return std::nullopt;
    return UiThemeSource{"cvc://themes/" + id + ".ari", is_builtin_ui_theme(id)};
  };
}

// The built-ins, from the source tree.
void serve_builtins(cvc::app &app) {
  register_cvc_uri_handler(app, {(kSource / "src/cvc/ariadne").string()});
}

UiThemeLookup builtin_lookup() {
  return [](const std::string &id) -> std::optional<UiThemeSource> {
    if (!is_builtin_ui_theme(id))
      return std::nullopt;
    return UiThemeSource{"cvc://themes/" + id + ".ari", true};
  };
}

UiThemeRead read_builtin(cvc::app &app, const std::string &id) {
  UiThemeReadOptions opt;
  opt.builtin = true;
  return resolve_ui_theme_bases(app, read_ui_theme(app, "cvc://themes/" + id + ".ari", opt),
                                builtin_lookup());
}

UiThemeRead read_memory(cvc::app &app, const std::shared_ptr<MemoryThemes> &m,
                        const std::string &id) {
  return resolve_ui_theme_bases(app, read_ui_theme(app, "cvc://themes/" + id + ".ari"),
                                lookup_in(m));
}

UiColor role(const UiThemeVariant &v, UiRole r) {
  const auto &c = v.colors[static_cast<std::size_t>(r)];
  return c ? *c : UiColor{1, 2, 3, 4}; // a colour no test expects
}

} // namespace

// ---- 1. reading ---------------------------------------------------------------------------------

TEST(UiThemeRead, EachKeyOfAppendixA) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  const std::string dir = (fs::temp_directory_path() / "harbour").generic_string();
  const auto in_dir = [&](const char *rel) {
    return (fs::path(dir) / rel).lexically_normal().generic_string();
  };
  const std::string text = R"(meta:
  name: Harbour
  description: Every key of the theme block
  author: libcvc tests
  version: "1.2"
  min_libcvc: 4.0.0
  icons:
    - { src: media/small.png, size: 32 }
    - { src: media/thumb.png, size: 160 }
theme:
  license: CC-BY-4.0
  credits:
    - { file: media/dusk.jpg, author: libcvc, license: CC0-1.0, source: drawn }
  default_variant: light
  metrics: { window_rounding: 99, control_rounding: 4, window_border: 1, control_border: 2,
             window_padding: [8, 40], control_padding: [6, 3], spacing: [8, 4],
             inner_spacing: [4, 4], indent: 20, scrollbar: 2 }
  fonts:
    ui: { family: DejaVu Sans, size: 15, weight: 500,
          files: { regular: fonts/r.ttf, bold: fonts/b.ttf, italic: fonts/i.ttf,
                   bold_italic: fonts/bi.ttf } }
    mono: { family: DejaVu Sans Mono, size: 14 }
  imgui: { colors: { WindowBg: "#10203040" } }
  variants:
    dark:
      colors: { background: "#0b0f18", surface: "#141b26", text: "#d8dee9", accent: "#5aa9e6",
                warning: "#e0b050" }
      metrics: { window_rounding: 2 }
      fonts: { mono: { size: 13 } }
      main_window:
        show: image
        image: { src: media/dusk.jpg, fit: stretch }
        color: "#0b0f18"
        gradient: { angle: 90, colors: ["#000000", { color: "#ffffff", at: 0.25 }] }
      terminal:
        ansi: { accent: bright_blue, code: "235", text: default }
        palette: { foreground: "#d8dee9", background: "#0b0f18", cursor: "#5aa9e6",
                   colors: ["#000000", "#cd0000", "#00cd00", "#cdcd00", "#0000ee", "#cd00cd",
                            "#00cdcd", "#e5e5e5", "#7f7f7f", "#ff0000", "#00ff00", "#ffff00",
                            "#5c5cff", "#ff00ff", "#00ffff", "#ffffff"] }
        frame: light
        frame_focused: double
      canvas: { ink: "#d8dee9", paper: "#0b0f18cc" }
    light:
      colors: { background: "#e9eef4", surface: "#fbfcfd", text: "#1d2733", accent: "#1f6fb2" }
      main_window:
        show: video
        video: { src: media/noon.webm, fit: cover, loop: false, muted: true }
)";
  const UiThemeRead r = read_ui_theme_text(app, text, "harbour", dir);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << all(r.warnings);
  const UiTheme &t = r.theme;
  EXPECT_EQ(t.id, "harbour");
  EXPECT_EQ(t.name, "Harbour");
  EXPECT_EQ(t.description, "Every key of the theme block");
  EXPECT_EQ(t.author, "libcvc tests");
  EXPECT_EQ(t.version, "1.2");
  EXPECT_EQ(t.thumbnail, in_dir("media/thumb.png")); // the largest icon
  EXPECT_EQ(t.license, "CC-BY-4.0");
  ASSERT_EQ(t.credits.size(), 1u);
  EXPECT_EQ(t.credits[0].file, "media/dusk.jpg");
  EXPECT_EQ(t.credits[0].author, "libcvc");
  EXPECT_EQ(t.credits[0].license, "CC0-1.0");
  EXPECT_EQ(t.credits[0].source, "drawn");
  EXPECT_FALSE(t.native);
  EXPECT_TRUE(t.base.empty());
  ASSERT_TRUE(t.default_variant.has_value());
  EXPECT_EQ(*t.default_variant, UiVariant::light);
  EXPECT_EQ(t.first_variant(), UiVariant::light);
  // metrics, each clamped to its range (3.4)
  EXPECT_EQ(t.metrics.window_rounding, 16.0f);
  EXPECT_EQ(t.metrics.control_rounding, 4.0f);
  EXPECT_EQ(t.metrics.window_border, 1.0f);
  EXPECT_EQ(t.metrics.control_border, 2.0f);
  EXPECT_EQ(t.metrics.indent, 20.0f);
  EXPECT_EQ(t.metrics.scrollbar, 6.0f);
  EXPECT_EQ(t.metrics.window_padding, (std::array<float, 2>{8, 32}));
  EXPECT_EQ(t.metrics.control_padding, (std::array<float, 2>{6, 3}));
  EXPECT_EQ(t.metrics.spacing, (std::array<float, 2>{8, 4}));
  EXPECT_EQ(t.metrics.inner_spacing, (std::array<float, 2>{4, 4}));
  // fonts, their files inside the theme
  EXPECT_EQ(t.fonts.ui.family, "DejaVu Sans");
  EXPECT_EQ(t.fonts.ui.size, 15.0f);
  EXPECT_EQ(t.fonts.ui.weight, 500);
  EXPECT_EQ(t.fonts.ui.regular, in_dir("fonts/r.ttf"));
  EXPECT_EQ(t.fonts.ui.bold, in_dir("fonts/b.ttf"));
  EXPECT_EQ(t.fonts.ui.italic, in_dir("fonts/i.ttf"));
  EXPECT_EQ(t.fonts.ui.bold_italic, in_dir("fonts/bi.ttf"));
  EXPECT_EQ(t.fonts.mono.family, "DejaVu Sans Mono");
  EXPECT_EQ(t.fonts.mono.size, 14.0f);
  ASSERT_EQ(t.imgui.count("WindowBg"), 1u);
  EXPECT_EQ(t.imgui.at("WindowBg"), (UiColor{0x10, 0x20, 0x30, 0x40}));
  // the dark variant
  ASSERT_TRUE(t.dark && t.light);
  const UiThemeVariant &d = *t.dark;
  EXPECT_EQ(role(d, UiRole::background), hex("#0b0f18"));
  EXPECT_EQ(role(d, UiRole::surface), hex("#141b26"));
  EXPECT_EQ(role(d, UiRole::text), hex("#d8dee9"));
  EXPECT_EQ(role(d, UiRole::accent), hex("#5aa9e6"));
  EXPECT_EQ(role(d, UiRole::warning), hex("#e0b050"));
  EXPECT_FALSE(d.colors[static_cast<std::size_t>(UiRole::muted)].has_value());
  EXPECT_EQ(d.metrics.window_rounding, 2.0f);
  EXPECT_EQ(d.fonts.mono.size, 13.0f);
  EXPECT_EQ(d.main_window.at("show"), "image");
  EXPECT_EQ(d.main_window.at("image.src"), in_dir("media/dusk.jpg"));
  EXPECT_EQ(d.main_window.at("image.fit"), "fill"); // stretch is fill
  EXPECT_EQ(d.main_window.at("color"), "#0b0f18");
  EXPECT_EQ(std::stod(d.main_window.at("gradient.angle")), 90.0);
  EXPECT_EQ(d.main_window.at("gradient.colors.0"), "#000000");
  EXPECT_EQ(d.main_window.at("gradient.colors.1"), "#ffffff");
  EXPECT_EQ(std::stod(d.main_window.at("gradient.at.0")), -1.0); // spread evenly
  EXPECT_EQ(std::stod(d.main_window.at("gradient.at.1")), 0.25);
  EXPECT_EQ(d.terminal.ansi.at(UiRole::accent), (TermColor{TermColor::Kind::index, 12, {}}));
  EXPECT_EQ(d.terminal.ansi.at(UiRole::code), (TermColor{TermColor::Kind::index, 235, {}}));
  EXPECT_EQ(d.terminal.ansi.at(UiRole::text), TermColor{});
  ASSERT_TRUE(d.terminal.has_palette);
  EXPECT_EQ(d.terminal.cursor, hex("#5aa9e6"));
  EXPECT_EQ(d.terminal.palette[4], hex("#0000ee"));
  EXPECT_EQ(d.terminal.palette[15], hex("#ffffff"));
  EXPECT_EQ(d.terminal.frame, "light");
  EXPECT_EQ(d.terminal.frame_focused, "double");
  EXPECT_EQ(d.canvas.ink, hex("#d8dee9"));
  EXPECT_EQ(d.canvas.paper, hex("#0b0f18cc"));
  // the light variant
  const UiThemeVariant &l = *t.light;
  EXPECT_EQ(role(l, UiRole::accent), hex("#1f6fb2"));
  EXPECT_EQ(l.main_window.at("show"), "video");
  EXPECT_EQ(l.main_window.at("video.src"), in_dir("media/noon.webm"));
  EXPECT_EQ(l.main_window.at("video.fit"), "cover");
  EXPECT_EQ(l.main_window.at("video.loop"), "false");
  EXPECT_EQ(l.main_window.at("video.muted"), "true");
}

TEST(UiThemeRead, NameAndId) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  const UiThemeRead named = read_ui_theme_text(app, doc(kFour), "harbour");
  ASSERT_TRUE(named.ok) << named.error;
  EXPECT_EQ(named.theme.name, "T");
  const UiThemeRead unnamed =
      read_ui_theme_text(app, doc(kFour, "{ min_libcvc: 4.0.0 }"), "harbour");
  ASSERT_TRUE(unnamed.ok) << unnamed.error;
  EXPECT_EQ(unnamed.theme.name, "harbour"); // the id, when meta: has no name
  EXPECT_EQ(ui_theme_id_for("themes/slate.ari"), "slate");
  EXPECT_EQ(ui_theme_id_for("C:/Users/me/cvc/themes/harbour/theme.ari"), "harbour");
  EXPECT_EQ(ui_theme_id_for("cvc://themes/sand.ari"), "sand");
  EXPECT_TRUE(valid_ui_theme_id("my_slate-2"));
  EXPECT_FALSE(valid_ui_theme_id(""));
  EXPECT_FALSE(valid_ui_theme_id("Slate"));
  EXPECT_FALSE(valid_ui_theme_id("a.b"));
  EXPECT_FALSE(valid_ui_theme_id(std::string(65, 'a')));
  EXPECT_TRUE(valid_ui_theme_id(std::string(64, 'a')));
  EXPECT_FALSE(read_ui_theme_text(app, doc(kFour), "Not An Id").ok);

  // a lone file's stem, and a directory's name for <id>/theme.ari
  const fs::path tmp =
      fs::temp_directory_path() /
      ("cvc_ui_theme_id_" +
       std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
  fs::create_directories(tmp / "harbour");
  std::ofstream(tmp / "lone.ari", std::ios::binary) << doc(kFour);
  std::ofstream(tmp / "harbour" / "theme.ari", std::ios::binary) << doc(kFour);
  const UiThemeRead lone = read_ui_theme(app, (tmp / "lone.ari").generic_string());
  const UiThemeRead dir = read_ui_theme(app, (tmp / "harbour" / "theme.ari").generic_string());
  EXPECT_TRUE(lone.ok) << lone.error;
  EXPECT_TRUE(dir.ok) << dir.error;
  EXPECT_EQ(lone.theme.id, "lone");
  EXPECT_EQ(dir.theme.id, "harbour");
  EXPECT_TRUE(fs::equivalent(fs::path(dir.theme.dir), tmp / "harbour")) << dir.theme.dir;
  std::error_code ec;
  fs::remove_all(tmp, ec);
}

TEST(UiThemeRead, AnUnknownRoleWarnsAndIsSkipped) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  const UiThemeRead r = read_ui_theme_text(app, doc(R"(  variants:
    dark:
      colors: { background: "#000000", surface: "#111111", text: "#ffffff", accent: "#4296fa",
                sparkle: "#ff00ff" }
)"),
                                           "t");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(has(r.warnings, "sparkle")) << all(r.warnings);
  EXPECT_EQ(r.warnings.size(), 1u) << all(r.warnings);
  EXPECT_FALSE(ui_role_from_name("sparkle").has_value());
}

TEST(UiThemeRead, ExpressionsAreRefused) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  const UiThemeRead paren = read_ui_theme_text(app, doc(R"y(  variants:
    dark:
      colors: { background: "#000000", surface: "#111111", text: "#ffffff",
                accent: "(rgb 1 0 0)" }
)y"),
                                               "t");
  EXPECT_FALSE(paren.ok);
  EXPECT_NE(paren.error.find("starts with '('"), std::string::npos) << paren.error;
  const UiThemeRead clew = read_ui_theme_text(app, doc(R"y(  variants:
    dark:
      colors: { background: "#000000", surface: "#111111", text: "#ffffff",
                accent: !clew "rgb(1, 0, 0)" }
)y"),
                                              "t");
  EXPECT_FALSE(clew.ok);
  EXPECT_NE(clew.error.find("!clew"), std::string::npos) << clew.error;
  EXPECT_EQ(clew.theme.id, "default"); // what a host draws instead
}

TEST(UiThemeRead, EachCapRefuses) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  const auto refused = [&](const std::string &text, const char *why) {
    const UiThemeRead r = read_ui_theme_text(app, text, "t");
    EXPECT_FALSE(r.ok) << why;
    EXPECT_NE(r.error.find(why), std::string::npos) << r.error;
  };
  // a 257 KiB file (256 KiB reads)
  const std::string pad = "# " + std::string(1022, 'x') + "\n";
  std::string big = doc(kFour);
  while (big.size() <= 256 * 1024)
    big += pad;
  refused(big, "larger than 256 KiB");
  big.resize(256 * 1024);
  big.resize(big.rfind('\n') + 1);
  EXPECT_TRUE(read_ui_theme_text(app, big, "t").ok);
  // 4097 nodes and more, reached through aliases
  const std::string aliases = R"(x-a: &a [1, 1, 1, 1, 1, 1, 1, 1]
x-b: &b [*a, *a, *a, *a, *a, *a, *a, *a]
x-c: &c [*b, *b, *b, *b, *b, *b, *b, *b]
)";
  EXPECT_TRUE(read_ui_theme_text(app, aliases + doc(kFour), "t").ok);
  refused(aliases + "x-d: [*c, *c, *c, *c, *c, *c, *c, *c]\n" + doc(kFour), "4096 YAML nodes");
  // a 65th role (64 read)
  std::string roles = R"(  variants:
    dark:
      colors:
        background: "#000000"
        surface: "#111111"
        text: "#ffffff"
        accent: "#4296fa"
)";
  for (int i = 0; i < 60; ++i)
    roles += "        x-r" + std::to_string(i) + ": \"#000000\"\n";
  EXPECT_TRUE(read_ui_theme_text(app, doc(roles), "t").ok);
  refused(doc(roles + "        x-r60: \"#000000\"\n"), "more than 64 roles");
  // a 2 KiB string (1 KiB reads), in theme: and in meta:
  EXPECT_TRUE(
      read_ui_theme_text(app, doc("  license: " + std::string(1024, 'a') + "\n" + kFour), "t").ok);
  refused(doc("  license: " + std::string(2048, 'a') + "\n" + kFour), "longer than 1024 bytes");
  refused(doc(kFour, "{ name: " + std::string(2048, 'a') + ", min_libcvc: 4.0.0 }"),
          "longer than 1024 bytes");
  // a depth of 7 (6 reads)
  EXPECT_TRUE(
      read_ui_theme_text(app, doc("  x-a: {b: {c: {d: {e: {f: {g: 1}}}}}}\n" + kFour), "t").ok);
  refused(doc("  x-a: {b: {c: {d: {e: {f: {g: {h: 1}}}}}}}\n" + kFour), "nests deeper than 6");
}

TEST(UiThemeRead, ABuiltinsIdIsReserved) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  for (const std::string &id : builtin_ui_theme_ids()) {
    const UiThemeRead r = read_ui_theme_text(app, doc(kFour), id);
    EXPECT_FALSE(r.ok) << id;
    EXPECT_NE(r.error.find("built-in"), std::string::npos) << r.error;
    EXPECT_TRUE(read_ui_theme_text(app, doc(kFour), id, "", true).ok) << id;
  }
  EXPECT_EQ(builtin_ui_theme_ids(),
            (std::vector<std::string>{"default", "high_contrast", "slate", "sand"}));
  // native: is a built-in's alone
  const UiThemeRead n = read_ui_theme_text(app, doc("  native: true\n" + kFour), "mine");
  ASSERT_TRUE(n.ok) << n.error;
  EXPECT_FALSE(n.theme.native);
  EXPECT_TRUE(has(n.warnings, "native")) << all(n.warnings);
}

TEST(UiThemeRead, ADocumentWithAnotherBlockIsNoTheme) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  for (const char *other : {"init: (state-set \"x\" 1)\n", "root: [ { text: hi } ]\n"}) {
    const UiThemeRead r = read_ui_theme_text(app, other + doc(kFour), "t");
    EXPECT_FALSE(r.ok) << other;
    EXPECT_NE(r.error.find("no theme"), std::string::npos) << r.error;
  }
  EXPECT_FALSE(read_ui_theme_text(app, "meta: { name: T, min_libcvc: 4.0.0 }\n", "t").ok);
  EXPECT_FALSE(read_ui_theme_text(app, "- a list\n", "t").ok);
  EXPECT_FALSE(read_ui_theme_text(app, "meta: [unclosed\n", "t").ok);
  // a variant without its required roles, and no variant at all
  EXPECT_FALSE(
      read_ui_theme_text(app, doc("  variants: { dark: { colors: { text: \"#ffffff\" } } }\n"), "t")
          .ok);
  EXPECT_FALSE(read_ui_theme_text(app, doc("  license: MIT\n"), "t").ok);
  // ...and the loader ignores a theme: block in any other document, with a warning (Q15)
  const LoadResult l = load_string(
      app, "meta: { name: D, min_libcvc: 4.0.0 }\nroot: [ { text: hi } ]\ntheme:\n" + kFour);
  EXPECT_TRUE(has(l.warnings, "theme:")) << all(l.warnings);
  const LoadResult alone = load_string(app, doc(kFour));
  EXPECT_FALSE(has(alone.warnings, "theme:")) << all(alone.warnings);
}

// A dsl: line is no block (spec §8.1): `ari fmt --to clew` writes it into every document, and a
// built-in converted so reads as the same theme and still loads as a theme document.
TEST(UiThemeRead, ADslLineIsNoBlock) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  serve_builtins(app);
  const auto same_look = [](const UiTheme &a, const UiTheme &b) {
    for (UiMode m : {UiMode::dark, UiMode::light}) {
      const UiLook x = resolve_ui_look(a, m, {}, {}), y = resolve_ui_look(b, m, {}, {});
      if (x.variant != y.variant || x.roles != y.roles || x.ansi != y.ansi ||
          x.main_window != y.main_window || x.imgui != y.imgui || !(x.ink == y.ink) ||
          !(x.paper == y.paper))
        return false;
    }
    return true;
  };
  for (const std::string &id : builtin_ui_theme_ids()) {
    const fs::path file = kThemes / (id + ".ari");
    const std::string text = read_file(file), dir = file.parent_path().string();
    fmt_options to_clew;
    to_clew.to = fmt_to::clew;
    const fmt_result clew = format_document(text, to_clew, id + ".ari");
    ASSERT_TRUE(clew.error.empty()) << id << ": " << clew.error;
    EXPECT_NE(clew.text.find("dsl: clew"), std::string::npos) << id;
    const UiThemeRead was = read_ui_theme_text(app, text, id, dir, true);
    const UiThemeRead now = read_ui_theme_text(app, clew.text, id, dir, true);
    ASSERT_TRUE(was.ok) << id << ": " << was.error;
    ASSERT_TRUE(now.ok) << id << ": " << now.error;
    EXPECT_EQ(now.warnings.size(), was.warnings.size()) << id << all(now.warnings);
    EXPECT_EQ(now.theme.name, was.theme.name) << id;
    EXPECT_EQ(now.theme.base, was.theme.base) << id;
    EXPECT_EQ(now.theme.native, was.theme.native) << id;
    EXPECT_TRUE(same_look(now.theme, was.theme)) << id;
    // ...and the loader still takes it for a theme document: no warning about its theme:
    const LoadResult l = load_string(app, clew.text);
    EXPECT_FALSE(has(l.warnings, "theme:")) << id << all(l.warnings);
  }
  // Either value reads; any other refuses the theme, as it refuses a load.
  EXPECT_TRUE(read_ui_theme_text(app, "dsl: sexp\n" + doc(kFour), "t").ok);
  for (const char *bad : {"dsl: lisp\n", "dsl: [clew]\n"}) {
    const UiThemeRead r = read_ui_theme_text(app, bad + doc(kFour), "t");
    EXPECT_FALSE(r.ok) << bad;
    EXPECT_NE(r.error.find("dsl:"), std::string::npos) << r.error;
  }
}

TEST(UiThemeRead, TheVersionGate) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  const UiThemeRead later =
      read_ui_theme_text(app, doc(kFour, "{ name: T, min_libcvc: 999.0.0 }"), "t");
  EXPECT_FALSE(later.ok);
  EXPECT_NE(later.error.find("999.0.0"), std::string::npos) << later.error;
  EXPECT_FALSE(
      read_ui_theme_text(app, doc(kFour, "{ name: T, min_libcvc: 4.0.0, schema: 2 }"), "t").ok);
}

TEST(UiThemeRead, MediaStayInsideTheTheme) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  const std::string dir = (fs::temp_directory_path() / "harbour").generic_string();
  const auto with_image = [&](const std::string &src) {
    return read_ui_theme_text(
        app, doc(kFour + "      main_window: { show: image, image: \"" + src + "\" }\n"), "harbour",
        dir);
  };
  EXPECT_TRUE(with_image("media/a.png").ok);
  EXPECT_TRUE(with_image("./media/../a.png").ok);
  for (const char *out : {"../a.png", "media/../../a.png", "/etc/a.png", "C:/a.png", "C:a.png",
                          "https://example.org/a.png"}) {
    const UiThemeRead r = with_image(out);
    EXPECT_FALSE(r.ok) << out;
    EXPECT_NE(r.error.find("leaves the theme's directory"), std::string::npos) << r.error;
  }
  const UiThemeRead icon = read_ui_theme_text(
      app, doc(kFour, "{ name: T, min_libcvc: 4.0.0, icons: [../x.png] }"), "harbour", dir);
  EXPECT_FALSE(icon.ok);
  const UiThemeRead font = read_ui_theme_text(
      app, doc("  fonts: { ui: { files: { regular: /x.ttf } } }\n" + kFour), "harbour", dir);
  EXPECT_FALSE(font.ok);
}

// ---- 2. read, never run -------------------------------------------------------------------------

TEST(UiThemeReadNeverRun, ReadsNothingButTheDocumentAndItsBase) {
  SKIP_WITHOUT_YAML();
  cvc::app app; // no Runtime, no state: a theme needs neither
  auto m = serve(app);
  m->docs["lone"] = doc(kFour);
  m->docs["over"] =
      doc("  base: lone\n  variants: { dark: { colors: { accent: \"#e07a5f\" } } }\n");
  const UiThemeRead lone = read_memory(app, m, "lone");
  ASSERT_TRUE(lone.ok) << lone.error;
  EXPECT_EQ(m->reads.load(), 1);
  m->reads = 0;
  const UiThemeRead over = read_memory(app, m, "over");
  ASSERT_TRUE(over.ok) << over.error;
  EXPECT_EQ(m->reads.load(), 2);
  // an http(s) theme is refused before anything is fetched (Q16)
  std::atomic<int> fetched{0};
  register_uri_handler(app, "https", UriLocalHandler([&](const Uri &, const std::string &) {
                         ++fetched;
                         return UriResult{};
                       }));
  const UiThemeRead web = read_ui_theme(app, "https://example.org/theme.ari");
  EXPECT_FALSE(web.ok);
  EXPECT_EQ(fetched.load(), 0);
}

TEST(UiThemeReadNeverRun, EveryBuiltinIsValidAndReadsCleanly) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  serve_builtins(app);
  for (const std::string &id : builtin_ui_theme_ids()) {
    if (have_jsonschema()) {
      const ValidationResult v = validate_file(app, (kThemes / (id + ".ari")).string());
      EXPECT_TRUE(v.error.empty()) << id << ": " << v.error;
      for (const SchemaIssue &i : v.issues)
        ADD_FAILURE() << id << ": " << i.text();
    }
    const UiThemeRead r = read_builtin(app, id);
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.warnings.empty()) << id << all(r.warnings);
    EXPECT_EQ(r.theme.id, id);
    EXPECT_TRUE(r.theme.dark && r.theme.light) << id << ": dark and light (7.1)";
    EXPECT_EQ(r.theme.native, id == "default") << id;
    EXPECT_FALSE(r.theme.name.empty());
    // and a user's copy under a built-in's name is refused
    EXPECT_FALSE(read_ui_theme(app, (kThemes / (id + ".ari")).string()).ok) << id;
  }
}

// ---- 3. bases (Q17) -----------------------------------------------------------------------------

TEST(UiThemeBases, AChainOfFourReadsAndAFifthIsRefused) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  auto m = serve(app);
  // t0 on t1 on ... on t4: four bases; u0 on ... on u5: five
  for (int i = 0; i < 4; ++i)
    m->docs["t" + std::to_string(i)] = doc("  base: t" + std::to_string(i + 1) + "\n");
  m->docs["t4"] = doc(kFour);
  for (int i = 0; i < 5; ++i)
    m->docs["u" + std::to_string(i)] = doc("  base: u" + std::to_string(i + 1) + "\n");
  m->docs["u5"] = doc(kFour);
  const UiThemeRead four = read_memory(app, m, "t0");
  ASSERT_TRUE(four.ok) << four.error;
  EXPECT_EQ(role(*four.theme.dark, UiRole::accent), hex("#6aaef0"));
  EXPECT_EQ(four.theme.id, "t0");
  const UiThemeRead five = read_memory(app, m, "u0");
  EXPECT_FALSE(five.ok);
  EXPECT_NE(five.error.find("more than 4"), std::string::npos) << five.error;
  EXPECT_EQ(five.theme.id, "default");
}

TEST(UiThemeBases, ACycleIsRefused) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  auto m = serve(app);
  m->docs["a"] = doc("  base: b\n" + kFour);
  m->docs["b"] = doc("  base: a\n" + kFour);
  const UiThemeRead r = read_memory(app, m, "a");
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("cycle"), std::string::npos) << r.error;
  EXPECT_FALSE(read_ui_theme_text(app, doc("  base: self\n" + kFour), "self").ok);
}

TEST(UiThemeBases, AMissingBaseWarns) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  auto m = serve(app);
  m->docs["whole"] = doc("  base: gone\n" + kFour);
  m->docs["part"] =
      doc("  base: gone\n  variants: { dark: { colors: { accent: \"#e07a5f\" } } }\n");
  const UiThemeRead whole = read_memory(app, m, "whole");
  ASSERT_TRUE(whole.ok) << whole.error; // it gives the four required roles
  EXPECT_TRUE(has(whole.warnings, "'gone' is not installed")) << all(whole.warnings);
  const UiThemeRead part = read_memory(app, m, "part");
  EXPECT_FALSE(part.ok);
  EXPECT_TRUE(has(part.warnings, "'gone' is not installed")) << all(part.warnings);
  EXPECT_EQ(part.theme.id, "default"); // resolved as default
}

TEST(UiThemeBases, TheDocumentsValuesWinKeyByKey) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  auto m = serve(app);
  m->docs["under"] = doc(R"(  default_variant: light
  metrics: { window_rounding: 9, control_rounding: 5 }
  fonts: { ui: { family: Under, size: 14 } }
  variants:
    dark:
      colors: { background: "#0f1419", surface: "#171e26", text: "#d9e1ea", accent: "#6aaef0",
                border: "#123456" }
      terminal: { ansi: { link: red, code: "236" }, frame: heavy }
    light:
      colors: { background: "#ffffff", surface: "#ffffff", text: "#000000", accent: "#003c9e" }
)");
  m->docs["over"] = doc(R"(  base: under
  metrics: { window_rounding: 3 }
  fonts: { ui: { size: 18 } }
  variants:
    dark:
      colors: { accent: "#ff0000" }
      terminal: { ansi: { link: blue } }
)");
  const UiThemeRead r = read_memory(app, m, "over");
  ASSERT_TRUE(r.ok) << r.error;
  const UiTheme &t = r.theme;
  EXPECT_EQ(t.id, "over");
  EXPECT_EQ(t.base, "under");
  EXPECT_EQ(t.default_variant, UiVariant::light);
  EXPECT_EQ(t.metrics.window_rounding, 3.0f);
  EXPECT_EQ(t.metrics.control_rounding, 5.0f);
  EXPECT_EQ(t.fonts.ui.family, "Under");
  EXPECT_EQ(t.fonts.ui.size, 18.0f);
  EXPECT_EQ(role(*t.dark, UiRole::accent), hex("#ff0000"));
  EXPECT_EQ(role(*t.dark, UiRole::border), hex("#123456"));
  EXPECT_EQ(role(*t.dark, UiRole::text), hex("#d9e1ea"));
  EXPECT_EQ(t.dark->terminal.ansi.at(UiRole::link), (TermColor{TermColor::Kind::index, 4, {}}));
  EXPECT_EQ(t.dark->terminal.ansi.at(UiRole::code), (TermColor{TermColor::Kind::index, 236, {}}));
  EXPECT_EQ(t.dark->terminal.frame, "heavy");
  EXPECT_EQ(role(*t.light, UiRole::accent), hex("#003c9e"));
  EXPECT_FALSE(t.native);
  EXPECT_TRUE(t.dark->above_native.none());
}

TEST(UiThemeBases, AThemeBuiltOnDefaultStaysNative) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  auto m = serve(app);
  m->docs["mine"] =
      doc("  base: default\n  variants: { dark: { colors: { accent: \"#e07a5f\" } } }\n");
  const UiThemeRead r = read_memory(app, m, "mine");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.theme.native);
  EXPECT_EQ(role(*r.theme.dark, UiRole::accent), hex("#e07a5f"));
  EXPECT_EQ(role(*r.theme.dark, UiRole::surface), hex("#0f0f0ff0")); // default's
  UiRoleSet accent_only;
  accent_only.set(static_cast<std::size_t>(UiRole::accent));
  EXPECT_EQ(r.theme.dark->above_native, accent_only);
  EXPECT_TRUE(r.theme.light->above_native.none());
  const UiLook look = resolve_ui_look(r.theme, UiMode::dark, {}, {});
  EXPECT_TRUE(look.native);
  EXPECT_EQ(look.overridden, accent_only);
}

// ---- 4. derivation ------------------------------------------------------------------------------

namespace {
UiRoleColors four(const char *bg, const char *surface, const char *text, const char *accent) {
  UiRoleColors c;
  c[static_cast<std::size_t>(UiRole::background)] = hex(bg);
  c[static_cast<std::size_t>(UiRole::surface)] = hex(surface);
  c[static_cast<std::size_t>(UiRole::text)] = hex(text);
  c[static_cast<std::size_t>(UiRole::accent)] = hex(accent);
  return c;
}

std::string table(const std::array<UiColor, kUiRoleCount> &roles) {
  std::string s;
  for (std::size_t i = 0; i < kUiRoleCount; ++i)
    s += std::string("      \"") + roles[i].hex() + "\", // " +
         ui_role_name(static_cast<UiRole>(i)) + "\n";
  return s;
}

// Derived from four roles, pinned (3.3: the derivation's constants belong to the format).
// From background #0f1419, surface #171e26, text #d9e1ea, accent #6aaef0:
const char *const kPinnedDark[kUiRoleCount] = {
    "#0f1419", "#171e26", "#252d35", "#252d35",   // background, surface, raised, title
    "#3d5771", "#d9e1ea", "#7e858f", "#384048",   // title_active, text, muted, border
    "#242b33", "#6aaef0", "#000000", "#324c66",   // control, accent, on_accent, selection
    "#6aaef0", "#6aaef0", "#6aaef0", "#6cc581",   // focus, link, info, success
    "#dea143", "#f58c81", "#000000", "#000000",   // warning, error, on_info, on_success
    "#000000", "#000000", "#242b33", "#0f141999", // on_warning, on_error, code, scrim
    "#3987e5", "#d95926", "#199e70", "#c98500",   // c0, c1, c2, c3
    "#d55181", "#008300", "#9085e9", "#e66767",   // c4, c5, c6, c7
};
// From background #dfe5ec, surface #f6f8fa, text #1c2530, accent #2563a8:
const char *const kPinnedLight[kUiRoleCount] = {
    "#dfe5ec", "#f6f8fa", "#e2e4e6", "#e2e4e6",   // background, surface, raised, title
    "#a0b7d2", "#1c2530", "#6c737c", "#c5c9ce",   // title_active, text, muted, border
    "#e2e5e8", "#2563a8", "#ffffff", "#acc3df",   // control, accent, on_accent, selection
    "#2563a8", "#2563a8", "#2563a8", "#1d7d3e",   // focus, link, info, success
    "#8d5e00", "#a7463e", "#ffffff", "#ffffff",   // warning, error, on_info, on_success
    "#ffffff", "#ffffff", "#e2e5e8", "#dfe5ec99", // on_warning, on_error, code, scrim
    "#2a78d6", "#eb6834", "#1baf7a", "#eda100",   // c0, c1, c2, c3
    "#e87ba4", "#008300", "#6250d6", "#e34948",   // c4, c5, c6, c7
};
} // namespace

TEST(UiThemeDerivation, AFourRoleThemeGetsEveryRole) {
  for (UiVariant v : {UiVariant::dark, UiVariant::light}) {
    const UiRoleColors given = v == UiVariant::dark
                                   ? four("#0f1419", "#171e26", "#d9e1ea", "#6aaef0")
                                   : four("#dfe5ec", "#f6f8fa", "#1c2530", "#2563a8");
    const auto r = derive_ui_roles(given, v);
    const auto at = [&](UiRole x) { return r[static_cast<std::size_t>(x)]; };
    for (UiRole x : kUiRequiredRoles)
      EXPECT_EQ(at(x), *given[static_cast<std::size_t>(x)]);
    EXPECT_EQ(at(UiRole::focus), at(UiRole::accent));
    EXPECT_EQ(at(UiRole::info), at(UiRole::accent));
    EXPECT_EQ(at(UiRole::title), at(UiRole::raised));
    EXPECT_EQ(at(UiRole::code), at(UiRole::control));
    EXPECT_EQ(at(UiRole::scrim), (UiColor{at(UiRole::background).r, at(UiRole::background).g,
                                          at(UiRole::background).b, 153}));
    for (int i = 0; i < 8; ++i) {
      const unsigned slot = (v == UiVariant::dark ? kUiSlotsDark : kUiSlotsLight)[i];
      EXPECT_EQ(at(static_cast<UiRole>(static_cast<int>(UiRole::c0) + i)),
                (UiColor{static_cast<std::uint8_t>(slot >> 16),
                         static_cast<std::uint8_t>((slot >> 8) & 0xff),
                         static_cast<std::uint8_t>(slot & 0xff), 255}));
    }
    // what the derivation promises (3.3): muted and link read at 4.5:1 on surface, the tones too
    const UiColor surface = at(UiRole::surface);
    EXPECT_GE(ui_contrast(at(UiRole::muted), surface), 4.5);
    EXPECT_LT(ui_contrast(at(UiRole::muted), surface), 4.7); // the dimmest that reads
    EXPECT_GE(ui_contrast(at(UiRole::link), surface), 4.5);
    for (UiRole t : {UiRole::success, UiRole::warning, UiRole::error})
      EXPECT_GE(ui_contrast(at(t), surface), 4.5) << ui_role_name(t);
    for (UiRole on : {UiRole::on_accent, UiRole::on_info, UiRole::on_success, UiRole::on_warning,
                      UiRole::on_error})
      EXPECT_TRUE(at(on) == (UiColor{0, 0, 0, 255}) || at(on) == (UiColor{255, 255, 255, 255}));
  }
}

TEST(UiThemeDerivation, PinnedForTwoInputs) {
  const auto dark =
      derive_ui_roles(four("#0f1419", "#171e26", "#d9e1ea", "#6aaef0"), UiVariant::dark);
  const auto light =
      derive_ui_roles(four("#dfe5ec", "#f6f8fa", "#1c2530", "#2563a8"), UiVariant::light);
  for (std::size_t i = 0; i < kUiRoleCount; ++i) {
    ASSERT_NE(kPinnedDark[i], nullptr) << "pin the derived colours:\n  dark:\n"
                                       << table(dark) << "  light:\n"
                                       << table(light);
    EXPECT_EQ(dark[i].hex(), kPinnedDark[i]) << ui_role_name(static_cast<UiRole>(i));
    EXPECT_EQ(light[i].hex(), kPinnedLight[i]) << ui_role_name(static_cast<UiRole>(i));
  }
}

TEST(UiThemeDerivation, AnAccentOverrideReDerivesWhatComesFromIt) {
  UiTheme t;
  t.id = "t";
  t.dark = UiThemeVariant{};
  t.dark->colors = four("#0f1419", "#171e26", "#d9e1ea", "#6aaef0");
  const UiLook before = resolve_ui_look(t, UiMode::dark, {}, {});
  UiOverrides o;
  o.colors[UiRole::accent] = hex("#e07a5f");
  const UiLook after = resolve_ui_look(t, UiMode::dark, o, {});
  for (UiRole r : {UiRole::accent, UiRole::selection, UiRole::link, UiRole::focus,
                   UiRole::title_active, UiRole::info})
    EXPECT_NE(before.role(r), after.role(r)) << ui_role_name(r);
  for (UiRole r : {UiRole::text, UiRole::surface, UiRole::raised, UiRole::muted, UiRole::border})
    EXPECT_EQ(before.role(r), after.role(r)) << ui_role_name(r);
  EXPECT_EQ(after.role(UiRole::focus), hex("#e07a5f"));
  EXPECT_TRUE(after.overridden.test(static_cast<std::size_t>(UiRole::accent)));
}

TEST(UiThemeDerivation, DefaultAriIsTheCompiledInDefault) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  serve_builtins(app);
  const UiThemeRead r = read_builtin(app, "default");
  ASSERT_TRUE(r.ok) << r.error;
  const UiTheme &a = r.theme;
  const UiTheme b = default_ui_theme();
  EXPECT_EQ(a.id, b.id);
  EXPECT_EQ(a.name, b.name);
  EXPECT_EQ(a.description, b.description);
  EXPECT_EQ(a.author, b.author);
  EXPECT_EQ(a.license, b.license);
  EXPECT_EQ(a.native, b.native);
  EXPECT_EQ(a.default_variant, b.default_variant);
  EXPECT_EQ(a.base, b.base);
  EXPECT_TRUE(a.imgui.empty() && b.imgui.empty());
  EXPECT_TRUE(a.credits.empty());
  for (UiVariant v : {UiVariant::dark, UiVariant::light}) {
    const UiThemeVariant *va = a.variant(v), *vb = b.variant(v);
    ASSERT_TRUE(va && vb);
    for (std::size_t i = 0; i < kUiRoleCount; ++i) {
      EXPECT_EQ(va->colors[i].has_value(), vb->colors[i].has_value())
          << ui_variant_name(v) << " " << ui_role_name(static_cast<UiRole>(i));
      if (va->colors[i] && vb->colors[i])
        EXPECT_EQ(va->colors[i]->hex(), vb->colors[i]->hex())
            << ui_variant_name(v) << " " << ui_role_name(static_cast<UiRole>(i));
    }
    EXPECT_EQ(va->terminal.ansi, vb->terminal.ansi) << ui_variant_name(v);
    EXPECT_EQ(va->main_window, vb->main_window);
    EXPECT_FALSE(va->terminal.has_palette);
    EXPECT_TRUE(va->terminal.frame.empty() && va->terminal.frame_focused.empty());
    EXPECT_FALSE(va->canvas.ink || va->canvas.paper);
  }
  // today's look, unchanged: ImGui's StyleColorsDark, and the main window's colour behind it
  const UiLook look = resolve_ui_look(b, UiMode::dark, {}, {});
  EXPECT_EQ(look.role(UiRole::surface), (UiColor{15, 15, 15, 240}));
  EXPECT_EQ(look.role(UiRole::background), (UiColor{23, 26, 31, 255}));
  EXPECT_TRUE(look.native);
  EXPECT_TRUE(look.overridden.none());
}

// ---- 5. contrast --------------------------------------------------------------------------------

TEST(UiThemeContrast, KnownRatios) {
  EXPECT_NEAR(ui_contrast(hex("#000000"), hex("#ffffff")), 21.0, 1e-9);
  EXPECT_NEAR(ui_contrast(hex("#ffffff"), hex("#000000")), 21.0, 1e-9);
  EXPECT_NEAR(ui_contrast(hex("#767676"), hex("#ffffff")), 4.54, 0.005);
  EXPECT_NEAR(ui_contrast(hex("#777777"), hex("#ffffff")), 4.48, 0.005);
  EXPECT_NEAR(ui_contrast(hex("#808080"), hex("#808080")), 1.0, 1e-9);
  // opacity is composited first: white at 50 % over black is #808080
  EXPECT_EQ(ui_over(hex("#ffffff80"), hex("#000000")), hex("#808080"));
  EXPECT_EQ(ui_over(hex("#12345600"), hex("#abcdef")), hex("#abcdef"));
  EXPECT_EQ(ui_over(hex("#123456"), hex("#abcdef")), hex("#123456"));
}

TEST(UiThemeContrast, Colours) {
  UiColor c;
  EXPECT_TRUE(parse_ui_color("#0A0b0c", c));
  EXPECT_EQ(c, (UiColor{10, 11, 12, 255}));
  EXPECT_TRUE(parse_ui_color(" #0a0b0c80 ", c));
  EXPECT_EQ(c, (UiColor{10, 11, 12, 128}));
  EXPECT_EQ(c.hex(), "#0a0b0c80");
  EXPECT_EQ(hex("#0a0b0c").hex(), "#0a0b0c");
  for (const char *bad : {"", "#abc", "#abcde", "#abcdefa", "#ggggggg", "0a0b0c", "c3", "1,0,0",
                          "(rgb 1 0 0)", "#0a0b0c800"})
    EXPECT_FALSE(parse_ui_color(bad, c)) << bad;
  // OKLab round trips, and a mix's ends are its colours
  for (const char *s : {"#000000", "#ffffff", "#4296fa", "#e14040", "#008300"})
    EXPECT_EQ(ui_from_oklab(ui_to_oklab(hex(s))), hex(s)) << s;
  EXPECT_EQ(ui_mix(hex("#4296fa"), hex("#e14040"), 0.0), hex("#4296fa"));
  EXPECT_EQ(ui_mix(hex("#4296fa"), hex("#e14040"), 1.0), hex("#e14040"));
  EXPECT_NEAR(ui_to_oklab(hex("#ffffff")).L, 1.0, 1e-4);
  EXPECT_NEAR(ui_to_oklab(hex("#000000")).L, 0.0, 1e-9);
}

// ---- 6. section 9's table -----------------------------------------------------------------------

namespace {
struct Exception {
  const char *variant;
  TermDepth depth;
  const char *pair;
  double ratio;
};
// `default`'s shortfalls (Q13): today's look, kept, each with its measured ratio.
const Exception kDefaultExceptions[] = {
    {"dark", TermDepth::truecolor, "on_accent on accent", 3.01},                // needs 4.5
    {"dark", TermDepth::truecolor, "on_accent on focus", 3.01},                 // needs 4.5
    {"dark", TermDepth::truecolor, "on_info on info", 3.37},                    // needs 4.5
    {"dark", TermDepth::truecolor, "on_warning on warning", 2.19},              // needs 4.5
    {"dark", TermDepth::truecolor, "on_error on error", 4.19},                  // needs 4.5
    {"dark", TermDepth::truecolor, "control or border against surface", 1.83},  // needs 3.0
    {"dark", TermDepth::c256, "on_accent on accent", 3.28},                     // needs 4.5
    {"dark", TermDepth::c256, "on_accent on focus", 3.28},                      // needs 4.5
    {"dark", TermDepth::c256, "on_info on info", 3.55},                         // needs 4.5
    {"dark", TermDepth::c256, "on_warning on warning", 2.06},                   // needs 4.5
    {"dark", TermDepth::c256, "on_error on error", 3.69},                       // needs 4.5
    {"dark", TermDepth::c256, "control or border against surface", 1.92},       // needs 3.0
    {"dark", TermDepth::c16, "text on selection", 3.18},                        // needs 4.5
    {"dark", TermDepth::c16, "info on surface", 2.23},                          // needs 4.5
    {"dark", TermDepth::c16, "error on surface", 3.60},                         // needs 4.5
    {"dark", TermDepth::c16, "accent against surface", 1.00},                   // needs 3.0
    {"light", TermDepth::truecolor, "muted on surface", 2.50},                  // needs 4.5
    {"light", TermDepth::truecolor, "muted on raised", 2.85},                   // needs 4.5
    {"light", TermDepth::truecolor, "link on surface", 2.64},                   // needs 4.5
    {"light", TermDepth::truecolor, "link on raised", 3.01},                    // needs 4.5
    {"light", TermDepth::truecolor, "on_info on info", 3.37},                   // needs 4.5
    {"light", TermDepth::truecolor, "on_warning on warning", 2.19},             // needs 4.5
    {"light", TermDepth::truecolor, "on_error on error", 4.19},                 // needs 4.5
    {"light", TermDepth::truecolor, "info on surface", 2.96},                   // needs 4.5
    {"light", TermDepth::truecolor, "warning on surface", 1.92},                // needs 4.5
    {"light", TermDepth::truecolor, "error on surface", 3.68},                  // needs 4.5
    {"light", TermDepth::truecolor, "focus against surface", 2.17},             // needs 3.0
    {"light", TermDepth::truecolor, "accent against surface", 2.64},            // needs 3.0
    {"light", TermDepth::truecolor, "control or border against surface", 2.09}, // needs 3.0
    {"light", TermDepth::truecolor, "c1 against surface", 2.81},                // needs 3.0
    {"light", TermDepth::truecolor, "c2 against surface", 2.47},                // needs 3.0
    {"light", TermDepth::truecolor, "c3 against surface", 1.90},                // needs 3.0
    {"light", TermDepth::truecolor, "c4 against surface", 2.36},                // needs 3.0
    {"light", TermDepth::c256, "muted on surface", 2.31},                       // needs 4.5
    {"light", TermDepth::c256, "muted on raised", 2.68},                        // needs 4.5
    {"light", TermDepth::c256, "link on surface", 2.83},                        // needs 4.5
    {"light", TermDepth::c256, "link on raised", 3.28},                         // needs 4.5
    {"light", TermDepth::c256, "on_info on info", 3.55},                        // needs 4.5
    {"light", TermDepth::c256, "on_warning on warning", 2.06},                  // needs 4.5
    {"light", TermDepth::c256, "on_error on error", 3.69},                      // needs 4.5
    {"light", TermDepth::c256, "info on surface", 3.06},                        // needs 4.5
    {"light", TermDepth::c256, "success on surface", 3.91},                     // needs 4.5
    {"light", TermDepth::c256, "warning on surface", 1.78},                     // needs 4.5
    {"light", TermDepth::c256, "error on surface", 3.18},                       // needs 4.5
    {"light", TermDepth::c256, "focus against surface", 2.00},                  // needs 3.0
    {"light", TermDepth::c256, "accent against surface", 2.83},                 // needs 3.0
    {"light", TermDepth::c256, "control or border against surface", 2.05},      // needs 3.0
    {"light", TermDepth::c256, "c1 against surface", 2.63},                     // needs 3.0
    {"light", TermDepth::c256, "c2 against surface", 2.42},                     // needs 3.0
    {"light", TermDepth::c256, "c3 against surface", 1.59},                     // needs 3.0
    {"light", TermDepth::c256, "c4 against surface", 2.27},                     // needs 3.0
    {"light", TermDepth::c16, "link on surface", 1.98},                         // needs 4.5
    {"light", TermDepth::c16, "link on raised", 1.98},                          // needs 4.5
    {"light", TermDepth::c16, "warning on surface", 1.70},                      // needs 4.5
    {"light", TermDepth::c16, "accent against surface", 1.00},                  // needs 3.0
    {"light", TermDepth::c16, "c2 against surface", 1.98},                      // needs 3.0
    {"light", TermDepth::c16, "c3 against surface", 1.70},                      // needs 3.0
};

std::string line(const std::string &id, UiVariant v, TermDepth d, const UiContrastShortfall &s) {
  char buf[256];
  std::snprintf(buf, sizeof buf, "    {\"%s\", TermDepth::%s, \"%s\", %.2f}, // %s, needs %.1f",
                ui_variant_name(v),
                d == TermDepth::truecolor ? "truecolor"
                : d == TermDepth::c256    ? "c256"
                                          : "c16",
                s.pair.c_str(), s.ratio, id.c_str(), s.need);
  return buf;
}
} // namespace

TEST(UiThemeContrast, SectionNinesTableForEveryBuiltin) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  serve_builtins(app);
  std::string report;
  for (const std::string &id : builtin_ui_theme_ids()) {
    const UiThemeRead r = read_builtin(app, id);
    ASSERT_TRUE(r.ok) << r.error;
    for (UiVariant v : {UiVariant::dark, UiVariant::light}) {
      const UiLook look =
          resolve_ui_look(r.theme, v == UiVariant::dark ? UiMode::dark : UiMode::light, {}, {});
      ASSERT_EQ(look.variant, v);
      EXPECT_TRUE(look.warnings.empty()) << id << all(look.warnings);
      for (TermDepth d : {TermDepth::truecolor, TermDepth::c256, TermDepth::c16}) {
        for (const UiContrastShortfall &s : check_ui_contrast(look, d, id == "high_contrast")) {
          bool excepted = false;
          if (id == "default")
            for (const Exception &e : kDefaultExceptions)
              if (e.variant == std::string(ui_variant_name(v)) && e.depth == d &&
                  s.pair == e.pair && std::fabs(s.ratio - e.ratio) < 0.01)
                excepted = true;
          if (!excepted)
            report += "\n" + line(id, v, d, s);
        }
        if (id == "default") // every exception is still measured as recorded
          for (const Exception &e : kDefaultExceptions) {
            if (e.variant != std::string(ui_variant_name(v)) || e.depth != d)
              continue;
            const auto now = check_ui_contrast(look, d, false);
            const bool still =
                std::any_of(now.begin(), now.end(), [&](const UiContrastShortfall &s) {
                  return s.pair == e.pair && std::fabs(s.ratio - e.ratio) < 0.01;
                });
            if (!still)
              report += std::string("\n    no longer short: ") + e.variant + " " + e.pair;
          }
      }
    }
  }
  EXPECT_TRUE(report.empty()) << "under section 9's thresholds:" << report;
}

TEST(UiThemeContrast, MonoDrawsNoColour) {
  const UiLook look = resolve_ui_look(default_ui_theme(), UiMode::dark, {}, {});
  EXPECT_TRUE(check_ui_contrast(look, TermDepth::mono, true).empty());
  for (std::size_t i = 0; i < kUiRoleCount; ++i)
    EXPECT_EQ(ui_term_color(look, static_cast<UiRole>(i), TermDepth::mono), TermColor{});
}

// ---- 7. resolving -------------------------------------------------------------------------------

TEST(UiThemeResolve, BaseThenVariantThenOverridesThenDerivationThenTheFloor) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  auto m = serve(app);
  m->docs["under"] = doc(R"(  variants:
    dark:
      colors: { background: "#0f1419", surface: "#171e26", text: "#d9e1ea", accent: "#ff0000",
                muted: "#9aa7b5" }
)");
  m->docs["over"] =
      doc("  base: under\n  variants: { dark: { colors: { accent: \"#00ff00\" } } }\n");
  const UiThemeRead r = read_memory(app, m, "over");
  ASSERT_TRUE(r.ok) << r.error;
  const UiLook plain = resolve_ui_look(r.theme, UiMode::dark, {}, {});
  EXPECT_EQ(plain.role(UiRole::accent), hex("#00ff00")); // the document over its base
  EXPECT_EQ(plain.role(UiRole::muted), hex("#9aa7b5"));  // the base's, kept
  EXPECT_EQ(plain.role(UiRole::focus), hex("#00ff00"));  // derived from the result
  UiOverrides o;
  o.colors[UiRole::accent] = hex("#0000ff");
  o.colors[UiRole::text] = hex("#20262e"); // about 1.2:1 on surface: under the floor
  o.metrics.window_rounding = 7.0f;
  UiHostFacts host;
  host.scale = 9.0f;
  const UiLook look = resolve_ui_look(r.theme, UiMode::dark, o, host);
  EXPECT_EQ(look.role(UiRole::accent), hex("#0000ff")); // the user's over the theme
  EXPECT_EQ(look.role(UiRole::focus), hex("#0000ff"));  // derivation after the overrides
  EXPECT_EQ(look.role(UiRole::text), hex("#d9e1ea"));   // the floor: the theme's own
  EXPECT_TRUE(has(look.warnings, "text")) << all(look.warnings);
  EXPECT_FALSE(look.overridden.test(static_cast<std::size_t>(UiRole::text)));
  EXPECT_TRUE(look.overridden.test(static_cast<std::size_t>(UiRole::accent)));
  EXPECT_EQ(look.metrics.window_rounding, 7.0f);
  EXPECT_EQ(look.scale, 3.0f); // clamped
  // muted and link under 3:1 are dropped as text is; a readable override is kept
  UiOverrides ml;
  ml.colors[UiRole::muted] = hex("#1a2029");
  ml.colors[UiRole::link] = hex("#1c232c");
  ml.colors[UiRole::border] = hex("#1a2029"); // not under the floor's rule
  const UiLook l2 = resolve_ui_look(r.theme, UiMode::dark, ml, {});
  EXPECT_EQ(l2.role(UiRole::muted), hex("#9aa7b5"));
  EXPECT_NE(l2.role(UiRole::link), hex("#1c232c"));
  EXPECT_EQ(l2.role(UiRole::border), hex("#1a2029"));
  EXPECT_EQ(l2.warnings.size(), 2u) << all(l2.warnings);
  // a surface that would leave the text under 3:1 is the theme's own again
  UiOverrides s;
  s.colors[UiRole::surface] = hex("#d0d8e0");
  const UiLook l3 = resolve_ui_look(r.theme, UiMode::dark, s, {});
  EXPECT_EQ(l3.role(UiRole::surface), hex("#171e26"));
  EXPECT_GE(ui_contrast(l3.role(UiRole::text), l3.role(UiRole::surface)), 3.0);
  EXPECT_FALSE(l3.warnings.empty());
}

TEST(UiThemeResolve, TheModeAndTheSystem) {
  UiTheme t;
  t.id = "t";
  t.default_variant = UiVariant::light;
  t.dark = UiThemeVariant{};
  t.dark->colors = four("#0f1419", "#171e26", "#d9e1ea", "#6aaef0");
  t.light = UiThemeVariant{};
  t.light->colors = four("#dfe5ec", "#f6f8fa", "#1c2530", "#2563a8");
  EXPECT_EQ(resolve_ui_look(t, UiMode::dark, {}, {}).variant, UiVariant::dark);
  EXPECT_EQ(resolve_ui_look(t, UiMode::light, {}, {}).variant, UiVariant::light);
  UiHostFacts host;
  EXPECT_EQ(resolve_ui_look(t, UiMode::system, {}, host).variant, UiVariant::light); // can't tell
  host.system = UiVariant::dark;
  EXPECT_EQ(resolve_ui_look(t, UiMode::system, {}, host).variant, UiVariant::dark);
  // a theme with one variant always shows it
  t.light.reset();
  t.default_variant.reset();
  EXPECT_EQ(resolve_ui_look(t, UiMode::light, {}, {}).variant, UiVariant::dark);
  EXPECT_EQ(resolve_ui_look(t, UiMode::light, {}, {}).role(UiRole::accent), hex("#6aaef0"));
  // canvas defaults: ink is text, paper transparent
  const UiLook look = resolve_ui_look(t, UiMode::dark, {}, {});
  EXPECT_EQ(look.ink, hex("#d9e1ea"));
  EXPECT_EQ(look.paper.a, 0);
}

// ---- 8. terminals -------------------------------------------------------------------------------

TEST(UiThemeTerminal, NearestOf256) {
  EXPECT_EQ(nearest_xterm(hex("#000000"), 256), 0);
  EXPECT_EQ(nearest_xterm(hex("#ff0000"), 256), 9);
  EXPECT_EQ(nearest_xterm(hex("#808080"), 256), 244);
  EXPECT_EQ(nearest_xterm(hex("#5f87af"), 256), 67);
  EXPECT_EQ(nearest_xterm(hex("#e4e4e4"), 256), 254);
  EXPECT_EQ(nearest_xterm(hex("#e5e5e5"), 256), 7);
  EXPECT_EQ(nearest_xterm(hex("#3a3a3a"), 256), 237); // today's code runs (Grey23)
  EXPECT_EQ(nearest_xterm(hex("#5f5faf"), 256), 61);
  EXPECT_EQ(xterm_color(16), hex("#000000"));
  EXPECT_EQ(xterm_color(231), hex("#ffffff"));
  EXPECT_EQ(xterm_color(237), hex("#3a3a3a"));
  EXPECT_EQ(xterm_color(255), hex("#eeeeee"));
  EXPECT_EQ(xterm_color(12), hex("#5c5cff"));
}

TEST(UiThemeTerminal, AnsiNames) {
  TermColor c;
  EXPECT_TRUE(parse_term_color("default", c));
  EXPECT_EQ(c, TermColor{});
  EXPECT_TRUE(parse_term_color("bright_cyan", c));
  EXPECT_EQ(c, (TermColor{TermColor::Kind::index, 14, {}}));
  EXPECT_TRUE(parse_term_color("black", c));
  EXPECT_EQ(c.index, 0);
  EXPECT_TRUE(parse_term_color(" 235 ", c));
  EXPECT_EQ(c, (TermColor{TermColor::Kind::index, 235, {}}));
  for (const char *bad : {"256", "-1", "grey", "Cyan", "", "1e2", "#ffffff"})
    EXPECT_FALSE(parse_term_color(bad, c)) << bad;
}

TEST(UiThemeTerminal, AnsiDerivation) {
  UiTheme t;
  t.id = "t";
  t.dark = UiThemeVariant{};
  t.dark->colors = four("#0f1419", "#171e26", "#d9e1ea", "#6aaef0");
  t.dark->terminal.ansi[UiRole::link] = TermColor{TermColor::Kind::index, 6, {}};
  const UiLook look = resolve_ui_look(t, UiMode::dark, {}, {});
  for (UiRole own : {UiRole::text, UiRole::surface, UiRole::raised, UiRole::background})
    EXPECT_EQ(look.ansi[static_cast<std::size_t>(own)], TermColor{}) << ui_role_name(own);
  EXPECT_EQ(look.ansi[static_cast<std::size_t>(UiRole::link)],
            (TermColor{TermColor::Kind::index, 6, {}}));
  const UiColor accent = look.role(UiRole::accent);
  EXPECT_EQ(look.ansi[static_cast<std::size_t>(UiRole::accent)],
            (TermColor{TermColor::Kind::index, nearest_xterm(accent, 16), {}}));
  // at each depth
  EXPECT_EQ(ui_term_color(look, UiRole::accent, TermDepth::truecolor),
            (TermColor{TermColor::Kind::rgb, 0, accent}));
  EXPECT_EQ(ui_term_color(look, UiRole::accent, TermDepth::c256),
            (TermColor{TermColor::Kind::index, nearest_xterm(accent, 256), {}}));
  EXPECT_EQ(ui_term_color(look, UiRole::text, TermDepth::c16), TermColor{});
  // an index past 16 is drawn at 16 colours as its nearest of the 16
  t.dark->terminal.ansi[UiRole::code] = TermColor{TermColor::Kind::index, 237, {}};
  const UiLook l2 = resolve_ui_look(t, UiMode::dark, {}, {});
  EXPECT_EQ(ui_term_color(l2, UiRole::code, TermDepth::c16),
            (TermColor{TermColor::Kind::index, nearest_xterm(xterm_color(237), 16), {}}));
}

// 5.3 a terminal whose colours the shell sets (ari.html's xterm.js): the variant's own palette
// when it gives one, else one made from the roles, every colour opaque.
TEST(UiThemeTerminal, APaletteFromTheRoles) {
  UiTheme t;
  t.id = "t";
  t.dark = UiThemeVariant{};
  t.dark->colors = four("#0f1419", "#171e26", "#d9e1ea", "#6aaef0");
  const UiLook look = resolve_ui_look(t, UiMode::dark, {}, {});
  const UiTerminalColors p = ui_term_palette(look);
  EXPECT_FALSE(p.has_palette);
  EXPECT_EQ(p.foreground, look.role(UiRole::text));
  EXPECT_EQ(p.background, look.role(UiRole::surface));
  EXPECT_EQ(p.cursor.hex(), look.role(UiRole::accent).hex());
  EXPECT_EQ(p.palette[0], look.role(UiRole::surface)); // dark: black is the surface
  EXPECT_EQ(p.palette[15], look.role(UiRole::text));   // and bright white the text
  EXPECT_EQ(p.palette[1].hex(), look.role(UiRole::error).hex());
  EXPECT_EQ(p.palette[4].hex(), look.role(UiRole::info).hex());
  EXPECT_EQ(p.palette[6].hex(), look.role(UiRole::link).hex());
  EXPECT_EQ(p.palette[5], xterm_color(5));
  for (std::size_t i = 0; i < 16; ++i)
    EXPECT_EQ(p.palette[i].a, 255) << i;
  // black, bright black, white, bright white: darker to lighter
  EXPECT_LT(ui_luminance(p.palette[0]), ui_luminance(p.palette[8]));
  EXPECT_LT(ui_luminance(p.palette[8]), ui_luminance(p.palette[7]));
  EXPECT_LT(ui_luminance(p.palette[7]), ui_luminance(p.palette[15]));
  for (std::size_t i = 1; i <= 6; ++i) // each bright colour toward the light end
    EXPECT_GT(ui_luminance(p.palette[i + 8]), ui_luminance(p.palette[i])) << i;
  // light: black is the text, white the surface
  t.light = t.dark;
  t.light->colors = four("#f4f6f8", "#ffffff", "#1b1f24", "#0a62c9");
  const UiTerminalColors q = ui_term_palette(resolve_ui_look(t, UiMode::light, {}, {}));
  EXPECT_EQ(q.palette[0].hex(), "#1b1f24");
  EXPECT_EQ(q.palette[15].hex(), "#ffffff");
  // a variant's own palette is kept as it is
  t.dark->terminal.has_palette = true;
  t.dark->terminal.foreground = UiColor{1, 2, 3, 255};
  t.dark->terminal.palette[1] = UiColor{200, 0, 0, 255};
  const UiTerminalColors own = ui_term_palette(resolve_ui_look(t, UiMode::dark, {}, {}));
  EXPECT_TRUE(own.has_palette);
  EXPECT_EQ(own.foreground, (UiColor{1, 2, 3, 255}));
  EXPECT_EQ(own.palette[1], (UiColor{200, 0, 0, 255}));
}

// 5.3 what ari.html's page takes (Module.ariadneLook): `default` keeps the page's own colours;
// another theme gives xterm.js's theme and the page's variables.
TEST(UiThemeTerminal, ThePagesLook) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  serve_builtins(app);
  const UiThemeRead d = read_builtin(app, "default");
  ASSERT_TRUE(d.ok) << d.error;
  EXPECT_EQ(ui_page_look_json(resolve_ui_look(d.theme, UiMode::dark, {}, {})),
            "{\"variant\":\"dark\",\"native\":true}");
  const UiThemeRead s = read_builtin(app, "slate");
  ASSERT_TRUE(s.ok) << s.error;
  const UiLook look = resolve_ui_look(s.theme, UiMode::light, {}, {});
  const std::string j = ui_page_look_json(look);
  const UiTerminalColors p = ui_term_palette(look);
  const std::string head =
      "{\"variant\":\"light\",\"theme\":{\"foreground\":\"" + p.foreground.hex() + "\"";
  EXPECT_EQ(j.rfind(head, 0), 0u) << j;
  for (const char *k :
       {"\"background\"", "\"cursor\"", "\"selectionBackground\"", "\"black\"", "\"brightWhite\"",
        "\"--bg\"", "\"--fg\"", "\"--dim\"", "\"--line\"", "\"--accent\"", "\"--bad\""})
    EXPECT_NE(j.find(k), std::string::npos) << k << " in " << j;
  EXPECT_NE(j.find(std::string("\"red\":\"") + p.palette[1].hex() + "\""), std::string::npos) << j;
  EXPECT_NE(j.find(std::string("\"--fg\":\"") + look.role(UiRole::text).hex() + "\""),
            std::string::npos)
      << j;
  EXPECT_EQ(j.back(), '}');
}

TEST(UiThemeTerminal, APairThatCollapsesFallsBackToInverse) {
  UiTheme t;
  t.id = "t";
  t.dark = UiThemeVariant{};
  t.dark->colors = four("#0f1419", "#171e26", "#d9e1ea", "#6aaef0");
  t.dark->colors[static_cast<std::size_t>(UiRole::code)] = hex("#1a1a8a");
  t.dark->terminal.ansi[UiRole::link] = TermColor{TermColor::Kind::index, 4, {}};
  t.dark->terminal.ansi[UiRole::code] = TermColor{TermColor::Kind::index, 4, {}};
  const UiLook look = resolve_ui_look(t, UiMode::dark, {}, {});
  const TermPair at16 = ui_term_pair(look, UiRole::link, UiRole::code, TermDepth::c16);
  EXPECT_TRUE(at16.inverse);
  EXPECT_EQ(at16.fg, TermColor{});
  EXPECT_EQ(at16.bg, TermColor{});
  const TermPair true_colour = ui_term_pair(look, UiRole::link, UiRole::code, TermDepth::truecolor);
  EXPECT_FALSE(true_colour.inverse);
  const TermPair text = ui_term_pair(look, UiRole::text, UiRole::surface, TermDepth::c16);
  EXPECT_FALSE(text.inverse); // the terminal's own foreground on its own background
  EXPECT_EQ(ui_term_shown(text.fg, true, true), hex("#e5e5e5"));
  EXPECT_EQ(ui_term_shown(text.bg, false, true), hex("#000000"));
  EXPECT_EQ(ui_term_shown(text.fg, true, false), hex("#000000"));
  EXPECT_EQ(ui_term_shown(text.bg, false, false), hex("#ffffff"));
  // A set colour over the terminal's own: the own side is drawn as its nearest of the 16, so a
  // dark variant's bright white text stays on black on a light terminal.
  t.dark->terminal.ansi[UiRole::text] = TermColor{TermColor::Kind::index, 15, {}};
  const UiLook l2 = resolve_ui_look(t, UiMode::dark, {}, {});
  const TermPair mixed = ui_term_pair(l2, UiRole::text, UiRole::surface, TermDepth::c16);
  EXPECT_FALSE(mixed.inverse);
  EXPECT_EQ(mixed.fg, (TermColor{TermColor::Kind::index, 15, {}}));
  EXPECT_EQ(mixed.bg, (TermColor{TermColor::Kind::index, nearest_xterm(hex("#171e26"), 16), {}}));
  EXPECT_EQ(mixed.bg.index, 0);
}

// ---- 10. two apps on two threads ----------------------------------------------------------------

TEST(UiThemeApps, TwoAppsResolveDifferentThemesOnTwoThreads) {
  SKIP_WITHOUT_YAML();
  struct Want {
    std::string id;
    UiMode mode;
    std::array<UiColor, kUiRoleCount> roles;
  };
  const auto resolve = [](cvc::app &app, const std::string &id, UiMode mode) {
    const UiThemeRead r = read_builtin(app, id);
    EXPECT_TRUE(r.ok) << r.error;
    return resolve_ui_look(r.theme, mode, {}, {}).roles;
  };
  Want a{"slate", UiMode::dark, {}}, b{"sand", UiMode::light, {}};
  {
    cvc::app once;
    serve_builtins(once);
    a.roles = resolve(once, a.id, a.mode);
    b.roles = resolve(once, b.id, b.mode);
  }
  ASSERT_NE(a.roles, b.roles);
  for (int order = 0; order < 2; ++order) { // both orders
    cvc::app first, second;
    serve_builtins(first);
    serve_builtins(second);
    const Want &wa = order == 0 ? a : b;
    const Want &wb = order == 0 ? b : a;
    std::atomic<int> wrong{0};
    const auto run = [&](cvc::app &app, const Want &w) {
      for (int i = 0; i < 20; ++i)
        if (resolve(app, w.id, w.mode) != w.roles)
          ++wrong;
    };
    std::thread t1([&] { run(first, wa); });
    std::thread t2([&] { run(second, wb); });
    t1.join();
    t2.join();
    EXPECT_EQ(wrong.load(), 0) << "order " << order;
  }
}

// ---- a terminal's dark or light (ARIADNE_THEMES.md 4.4, TH4) -----------------------------------

// OSC 11's answer in its forms: 2 and 4 hex digits a channel (and 1 and 3, scaled as XParseColor
// scales them), ended by BEL or ST, among other replies; one that is not a colour is none.
TEST(TermAppearance, AnOsc11AnswersForms) {
  const auto rgb = [](std::string_view reply) {
    const std::optional<UiColor> c = parse_osc11_reply(reply);
    return c ? c->hex() : std::string("none");
  };
  EXPECT_EQ(rgb("\x1b]11;rgb:ffff/ffff/ffff\x07"), "#ffffff");
  EXPECT_EQ(rgb("\x1b]11;rgb:00/00/00\x1b\\"), "#000000");
  EXPECT_EQ(rgb("\x1b]11;rgb:1e1e/1e1e/2e2e\x1b\\"), "#1e1e2e");
  EXPECT_EQ(rgb("\x1b]11;rgb:1e/1e/2e\x07"), "#1e1e2e");
  EXPECT_EQ(rgb("\x1b]11;rgb:f/8/0\x07"), "#ff8800");
  EXPECT_EQ(rgb("\x1b]11;rgb:fff/800/000\x07"), "#ff8000");
  EXPECT_EQ(rgb("\x1b]11;rgba:ffff/0000/0000/ffff\x07"), "#ff0000");
  EXPECT_EQ(rgb("\x1b]11;#102030\x07"), "#102030");
  // Among the DA1 reply and a key typed meanwhile.
  EXPECT_EQ(rgb("x\x1b]11;rgb:2020/3030/4040\x1b\\\x1b[?62;4c"), "#203040");
  EXPECT_EQ(rgb("\x1b[?62;4c"), "none");
  EXPECT_EQ(rgb("\x1b]11;rgb:zz/00/00\x07"), "none");
  EXPECT_EQ(rgb("\x1b]11;rgb:00/00\x07"), "none");
  EXPECT_EQ(rgb("\x1b]11;rgb:00000/0/0\x07"), "none");
  EXPECT_EQ(rgb("\x1b]11;rgb:ff/ff/ff"), "none") << "not ended yet";
  EXPECT_EQ(rgb("\x1b]10;rgb:ff/ff/ff\x07"), "none") << "the foreground's, not the background's";
}

// Dark under 0.5 L (OKLab): #5e5e5e is about 0.48, #777777 about 0.57.
TEST(TermAppearance, DarkUnderHalfL) {
  EXPECT_EQ(background_appearance(UiColor{0, 0, 0, 255}), "dark");
  EXPECT_EQ(background_appearance(UiColor{0x5e, 0x5e, 0x5e, 255}), "dark");
  EXPECT_EQ(background_appearance(UiColor{0x77, 0x77, 0x77, 255}), "light");
  EXPECT_EQ(background_appearance(UiColor{255, 255, 255, 255}), "light");
  EXPECT_EQ(background_appearance(UiColor{0x1e, 0x1e, 0x2e, 255}), "dark");
  EXPECT_EQ(background_appearance(UiColor{0xfd, 0xf6, 0xe3, 255}), "light"); // a cream
}

// $COLORFGBG: its last field is the background, 0 to 6 and 8 dark, 7 and 9 to 15 light.
TEST(TermAppearance, ColorFgBgForms) {
  EXPECT_EQ(colorfgbg_appearance("15;0"), "dark");
  EXPECT_EQ(colorfgbg_appearance("0;15"), "light");
  EXPECT_EQ(colorfgbg_appearance("15;default;0"), "dark");
  EXPECT_EQ(colorfgbg_appearance("0;default;7"), "light");
  EXPECT_EQ(colorfgbg_appearance("7;8"), "dark");
  EXPECT_EQ(colorfgbg_appearance("0;11"), "light");
  EXPECT_EQ(colorfgbg_appearance("default;default"), "");
  EXPECT_EQ(colorfgbg_appearance(""), "");
  EXPECT_EQ(colorfgbg_appearance("15"), "");
  EXPECT_EQ(colorfgbg_appearance("15;16"), "");
  EXPECT_EQ(colorfgbg_appearance("15;x"), "");
  EXPECT_EQ(colorfgbg_appearance("15;"), "");
}

// The exchange: the answer as it comes, in pieces; a terminal that answers only DA1 (no OSC 11),
// at once; one that never answers, once the time is up and not long after; one that cannot be
// written to, without waiting.
TEST(TermAppearance, TheQueryAndItsTimeout) {
  using clock = std::chrono::steady_clock;
  std::vector<std::string> pieces;
  std::string sent;
  TermExchange term;
  term.write = [&sent](const std::string &q) {
    sent += q;
    return true;
  };
  term.read = [&pieces](int ms) {
    if (pieces.empty()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(ms));
      return std::string();
    }
    std::string p = pieces.front();
    pieces.erase(pieces.begin());
    return p;
  };
  pieces = {"\x1b]11;rgb:fdfd/f6f6/", "e3e3\x1b\\", "\x1b[?62;22c"};
  std::optional<UiColor> c = query_background(term, 100);
  ASSERT_TRUE(c.has_value());
  EXPECT_EQ(c->hex(), "#fdf6e3");
  EXPECT_EQ(sent, background_query());
  EXPECT_EQ(sent, "\x1b]11;?\x1b\\\x1b[c");

  pieces = {"\x1b[?1;2c"};
  auto t0 = clock::now();
  EXPECT_FALSE(query_background(term, 2000).has_value());
  EXPECT_LT(clock::now() - t0, std::chrono::milliseconds(1000)) << "the DA1 reply ends it";

  pieces.clear();
  t0 = clock::now();
  EXPECT_FALSE(query_background(term, 100).has_value());
  const auto took = clock::now() - t0;
  EXPECT_GE(took, std::chrono::milliseconds(90));
  EXPECT_LT(took, std::chrono::milliseconds(1500));

  TermExchange broken = term;
  broken.write = [](const std::string &) { return false; };
  pieces.clear();
  t0 = clock::now();
  EXPECT_FALSE(query_background(broken, 2000).has_value());
  EXPECT_LT(clock::now() - t0, std::chrono::milliseconds(1000));
}
