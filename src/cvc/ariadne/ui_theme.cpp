// UI themes, the model (docs/roadmap/ARIADNE_THEMES.md, TH1; inc/cvc/ariadne/ui_theme.h).

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/color_value.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/ui_theme.h>
#include <cvc/ariadne/uri.h>
#include <exception>
#include <filesystem>
#include <set>
#include <utility>

#ifdef CVC_ARIADNE_HAVE_YAML
#include <yaml-cpp/yaml.h>
#endif

namespace cvc {
namespace ariadne {

namespace {
namespace fs = std::filesystem;

constexpr const char *kRoleNames[kUiRoleCount] = {
    "background", "surface", "raised",  "title",     "title_active", "text",       "muted",
    "border",     "control", "accent",  "on_accent", "selection",    "focus",      "link",
    "info",       "success", "warning", "error",     "on_info",      "on_success", "on_warning",
    "on_error",   "code",    "scrim",   "c0",        "c1",           "c2",         "c3",
    "c4",         "c5",      "c6",      "c7"};
constexpr const char *kBuiltinIds[] = {"default", "high_contrast", "slate", "sand"};
constexpr const char *kAnsiNames[16] = {
    "black",        "red",           "green",       "yellow",         "blue",
    "magenta",      "cyan",          "white",       "bright_black",   "bright_red",
    "bright_green", "bright_yellow", "bright_blue", "bright_magenta", "bright_cyan",
    "bright_white"};
// xterm's default values for the ANSI 16.
constexpr unsigned kXterm16[16] = {0x000000, 0xcd0000, 0x00cd00, 0xcdcd00, 0x0000ee, 0xcd00cd,
                                   0x00cdcd, 0xe5e5e5, 0x7f7f7f, 0xff0000, 0x00ff00, 0xffff00,
                                   0x5c5cff, 0xff00ff, 0x00ffff, 0xffffff};
constexpr unsigned kCubeLevels[6] = {0, 95, 135, 175, 215, 255};

constexpr std::size_t idx(UiRole r) { return static_cast<std::size_t>(r); }

constexpr UiColor rgb(unsigned hex, std::uint8_t a = 255) {
  return UiColor{static_cast<std::uint8_t>((hex >> 16) & 0xff),
                 static_cast<std::uint8_t>((hex >> 8) & 0xff),
                 static_cast<std::uint8_t>(hex & 0xff), a};
}

std::uint8_t to_u8(double v) {
  return static_cast<std::uint8_t>(std::lround(std::clamp(v, 0.0, 1.0) * 255.0));
}

double srgb_to_linear(double c) {
  return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}
double linear_to_srgb(double c) {
  return c <= 0.0031308 ? c * 12.92 : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
}

// OKLab to linear sRGB (Ottosson).
void oklab_to_linear(const UiOklab &k, double out[3]) {
  const double l_ = k.L + 0.3963377774 * k.a + 0.2158037573 * k.b;
  const double m_ = k.L - 0.1055613458 * k.a - 0.0638541728 * k.b;
  const double s_ = k.L - 0.0894841775 * k.a - 1.2914855480 * k.b;
  const double l = l_ * l_ * l_, m = m_ * m_ * m_, s = s_ * s_ * s_;
  out[0] = 4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s;
  out[1] = -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s;
  out[2] = -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s;
}

bool in_gamut(const double lin[3]) {
  constexpr double eps = 1e-6;
  return lin[0] >= -eps && lin[0] <= 1 + eps && lin[1] >= -eps && lin[1] <= 1 + eps &&
         lin[2] >= -eps && lin[2] <= 1 + eps;
}

constexpr UiColor kBlack = rgb(0x000000);
constexpr UiColor kWhite = rgb(0xffffff);

std::string_view trim(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
    s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
    s.remove_suffix(1);
  return s;
}
} // namespace

// ---- colours ------------------------------------------------------------------------------------

std::string UiColor::hex() const {
  char buf[16];
  if (a == 255)
    std::snprintf(buf, sizeof buf, "#%02x%02x%02x", r, g, b);
  else
    std::snprintf(buf, sizeof buf, "#%02x%02x%02x%02x", r, g, b, a);
  return buf;
}

bool parse_ui_color(std::string_view s, UiColor &out) {
  s = trim(s);
  if ((s.size() != 7 && s.size() != 9) || s[0] != '#')
    return false;
  for (std::size_t i = 1; i < s.size(); ++i)
    if (!std::isxdigit(static_cast<unsigned char>(s[i])))
      return false;
  float f[3];
  if (!parse_color_text(s.substr(0, 7), f))
    return false;
  UiColor c{to_u8(f[0]), to_u8(f[1]), to_u8(f[2]), 255};
  if (s.size() == 9)
    c.a = static_cast<std::uint8_t>(std::stoi(std::string(s.substr(7, 2)), nullptr, 16));
  out = c;
  return true;
}

UiColor ui_over(UiColor top, UiColor under) {
  const double ta = top.a / 255.0, ua = under.a / 255.0;
  const double oa = ta + ua * (1.0 - ta);
  if (oa <= 0.0)
    return UiColor{0, 0, 0, 0};
  const auto ch = [&](std::uint8_t t, std::uint8_t u) {
    return (t / 255.0 * ta + u / 255.0 * ua * (1.0 - ta)) / oa;
  };
  return UiColor{to_u8(ch(top.r, under.r)), to_u8(ch(top.g, under.g)), to_u8(ch(top.b, under.b)),
                 to_u8(oa)};
}

double ui_luminance(UiColor c) {
  return 0.2126 * srgb_to_linear(c.r / 255.0) + 0.7152 * srgb_to_linear(c.g / 255.0) +
         0.0722 * srgb_to_linear(c.b / 255.0);
}

double ui_contrast(UiColor a, UiColor b) {
  const double la = ui_luminance(a), lb = ui_luminance(b);
  return (std::max(la, lb) + 0.05) / (std::min(la, lb) + 0.05);
}

UiOklab ui_to_oklab(UiColor c) {
  const double r = srgb_to_linear(c.r / 255.0), g = srgb_to_linear(c.g / 255.0),
               b = srgb_to_linear(c.b / 255.0);
  const double l = std::cbrt(0.4122214708 * r + 0.5363325363 * g + 0.0514459929 * b);
  const double m = std::cbrt(0.2119034982 * r + 0.6806995451 * g + 0.1073969566 * b);
  const double s = std::cbrt(0.0883024619 * r + 0.2817188376 * g + 0.6299787005 * b);
  return UiOklab{0.2104542553 * l + 0.7936177850 * m - 0.0040720468 * s,
                 1.9779984951 * l - 2.4285922050 * m + 0.4505937099 * s,
                 0.0259040371 * l + 0.7827717662 * m - 0.8086757660 * s};
}

UiColor ui_from_oklab(const UiOklab &c, std::uint8_t alpha) {
  UiOklab k{std::clamp(c.L, 0.0, 1.0), c.a, c.b};
  double lin[3];
  oklab_to_linear(k, lin);
  if (!in_gamut(lin)) { // keep lightness and hue, give up chroma until it fits
    double lo = 0.0, hi = 1.0;
    for (int i = 0; i < 30; ++i) {
      const double mid = 0.5 * (lo + hi);
      oklab_to_linear(UiOklab{k.L, k.a * mid, k.b * mid}, lin);
      (in_gamut(lin) ? lo : hi) = mid;
    }
    oklab_to_linear(UiOklab{k.L, k.a * lo, k.b * lo}, lin);
  }
  return UiColor{to_u8(linear_to_srgb(std::clamp(lin[0], 0.0, 1.0))),
                 to_u8(linear_to_srgb(std::clamp(lin[1], 0.0, 1.0))),
                 to_u8(linear_to_srgb(std::clamp(lin[2], 0.0, 1.0))), alpha};
}

UiColor ui_mix(UiColor a, UiColor b, double t) {
  const UiOklab x = ui_to_oklab(a), y = ui_to_oklab(b);
  const double alpha = a.a + (b.a - a.a) * t;
  return ui_from_oklab(UiOklab{x.L + (y.L - x.L) * t, x.a + (y.a - x.a) * t, x.b + (y.b - x.b) * t},
                       static_cast<std::uint8_t>(std::lround(std::clamp(alpha, 0.0, 255.0))));
}

// ---- roles --------------------------------------------------------------------------------------

const char *ui_role_name(UiRole r) {
  const std::size_t i = idx(r);
  return i < kUiRoleCount ? kRoleNames[i] : "";
}

std::optional<UiRole> ui_role_from_name(std::string_view name) {
  for (std::size_t i = 0; i < kUiRoleCount; ++i)
    if (name == kRoleNames[i])
      return static_cast<UiRole>(i);
  return std::nullopt;
}

const char *ui_variant_name(UiVariant v) { return v == UiVariant::dark ? "dark" : "light"; }

namespace {
// `c` one lightness step of `step` (OKLab L) toward `toward`'s lightness, its hue kept.
UiColor step_toward(UiColor c, UiColor toward, double step) {
  UiOklab k = ui_to_oklab(c);
  const double target = ui_to_oklab(toward).L;
  k.L += target >= k.L ? step : -step;
  return ui_from_oklab(k, c.a);
}

// `c` stepped in lightness, away from `bg` (opaque), until it is `need`:1 on it, or as far as it
// goes.
UiColor step_until(UiColor c, UiColor bg, double need) {
  UiOklab k = ui_to_oklab(c);
  const double dir = ui_to_oklab(bg).L < 0.5 ? 0.01 : -0.01;
  UiColor out = c;
  for (int i = 0; i <= 100; ++i) {
    out = ui_from_oklab(k, c.a);
    if (ui_contrast(ui_over(out, bg), bg) >= need || k.L <= 0.0 || k.L >= 1.0)
      break;
    k.L = std::clamp(k.L + dir, 0.0, 1.0);
  }
  return out;
}

// `text` mixed toward `surface` until it is just `need`:1 on `bg` (surface, opaque): the dimmest
// that still reads. `text` itself when even it does not.
UiColor dim_until(UiColor text, UiColor surface, UiColor bg, double need) {
  if (ui_contrast(ui_over(text, bg), bg) < need)
    return text;
  double lo = 0.0, hi = 1.0;
  for (int i = 0; i < 30; ++i) {
    const double mid = 0.5 * (lo + hi);
    (ui_contrast(ui_over(ui_mix(text, surface, mid), bg), bg) >= need ? lo : hi) = mid;
  }
  return ui_mix(text, surface, lo);
}

// Black or white, whichever contrasts more with `bg` (opaque).
UiColor black_or_white(UiColor bg) {
  return ui_contrast(kBlack, bg) >= ui_contrast(kWhite, bg) ? kBlack : kWhite;
}

// A tone (success, warning, error) from its OKLCh hue, at the variant's lightness, stepped until
// it reads as text on `bg` (4.5:1, which a fill's 3:1 needs too).
UiColor tone(double hue_deg, bool dark, UiColor bg) {
  const double h = hue_deg * 3.14159265358979323846 / 180.0;
  const UiColor start =
      ui_from_oklab(UiOklab{dark ? 0.75 : 0.52, 0.13 * std::cos(h), 0.13 * std::sin(h)});
  return step_until(start, bg, 4.5);
}

UiColor variant_slot(UiVariant v, int i) {
  return rgb((v == UiVariant::dark ? kUiSlotsDark : kUiSlotsLight)[i]);
}
} // namespace

std::array<UiColor, kUiRoleCount> derive_ui_roles(const UiRoleColors &given, UiVariant variant) {
  std::array<UiColor, kUiRoleCount> out{};
  std::array<bool, kUiRoleCount> have{};
  for (std::size_t i = 0; i < kUiRoleCount; ++i)
    if (given[i]) {
      out[i] = *given[i];
      have[i] = true;
    }
  // A required role left out: default's, for the variant.
  bool any_missing = false;
  for (UiRole r : kUiRequiredRoles)
    any_missing = any_missing || !have[idx(r)];
  if (any_missing) {
    const UiTheme d = default_ui_theme();
    const UiThemeVariant *dv = d.variant(variant);
    for (UiRole r : kUiRequiredRoles)
      if (!have[idx(r)] && dv && dv->colors[idx(r)]) {
        out[idx(r)] = *dv->colors[idx(r)];
        have[idx(r)] = true;
      }
  }
  const auto set = [&](UiRole r, UiColor c) {
    if (!have[idx(r)]) {
      out[idx(r)] = c;
      have[idx(r)] = true;
    }
  };
  const auto get = [&](UiRole r) { return out[idx(r)]; };
  const bool dark = variant == UiVariant::dark;
  const UiColor bg = ui_over(get(UiRole::background), kBlack);
  const UiColor surface = ui_over(get(UiRole::surface), bg); // opaque, as text is read on it
  const UiColor text = get(UiRole::text), accent = get(UiRole::accent);

  set(UiRole::raised, step_toward(get(UiRole::surface), text, 0.06));
  set(UiRole::title, get(UiRole::raised));
  set(UiRole::title_active, ui_mix(get(UiRole::title), accent, 0.35));
  set(UiRole::muted, dim_until(text, get(UiRole::surface), surface, 4.5));
  set(UiRole::border, ui_mix(text, get(UiRole::surface), 0.80));
  set(UiRole::control, ui_mix(get(UiRole::surface), text, 0.08));
  set(UiRole::selection, ui_mix(get(UiRole::surface), accent, 0.35));
  set(UiRole::focus, accent);
  set(UiRole::link, step_until(accent, surface, 4.5));
  set(UiRole::info, accent);
  set(UiRole::success, tone(150.0, dark, surface));
  set(UiRole::warning, tone(75.0, dark, surface));
  set(UiRole::error, tone(27.0, dark, surface));
  set(UiRole::on_accent, black_or_white(ui_over(accent, surface)));
  set(UiRole::on_info, black_or_white(ui_over(get(UiRole::info), surface)));
  set(UiRole::on_success, black_or_white(ui_over(get(UiRole::success), surface)));
  set(UiRole::on_warning, black_or_white(ui_over(get(UiRole::warning), surface)));
  set(UiRole::on_error, black_or_white(ui_over(get(UiRole::error), surface)));
  set(UiRole::code, get(UiRole::control));
  UiColor scrim = get(UiRole::background);
  scrim.a = 153; // 60 %
  set(UiRole::scrim, scrim);
  for (int i = 0; i < 8; ++i)
    set(static_cast<UiRole>(idx(UiRole::c0) + i), variant_slot(variant, i));
  return out;
}

// ---- terminals ----------------------------------------------------------------------------------

bool parse_term_color(std::string_view s, TermColor &out) {
  s = trim(s);
  if (s == "default") {
    out = TermColor{};
    return true;
  }
  for (int i = 0; i < 16; ++i)
    if (s == kAnsiNames[i]) {
      out = TermColor{TermColor::Kind::index, i, {}};
      return true;
    }
  if (s.empty() || s.size() > 3)
    return false;
  int v = 0;
  for (char ch : s) {
    if (!std::isdigit(static_cast<unsigned char>(ch)))
      return false;
    v = v * 10 + (ch - '0');
  }
  if (v > 255)
    return false;
  out = TermColor{TermColor::Kind::index, v, {}};
  return true;
}

UiColor xterm_color(int index) {
  if (index < 0 || index > 255)
    return kBlack;
  if (index < 16)
    return rgb(kXterm16[index]);
  if (index < 232) {
    const int i = index - 16;
    return UiColor{static_cast<std::uint8_t>(kCubeLevels[i / 36]),
                   static_cast<std::uint8_t>(kCubeLevels[(i / 6) % 6]),
                   static_cast<std::uint8_t>(kCubeLevels[i % 6]), 255};
  }
  const auto v = static_cast<std::uint8_t>(8 + 10 * (index - 232));
  return UiColor{v, v, v, 255};
}

int nearest_xterm(UiColor c, int count) {
  const UiOklab k = ui_to_oklab(c);
  int best = 0;
  double best_d = 1e9;
  for (int i = 0; i < std::clamp(count, 1, 256); ++i) {
    const UiOklab x = ui_to_oklab(xterm_color(i));
    const double d =
        (k.L - x.L) * (k.L - x.L) + (k.a - x.a) * (k.a - x.a) + (k.b - x.b) * (k.b - x.b);
    if (d < best_d) {
      best_d = d;
      best = i;
    }
  }
  return best;
}

const char *term_depth_name(TermDepth d) {
  switch (d) {
  case TermDepth::truecolor:
    return "truecolour";
  case TermDepth::c256:
    return "256 colours";
  case TermDepth::c16:
    return "16 colours";
  case TermDepth::mono:
    return "mono";
  }
  return "";
}

std::array<UiColor, kUiRoleCount> ui_opaque_roles(const std::array<UiColor, kUiRoleCount> &r) {
  std::array<UiColor, kUiRoleCount> o{};
  const auto at = [&](UiRole x) { return r[idx(x)]; };
  const UiColor bg = ui_over(at(UiRole::background), kBlack);
  const UiColor surface = ui_over(at(UiRole::surface), bg);
  for (std::size_t i = 0; i < kUiRoleCount; ++i)
    o[i] = ui_over(r[i], surface);
  o[idx(UiRole::background)] = bg;
  o[idx(UiRole::surface)] = surface;
  o[idx(UiRole::title)] = ui_over(at(UiRole::title), bg);
  o[idx(UiRole::title_active)] = ui_over(at(UiRole::title_active), bg);
  o[idx(UiRole::on_accent)] = ui_over(at(UiRole::on_accent), o[idx(UiRole::accent)]);
  o[idx(UiRole::on_info)] = ui_over(at(UiRole::on_info), o[idx(UiRole::info)]);
  o[idx(UiRole::on_success)] = ui_over(at(UiRole::on_success), o[idx(UiRole::success)]);
  o[idx(UiRole::on_warning)] = ui_over(at(UiRole::on_warning), o[idx(UiRole::warning)]);
  o[idx(UiRole::on_error)] = ui_over(at(UiRole::on_error), o[idx(UiRole::error)]);
  return o;
}

namespace {
bool own_terminal_role(UiRole r) {
  return r == UiRole::text || r == UiRole::surface || r == UiRole::raised ||
         r == UiRole::background;
}
} // namespace

std::array<TermColor, kUiRoleCount> ui_term_ansi(const std::array<UiColor, kUiRoleCount> &roles,
                                                 const std::map<UiRole, TermColor> &given) {
  const std::array<UiColor, kUiRoleCount> o = ui_opaque_roles(roles);
  std::array<TermColor, kUiRoleCount> out{};
  for (std::size_t i = 0; i < kUiRoleCount; ++i) {
    const UiRole r = static_cast<UiRole>(i);
    if (auto it = given.find(r); it != given.end())
      out[i] = it->second;
    else if (own_terminal_role(r))
      out[i] = TermColor{};
    else
      out[i] = TermColor{TermColor::Kind::index, nearest_xterm(o[i], 16), {}};
  }
  return out;
}

TermColor ui_term_color(const UiLook &look, UiRole role, TermDepth d) {
  const UiColor c = ui_opaque_roles(look.roles)[idx(role)];
  switch (d) {
  case TermDepth::truecolor:
    return TermColor{TermColor::Kind::rgb, 0, c};
  case TermDepth::c256:
    return TermColor{TermColor::Kind::index, nearest_xterm(c, 256), {}};
  case TermDepth::c16: {
    TermColor t = look.ansi[idx(role)];
    if (t.kind == TermColor::Kind::index && t.index >= 16)
      t.index = nearest_xterm(xterm_color(t.index), 16);
    return t;
  }
  case TermDepth::mono:
    break;
  }
  return TermColor{};
}

UiColor ui_term_shown(const TermColor &c, bool foreground, bool on_dark) {
  switch (c.kind) {
  case TermColor::Kind::index:
    return xterm_color(c.index);
  case TermColor::Kind::rgb:
    return c.rgb;
  case TermColor::Kind::terminal:
    break;
  }
  if (foreground)
    return on_dark ? rgb(0xe5e5e5) : kBlack;
  return on_dark ? kBlack : kWhite;
}

UiTerminalColors ui_term_palette(const UiLook &look) {
  if (look.terminal.has_palette)
    return look.terminal;
  UiTerminalColors t = look.terminal;
  const std::array<UiColor, kUiRoleCount> o = ui_opaque_roles(look.roles);
  const UiColor text = o[idx(UiRole::text)], surface = o[idx(UiRole::surface)];
  const bool text_lighter = ui_luminance(text) > ui_luminance(surface);
  const UiColor dark = text_lighter ? surface : text, light = text_lighter ? text : surface;
  const auto opaque = [](UiColor c) {
    c.a = 255;
    return c;
  };
  t.foreground = text;
  t.background = surface;
  t.cursor = o[idx(UiRole::accent)];
  t.palette[0] = dark;
  t.palette[8] = opaque(ui_mix(dark, light, 0.35));
  t.palette[7] = opaque(ui_mix(dark, light, 0.8));
  t.palette[15] = light;
  t.palette[1] = o[idx(UiRole::error)];
  t.palette[2] = o[idx(UiRole::success)];
  t.palette[3] = o[idx(UiRole::warning)];
  t.palette[4] = o[idx(UiRole::info)];
  t.palette[5] = xterm_color(5);
  t.palette[6] = o[idx(UiRole::link)];
  for (int i = 1; i <= 6; ++i)
    t.palette[static_cast<std::size_t>(i + 8)] =
        opaque(ui_mix(t.palette[static_cast<std::size_t>(i)], light, 0.25));
  return t;
}

std::string ui_page_look_json(const UiLook &look) {
  std::string j = std::string("{\"variant\":\"") + ui_variant_name(look.variant) + "\"";
  if (look.native && !look.terminal.has_palette)
    return j + ",\"native\":true}";
  const auto opaque = [](UiColor c) {
    c.a = 255;
    return c.hex();
  };
  const auto put = [&j](bool first, const char *key, const std::string &hex) {
    j += std::string(first ? "" : ",") + "\"" + key + "\":\"" + hex + "\"";
  };
  const UiTerminalColors t = ui_term_palette(look);
  const std::array<UiColor, kUiRoleCount> o = ui_opaque_roles(look.roles);
  const auto role = [&o, &opaque](UiRole r) { return opaque(o[idx(r)]); };
  j += ",\"theme\":{";
  put(true, "foreground", opaque(t.foreground));
  put(false, "background", opaque(t.background));
  put(false, "cursor", opaque(t.cursor));
  put(false, "cursorAccent", opaque(t.background));
  put(false, "selectionBackground", role(UiRole::selection));
  put(false, "selectionForeground", role(UiRole::text));
  const char *const kNames[16] = {"black",       "red",           "green",       "yellow",
                                  "blue",        "magenta",       "cyan",        "white",
                                  "brightBlack", "brightRed",     "brightGreen", "brightYellow",
                                  "brightBlue",  "brightMagenta", "brightCyan",  "brightWhite"};
  for (std::size_t i = 0; i < 16; ++i)
    put(false, kNames[i], opaque(t.palette[i]));
  j += "},\"css\":{";
  put(true, "--bg", role(UiRole::background));
  put(false, "--fg", role(UiRole::text));
  put(false, "--dim", role(UiRole::muted));
  put(false, "--line", role(UiRole::border));
  put(false, "--accent", role(UiRole::accent));
  put(false, "--bad", role(UiRole::error));
  return j + "}}";
}

TermPair ui_term_pair(const UiLook &look, UiRole fg, UiRole bg, TermDepth d) {
  TermPair p{ui_term_color(look, fg, d), ui_term_color(look, bg, d), false};
  // One side the terminal's own and the other a set colour: the own side as its nearest of the
  // 16 (or 256), so the pair is the one section 9 measured whatever the terminal's own colours
  // are: a dark variant's bright white text stays on black on a light terminal.
  const bool own_fg = p.fg.kind == TermColor::Kind::terminal,
             own_bg = p.bg.kind == TermColor::Kind::terminal;
  if (own_fg != own_bg && d != TermDepth::mono) {
    const UiColor rgb = ui_opaque_roles(look.roles)[idx(own_fg ? fg : bg)];
    (own_fg ? p.fg : p.bg) = d == TermDepth::truecolor
                                 ? TermColor{TermColor::Kind::rgb, 0, rgb}
                                 : TermColor{TermColor::Kind::index,
                                             nearest_xterm(rgb, d == TermDepth::c16 ? 16 : 256),
                                             {}};
  }
  const bool dark = look.variant == UiVariant::dark;
  if (ui_term_shown(p.fg, true, dark) == ui_term_shown(p.bg, false, dark))
    p = TermPair{TermColor{}, TermColor{}, true};
  return p;
}

// ---- contrast -----------------------------------------------------------------------------------

std::vector<UiContrastShortfall> check_ui_contrast(const UiLook &look, TermDepth d, bool aaa) {
  std::vector<UiContrastShortfall> out;
  if (d == TermDepth::mono)
    return out;
  const bool dark = look.variant == UiVariant::dark;
  const std::array<UiColor, kUiRoleCount> o = ui_opaque_roles(look.roles);
  // The ratio of `a` over `b` as drawn at this depth. `fill`: a terminal draws `a` as a background
  // (a button, a field), else as text or a line. A text pair that becomes one colour there is
  // drawn inverse (5.4) and passes: 0 here. Anything else that does is not seen: 1.
  const auto ratio = [&](UiRole a, UiRole b, bool fill, bool text_pair) {
    if (d == TermDepth::truecolor)
      return ui_contrast(ui_over(look.role(a), o[idx(b)]), o[idx(b)]);
    const UiColor f = ui_term_shown(ui_term_color(look, a, d), !fill, dark);
    const UiColor g = ui_term_shown(ui_term_color(look, b, d), false, dark);
    if (f == g)
      return text_pair ? 0.0 : 1.0;
    return ui_contrast(f, g);
  };
  const auto need = [&](double aa_need, double aaa_need) { return aaa ? aaa_need : aa_need; };
  const auto short_of = [&](const std::string &pair, double r, double n) {
    if (r != 0.0 && r + 1e-9 < n)
      out.push_back({pair, r, n});
  };
  const auto on = [&](UiRole fg, UiRole bg, double n) {
    short_of(std::string(ui_role_name(fg)) + " on " + ui_role_name(bg), ratio(fg, bg, false, true),
             n);
  };
  const auto against = [&](UiRole a, bool fill, double n) {
    short_of(std::string(ui_role_name(a)) + " against surface",
             ratio(a, UiRole::surface, fill, false), n);
  };
  const double text = need(4.5, 7.0), ui = need(3.0, 4.5);
  for (UiRole bg :
       {UiRole::surface, UiRole::raised, UiRole::control, UiRole::selection, UiRole::title_active})
    on(UiRole::text, bg, text);
  for (UiRole fg : {UiRole::muted, UiRole::link})
    for (UiRole bg : {UiRole::surface, UiRole::raised})
      on(fg, bg, text);
  on(UiRole::on_accent, UiRole::accent, text);
  on(UiRole::on_accent, UiRole::focus, text);
  on(UiRole::on_info, UiRole::info, text);
  on(UiRole::on_success, UiRole::success, text);
  on(UiRole::on_warning, UiRole::warning, text);
  on(UiRole::on_error, UiRole::error, text);
  for (UiRole t : {UiRole::info, UiRole::success, UiRole::warning, UiRole::error})
    on(t, UiRole::surface, text);
  against(UiRole::focus, false, ui);
  against(UiRole::accent, true, ui);
  // An input's edge: its field or its border against the window, whichever shows more.
  short_of("control or border against surface",
           std::max(ratio(UiRole::control, UiRole::surface, true, false),
                    ratio(UiRole::border, UiRole::surface, false, false)),
           ui);
  for (int i = 0; i < 8; ++i)
    against(static_cast<UiRole>(idx(UiRole::c0) + i), false, 3.0);
  return out;
}

// ---- a theme ------------------------------------------------------------------------------------

UiVariant UiTheme::first_variant() const {
  if (default_variant && variant(*default_variant))
    return *default_variant;
  return dark || !light ? UiVariant::dark : UiVariant::light;
}

bool valid_ui_theme_id(std::string_view id) {
  if (id.empty() || id.size() > 64)
    return false;
  return std::all_of(id.begin(), id.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
  });
}

std::string ui_theme_id_for(const std::string &path) {
  std::string p = path;
  if (const auto sep = p.find("://"); sep != std::string::npos)
    p = p.substr(sep + 3);
  const fs::path f = fs::path(p).lexically_normal();
  if (f.filename() == "theme.ari")
    return f.parent_path().filename().string();
  return f.stem().string();
}

std::vector<std::string> builtin_ui_theme_ids() {
  return std::vector<std::string>(std::begin(kBuiltinIds), std::end(kBuiltinIds));
}

bool is_builtin_ui_theme(std::string_view id) {
  return std::any_of(std::begin(kBuiltinIds), std::end(kBuiltinIds),
                     [&](const char *b) { return id == b; });
}

namespace {
// Section 3.4's metrics and their clamps: one number each, or a pair (x, y).
struct MetricOne {
  const char *key;
  std::optional<float> UiMetrics::*field;
  float lo, hi;
};
struct MetricTwo {
  const char *key;
  std::optional<std::array<float, 2>> UiMetrics::*field;
  float hi0, hi1;
};
constexpr MetricOne kMetricOne[] = {{"window_rounding", &UiMetrics::window_rounding, 0, 16},
                                    {"control_rounding", &UiMetrics::control_rounding, 0, 12},
                                    {"window_border", &UiMetrics::window_border, 0, 3},
                                    {"control_border", &UiMetrics::control_border, 0, 3},
                                    {"indent", &UiMetrics::indent, 0, 48},
                                    {"scrollbar", &UiMetrics::scrollbar, 6, 32}};
constexpr MetricTwo kMetricTwo[] = {{"window_padding", &UiMetrics::window_padding, 32, 32},
                                    {"control_padding", &UiMetrics::control_padding, 24, 16},
                                    {"spacing", &UiMetrics::spacing, 24, 16},
                                    {"inner_spacing", &UiMetrics::inner_spacing, 16, 16}};

std::optional<float> number_of(std::string_view t) {
  t = trim(t);
  if (t.empty())
    return std::nullopt;
  const std::string s(t);
  char *end = nullptr;
  const double v = std::strtod(s.c_str(), &end);
  if (end != s.c_str() + s.size() || !std::isfinite(v))
    return std::nullopt;
  return static_cast<float>(v);
}
} // namespace

bool set_ui_metric(UiMetrics &m, std::string_view name, std::string_view text) {
  for (const MetricOne &o : kMetricOne)
    if (name == o.key) {
      const auto v = number_of(text);
      if (!v)
        return false;
      m.*o.field = std::clamp(*v, o.lo, o.hi);
      return true;
    }
  for (const MetricTwo &t : kMetricTwo)
    if (name == t.key) {
      // "8,4", "8 4" or "[8, 4]".
      std::string s(text);
      for (char &c : s)
        if (c == '[' || c == ']' || c == ',')
          c = ' ';
      const std::string_view sv = trim(s);
      const std::size_t gap = sv.find(' ');
      if (gap == std::string_view::npos)
        return false;
      const auto x = number_of(sv.substr(0, gap)), y = number_of(sv.substr(gap + 1));
      if (!x || !y)
        return false;
      m.*t.field = std::array<float, 2>{std::clamp(*x, 0.0f, t.hi0), std::clamp(*y, 0.0f, t.hi1)};
      return true;
    }
  return false;
}

std::vector<std::string> ui_metric_names() {
  std::vector<std::string> out;
  for (const MetricOne &o : kMetricOne)
    out.emplace_back(o.key);
  for (const MetricTwo &t : kMetricTwo)
    out.emplace_back(t.key);
  return out;
}

namespace {
std::vector<UiRole> missing_required(const UiThemeVariant &v) {
  std::vector<UiRole> out;
  for (UiRole r : kUiRequiredRoles)
    if (!v.colors[idx(r)])
      out.push_back(r);
  return out;
}

// The first variant that lacks a required role, as "the dark variant lacks surface, text".
std::string required_problem(const UiTheme &t) {
  if (!t.dark && !t.light)
    return "it has no variant (theme: variants: gives dark:, light: or both)";
  for (UiVariant v : {UiVariant::dark, UiVariant::light}) {
    const UiThemeVariant *tv = t.variant(v);
    if (!tv)
      continue;
    const std::vector<UiRole> m = missing_required(*tv);
    if (m.empty())
      continue;
    std::string s = std::string("its ") + ui_variant_name(v) + " variant lacks ";
    for (std::size_t i = 0; i < m.size(); ++i)
      s += (i ? ", " : "") + std::string(ui_role_name(m[i]));
    return s + " (background, surface, text and accent are required)";
  }
  return "";
}

template <class T> void over(std::optional<T> &base, const std::optional<T> &top) {
  if (top)
    base = top;
}
void over(std::string &base, const std::string &top) {
  if (!top.empty())
    base = top;
}

UiMetrics merge_metrics(UiMetrics m, const UiMetrics &t) {
  over(m.window_rounding, t.window_rounding);
  over(m.control_rounding, t.control_rounding);
  over(m.window_border, t.window_border);
  over(m.control_border, t.control_border);
  over(m.indent, t.indent);
  over(m.scrollbar, t.scrollbar);
  over(m.window_padding, t.window_padding);
  over(m.control_padding, t.control_padding);
  over(m.spacing, t.spacing);
  over(m.inner_spacing, t.inner_spacing);
  return m;
}

UiFont merge_font(UiFont f, const UiFont &t) {
  over(f.family, t.family);
  over(f.size, t.size);
  over(f.weight, t.weight);
  over(f.regular, t.regular);
  over(f.bold, t.bold);
  over(f.italic, t.italic);
  over(f.bold_italic, t.bold_italic);
  over(f.file, t.file);
  return f;
}

UiFonts merge_fonts(const UiFonts &f, const UiFonts &t) {
  return UiFonts{merge_font(f.ui, t.ui), merge_font(f.mono, t.mono)};
}

UiThemeVariant merge_variant(UiThemeVariant v, const UiThemeVariant &t, bool base_native) {
  for (std::size_t i = 0; i < kUiRoleCount; ++i)
    if (t.colors[i]) {
      v.colors[i] = t.colors[i];
      if (base_native)
        v.above_native.set(i);
    }
  v.above_native |= t.above_native;
  v.metrics = merge_metrics(v.metrics, t.metrics);
  v.fonts = merge_fonts(v.fonts, t.fonts);
  for (const auto &kv : t.main_window)
    v.main_window[kv.first] = kv.second;
  for (const auto &kv : t.terminal.ansi)
    v.terminal.ansi[kv.first] = kv.second;
  if (t.terminal.has_palette) {
    v.terminal.has_palette = true;
    v.terminal.foreground = t.terminal.foreground;
    v.terminal.background = t.terminal.background;
    v.terminal.cursor = t.terminal.cursor;
    v.terminal.palette = t.terminal.palette;
  }
  over(v.terminal.frame, t.terminal.frame);
  over(v.terminal.frame_focused, t.terminal.frame_focused);
  over(v.canvas.ink, t.canvas.ink);
  over(v.canvas.paper, t.canvas.paper);
  return v;
}
} // namespace

UiTheme merge_ui_theme(const UiTheme &base, const UiTheme &top) {
  UiTheme m = top;
  m.native = base.native;
  m.base = top.base;
  if (!top.default_variant)
    m.default_variant = base.default_variant;
  m.metrics = merge_metrics(base.metrics, top.metrics);
  m.fonts = merge_fonts(base.fonts, top.fonts);
  m.imgui = base.imgui;
  for (const auto &kv : top.imgui)
    m.imgui[kv.first] = kv.second;
  const auto variant =
      [&](const std::optional<UiThemeVariant> &b,
          const std::optional<UiThemeVariant> &t) -> std::optional<UiThemeVariant> {
    if (b && t)
      return merge_variant(*b, *t, base.native);
    if (t)
      return merge_variant(UiThemeVariant{}, *t, base.native);
    return b;
  };
  m.dark = variant(base.dark, top.dark);
  m.light = variant(base.light, top.light);
  return m;
}

UiThemeRead resolve_ui_theme_bases(cvc::app &app, UiThemeRead read, const UiThemeLookup &lookup) {
  if (!read.ok)
    return read;
  const auto fail = [&](const std::string &why) {
    UiThemeRead r;
    r.error = "ui theme '" + read.theme.id + "': " + why;
    r.warnings = std::move(read.warnings);
    r.theme = default_ui_theme(); // what a host draws instead (4.2)
    return r;
  };
  std::vector<UiTheme> chain{read.theme};
  std::vector<std::string> ids{read.theme.id};
  for (std::string next = read.theme.base; !next.empty();) {
    if (std::find(ids.begin(), ids.end(), next) != ids.end()) {
      std::string path;
      for (const std::string &i : ids)
        path += i + " -> ";
      return fail("its bases make a cycle: " + path + next);
    }
    if (chain.size() > kUiThemeMaxBases)
      return fail("it builds on more than " + std::to_string(kUiThemeMaxBases) +
                  " themes (base: through '" + next + "')");
    const std::optional<UiThemeSource> src = lookup ? lookup(next) : std::nullopt;
    if (!src) {
      read.warnings.push_back("ui theme '" + chain.back().id + "': its base '" + next +
                              "' is not installed; it goes on without it");
      break;
    }
    UiThemeReadOptions opt;
    opt.builtin = src->builtin;
    UiThemeRead b = read_ui_theme(app, src->uri, opt);
    if (!b.ok) {
      read.warnings.push_back("ui theme '" + chain.back().id + "': its base '" + next +
                              "' cannot be read (" + b.error + "); it goes on without it");
      break;
    }
    read.warnings.insert(read.warnings.end(), b.warnings.begin(), b.warnings.end());
    ids.push_back(next);
    next = b.theme.base;
    chain.push_back(std::move(b.theme));
  }
  UiTheme m = chain.back();
  for (std::size_t i = chain.size() - 1; i-- > 0;)
    m = merge_ui_theme(m, chain[i]);
  if (const std::string why = required_problem(m); !why.empty())
    return fail(why);
  read.theme = std::move(m);
  return read;
}

// ---- default, compiled in -----------------------------------------------------------------------

UiTheme default_ui_theme() {
  UiTheme t;
  t.id = "default";
  t.name = "Default";
  t.description = "Today's look: ImGui's own dark and light styles, and a terminal's own colours";
  t.author = "libcvc";
  t.license = "LGPL-2.1-only";
  t.native = true;
  t.default_variant = UiVariant::dark;
  // What FTXUI draws today (ftxui_backend.cpp): links cyan, code runs on grey 23, a lit card on
  // dark grey, the tray's tones blue, yellow and red with bright white (FTXUI's White, 15) or
  // black on them; every other role in the terminal's own colours, and the chart's slots their
  // nearest of the 16.
  std::map<UiRole, TermColor> ansi;
  const auto index = [](int i) { return TermColor{TermColor::Kind::index, i, {}}; };
  for (UiRole r : {UiRole::title, UiRole::title_active, UiRole::muted, UiRole::border,
                   UiRole::control, UiRole::accent, UiRole::on_accent, UiRole::focus,
                   UiRole::success, UiRole::on_success, UiRole::scrim})
    ansi[r] = TermColor{};
  ansi[UiRole::selection] = index(8);
  ansi[UiRole::link] = index(6);
  ansi[UiRole::code] = index(237);
  ansi[UiRole::info] = index(4);
  ansi[UiRole::warning] = index(3);
  ansi[UiRole::error] = index(1);
  ansi[UiRole::on_info] = index(15);
  ansi[UiRole::on_warning] = index(0);
  ansi[UiRole::on_error] = index(15);
  const auto put = [](UiThemeVariant &v, UiRole r, unsigned hex, std::uint8_t a = 255) {
    v.colors[idx(r)] = rgb(hex, a);
  };
  // Dark: ImGui's StyleColorsDark() (imgui 1.92), the main window's colour behind it, and the
  // tray's tones (ImGuiBackend.cpp).
  UiThemeVariant d;
  put(d, UiRole::background, 0x171a1f);
  put(d, UiRole::surface, 0x0f0f0f, 0xf0);
  put(d, UiRole::raised, 0x141414, 0xf0);
  put(d, UiRole::title, 0x0a0a0a);
  put(d, UiRole::title_active, 0x294a7a);
  put(d, UiRole::text, 0xffffff);
  put(d, UiRole::muted, 0x808080);
  put(d, UiRole::border, 0x6e6e80, 0x80);
  put(d, UiRole::control, 0x294a7a, 0x8a);
  put(d, UiRole::accent, 0x4296fa);
  put(d, UiRole::on_accent, 0xffffff);
  put(d, UiRole::selection, 0x4296fa, 0x59);
  put(d, UiRole::focus, 0x4296fa);
  put(d, UiRole::link, 0x4296fa);
  put(d, UiRole::info, 0x408cf0);
  put(d, UiRole::warning, 0xeba028);
  put(d, UiRole::error, 0xe14040);
  put(d, UiRole::on_info, 0xffffff);
  put(d, UiRole::on_warning, 0xffffff);
  put(d, UiRole::on_error, 0xffffff);
  put(d, UiRole::scrim, 0xcccccc, 0x59);
  d.terminal.ansi = ansi;
  // Light: ImGui's StyleColorsLight().
  UiThemeVariant l;
  put(l, UiRole::background, 0xe0e0e0);
  put(l, UiRole::surface, 0xf0f0f0);
  put(l, UiRole::raised, 0xffffff, 0xfa);
  put(l, UiRole::title, 0xf5f5f5);
  put(l, UiRole::title_active, 0xd1d1d1);
  put(l, UiRole::text, 0x000000);
  put(l, UiRole::muted, 0x999999);
  put(l, UiRole::border, 0x000000, 0x4d);
  put(l, UiRole::control, 0xffffff);
  put(l, UiRole::accent, 0x4296fa);
  put(l, UiRole::on_accent, 0x000000);
  put(l, UiRole::selection, 0x4296fa, 0x59);
  put(l, UiRole::focus, 0x4296fa, 0xcc);
  put(l, UiRole::link, 0x4296fa);
  put(l, UiRole::info, 0x408cf0);
  put(l, UiRole::warning, 0xeba028);
  put(l, UiRole::error, 0xe14040);
  put(l, UiRole::on_info, 0xffffff);
  put(l, UiRole::on_warning, 0xffffff);
  put(l, UiRole::on_error, 0xffffff);
  put(l, UiRole::scrim, 0x333333, 0x59);
  l.terminal.ansi = ansi;
  t.dark = std::move(d);
  t.light = std::move(l);
  return t;
}

// ---- the look -----------------------------------------------------------------------------------

UiLook resolve_ui_look(const UiTheme &theme, UiMode mode, const UiOverrides &overrides,
                       const UiHostFacts &host) {
  UiLook look;
  look.theme = theme.id;
  look.native = theme.native;
  UiVariant want = theme.first_variant();
  if (mode == UiMode::dark)
    want = UiVariant::dark;
  else if (mode == UiMode::light)
    want = UiVariant::light;
  else if (host.system)
    want = *host.system;
  const UiThemeVariant *tv = theme.variant(want);
  if (!tv) { // a theme with one variant always shows it
    want = theme.first_variant();
    tv = theme.variant(want);
  }
  const UiTheme fallback = tv ? UiTheme() : default_ui_theme();
  if (!tv) {
    want = UiVariant::dark;
    tv = fallback.variant(want);
  }
  look.variant = want;

  // 1-3: the variant's roles, the user's over them, then every role still empty derived.
  const UiRoleColors &given = tv->colors;
  UiRoleColors with_user = given;
  for (std::size_t i = 0; i < kUiRoleCount; ++i)
    look.given.set(i, given[i].has_value());
  look.overridden = tv->above_native;
  for (const auto &kv : overrides.colors) {
    with_user[idx(kv.first)] = kv.second;
    look.overridden.set(idx(kv.first));
  }
  const std::array<UiColor, kUiRoleCount> own = derive_ui_roles(given, want);
  std::array<UiColor, kUiRoleCount> roles = derive_ui_roles(with_user, want);

  // 4: the floor. A text, muted or link override under 3:1 on surface is never applied: the
  // theme's own is (4.2), and what derives from it is derived again. A theme's own value is its
  // own, under the floor or not: the Appearance section shows its ratios (section 9).
  const auto under = [&](const std::array<UiColor, kUiRoleCount> &r, UiRole fg) {
    const std::array<UiColor, kUiRoleCount> o = ui_opaque_roles(r);
    return ui_contrast(ui_over(r[idx(fg)], o[idx(UiRole::surface)]), o[idx(UiRole::surface)]) < 3.0;
  };
  constexpr UiRole kFloor[] = {UiRole::text, UiRole::muted, UiRole::link};
  const auto keep_own = [&](UiRole r) {
    with_user[idx(r)] = given[idx(r)];
    if (!tv->above_native[idx(r)])
      look.overridden.reset(idx(r));
    roles = derive_ui_roles(with_user, want);
  };
  for (UiRole r : kFloor)
    if (under(roles, r) && roles[idx(r)] != own[idx(r)]) {
      look.warnings.push_back(std::string(ui_role_name(r)) + " " + roles[idx(r)].hex() +
                              " is under 3:1 on surface: the theme's own is used");
      keep_own(r);
    }
  // An override of surface or background that leaves the theme's text under 3:1.
  if (std::any_of(std::begin(kFloor), std::end(kFloor),
                  [&](UiRole r) { return under(roles, r) && !under(own, r); })) {
    look.warnings.push_back("surface " + roles[idx(UiRole::surface)].hex() +
                            " leaves text under 3:1: the theme's own surface is used");
    keep_own(UiRole::surface);
    keep_own(UiRole::background);
    for (UiRole r : kFloor)
      if (under(roles, r) && !under(own, r))
        keep_own(r);
  }
  look.roles = roles;

  // The metrics, fonts and the rest: the theme's, the variant's, the user's.
  look.metrics = merge_metrics(merge_metrics(theme.metrics, tv->metrics), overrides.metrics);
  look.fonts = merge_fonts(merge_fonts(theme.fonts, tv->fonts), overrides.fonts);
  look.scale = std::clamp(host.scale, 0.5f, 3.0f);
  look.terminal = tv->terminal;
  look.ansi = ui_term_ansi(look.roles, tv->terminal.ansi);
  look.ink = tv->canvas.ink ? *tv->canvas.ink : look.role(UiRole::text);
  look.paper = tv->canvas.paper ? *tv->canvas.paper : UiColor{0, 0, 0, 0};
  look.main_window = tv->main_window;
  look.imgui = theme.imgui;
  return look;
}

// ---- reading a theme document -------------------------------------------------------------------

#ifdef CVC_ARIADNE_HAVE_YAML
namespace {

// Count `n`'s nodes, each alias as the copy it stands for, stopping past `limit`.
bool count_nodes(const YAML::Node &n, std::size_t &count, std::size_t limit, int depth) {
  if (++count > limit || depth > 200)
    return false;
  if (n.IsMap()) {
    for (const auto &kv : n)
      if (!count_nodes(kv.first, count, limit, depth + 1) ||
          !count_nodes(kv.second, count, limit, depth + 1))
        return false;
  } else if (n.IsSequence()) {
    for (const auto &e : n)
      if (!count_nodes(e, count, limit, depth + 1))
        return false;
  }
  return true;
}

// The first thing under `n` (theme:'s map, at depth 0) that breaks a cap or is an expression:
// maps and lists deeper than kUiThemeMaxDepth, text longer than kUiThemeMaxString, a value that
// starts with `(` or is tagged !clew. "" when none.
std::string first_refusal(const YAML::Node &n, std::size_t depth, const std::string &where) {
  if (n.Tag() == "!clew")
    return where + " is tagged !clew: a theme holds no programs";
  if (n.IsScalar()) {
    const std::string &s = n.Scalar();
    if (s.size() > kUiThemeMaxString)
      return where + " is longer than " + std::to_string(kUiThemeMaxString) + " bytes";
    if (!trim(s).empty() && trim(s).front() == '(')
      return where + " starts with '(': a theme holds no expressions";
    return "";
  }
  if (!n.IsMap() && !n.IsSequence())
    return "";
  if (depth > kUiThemeMaxDepth)
    return where + " nests deeper than " + std::to_string(kUiThemeMaxDepth) + " levels";
  if (n.IsMap()) {
    for (const auto &kv : n) {
      const std::string key = kv.first.IsScalar() ? kv.first.Scalar() : "?";
      if (std::string why = first_refusal(kv.first, depth + 1, where + "." + key); !why.empty())
        return why;
      if (std::string why = first_refusal(kv.second, depth + 1, where + "." + key); !why.empty())
        return why;
    }
  } else {
    std::size_t i = 0;
    for (const auto &e : n) {
      const std::string at = where + "[" + std::to_string(i++) + "]";
      if (std::string why = first_refusal(e, depth + 1, at); !why.empty())
        return why;
    }
  }
  return "";
}

std::string text_of(const YAML::Node &n) { return n && n.IsScalar() ? n.Scalar() : std::string(); }

constexpr const char *kFits[] = {"cover", "contain", "fill", "tile", "center"};
constexpr const char *kFrames[] = {"rounded", "light", "heavy", "double"};

// One theme document being read.
struct Reader {
  cvc::app &app;
  std::string id, dir;
  bool builtin = false;
  bool schema_checked = false; // the schema check ran: it reports unknown keys itself
  std::vector<std::string> warnings;
  std::string error;

