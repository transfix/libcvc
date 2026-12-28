// The user's choice of look (docs/roadmap/ARIADNE_THEMES.md section 4, TH2; appearance.h).

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/appearance.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/color_value.h>    // parse_color_text
#include <cvc/ariadne/main_window.h>    // main_window_source
#include <cvc/ariadne/saved_settings.h> // default_settings_dir
#include <cvc/ariadne/uri.h>            // parse_uri
#include <cvc/core/process.h>           // self_path
#include <exception>
#include <filesystem>
#include <set>

#ifdef CVC_ARIADNE_HAVE_YAML
#include <yaml-cpp/yaml.h>
#endif

namespace cvc {
namespace ariadne {

namespace {
namespace fs = std::filesystem;

std::string_view trim(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
    s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
    s.remove_suffix(1);
  return s;
}

std::optional<double> number_of(std::string_view t) {
  t = trim(t);
  if (t.empty())
    return std::nullopt;
  const std::string s(t);
  char *end = nullptr;
  const double v = std::strtod(s.c_str(), &end);
  if (end != s.c_str() + s.size() || !std::isfinite(v))
    return std::nullopt;
  return v;
}

constexpr const char *kFontRoles[] = {"ui", "mono"};
constexpr const char *kFontKeys[] = {"family", "size", "weight", "file"};

std::vector<std::string> split_path_list(const char *v) {
  std::vector<std::string> out;
  if (!v || !*v)
    return out;
#ifdef _WIN32
  const char sep = ';';
#else
  const char sep = ':';
#endif
  const std::string s(v);
  for (std::size_t a = 0; a <= s.size();) {
    const std::size_t b = std::min(s.find(sep, a), s.size());
    if (b > a)
      out.push_back(s.substr(a, b - a));
    a = b + 1;
  }
  return out;
}

// "r,g,b", each 0 to 1: what a colour picker writes to its key.
bool picked_color(const std::string &t, UiColor &out) {
  float f[3];
  if (t.find(',') == std::string::npos || !parse_color_text(t, f))
    return false;
  const auto u8 = [](float v) { return static_cast<std::uint8_t>(std::lround(v * 255.0f)); };
  out = UiColor{u8(f[0]), u8(f[1]), u8(f[2]), 255};
  return true;
}

// A metric's number, or its pair, as set_ui_metric reads it; "" for none.
std::string metric_text(const std::optional<float> &v) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%g", v ? static_cast<double>(*v) : 0.0);
  return v ? std::string(buf) : std::string();
}
std::string metric_text(const std::optional<std::array<float, 2>> &v) {
  return v ? metric_text(std::optional<float>((*v)[0])) + "," +
                 metric_text(std::optional<float>((*v)[1]))
           : std::string();
}

std::string two_places(double v) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.2f", v);
  return buf;
}
} // namespace

// ---- the appearance: block ----------------------------------------------------------------------

std::vector<std::string> appearance_leaf_names() {
  std::vector<std::string> out = {"theme", "mode", "terminal", "scale"};
  for (std::size_t i = 0; i < kUiRoleCount; ++i)
    out.push_back(std::string("colors.") + ui_role_name(static_cast<UiRole>(i)));
  for (const std::string &m : ui_metric_names())
    out.push_back("metrics." + m);
  for (const char *f : kFontRoles)
    for (const char *k : kFontKeys)
      out.push_back(std::string("fonts.") + f + "." + k);
  return out;
}

