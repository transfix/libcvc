#ifndef CVC_ARIADNE_UI_THEME_H
#define CVC_ARIADNE_UI_THEME_H

// UI themes, the model (docs/roadmap/ARIADNE_THEMES.md, TH1): a theme is an Ariadne document, a
// `meta:` block and a `theme:` block, read and never run (sections 3.1, 10). This header reads one
// (read_ui_theme), builds it on its bases (resolve_ui_theme_bases), resolves the look a host draws
// (resolve_ui_look: the variant, the user's overrides, the derived roles, the contrast floor),
// measures contrast as WCAG 2.2 does, and maps colours onto a terminal's (xterm's 256 and 16).
//
// Everything here is a pure function of its arguments: nothing is kept between calls, and no
// state is shared between apps. The built-in themes are documents under src/cvc/ariadne/themes/,
// found as cvc://themes/<id>.ari; `default`'s values are also compiled in (default_ui_theme), the
// look a host falls back to when no theme can be read. A world theme (world_theme.h) is another
// thing; the UI's is `ui_theme` in C++ so the two never meet.

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

// ---- colours ------------------------------------------------------------------------------------

// An sRGB colour with its opacity, 0..255 each.
struct UiColor {
  std::uint8_t r = 0, g = 0, b = 0, a = 255;
  bool operator==(const UiColor &o) const { return r == o.r && g == o.g && b == o.b && a == o.a; }
  bool operator!=(const UiColor &o) const { return !(*this == o); }
  // "#rrggbb", or "#rrggbbaa" when it is not opaque.
  std::string hex() const;
};

// A theme's colour (section 3.2): "#rrggbb" or "#rrggbbaa", spaces around it ignored. False, `out`
// untouched, for anything else.
bool parse_ui_color(std::string_view s, UiColor &out);

// `top` over `under` (source-over), the result as opaque as `under` makes it.
UiColor ui_over(UiColor top, UiColor under);

// WCAG 2.2's relative luminance of an opaque colour (its opacity is ignored), 0..1.
double ui_luminance(UiColor c);

// WCAG 2.2's contrast ratio of two colours, 1..21. Each is taken as opaque: composite first
// (ui_over) where a colour lies over another.
double ui_contrast(UiColor a, UiColor b);

// A colour in OKLab (Ottosson): L 0..1, a and b around 0.
struct UiOklab {
  double L = 0, a = 0, b = 0;
};
UiOklab ui_to_oklab(UiColor c);
// Back to sRGB with opacity `alpha`; a colour outside sRGB keeps its lightness and hue and loses
// chroma until it fits.
UiColor ui_from_oklab(const UiOklab &c, std::uint8_t alpha = 255);
// `a` mixed toward `b` by t (0: a, 1: b) in OKLab, opacity mixed too.
UiColor ui_mix(UiColor a, UiColor b, double t);

// ---- roles --------------------------------------------------------------------------------------

// The colour roles (section 3.2), a closed list.
enum class UiRole : int {
  background,
  surface,
  raised,
  title,
  title_active,
  text,
  muted,
  border,
  control,
  accent,
  on_accent,
  selection,
  focus,
  link,
  info,
  success,
  warning,
  error,
  on_info,
  on_success,
  on_warning,
  on_error,
  code,
  scrim,
  c0,
  c1,
  c2,
  c3,
  c4,
  c5,
  c6,
  c7,
};
constexpr std::size_t kUiRoleCount = 32;
using UiRoleSet = std::bitset<kUiRoleCount>;

// A role's name as a theme writes it ("title_active"), and the role a name is (none for any
// other word).
const char *ui_role_name(UiRole r);
std::optional<UiRole> ui_role_from_name(std::string_view name);
// The four roles a variant must give, or its base must (section 3.2).
constexpr UiRole kUiRequiredRoles[] = {UiRole::background, UiRole::surface, UiRole::text,
                                       UiRole::accent};