  void warn(const std::string &w) { warnings.push_back("ui theme '" + id + "': " + w); }
  void unknown(const std::string &key, const std::string &where) {
    if (!schema_checked)
      warn("unknown key '" + key + "' in " + where + " (skipped)");
  }
  bool fail(const std::string &e) {
    if (error.empty())
      error = "ui theme '" + id + "': " + e;
    return false;
  }

  // A path inside the theme's directory, absolute once read (as written when there is none).
  bool inside(const std::string &rel, const std::string &what, std::string &out) {
    const std::string bad = what + " '" + rel + "' leaves the theme's directory";
    if (rel.empty() || rel.find("://") != std::string::npos || rel.find(':') != std::string::npos ||
        rel.front() == '/' || rel.front() == '\\')
      return fail(bad);
    const fs::path p = fs::path(rel).lexically_normal();
    if (p.is_absolute() || p.has_root_name() || p.empty())
      return fail(bad);
    for (const fs::path &part : p)
      if (part == "..")
        return fail(bad);
    if (dir.empty()) {
      out = p.generic_string();
      return true;
    }
    const fs::path full = (fs::path(dir) / p).lexically_normal();
    std::error_code ec;
    if (fs::exists(full, ec)) { // a link may point out
      const fs::path real = fs::weakly_canonical(full, ec);
      const fs::path root = fs::weakly_canonical(fs::path(dir), ec);
      const fs::path rel_real = real.lexically_relative(root);
      if (ec || rel_real.empty() || *rel_real.begin() == "..")
        return fail(bad);
    }
    out = full.generic_string();
    return true;
  }

