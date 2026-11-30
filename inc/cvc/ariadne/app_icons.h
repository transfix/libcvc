// Ariadne application icons (docs/roadmap/ARIADNE_SHELL.md 4.9): a document names its icon at
// several sizes in `meta.icons:`, as a web page names its favicons, and a menu item shows one
// (`icon:`). The document hosting it picks the size it draws.
#pragma once

#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

// An application's icon at one size, as a document's `meta.icons:` names it: `src` a picture URI
// (a path relative to the document is made a file:// URI against its directory when it is read,
// icon_uri), `size` its width and height in px (0: not said).
struct AppIcon {
  std::string src;
  int size = 0;
  bool operator==(const AppIcon &) const = default;
};

// A menu item's icon set: `icon:` as a list of {src, size} (`list`, each src made a URI against
// the document's directory), or `{ bind: KEY }` (`bind`), a set on the state tree as KEY.0, KEY.1,
// ... each with src and size, written by a program (the shell's, from (app-info URI)). The runtime
// draws the one that fits the menu's line (choose_icon), and for a set with none, a tile with the
// item's first letter.
struct MenuIcons {
  std::vector<AppIcon> list;
  std::string bind;
};

// The icon of `icons` to draw `px` px tall: the smallest at least that large, to be scaled down,
// or when none is, the largest, to be scaled up. One whose size is not said is taken only when no
// other is. Null for none.
const AppIcon *choose_icon(const std::vector<AppIcon> &icons, int px);

// `src` as an icon names it, made a URI: one with a scheme (http:, cvc:, file:, state:) as it is,
// a path as file://<its absolute path>, a relative one against `base_dir` (a document's
// directory). Empty for an empty `src`.
std::string icon_uri(const std::string &src, const std::string &base_dir);

// The first letter of `name`, for the tile drawn for an application with no icon: its first
// character that is a letter or a digit (a whole UTF-8 sequence for one beyond ASCII), an ASCII
// letter in upper case. Empty when it has none.
std::string icon_letter(const std::string &name);

} // namespace ariadne
} // namespace cvc