// A theme's two variants.
enum class UiVariant { dark, light };
const char *ui_variant_name(UiVariant v);

// The chart's categorical slots for each variant, c0..c7 when a theme gives none (as 0xRRGGBB:
// what a chart's and a plot's series take, chart_draw.cpp, by the backend's Backend::ui_rgba).
constexpr unsigned kUiSlotsDark[8] = {0x3987e5, 0xd95926, 0x199e70, 0xc98500,
                                      0xd55181, 0x008300, 0x9085e9, 0xe66767};
constexpr unsigned kUiSlotsLight[8] = {0x2a78d6, 0xeb6834, 0x1baf7a, 0xeda100,
                                       0xe87ba4, 0x008300, 0x6250d6, 0xe34948};

// A colour for each role, some left out.
using UiRoleColors = std::array<std::optional<UiColor>, kUiRoleCount>;

// Section 3.3: every role `given` leaves out, derived in OKLab from the ones it holds, for
// `variant` (which picks c0..c7's defaults). The four required roles must be present; a missing
// one is taken from `default`'s variant.
std::array<UiColor, kUiRoleCount> derive_ui_roles(const UiRoleColors &given, UiVariant variant);

// ---- a theme ------------------------------------------------------------------------------------

// Section 3.4's metrics, in px at UI size 100 %, each clamped to its range when read.
struct UiMetrics {
  std::optional<float> window_rounding, control_rounding, window_border, control_border, indent,
      scrollbar;
  std::optional<std::array<float, 2>> window_padding, control_padding, spacing, inner_spacing;
  bool operator==(const UiMetrics &) const = default;
};
// Section 3.4's metric `name` from text ("8", or "8,4" for a pair), clamped as a theme's is. False
// for a name that is no metric or a value that does not parse (`m` is left as it was).
bool set_ui_metric(UiMetrics &m, std::string_view name, std::string_view text);
// The metrics' names, in section 3.4's order.
std::vector<std::string> ui_metric_names();

// Section 3.5: one font role. `files` paths are absolute once read (inside the theme's
// directory); `file` is a user's override only.
struct UiFont {
  std::string family;
  std::optional<float> size;
  std::optional<int> weight;
  std::string regular, bold, italic, bold_italic;
  std::string file;
  bool operator==(const UiFont &) const = default;
};
struct UiFonts {
  UiFont ui, mono;
  bool operator==(const UiFonts &) const = default;
};

// A colour a terminal draws: its own foreground or background, one of its indexed colours (0..15
// the ANSI 16, 16..255 xterm's cube and greys), or an RGB colour (truecolour).
struct TermColor {
  enum class Kind { terminal, index, rgb };
  Kind kind = Kind::terminal;
  int index = 0;
  UiColor rgb;
  bool operator==(const TermColor &o) const {
    return kind == o.kind && (kind != Kind::index || index == o.index) &&
           (kind != Kind::rgb || rgb == o.rgb);
  }
  bool operator!=(const TermColor &o) const { return !(*this == o); }
};
// A terminal colour as a theme writes it in `terminal: ansi:` (section 3.8): an ANSI name (black,
// red, green, yellow, blue, magenta, cyan, white, and each with bright_), `default`, or an xterm
// 256-colour index ("235"). False for anything else.
bool parse_term_color(std::string_view s, TermColor &out);
// xterm's default value for index 0..255.
UiColor xterm_color(int index);
// The nearest of xterm's first `count` colours (16 or 256) to `c`, in OKLab.
int nearest_xterm(UiColor c, int count);

// Section 3.8.
struct UiTerminalColors {
  std::map<UiRole, TermColor> ansi; // as written; the rest derived (ui_term_ansi)
  bool has_palette = false;
  UiColor foreground, background, cursor;
  std::array<UiColor, 16> palette{};
  std::string frame, frame_focused; // rounded, light, heavy, double; "" for the default
  bool operator==(const UiTerminalColors &) const = default;
};

