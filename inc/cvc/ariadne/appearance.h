#ifndef CVC_ARIADNE_APPEARANCE_H
#define CVC_ARIADNE_APPEARANCE_H
// The user's choice of look (docs/roadmap/ARIADNE_THEMES.md section 4, TH2): a document's
// `appearance:` block and its leaves, the theme catalogue (4.3, 7.3), what a backend honours of a
// look (5.1), and the leaves the runtime mirrors under <prefix>.ariadne.appearance (4.3).
//
// GL-free and pure but for the catalogue, which reads theme documents through the app's URI
// handlers. The Runtime holds the catalogue and the look it resolved: nothing here is
// process-wide.
#include <cstdint>
#include <cvc/ariadne/ui_theme.h>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

// ---- the appearance: block (section 4.1) --------------------------------------------------------

// A document's `appearance:` block (Widget::appearance on its root): the key its subtree is read
// from ("" for none, relative to the document's prefix as any bind), its literal fields as leaves
// (leaf path, text), the defaults for leaves the subtree does not hold, and the document's
// directory, which a literal theme URI resolves against (Q16).
struct AppearanceSpec {
  std::string bind;
  std::vector<std::pair<std::string, std::string>> defaults;
  std::string base;
};

// The leaves, read: what the user, or the document, chose.
struct AppearanceChoice {
  std::string theme;           // an installed id; a literal field may name a theme document (Q16)
  bool users_theme = false;    // the bound subtree gave `theme`, so a literal URI does not apply
  std::optional<UiMode> mode;  // none: the theme's own first variant (dark for every built-in, Q2)
  bool terminal_theme = false; // terminal: theme (else own, Q3)
  std::optional<float> scale;  // clamped to 0.5..3 (Q1)
  UiOverrides overrides;
};

// A leaf's text: "" when it is not set.
using AppearanceLeafFn = std::function<std::string(std::string_view leaf)>;

// The choice from its leaves: each from `bound` (the subtree) when set there, else from `literal`
// (the block's fields). A leaf that does not parse is left out and adds a warning to `warns`.
AppearanceChoice appearance_from_leaves(const AppearanceLeafFn &bound,
                                        const AppearanceLeafFn &literal,
                                        std::vector<std::string> *warns = nullptr);

// Every leaf an appearance subtree may hold, in a fixed order: theme, mode, terminal, scale,
// colors.<role>, metrics.<name>, fonts.<ui|mono>.<family|size|weight|file>.
std::vector<std::string> appearance_leaf_names();

// Whether `theme` names a theme document rather than an installed id: it has a scheme, a path
// separator or a leading '.', or it ends in .ari (Q16).
bool is_ui_theme_uri(std::string_view theme);

// Whether `yaml` is a theme document by its top-level keys: theme:, and nothing beside it but
// meta:, x- keys and dsl:, which is no block (Q15). The rest is not checked here: read_ui_theme
// does that. False without yaml-cpp.
bool is_ui_theme_document_text(const std::string &yaml);

// ---- the catalogue (sections 4.3 and 7.3) -------------------------------------------------------

// Where themes are found, searched in this order (the first of an id wins; a built-in's id no
// other may take, read_ui_theme refuses it).
struct UiThemeFolders {
  std::vector<std::string> path;     // $CVC_THEME_PATH's directories, the first listed first
  std::string user;                  // the user's themes folder, <config dir>/themes
  std::vector<std::string> packages; // share/cvc-themes under the install prefixes
  bool builtins = true;              // cvc://themes/<id>.ari, or `default` compiled in
};

// The user's themes folder: %LOCALAPPDATA%\cvc\themes on Windows, else $XDG_CONFIG_HOME/cvc/themes
// or ~/.config/cvc/themes. "" when none can be named, and in a browser.
std::string default_ui_themes_dir();

// The folders from the environment: $CVC_THEME_PATH (an OS path list), the user's folder, and
// share/cvc-themes under the executable's prefix, $CONDA_PREFIX, $CVCPKG_PREFIX and $CVC_PREFIX.
UiThemeFolders default_ui_theme_folders();