  std::optional<UiColor> color(const YAML::Node &n, const std::string &where) {
    UiColor c;
    if (n.IsScalar() && parse_ui_color(n.Scalar(), c))
      return c;
    warn(where + ": '" + text_of(n) + "' is not a colour (#rrggbb or #rrggbbaa); skipped");
    return std::nullopt;
  }

  std::optional<double> number(const YAML::Node &n, const std::string &where) {
    if (n.IsScalar()) {
      try {
        const double v = n.as<double>();
        if (std::isfinite(v))
          return v;
      } catch (const std::exception &) {
      }
    }
    warn(where + ": '" + text_of(n) + "' is not a number; skipped");
    return std::nullopt;
  }

  std::optional<bool> flag(const YAML::Node &n, const std::string &where) {
    if (n.IsScalar()) {
      try {
        return n.as<bool>();
      } catch (const std::exception &) {
      }
    }
    warn(where + ": '" + text_of(n) + "' is not true or false; skipped");
    return std::nullopt;
  }

  void metrics(const YAML::Node &n, UiMetrics &m, const std::string &where) {
    if (!n.IsMap())
      return warn(where + " is not a map; skipped");
    for (const auto &kv : n) {
      const std::string key = text_of(kv.first);
      const std::string at = where + "." + key;
      bool known = false;
      for (const MetricOne &o : kMetricOne)
        if (key == o.key) {
          known = true;
          if (const auto v = number(kv.second, at))
            m.*o.field = std::clamp(static_cast<float>(*v), o.lo, o.hi);
        }
      for (const MetricTwo &t : kMetricTwo)
        if (key == t.key) {
          known = true;
          if (!kv.second.IsSequence() || kv.second.size() != 2) {
            warn(at + " is not [x, y]; skipped");
            continue;
          }
          const auto x = number(kv.second[0], at), y = number(kv.second[1], at);
          if (x && y)
            m.*t.field = std::array<float, 2>{std::clamp(static_cast<float>(*x), 0.0f, t.hi0),
                                              std::clamp(static_cast<float>(*y), 0.0f, t.hi1)};
        }
      if (!known)
        unknown(key, where);
    }
  }