// Section 3.9.
struct UiCanvasDefaults {
  std::optional<UiColor> ink, paper;
};

// One variant of a theme.
struct UiThemeVariant {
  UiRoleColors colors;
  UiMetrics metrics;
  UiFonts fonts;
  // Section 3.7's look, as leaves of shell.settings.main_window ("show", "image.src", "image.fit",
  // "video.src", "video.fit", "video.loop", "video.muted", "color", "gradient.angle",
  // "gradient.colors.<i>"); a picture's or video's src absolute once read.
  std::map<std::string, std::string> main_window;
  UiTerminalColors terminal;
  UiCanvasDefaults canvas;
  // The roles a theme gave over a native base (`default`): applied as a user's overrides are on
  // it (section 5.2).
  UiRoleSet above_native;
};

struct UiThemeCredit {
  std::string file, author, license, source;
};

// A theme document read (section 3.1, appendix A).
struct UiTheme {
  std::string id;  // its file's stem, or its directory's name for <id>/theme.ari
  std::string uri; // where it was read from (canonical), "" for text
  std::string dir; // its directory: its media and fonts are inside it ("" for text)
  // From meta:.
  std::string name, description, author, version;
  std::string thumbnail; // its largest meta.icons entry, absolute once read
  // From theme:.
  std::string license;
  std::vector<UiThemeCredit> credits;
  std::string base; // the id of the theme it builds on (Q17), "" for none
  bool native = false;
  std::optional<UiVariant> default_variant;
  UiMetrics metrics;
  UiFonts fonts;
  std::map<std::string, UiColor> imgui; // ImGuiCol name without its prefix -> colour
  std::optional<UiThemeVariant> dark, light;

  // The variant shown when the user asks for neither: default_variant when the theme has it,
  // else the first it gives (dark before light).
  UiVariant first_variant() const;
  const UiThemeVariant *variant(UiVariant v) const {
    return v == UiVariant::dark ? (dark ? &*dark : nullptr) : (light ? &*light : nullptr);
  }
};

// What reading a theme gave: the theme, or why there is none. A theme that cannot be used is
// drawn as `default` (section 4.2), so on failure `theme` is default_ui_theme().
struct UiThemeRead {
  bool ok = false;
  std::string error;
  std::vector<std::string> warnings;
  UiTheme theme;
};

// Section 10's caps.
constexpr std::size_t kUiThemeMaxBytes = 256 * 1024;
constexpr std::size_t kUiThemeMaxNodes = 4096; // YAML nodes, each alias counted as its copy
constexpr std::size_t kUiThemeMaxRoles = 64;   // entries in a variant's colors:
constexpr std::size_t kUiThemeMaxString = 1024;
constexpr std::size_t kUiThemeMaxDepth = 6; // maps and lists nested in theme:'s own map
constexpr std::size_t kUiThemeMaxBases = 4; // themes under one, through base:

// A theme id: [a-z0-9_-], 1 to 64 characters.
bool valid_ui_theme_id(std::string_view id);
// The id of the theme document at `path`: its stem, or its directory's name when it is
// <dir>/theme.ari.
std::string ui_theme_id_for(const std::string &path);
// The built-in themes' ids, which no other theme may take: default, high_contrast, slate, sand.
std::vector<std::string> builtin_ui_theme_ids();
bool is_builtin_ui_theme(std::string_view id);

// How a theme is read.
struct UiThemeReadOptions {
  // `uri`'s base (a directory, for a relative path), as resolve() takes it.
  std::string base;
  // Read from libcvc's own themes (cvc://themes/): only then may its id be a built-in's and may
  // it say `native: true`.
  bool builtin = false;
};