AppearanceChoice appearance_from_leaves(const AppearanceLeafFn &bound,
                                        const AppearanceLeafFn &literal,
                                        std::vector<std::string> *warns) {
  AppearanceChoice c;
  const auto warn = [&](const std::string &leaf, const std::string &text, const char *what) {
    if (warns)
      warns->push_back("appearance: " + leaf + " '" + text + "' is not " + what + "; ignored");
  };
  // The leaf's text, the subtree's when it has one.
  const auto get = [&](std::string_view leaf) {
    std::string t(trim(bound ? bound(leaf) : std::string()));
    if (t.empty() && literal)
      t = std::string(trim(literal(leaf)));
    return t;
  };
  // The leaf's texts in turn, the subtree's first: the first `take` accepts is used. One it
  // refuses warns, and the next is tried, so a bad leaf falls back to the block's literal field.
  const auto each = [&](const std::string &leaf, const char *what, const auto &take) {
    for (const AppearanceLeafFn *fn : {&bound, &literal}) {
      if (!*fn)
        continue;
      const std::string t((trim((*fn)(leaf))));
      if (t.empty())
        continue;
      if (take(t))
        return;
      warn(leaf, t, what);
    }
  };
  if (bound) {
    c.theme = std::string(trim(bound("theme")));
    c.users_theme = !c.theme.empty();
  }
  if (c.theme.empty() && literal)
    c.theme = std::string(trim(literal("theme")));
  each("mode", "dark, light or system", [&](const std::string &m) {
    if (m == "dark")
      c.mode = UiMode::dark;
    else if (m == "light")
      c.mode = UiMode::light;
    else if (m == "system")
      c.mode = UiMode::system;
    return c.mode.has_value();
  });
  each("terminal", "own or theme", [&](const std::string &t) {
    c.terminal_theme = t == "theme";
    return t == "theme" || t == "own";
  });
  each("scale", "a size from 0.5 to 3", [&](const std::string &s) {
    const auto v = number_of(s);
    if (v && *v > 0)
      c.scale = std::clamp(static_cast<float>(*v), 0.5f, 3.0f);
    return v && *v > 0;
  });
  for (std::size_t i = 0; i < kUiRoleCount; ++i) {
    const UiRole r = static_cast<UiRole>(i);
    each(std::string("colors.") + ui_role_name(r), "a colour (#rrggbb, #rrggbbaa or r,g,b)",
         [&](const std::string &t) {
           UiColor col;
           if (!parse_ui_color(t, col) && !picked_color(t, col))
             return false;
           c.overrides.colors[r] = col;
           return true;
         });
  }
  for (const std::string &m : ui_metric_names())
    each("metrics." + m, "a number (or x,y)",
         [&](const std::string &t) { return set_ui_metric(c.overrides.metrics, m, t); });
  for (const char *role : kFontRoles) {
    UiFont &f = std::string_view(role) == "ui" ? c.overrides.fonts.ui : c.overrides.fonts.mono;
    const std::string at = std::string("fonts.") + role + ".";
    f.family = get(at + "family");
    f.file = get(at + "file");
    each(at + "size", "a size in points", [&](const std::string &s) {
      const auto v = number_of(s);
      if (v)
        f.size = std::clamp(static_cast<float>(*v), 6.0f, 72.0f);
      return v.has_value();
    });
    each(at + "weight", "a weight from 100 to 900", [&](const std::string &w) {
      const auto v = number_of(w);
      if (v)
        f.weight = std::clamp(static_cast<int>(std::lround(*v)), 100, 900);
      return v.has_value();
    });
  }
  return c;
}

bool is_ui_theme_uri(std::string_view theme) {
  theme = trim(theme);
  if (theme.empty())
    return false;
  if (theme.find("://") != std::string_view::npos ||
      theme.find_first_of("/\\") != std::string_view::npos || theme.front() == '.')
    return true;
  return theme.size() > 4 && theme.substr(theme.size() - 4) == ".ari";
}

bool is_ui_theme_document_text(const std::string &yaml) {
#ifdef CVC_ARIADNE_HAVE_YAML
  try {
    const YAML::Node doc = YAML::Load(yaml);
    if (!doc.IsMap() || !doc["theme"])
      return false;
    for (const auto &kv : doc) {
      const std::string k = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
      if (k != "meta" && k != "theme" && k != "dsl" && k.rfind("x-", 0) != 0)
        return false;
    }
    return true;
  } catch (const std::exception &) {
    return false;
  }
#else
  (void)yaml;
  return false;
#endif
}

// ---- the catalogue ------------------------------------------------------------------------------

std::string default_ui_themes_dir() {
  const std::string shell = default_settings_dir(); // <config dir>/shell
  if (shell.empty())
    return std::string();
  return (fs::path(shell).parent_path() / "themes").string();
}