  bool font(const YAML::Node &n, UiFont &f, const std::string &where) {
    if (!n.IsMap()) {
      warn(where + " is not a map; skipped");
      return true;
    }
    for (const auto &kv : n) {
      const std::string key = text_of(kv.first);
      const std::string at = where + "." + key;
      if (key == "family") {
        f.family = text_of(kv.second);
      } else if (key == "size") {
        if (const auto v = number(kv.second, at))
          f.size = std::clamp(static_cast<float>(*v), 6.0f, 72.0f);
      } else if (key == "weight") {
        if (const auto v = number(kv.second, at))
          f.weight = std::clamp(static_cast<int>(std::lround(*v)), 100, 900);
      } else if (key == "files") {
        if (!kv.second.IsMap()) {
          warn(at + " is not a map; skipped");
          continue;
        }
        for (const auto &fk : kv.second) {
          const std::string face = text_of(fk.first);
          std::string *slot = face == "regular"       ? &f.regular
                              : face == "bold"        ? &f.bold
                              : face == "italic"      ? &f.italic
                              : face == "bold_italic" ? &f.bold_italic
                                                      : nullptr;
          if (!slot) {
            unknown(face, at);
            continue;
          }
          if (!inside(text_of(fk.second), "font file", *slot))
            return false;
        }
      } else {
        unknown(key, where);
      }
    }
    return true;
  }