// Read the theme document at `uri` (a file or cvc:// URI; any other scheme is refused, so reading
// a theme never fetches) without running any of it: the file within its caps, the version gate,
// the schema check (its problems are warnings), then meta: and theme:. A document with any other
// top-level block is no theme (Q15); a dsl: line (sexp or clew) is no block, and is allowed. Its
// base: is not read: resolve_ui_theme_bases does that.
UiThemeRead read_ui_theme(cvc::app &app, const std::string &uri,
                          const UiThemeReadOptions &opt = UiThemeReadOptions());
// The same for a document's text, its id given, its media and fonts relative to `dir` ("" for
// none: their paths stay as written).
UiThemeRead read_ui_theme_text(cvc::app &app, const std::string &yaml, const std::string &id,
                               const std::string &dir = std::string(), bool builtin = false);

// Where a theme with an id is: its URI, and whether it is a built-in.
struct UiThemeSource {
  std::string uri;
  bool builtin = false;
};
// A catalogue: the theme with an id, or none.
using UiThemeLookup = std::function<std::optional<UiThemeSource>(const std::string &id)>;

// `top`'s values over `base`'s, key by key (section 4.2, Q17). The result is native when `base`
// is, and the roles `top` gives are then marked above_native.
UiTheme merge_ui_theme(const UiTheme &base, const UiTheme &top);

// Build `read` on its bases (Q17): each base: read through `lookup` and merged under it, up to
// kUiThemeMaxBases deep. A cycle, or a chain deeper than that, fails. A base that is not found or
// cannot be read warns, and the theme goes on without it. Then each variant must hold the four
// required roles, or the theme fails. A theme with no base: is only checked.
UiThemeRead resolve_ui_theme_bases(cvc::app &app, UiThemeRead read, const UiThemeLookup &lookup);

// `default`, compiled in: today's look (sections 5.2, 7.1). cvc://themes/default.ari reads as
// exactly this.
UiTheme default_ui_theme();

// ---- the look a host draws ----------------------------------------------------------------------

enum class UiMode { dark, light, system };

// The user's overrides (shell.settings.appearance's colors, metrics and fonts).
struct UiOverrides {
  std::map<UiRole, UiColor> colors;
  UiMetrics metrics;
  UiFonts fonts;
};

// What the host says: its system's mode, when it can tell, and the UI's size.
struct UiHostFacts {
  std::optional<UiVariant> system;
  float scale = 1.0f;
};

// The look resolved for drawing (section 4.2).
struct UiLook {
  std::string theme;
  UiVariant variant = UiVariant::dark;
  bool native = false;
  std::array<UiColor, kUiRoleCount> roles{};
  UiRoleSet given;      // the roles the theme (with its bases) gave
  UiRoleSet overridden; // given over a native theme, by a theme above it or by the user
  UiMetrics metrics;
  UiFonts fonts;
  float scale = 1.0f;
  bool scale_chosen = false; // a `scale` leaf gave it (Q1); else the host's own size stands
  std::array<TermColor, kUiRoleCount> ansi{}; // each role at 16 colours (section 3.8)
  UiTerminalColors terminal;
  bool terminal_theme = false; // `terminal: theme` (Q3), else `own`; set by the runtime (5.4)
  UiColor ink, paper; // section 3.9 (paper transparent when the theme gives none)
  std::map<std::string, std::string> main_window;
  std::map<std::string, UiColor> imgui;
  std::vector<std::string> warnings; // the floor's, for the Appearance section
  UiColor role(UiRole r) const { return roles[static_cast<std::size_t>(r)]; }
  bool operator==(const UiLook &) const = default;
};

// Section 4.2: `theme`'s variant for `mode` (system: the host's, else the theme's
// first_variant), the user's overrides, derivation, the contrast floor (a text, muted or link
// override under 3:1 on surface is never applied: the theme's own value is; so is a surface or
// background override that leaves the theme's text under it), the UI's size.
UiLook resolve_ui_look(const UiTheme &theme, UiMode mode, const UiOverrides &overrides,
                       const UiHostFacts &host);