UiThemeFolders default_ui_theme_folders() {
  UiThemeFolders f;
  f.path = split_path_list(std::getenv("CVC_THEME_PATH"));
  f.user = default_ui_themes_dir();
  std::vector<fs::path> prefixes;
  const fs::path self = cvc::process::self_path();
  if (!self.empty())
    prefixes.push_back(self.parent_path().parent_path());
  for (const char *v : {"CVC_PREFIX", "CVCPKG_PREFIX", "CONDA_PREFIX"})
    if (const char *e = std::getenv(v); e && *e)
      prefixes.emplace_back(e);
  for (const fs::path &p : prefixes) {
    const std::string d = (p / "share" / "cvc-themes").string();
    if (std::find(f.packages.begin(), f.packages.end(), d) == f.packages.end())
      f.packages.push_back(d);
  }
  return f;
}

const UiThemeEntry *UiThemeCatalogue::find(std::string_view id) const {
  for (const UiThemeEntry &e : themes)
    if (e.id == id)
      return &e;
  return nullptr;
}

UiThemeLookup UiThemeCatalogue::lookup() const {
  return [this](const std::string &id) -> std::optional<UiThemeSource> {
    const UiThemeEntry *e = find(id);
    if (!e || e->uri.empty())
      return std::nullopt;
    return UiThemeSource{e->uri, e->source == "builtin"};
  };
}

namespace {
UiThemeEntry entry_of(UiThemeRead read, const std::string &source) {
  UiThemeEntry e;
  const UiTheme &t = read.theme;
  e.id = t.id;
  e.uri = t.uri;
  e.source = source;
  e.name = t.name.empty() ? t.id : t.name;
  e.description = t.description;
  e.base = t.base;
  e.thumbnail = t.thumbnail;
  e.dark = t.dark.has_value();
  e.light = t.light.has_value();
  e.read = std::move(read);
  return e;
}

// The roles a theme's row shows (section 6).
constexpr UiRole kSwatchRoles[] = {UiRole::background, UiRole::surface, UiRole::text,
                                   UiRole::accent,     UiRole::warning, UiRole::error};

// Each theme's swatch: its first variant as it is drawn, once every base is known.
void fill_swatches(cvc::app &app, UiThemeCatalogue &cat) {
  const UiThemeLookup lookup = cat.lookup();
  for (UiThemeEntry &e : cat.themes) {
    const UiThemeRead r = e.base.empty() ? e.read : resolve_ui_theme_bases(app, e.read, lookup);
    if (!r.ok)
      continue;
    const UiMode mode = r.theme.first_variant() == UiVariant::dark ? UiMode::dark : UiMode::light;
    const std::array<UiColor, kUiRoleCount> o =
        ui_opaque_roles(resolve_ui_look(r.theme, mode, {}, {}).roles);
    for (UiRole role : kSwatchRoles)
      e.swatch[role] = o[static_cast<std::size_t>(role)];
  }
}

// A theme from a loose file carries no font files (Q5, section 10): the ones it names are left
// out, wherever it names them. Whether it named any.
bool drop_font_files(UiTheme &t) {
  bool any = false;
  const auto drop = [&](UiFonts &f) {
    for (UiFont *x : {&f.ui, &f.mono})
      for (std::string *p : {&x->regular, &x->bold, &x->italic, &x->bold_italic, &x->file}) {
        any = any || !p->empty();
        p->clear();
      }
  };
  drop(t.fonts);
  for (std::optional<UiThemeVariant> *v : {&t.dark, &t.light})
    if (*v)
      drop((*v)->fonts);
  return any;
}

void add(UiThemeCatalogue &cat, UiThemeEntry e) {
  if (cat.find(e.id))
    return; // the first found wins (section 7.3)
  cat.themes.push_back(std::move(e));
}

// The theme documents in `dir`: each <id>.ari, and each <id>/theme.ari, in name order.
void scan_folder(cvc::app &app, const std::string &dir, const std::string &source,
                 UiThemeCatalogue &cat) {
  std::error_code ec;
  if (dir.empty() || !fs::is_directory(dir, ec))
    return;
  std::vector<fs::path> docs;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    const fs::path p = it->path();
    std::error_code e2;
    if (fs::is_regular_file(p, e2) && p.extension() == ".ari")
      docs.push_back(p);
    else if (fs::is_directory(p, e2) && fs::is_regular_file(p / "theme.ari", e2))
      docs.push_back(p / "theme.ari");
  }
  std::sort(docs.begin(), docs.end());
  for (const fs::path &p : docs) {
    UiThemeRead r = read_ui_theme(app, p.string());
    if (!r.ok) {
      cat.warnings.push_back("themes: " + p.string() + " skipped: " + r.error);
      continue;
    }
    if (source != "package")
      drop_font_files(r.theme);
    add(cat, entry_of(std::move(r), source));
  }
}
} // namespace

