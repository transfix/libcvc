// ui_theme_imgui.h — a look (cvc::ariadne::UiLook, docs/roadmap/ARIADNE_THEMES.md 4.2) as Dear
// ImGui draws it (section 5.2, appendix B): each ImGuiCol_ from its role, the hovered and pressed
// shades as steps of the role they vary, the theme's `imgui:` table over that, and the metrics onto
// the style's sizes. ImGuiBackend::apply_ui_look hands the result to ImGuiOverlay::setBaseStyle,
// which scales it.
//
// `default` is ImGui's own (5.2): its dark variant is the host's colours, StyleColorsDark() exactly
// unless the host chose others, and its light one StyleColorsLight(); only the roles a theme above
// it or the user changes are mapped onto that, by the same table, so an override changes only the
// entries its role names.
#ifndef CVC_GL_ARIADNE_UI_THEME_IMGUI_H
#define CVC_GL_ARIADNE_UI_THEME_IMGUI_H

#include <cvc/ariadne/ui_theme.h>
#include <span>
#include <string>
#include <utility>
#include <vector>

// Dear ImGui (global namespace), forward-declared: a source that includes this may define
// IMGUI_DEFINE_MATH_OPERATORS before its own imgui.h.
struct ImGuiStyle;

namespace cvc {
namespace gl {

// How an entry takes its role (appendix B).
enum class ImGuiShade {
  base,     // the role itself
  hovered,  // one step from the entry it varies
  active,   // two steps
  further,  // three steps (a scrollbar's grip, hovered: two from its track at rest)
  furthest, // four steps (... held)
  fill,     // a fill ImGui draws `text` on: the role mixed into `surface` while text reads on it
  fill_hov, // ... one step further
  fill_act, // ... two steps further
  faint,    // the role at a quarter of its opacity (a resize grip at rest)
  clear,    // transparent, as ImGui has it (a child window's body, a table's plain row)
};

// One row of the table: an ImGuiCol_ (its index), the role it is drawn in, and how.
struct ImGuiColRole {
  int col = 0;
  const char *name = ""; // ImGui's name without the ImGuiCol_ prefix ("FrameBgHovered")
  cvc::ariadne::UiRole role = cvc::ariadne::UiRole::text;
  ImGuiShade shade = ImGuiShade::base;
};

// The table: one row for every ImGuiCol_ below ImGuiCol_COUNT, in ImGui's order (empty without
// ImGui), read-only data. A test fails when an ImGui update adds an entry the table lacks.
std::span<const ImGuiColRole> imgui_col_roles();

// The contrast `text` needs on a fill ImGui draws it on (section 9): 7:1 under high_contrast, AAA,
// else 4.5:1, AA.
double imgui_text_contrast_needed(const cvc::ariadne::UiLook &look);

// A role's colour as ImGui takes it (0..1 each), and as a packed ImU32 (IM_COL32's layout).
void ui_color_rgba(cvc::ariadne::UiColor c, float out[4]);
unsigned ui_color_u32(cvc::ariadne::UiColor c);

// The page's look in a browser (section 5.3): its CSS variables, as name and value pairs ("--bg",
// "#171a1f"): --bg from background, --fg text, --dim muted, --line border, --accent accent, --bad
// error, each #rrggbb (#rrggbbaa when not opaque); and its color-scheme, "dark" or "light".
struct UiPageLook {
  std::vector<std::pair<std::string, std::string>> vars;
  std::string color_scheme;
};
UiPageLook ui_page_look(const cvc::ariadne::UiLook &look);
// ... as one line the page's script splits: "--bg=#171a1f;--fg=#ffffff;...".
std::string ui_page_vars_text(const UiPageLook &page);

// The style for `look`, unscaled: `host`'s sizes and font (its own unscaled style) with the look's
// colours and metrics. ImGuiOverlay scales it (setBaseStyle). Built with ImGui only.
ImGuiStyle imgui_style_for_look(const cvc::ariadne::UiLook &look, const ImGuiStyle &host);

} // namespace gl
} // namespace cvc

#endif // CVC_GL_ARIADNE_UI_THEME_IMGUI_H