  bool fonts(const YAML::Node &n, UiFonts &f, const std::string &where) {
    if (!n.IsMap()) {
      warn(where + " is not a map; skipped");
      return true;
    }
    for (const auto &kv : n) {
      const std::string key = text_of(kv.first);
      if (key == "ui") {
        if (!font(kv.second, f.ui, where + ".ui"))
          return false;
      } else if (key == "mono") {
        if (!font(kv.second, f.mono, where + ".mono"))
          return false;
      } else {
        unknown(key, where);
      }
    }
    return true;
  }

  // A picture's or video's look: a src alone, or a map of src and the rest.
  bool media(const YAML::Node &n, const std::string &kind, UiThemeVariant &v,
             const std::string &where) {
    const auto put_src = [&](const std::string &src) {
      std::string abs;
      if (!inside(src, kind, abs))
        return false;
      v.main_window[kind + ".src"] = abs;
      return true;
    };
    if (n.IsScalar())
      return put_src(n.Scalar());
    if (!n.IsMap()) {
      warn(where + " is not a src or a map; skipped");
      return true;
    }
    for (const auto &kv : n) {
      const std::string key = text_of(kv.first);
      const std::string at = where + "." + key;
      if (key == "src") {
        if (!put_src(text_of(kv.second)))
          return false;
      } else if (key == "fit") {
        std::string fit = text_of(kv.second);
        fit = fit == "stretch" ? "fill" : fit == "centre" ? "center" : fit;
        if (std::find(std::begin(kFits), std::end(kFits), fit) != std::end(kFits))
          v.main_window[kind + ".fit"] = fit;
        else
          warn(at + ": '" + fit + "' is not cover, contain, fill, tile or center; skipped");
      } else if (kind == "video" && (key == "loop" || key == "muted")) {
        if (const auto b = flag(kv.second, at))
          v.main_window[kind + "." + key] = *b ? "true" : "false";
      } else {
        unknown(key, where);
      }
    }
    return true;
  }