UiThemeCatalogue scan_ui_themes(cvc::app &app, const UiThemeFolders &folders) {
  UiThemeCatalogue cat;
  for (const std::string &d : folders.path)
    scan_folder(app, d, "path", cat);
  scan_folder(app, folders.user, "user", cat);
  for (const std::string &d : folders.packages)
    scan_folder(app, d, "package", cat);
  if (folders.builtins) {
    for (const std::string &id : builtin_ui_theme_ids()) {
      UiThemeReadOptions opt;
      opt.builtin = true;
      UiThemeRead r = read_ui_theme(app, "cvc://themes/" + id + ".ari", opt);
      if (!r.ok && id == "default") { // the look a host falls back to: compiled in (7.1)
        r = UiThemeRead{};
        r.ok = true;
        r.theme = default_ui_theme();
      } else if (!r.ok) {
        cat.warnings.push_back("themes: the built-in " + id + " skipped: " + r.error);
        continue;
      }
      add(cat, entry_of(std::move(r), "builtin"));
    }
  }
  // A built-in's id no other theme may take: a user's or a package's of that id was refused when
  // read. The built-ins come last in the search, so put them first in the list the user sees.
  std::stable_partition(cat.themes.begin(), cat.themes.end(),
                        [](const UiThemeEntry &e) { return e.source == "builtin"; });
  fill_swatches(app, cat);
  return cat;
}

// ---- installing a theme from a file -------------------------------------------------------------

namespace {
// The media a theme names, each an absolute path inside its directory (read_ui_theme checked it).
std::vector<std::string> media_of(const UiTheme &t) {
  std::set<std::string> out;
  if (!t.thumbnail.empty())
    out.insert(t.thumbnail);
  for (const std::optional<UiThemeVariant> *v : {&t.dark, &t.light})
    if (*v)
      for (const char *leaf : {"image.src", "video.src"})
        if (const auto it = (*v)->main_window.find(leaf);
            it != (*v)->main_window.end() && !it->second.empty())
          out.insert(it->second);
  return {out.begin(), out.end()};
}

// A folder of its own beside the themes folder, on its disk, removed with whatever is left in it.
struct Staging {
  fs::path dir;
  explicit Staging(const fs::path &themes) {
    const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
    dir = themes.parent_path() /
          (themes.filename().string() + ".new-" + std::to_string(static_cast<std::int64_t>(now)));
  }
  ~Staging() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};
} // namespace