// Each role as it is seen (section 9): composited over what lies behind it, background over black,
// the title bars over background, an on_ role over its fill, every other role over surface.
std::array<UiColor, kUiRoleCount> ui_opaque_roles(const std::array<UiColor, kUiRoleCount> &roles);

// ---- terminals ----------------------------------------------------------------------------------

// A terminal's colour depth.
enum class TermDepth { truecolor, c256, c16, mono };
const char *term_depth_name(TermDepth d);

// Section 3.8: each role at 16 colours. A role the theme names in `ansi` is that; any other is the
// nearest of xterm's 16 in OKLab, but text, surface, raised and background, which are the
// terminal's own.
std::array<TermColor, kUiRoleCount> ui_term_ansi(const std::array<UiColor, kUiRoleCount> &roles,
                                                 const std::map<UiRole, TermColor> &given);

// What a terminal of depth `d` draws for a role under `terminal: theme`: the role's colour at
// truecolour, the nearest of 256 at 256, the role's `ansi` at 16 (an index past 15 as its nearest
// of the 16), and the terminal's own in mono.
TermColor ui_term_color(const UiLook &look, UiRole role, TermDepth d);
// The colour a terminal colour shows: an index's xterm value, an RGB colour itself. The terminal's
// own colours are not known, so they are taken as a dark variant's terminal is taken to be, xterm's
// white (#e5e5e5) on black (`on_dark`), or else black on white.
UiColor ui_term_shown(const TermColor &c, bool foreground, bool on_dark);

// 5.3 the palette of a terminal whose own colours the shell sets (ari.html's xterm.js): the
// variant's `terminal.palette` when it gives one (has_palette), else one made from the roles:
// foreground `text`, background `surface`, cursor `accent`; black and white the darker and the
// lighter of `text` and `surface`, bright black and white between them (35 % and 80 % of the
// way), red `error`, green `success`, yellow `warning`, blue `info`, cyan `link`, magenta xterm's;
// each bright colour a quarter of the way to the lighter end. Every colour opaque (composited as
// it is seen, ui_opaque_roles). has_palette says which it is.
UiTerminalColors ui_term_palette(const UiLook &look);

// 5.3 the page's terminal and its CSS variables, as ari-web.js's Module.ariadneLook takes them:
// {"variant", "native"} for a native theme that gives no palette (`default`: the page keeps its
// own terminal colours and styles), else {"variant", "theme": xterm.js's ITheme from
// ui_term_palette, "css": the page's variables (--bg, --fg, --dim, --line, --accent, --bad)}.
std::string ui_page_look_json(const UiLook &look);

// A foreground role over a background role at depth `d`: the two colours, or, when they become
// one at that depth, the terminal's own colours, inverse (section 5.4). Where one is the
// terminal's own and the other is not, the own one is drawn as its nearest at the depth, so the
// pair reads on a terminal whose own colours are not the variant's (a light one under `dark`).
struct TermPair {
  TermColor fg, bg;
  bool inverse = false;
};
TermPair ui_term_pair(const UiLook &look, UiRole fg, UiRole bg, TermDepth d);

// ---- contrast (section 9) -----------------------------------------------------------------------

// One pair under its threshold.
struct UiContrastShortfall {
  std::string pair; // "text on surface", "control or border against surface", ...
  double ratio = 0;
  double need = 0;
};

// Section 9's table for `look` drawn at depth `d` (truecolour, 256 or 16): every pair under its
// threshold, AA's, or AAA's when `aaa`. Each colour is composited over what lies behind it first;
// at 256 and 16 each is the colour the terminal shows (its own colours taken as
// ui_term_shown takes them). A text pair that becomes one colour there is drawn inverse and
// passes; an edge, a fill or a chart's line that does is not seen, 1:1.
std::vector<UiContrastShortfall> check_ui_contrast(const UiLook &look, TermDepth d, bool aaa);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_UI_THEME_H