// One theme the catalogue found.
struct UiThemeEntry {
  std::string id, uri;
  std::string source; // builtin, package, user, or path (a $CVC_THEME_PATH folder)
  std::string name, description, base, thumbnail;
  bool dark = false, light = false; // the variants it gives
  // Its look at a glance: background, surface, text, accent, warning and error as its first variant
  // shows them, on its bases and derived. Empty for one that cannot be drawn.
  std::map<UiRole, UiColor> swatch;
  UiThemeRead read; // as read, not yet on its bases
};

struct UiThemeCatalogue {
  std::vector<UiThemeEntry> themes;  // in the search order, each id once
  std::vector<std::string> warnings; // documents skipped, and why
  const UiThemeEntry *find(std::string_view id) const;
  // For resolve_ui_theme_bases: an id's URI. The catalogue must outlive the lookup.
  UiThemeLookup lookup() const;
};

// Read every theme in `folders`: a lone <id>.ari or a directory <id>/theme.ari in each folder, and
// each built-in by its cvc:// URI. A document there that is not a theme, or that cannot be read,
// is skipped with a warning. `default` is always listed: compiled in when its document cannot be
// read (a damaged install, a build without yaml-cpp).
// A theme from a loose file (the user's folder, $CVC_THEME_PATH) carries no font files (Q5): the
// ones it names are left out.
UiThemeCatalogue scan_ui_themes(cvc::app &app, const UiThemeFolders &folders);

// ---- installing a theme from a file (section 7.3) -----------------------------------------------

// The most a theme's media may take, copied with it.
constexpr std::uint64_t kUiThemeMaxMediaBytes = 256ull * 1024 * 1024;

// What installing gave.
struct UiThemeInstall {
  bool ok = false;
  bool exists = false; // one of its id is there already, and `replace` was not asked for
  std::string id, name, error;
  std::string missing_base;       // its base:, when no theme of that id is installed (Q17)
  std::vector<std::string> notes; // what was left out, and why: its fonts, a missing picture
};

// Check the theme document at `source` (a path, or the directory of a theme.ari) as read_ui_theme
// does, then copy it into the user's themes folder: <id>.ari alone, or <id>/theme.ari with the
// media it names when it names any. Nothing else of its directory is copied. The copy is what is
// checked, before it takes its place, so nothing unread is installed. One of its id there already
// is kept unless `replace`; a theme built on a base that is there, but that does not resolve on
// it, is refused.
UiThemeInstall install_ui_theme(cvc::app &app, const std::string &source,
                                const UiThemeFolders &folders, bool replace = false);

// ---- what a backend honours (section 5.1) -------------------------------------------------------

struct UiLookSupport {
  // all: every role; c256: the nearest of 256 (a terminal); ansi: the variant's 16 colours;
  // none: no colour of the look.
  enum class Colors { none, ansi, c256, all };
  enum class Metrics { none, frames, all };
  Colors colors = Colors::none;
  Metrics metrics = Metrics::none;
  bool fonts = false;
  bool main_window = false; // show: theme (TH8)
  bool system_mode = false; // the host tells the system's mode (set_system_appearance)
};
const char *ui_look_colors_name(UiLookSupport::Colors c);
const char *ui_look_metrics_name(UiLookSupport::Metrics m);

// ---- the mirror (section 4.3) -------------------------------------------------------------------

// Leaves relative to <prefix>.ariadne.appearance, in a fixed order.
using MirrorLeaves = std::vector<std::pair<std::string, std::string>>;
// roles.<role> (each as #rrggbb, or #rrggbbaa when it is not opaque), contrast.<pair> (the ratios
// section 9 checks for text and focus, at truecolour, to two places) with contrast.<pair>.under
// (the ratio it should reach, "" when it does) and metrics.<name> ("" where the host keeps its
// own).
MirrorLeaves ui_look_mirror(const UiLook &look);
// themes.<i>.{id, uri, name, description, variants, base, source, swatch.<role>, thumbnail}.
MirrorLeaves ui_catalogue_mirror(const UiThemeCatalogue &catalogue);
// honours.{colors, metrics, fonts, main_window}.
MirrorLeaves ui_support_mirror(const UiLookSupport &support);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_APPEARANCE_H