  bool main_window(const YAML::Node &n, UiThemeVariant &v, const std::string &where) {
    if (!n.IsMap()) {
      warn(where + " is not a map; skipped");
      return true;
    }
    for (const auto &kv : n) {
      const std::string key = text_of(kv.first);
      const std::string at = where + "." + key;
      if (key == "show") {
        std::string show = text_of(kv.second);
        if (show == "colour")
          show = "color";
        if (show == "image" || show == "video" || show == "color" || show == "gradient")
          v.main_window["show"] = show;
        else
          warn(at + ": '" + show + "' is not image, video, color or gradient; skipped");
      } else if (key == "image" || key == "video") {
        if (!media(kv.second, key, v, at))
          return false;
      } else if (key == "color" || key == "colour") {
        if (const auto c = color(kv.second, at))
          v.main_window["color"] = c->hex();
      } else if (key == "gradient") {
        if (!kv.second.IsMap()) {
          warn(at + " is not a map; skipped");
          continue;
        }
        for (const auto &gk : kv.second) {
          const std::string g = text_of(gk.first);
          if (g == "angle") {
            if (const auto a = number(gk.second, at + ".angle"))
              v.main_window["gradient.angle"] = std::to_string(*a);
          } else if (g == "colors" && gk.second.IsSequence()) {
            // Each a colour, or {color, at}; when any is placed, each gets a place, -1 for
            // "spread evenly" (main_window.h's gradient_at).
            std::vector<std::pair<UiColor, double>> stops;
            bool placed = false;
            for (const auto &c : gk.second) {
              const YAML::Node col = c.IsMap() ? c["color"] : c;
              std::optional<double> place;
              if (c.IsMap() && c["at"])
                place = number(c["at"], at + ".colors.at");
              if (!col)
                continue;
              if (const auto cc = color(col, at + ".colors")) {
                stops.emplace_back(*cc, place ? std::clamp(*place, 0.0, 1.0) : -1.0);
                placed = placed || place.has_value();
              }
            }
            for (std::size_t i = 0; i < stops.size(); ++i) {
              v.main_window["gradient.colors." + std::to_string(i)] = stops[i].first.hex();
              if (placed)
                v.main_window["gradient.at." + std::to_string(i)] = std::to_string(stops[i].second);
            }
          } else {
            unknown(g, at);
          }
        }
      } else {
        unknown(key, where);
      }
    }
    return true;
  }