UiThemeInstall install_ui_theme(cvc::app &app, const std::string &source,
                                const UiThemeFolders &folders, bool replace) {
  UiThemeInstall out;
  const auto failed = [&out](std::string why) {
    out.ok = false;
    out.error = std::move(why);
    return out;
  };
  if (folders.user.empty())
    return failed("this host keeps no themes folder");
  std::string from = main_window_source(source); // as it was typed or pasted: "C:\My themes\a.ari"
  if (from.empty())
    return failed("name a theme document (a .ari file)");
  if (from.rfind("file://", 0) == 0)
    from.erase(0, 7);
  std::error_code ec;
  if (from.find("://") == std::string::npos && fs::is_directory(from, ec))
    from = (fs::path(from) / "theme.ari").string();
  const UiThemeRead read = read_ui_theme(app, from);
  if (!read.ok)
    return failed(read.error);
  const UiTheme &theme = read.theme;
  const fs::path file(parse_uri(theme.uri).path);
  out.id = theme.id;
  out.name = theme.name.empty() ? theme.id : theme.name;

  const fs::path root(folders.user);
  const fs::path alone = root / (theme.id + ".ari"), folder = root / theme.id;
  for (const fs::path &p : {alone, folder / "theme.ari"})
    if (fs::equivalent(p, file, ec))
      return failed(out.name + " is installed already, from this file");
  const bool there = fs::exists(alone, ec) || fs::exists(folder, ec);
  if (there && !replace) {
    out.exists = true;
    return failed(out.name + " is installed already");
  }

  // Its media, at the same places under the copy's directory.
  const fs::path dir = file.parent_path();
  std::vector<std::pair<fs::path, fs::path>> media; // from, relative to
  std::uint64_t bytes = 0;
  for (const std::string &m : media_of(theme)) {
    const fs::path rel = fs::path(m).lexically_relative(dir.lexically_normal());
    if (!fs::is_regular_file(m, ec)) {
      out.notes.push_back(rel.generic_string() + " is not there: the theme is drawn without it");
      continue;
    }
    bytes += fs::file_size(m, ec);
    media.emplace_back(m, rel);
  }
  if (bytes > kUiThemeMaxMediaBytes)
    return failed("its pictures and videos are over " +
                  std::to_string(kUiThemeMaxMediaBytes / (1024 * 1024)) + " MB");

  // Copied beside the themes folder, checked there, and moved into place whole.
  const Staging staging(root);
  const fs::path staged = staging.dir / (media.empty() ? theme.id + ".ari" : theme.id);
  const fs::path doc = media.empty() ? staged : staged / "theme.ari";
  try {
    fs::create_directories(doc.parent_path());
    fs::copy_file(file, doc);
    for (const auto &[m, rel] : media) {
      fs::create_directories((staged / rel).parent_path());
      fs::copy_file(m, staged / rel, fs::copy_options::overwrite_existing);
    }
  } catch (const fs::filesystem_error &e) {
    return failed(std::string("it could not be copied: ") + e.code().message());
  }
  UiThemeRead copy = read_ui_theme(app, doc.string());
  if (!copy.ok)
    return failed(copy.error);
  if (!copy.theme.base.empty()) {
    const UiThemeCatalogue have = scan_ui_themes(app, folders);
    if (!have.find(copy.theme.base)) {
      out.missing_base = copy.theme.base; // it installs, and is drawn without it until it is there
    } else if (UiThemeRead on = resolve_ui_theme_bases(app, copy, have.lookup()); !on.ok) {
      return failed(on.error);
    }
  }
  if (drop_font_files(copy.theme))
    out.notes.push_back("its font files are left out: a theme from a file carries none");

  const fs::path old = staging.dir / "old";
  std::vector<std::pair<fs::path, fs::path>> moved; // what was there, kept until the new one is in
  try {
    fs::create_directories(root);
    fs::create_directories(old);
    for (const fs::path &p : {alone, folder})
      if (fs::exists(p)) {
        fs::rename(p, old / p.filename());
        moved.emplace_back(p, old / p.filename());
      }
    fs::rename(staged, root / staged.filename());
  } catch (const fs::filesystem_error &e) {
    for (const auto &[was, kept] : moved)
      fs::rename(kept, was, ec);
    return failed(std::string("it could not be put in ") + folders.user + ": " +
                  e.code().message());
  }
  out.ok = true;
  return out;
}

// ---- what a backend honours ---------------------------------------------------------------------

// A backend that draws no look keeps its own, and honours none of one.
void Backend::apply_ui_look(const UiLook &look) { (void)look; }
UiLookSupport Backend::ui_look_support() const { return {}; }

const char *ui_look_colors_name(UiLookSupport::Colors c) {
  switch (c) {
  case UiLookSupport::Colors::all:
    return "all";
  case UiLookSupport::Colors::c256:
    return "256";
  case UiLookSupport::Colors::ansi:
    return "ansi";
  case UiLookSupport::Colors::none:
    break;
  }
  return "none";
}

const char *ui_look_metrics_name(UiLookSupport::Metrics m) {
  switch (m) {
  case UiLookSupport::Metrics::all:
    return "all";
  case UiLookSupport::Metrics::frames:
    return "frames";
  case UiLookSupport::Metrics::none:
    break;
  }
  return "none";
}