  void terminal(const YAML::Node &n, UiTerminalColors &t, const std::string &where) {
    if (!n.IsMap())
      return warn(where + " is not a map; skipped");
    for (const auto &kv : n) {
      const std::string key = text_of(kv.first);
      const std::string at = where + "." + key;
      if (key == "ansi") {
        if (!kv.second.IsMap()) {
          warn(at + " is not a map; skipped");
          continue;
        }
        for (const auto &ak : kv.second) {
          const std::string role = text_of(ak.first);
          const std::optional<UiRole> r = ui_role_from_name(role);
          TermColor c;
          if (!r)
            unknown(role, at);
          else if (!parse_term_color(text_of(ak.second), c))
            warn(at + "." + role + ": '" + text_of(ak.second) +
                 "' is not an ANSI colour, default or 0 to 255; skipped");
          else
            t.ansi[*r] = c;
        }
      } else if (key == "palette") {
        const YAML::Node p = kv.second;
        std::optional<UiColor> fg, bg, cur;
        std::vector<UiColor> cols;
        if (p.IsMap()) {
          if (p["foreground"])
            fg = color(p["foreground"], at + ".foreground");
          if (p["background"])
            bg = color(p["background"], at + ".background");
          if (p["cursor"])
            cur = color(p["cursor"], at + ".cursor");
          if (p["colors"] && p["colors"].IsSequence())
            for (const auto &c : p["colors"])
              if (const auto col = color(c, at + ".colors"))
                cols.push_back(*col);
        }
        if (!fg || !bg || !cur || cols.size() != 16) {
          warn(at + " needs foreground, background, cursor and 16 colors; skipped");
          continue;
        }
        t.has_palette = true;
        t.foreground = *fg;
        t.background = *bg;
        t.cursor = *cur;
        std::copy(cols.begin(), cols.end(), t.palette.begin());
      } else if (key == "frame" || key == "frame_focused") {
        const std::string f = text_of(kv.second);
        if (std::find(std::begin(kFrames), std::end(kFrames), f) == std::end(kFrames))
          warn(at + ": '" + f + "' is not rounded, light, heavy or double; skipped");
        else
          (key == "frame" ? t.frame : t.frame_focused) = f;
      } else {
        unknown(key, where);
      }
    }
  }

  bool variant(const YAML::Node &n, UiThemeVariant &v, const std::string &where) {
    if (!n.IsMap()) {
      warn(where + " is not a map; skipped");
      return true;
    }
    for (const auto &kv : n) {
      const std::string key = text_of(kv.first);
      const std::string at = where + "." + key;
      if (key == "colors") {
        if (!kv.second.IsMap()) {
          warn(at + " is not a map; skipped");
          continue;
        }
        if (kv.second.size() > kUiThemeMaxRoles)
          return fail(at + " has more than " + std::to_string(kUiThemeMaxRoles) + " roles");
        for (const auto &ck : kv.second) {
          const std::string role = text_of(ck.first);
          const std::optional<UiRole> r = ui_role_from_name(role);
          if (!r) {
            unknown(role, at);
            continue;
          }
          if (const auto c = color(ck.second, at + "." + role))
            v.colors[idx(*r)] = *c;
        }
      } else if (key == "metrics") {
        metrics(kv.second, v.metrics, at);
      } else if (key == "fonts") {
        if (!fonts(kv.second, v.fonts, at))
          return false;
      } else if (key == "main_window") {
        if (!main_window(kv.second, v, at))
          return false;
      } else if (key == "terminal") {
        terminal(kv.second, v.terminal, at);
      } else if (key == "canvas") {
        if (!kv.second.IsMap()) {
          warn(at + " is not a map; skipped");
          continue;
        }
        for (const auto &ck : kv.second) {
          const std::string c = text_of(ck.first);
          if (c == "ink")
            v.canvas.ink = color(ck.second, at + ".ink");
          else if (c == "paper")
            v.canvas.paper = color(ck.second, at + ".paper");
          else
            unknown(c, at);
        }
      } else {
        unknown(key, where);
      }
    }
    return true;
  }