// ---- the mirror ---------------------------------------------------------------------------------

MirrorLeaves ui_look_mirror(const UiLook &look) {
  MirrorLeaves out;
  // Each role as it is seen, so a document can draw it (#rrggbb, composited).
  const std::array<UiColor, kUiRoleCount> o = ui_opaque_roles(look.roles);
  for (std::size_t i = 0; i < kUiRoleCount; ++i)
    out.emplace_back(std::string("roles.") + ui_role_name(static_cast<UiRole>(i)), o[i].hex());
  // Section 9's text pairs and the focus ring.
  const auto at = [&](UiRole r) { return o[static_cast<std::size_t>(r)]; };
  // high_contrast is held to AAA, every other theme to AA (Q13).
  const bool aaa = look.theme == "high_contrast";
  const auto pair = [&](const char *name, UiRole fg, UiRole bg, double need) {
    const double ratio = ui_contrast(at(fg), at(bg));
    out.emplace_back(std::string("contrast.") + name, two_places(ratio));
    out.emplace_back(std::string("contrast.") + name + ".under",
                     ratio < need ? metric_text(static_cast<float>(need)) : std::string());
  };
  const double text = aaa ? 7.0 : 4.5, edge = aaa ? 4.5 : 3.0;
  pair("text_on_surface", UiRole::text, UiRole::surface, text);
  pair("muted_on_surface", UiRole::muted, UiRole::surface, text);
  pair("link_on_surface", UiRole::link, UiRole::surface, text);
  pair("text_on_selection", UiRole::text, UiRole::selection, text);
  pair("on_accent_on_accent", UiRole::on_accent, UiRole::accent, text);
  pair("focus_against_surface", UiRole::focus, UiRole::surface, edge);
  const UiMetrics &m = look.metrics;
  out.emplace_back("metrics.window_rounding", metric_text(m.window_rounding));
  out.emplace_back("metrics.control_rounding", metric_text(m.control_rounding));
  out.emplace_back("metrics.window_border", metric_text(m.window_border));
  out.emplace_back("metrics.control_border", metric_text(m.control_border));
  out.emplace_back("metrics.indent", metric_text(m.indent));
  out.emplace_back("metrics.scrollbar", metric_text(m.scrollbar));
  out.emplace_back("metrics.window_padding", metric_text(m.window_padding));
  out.emplace_back("metrics.control_padding", metric_text(m.control_padding));
  out.emplace_back("metrics.spacing", metric_text(m.spacing));
  out.emplace_back("metrics.inner_spacing", metric_text(m.inner_spacing));
  return out;
}

MirrorLeaves ui_catalogue_mirror(const UiThemeCatalogue &catalogue) {
  MirrorLeaves out;
  for (std::size_t i = 0; i < catalogue.themes.size(); ++i) {
    const UiThemeEntry &e = catalogue.themes[i];
    const std::string at = "themes." + std::to_string(i) + ".";
    out.emplace_back(at + "id", e.id);
    out.emplace_back(at + "uri", e.uri);
    out.emplace_back(at + "name", e.name);
    out.emplace_back(at + "description", e.description);
    out.emplace_back(at + "variants", e.dark && e.light ? "dark,light" : e.dark ? "dark" : "light");
    out.emplace_back(at + "base", e.base);
    out.emplace_back(at + "source", e.source);
    for (UiRole r : kSwatchRoles) {
      const auto it = e.swatch.find(r);
      out.emplace_back(at + "swatch." + ui_role_name(r),
                       it == e.swatch.end() ? std::string() : it->second.hex());
    }
    out.emplace_back(at + "thumbnail", e.thumbnail);
  }
  return out;
}

MirrorLeaves ui_support_mirror(const UiLookSupport &support) {
  return {{"honours.colors", ui_look_colors_name(support.colors)},
          {"honours.metrics", ui_look_metrics_name(support.metrics)},
          {"honours.fonts", support.fonts ? "yes" : "no"},
          {"honours.main_window", support.main_window ? "yes" : "no"}};
}

} // namespace ariadne
} // namespace cvc