  bool theme(const YAML::Node &n, UiTheme &t) {
    if (!n.IsMap())
      return fail("theme: is not a map");
    if (std::string why = first_refusal(n, 0, "theme"); !why.empty())
      return fail(why);
    for (const auto &kv : n) {
      const std::string key = text_of(kv.first);
      const std::string at = "theme." + key;
      if (key == "variants") {
        if (!kv.second.IsMap())
          return fail(at + " is not a map");
        for (const auto &vk : kv.second) {
          const std::string name = text_of(vk.first);
          if (name != "dark" && name != "light") {
            unknown(name, at);
            continue;
          }
          UiThemeVariant v;
          if (!variant(vk.second, v, at + "." + name))
            return false;
          (name == "dark" ? t.dark : t.light) = std::move(v);
        }
      } else if (key == "metrics") {
        metrics(kv.second, t.metrics, at);
      } else if (key == "fonts") {
        if (!fonts(kv.second, t.fonts, at))
          return false;
      } else if (key == "default_variant") {
        const std::string v = text_of(kv.second);
        if (v == "dark" || v == "light")
          t.default_variant = v == "dark" ? UiVariant::dark : UiVariant::light;
        else
          warn(at + ": '" + v + "' is not dark or light; skipped");
      } else if (key == "base") {
        const std::string b = text_of(kv.second);
        if (!valid_ui_theme_id(b))
          return fail(at + ": '" + b + "' is not a theme id ([a-z0-9_-], 1 to 64)");
        if (b == t.id)
          return fail(at + ": a theme cannot build on itself");
        t.base = b;
      } else if (key == "license") {
        t.license = text_of(kv.second);
      } else if (key == "credits") {
        if (!kv.second.IsSequence()) {
          warn(at + " is not a list; skipped");
          continue;
        }
        for (const auto &c : kv.second) {
          if (!c.IsMap()) {
            warn(at + ": an entry is not a map; skipped");
            continue;
          }
          UiThemeCredit cr;
          for (const auto &ck : c) {
            const std::string k = text_of(ck.first);
            std::string *slot = k == "file"      ? &cr.file
                                : k == "author"  ? &cr.author
                                : k == "license" ? &cr.license
                                : k == "source"  ? &cr.source
                                                 : nullptr;
            if (slot)
              *slot = text_of(ck.second);
            else
              unknown(k, at);
          }
          std::string unused;
          if (!cr.file.empty() && !inside(cr.file, "credited file", unused))
            return false;
          t.credits.push_back(std::move(cr));
        }
      } else if (key == "native") {
        const std::optional<bool> b = flag(kv.second, at);
        if (b && *b && !builtin)
          warn("only a built-in theme may say native: true; ignored");
        else if (b)
          t.native = *b;
      } else if (key == "imgui") {
        if (!kv.second.IsMap())
          continue;
        for (const auto &ik : kv.second) {
          if (text_of(ik.first) != "colors" || !ik.second.IsMap()) {
            unknown(text_of(ik.first), at);
            continue;
          }
          for (const auto &ck : ik.second)
            if (const auto c = color(ck.second, at + ".colors." + text_of(ck.first)))
              t.imgui[text_of(ck.first)] = *c;
        }
      } else {
        unknown(key, "theme");
      }
    }
    return true;
  }
};
} // namespace
#endif // CVC_ARIADNE_HAVE_YAML

namespace {
UiThemeRead read_text(cvc::app &app, const std::string &yaml, const std::string &id,
                      const std::string &dir, bool builtin) {
  UiThemeRead out;
  out.theme.id = id;
  out.theme.dir = dir;
  const std::string who = "ui theme '" + id + "': ";
  if (!valid_ui_theme_id(id)) {
    out.error = who + "the id is not [a-z0-9_-], 1 to 64 characters";
    return out;
  }
  if (!builtin && is_builtin_ui_theme(id)) {
    out.error = who + "the id is a built-in theme's, which no other theme may take";
    return out;
  }
  if (yaml.size() > kUiThemeMaxBytes) {
    out.error =
        who + "the document is larger than " + std::to_string(kUiThemeMaxBytes / 1024) + " KiB";
    return out;
  }
#ifndef CVC_ARIADNE_HAVE_YAML
  (void)app;
  out.error = who + "this libcvc was built without yaml-cpp, so it reads no theme documents";
  return out;
#else
  Reader rd{app, id, dir, builtin};
  YAML::Node loaded;
  try {
    std::vector<YAML::Node> docs = YAML::LoadAll(yaml);
    if (docs.size() > 1)
      rd.warn("the file holds more than one YAML document; only the first is read");
    if (!docs.empty())
      loaded = docs.front();
  } catch (const std::exception &e) {
    out.error = who + "YAML parse error: " + e.what();
    return out;
  }
  const YAML::Node doc = loaded; // looked up, never changed (a const lookup adds no key)
  std::size_t nodes = 0;
  if (!count_nodes(doc, nodes, kUiThemeMaxNodes, 0)) {
    out.error = who + "the document has more than " + std::to_string(kUiThemeMaxNodes) +
                " YAML nodes (each alias counted as its copy)";
    return out;
  }
  if (!doc.IsMap()) {
    out.error = who + "the document is not a map of meta: and theme:";
    return out;
  }
  // Q15: a theme document holds meta: and theme: (and x- keys), nothing else. A dsl: line is no
  // block: it says how a document's programs are written (spec §8.1), a theme has none, and
  // `ari fmt --to clew` writes it into every document. Its value is checked as the loader checks
  // it.
  for (const auto &kv : doc) {
    const std::string key = text_of(kv.first);
    if (key == "dsl") {
      const std::string how = text_of(kv.second);
      if (how != "sexp" && how != "clew") {
        out.error = who + "dsl: is sexp or clew";
        return out;
      }
      continue;
    }
    if (key != "meta" && key != "theme" && key.rfind("x-", 0) != 0) {
      out.error = who + "the document has a " + key +
                  ": block, so it is no theme (a theme document holds only meta: and theme:)";
      return out;
    }
  }
  if (!doc["theme"]) {
    out.error = who + "the document has no theme: block";
    return out;
  }
  UiTheme &t = out.theme;
  // The version gate (spec §3): meta: min_libcvc and schema.
  if (const YAML::Node m = doc["meta"]; m && m.IsMap()) {
    const std::string min = text_of(m["min_libcvc"]);
    if (!min.empty() && !version_at_least(libcvc_version(), min)) {
      out.error = who + "it needs libcvc " + min + " (this is " + libcvc_version() + ")";
      return out;
    }
    const std::string schema = text_of(m["schema"]);
    if (!schema.empty() && schema != std::to_string(kAriSchemaVersion)) {
      out.error = who + "it is written to .ari schema " + schema + ", which this build lacks";
      return out;
    }
    for (const char *k : {"name", "description", "author", "version"})
      if (text_of(m[k]).size() > kUiThemeMaxString) {
        out.error =
            who + "meta." + k + " is longer than " + std::to_string(kUiThemeMaxString) + " bytes";
        return out;
      }
    t.name = text_of(m["name"]);
    t.description = text_of(m["description"]);
    t.author = text_of(m["author"]);
    t.version = text_of(m["version"]);
    int best = -1;
    if (const YAML::Node icons = m["icons"]; icons && icons.IsSequence())
      for (const auto &i : icons) {
        const std::string src = i.IsScalar() ? i.Scalar() : text_of(i["src"]);
        int size = 0;
        if (i.IsMap() && i["size"] && i["size"].IsScalar()) {
          try {
            size = static_cast<int>(i["size"].as<double>());
          } catch (const std::exception &) {
          }
        }
        std::string abs;
        if (!rd.inside(src, "icon", abs)) {
          out.error = rd.error;
          return out;
        }
        if (size > best) {
          best = size;
          t.thumbnail = abs;
        }
      }
  }
  if (t.name.empty())
    t.name = id;
  // The schema check: its problems are warnings, as a document's are (spec §4.2).
  if (have_jsonschema()) {
    rd.schema_checked = true;
    const ValidationResult v = validate_string(app, yaml);
    for (const SchemaIssue &i : v.issues)
      rd.warn(i.text());
  }
  if (!rd.theme(doc["theme"], t)) {
    out.error = rd.error;
    out.warnings = std::move(rd.warnings);
    return out;
  }
  if (t.base.empty())
    if (const std::string why = required_problem(t); !why.empty()) {
      out.error = who + why;
      out.warnings = std::move(rd.warnings);
      return out;
    }
  out.warnings = std::move(rd.warnings);
  out.ok = true;
  return out;
#endif
}

// A theme that cannot be used is drawn as `default` (4.2): on failure, `theme` is it.
UiThemeRead or_default(UiThemeRead r) {
  if (!r.ok)
    r.theme = default_ui_theme();
  return r;
}
} // namespace

UiThemeRead read_ui_theme_text(cvc::app &app, const std::string &yaml, const std::string &id,
                               const std::string &dir, bool builtin) {
  return or_default(read_text(app, yaml, id, dir, builtin));
}

UiThemeRead read_ui_theme(cvc::app &app, const std::string &uri, const UiThemeReadOptions &opt) {
  UiThemeRead out;
  const Uri u = parse_uri(uri);
  if (u.scheme != "file" && u.scheme != "cvc") {
    out.error =
        "ui theme '" + uri + "': only file and cvc:// themes are read (not " + u.scheme + ")";
    return or_default(std::move(out));
  }
  const UriResult res = resolve(app, uri, opt.base);
  if (!res.ok) {
    out.error = "ui theme '" + uri + "': " + res.error;
    return or_default(std::move(out));
  }
  const std::string id = ui_theme_id_for(res.canonical.empty() ? uri : res.canonical);
  std::string dir;
  const Uri c = parse_uri(res.canonical);
  if (c.scheme == "file")
    dir = fs::path(c.path).parent_path().string();
  out = read_text(app, res.content, id, dir, opt.builtin);
  out.theme.uri = res.canonical;
  return or_default(std::move(out));
}

} // namespace ariadne
} // namespace cvc
