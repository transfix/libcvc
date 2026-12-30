// ui_theme_imgui.cpp — a look as Dear ImGui draws it (docs/roadmap/ARIADNE_THEMES.md 5.2 and
// appendix B). See ui_theme_imgui.h.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cvc/gl/ariadne/ui_theme_imgui.h>
#include <string>
#include <utility>

#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#endif

namespace cvc {
namespace gl {

namespace ari = cvc::ariadne;
using ari::UiColor;
using ari::UiRole;

namespace {

// One lightness step in OKLab, as section 3.3's derivation steps (`raised` is one).
constexpr double kStep = 0.06;

// How far a fill ImGui draws text on mixes `accent` into `surface` (0: surface, 1: accent), before
// readability caps it: at rest, hovered, pressed.
constexpr double kFill = 0.6, kFillHov = 0.75, kFillAct = 0.9;

UiColor with_alpha(UiColor c, double k) {
  c.a = static_cast<std::uint8_t>(std::clamp(std::lround(c.a * k), 0L, 255L));
  return c;
}

// The colours a look's roles are seen as: each composited over what lies behind it (section 9).
struct Seen {
  const ari::UiLook &look;
  std::array<UiColor, ari::kUiRoleCount> opaque;
  double need;
  explicit Seen(const ari::UiLook &l)
      : look(l), opaque(ari::ui_opaque_roles(l.roles)), need(imgui_text_contrast_needed(l)) {}
  UiColor surface() const { return opaque[static_cast<std::size_t>(UiRole::surface)]; }
  UiColor text() const { return opaque[static_cast<std::size_t>(UiRole::text)]; }
  // `c` as it is seen over a window's body.
  UiColor over_surface(UiColor c) const { return ari::ui_over(c, surface()); }
  bool reads(UiColor fill) const {
    return ari::ui_contrast(text(), over_surface(fill)) >= need - 1e-9;
  }
  // `c` stepped n lightness steps toward `text` (the direction that makes it stand out from a
  // window's body), or away from it when that would leave text unreadable on it where it read.
  UiColor step(UiColor c, int n) const {
    const ari::UiOklab t = ari::ui_to_oklab(text());
    const ari::UiOklab lab = ari::ui_to_oklab(c);
    double dir = t.L >= lab.L ? 1.0 : -1.0;
    const auto moved = [&](double d) {
      ari::UiOklab m = lab;
      m.L = std::clamp(lab.L + d * n * kStep, 0.0, 1.0);
      return ari::ui_from_oklab(m, c.a);
    };
    UiColor out = moved(dir);
    if (reads(c) && !reads(out))
      out = moved(-dir);
    return out;
  }
  // `accent` mixed into `surface` by t, as far as text still reads on it; past that, the farthest
  // that reads stepped `extra` steps away from text, so a hovered or pressed fill still shows.
  UiColor fill(double t, int extra) const {
    const UiColor accent = opaque[static_cast<std::size_t>(UiRole::accent)];
    double reach = 0.0;
    for (int i = 20; i >= 0; --i) {
      const double k = i / 20.0;
      if (reads(ari::ui_mix(surface(), accent, k))) {
        reach = k;
        break;
      }
    }
    if (t <= reach + 1e-9)
      return ari::ui_mix(surface(), accent, t);
    const UiColor at = ari::ui_mix(surface(), accent, reach);
    if (extra <= 0)
      return at;
    const ari::UiOklab tl = ari::ui_to_oklab(text());
    ari::UiOklab lab = ari::ui_to_oklab(at);
    const double away = tl.L >= lab.L ? -1.0 : 1.0;
    lab.L = std::clamp(lab.L + away * extra * kStep, 0.0, 1.0);
    return ari::ui_from_oklab(lab, at.a);
  }
};

UiColor shade_of(const Seen &s, const ImGuiColRole &row) {
  const UiColor c = s.look.role(row.role);
  switch (row.shade) {
  case ImGuiShade::base:
    return c;
  case ImGuiShade::hovered:
    return s.step(c, 1);
  case ImGuiShade::active:
    return s.step(c, 2);
  case ImGuiShade::further:
    return s.step(c, 3);
  case ImGuiShade::furthest:
    return s.step(c, 4);
  case ImGuiShade::fill:
    return row.role == UiRole::accent ? s.fill(kFill, 0) : c;
  case ImGuiShade::fill_hov:
    return s.fill(kFillHov, 1);
  case ImGuiShade::fill_act:
    return s.fill(kFillAct, 2);
  case ImGuiShade::faint:
    return with_alpha(c, 0.25);
  case ImGuiShade::clear:
    return UiColor{c.r, c.g, c.b, 0};
  }
  return c;
}

} // namespace

void ui_color_rgba(UiColor c, float out[4]) {
  out[0] = c.r / 255.0f;
  out[1] = c.g / 255.0f;
  out[2] = c.b / 255.0f;
  out[3] = c.a / 255.0f;
}

unsigned ui_color_u32(UiColor c) {
  // IM_COL32's layout (imgui.h, IMGUI_USE_BGRA_PACKED_COLOR unset): A, B, G, R from the top byte.
  return (static_cast<unsigned>(c.a) << 24) | (static_cast<unsigned>(c.b) << 16) |
         (static_cast<unsigned>(c.g) << 8) | static_cast<unsigned>(c.r);
}

namespace {

std::string css_color(UiColor c) {
  constexpr char hex[] = "0123456789abcdef";
  std::string out = "#";
  for (const std::uint8_t v : {c.r, c.g, c.b})
    out += {hex[v >> 4], hex[v & 15]};
  if (c.a != 255)
    out += {hex[c.a >> 4], hex[c.a & 15]};
  return out;
}

} // namespace

UiPageLook ui_page_look(const ari::UiLook &look) {
  UiPageLook p;
  const std::pair<const char *, UiRole> vars[] = {
      {"--bg", UiRole::background}, {"--fg", UiRole::text},       {"--dim", UiRole::muted},
      {"--line", UiRole::border},   {"--accent", UiRole::accent}, {"--bad", UiRole::error}};
  for (const auto &[name, role] : vars)
    p.vars.emplace_back(name, css_color(look.role(role)));
  p.color_scheme = look.variant == ari::UiVariant::light ? "light" : "dark";
  return p;
}

std::string ui_page_vars_text(const UiPageLook &page) {
  std::string out;
  for (const auto &[name, value] : page.vars) {
    if (!out.empty())
      out += ';';
    out += name + "=" + value;
  }
  return out;
}

double imgui_text_contrast_needed(const ari::UiLook &look) {
  // Section 9's AAA is high_contrast's, as check_ui_contrast's callers take it.
  return look.theme == "high_contrast" ? 7.0 : 4.5;
}

#ifdef CVC_ENABLE_IMGUI

namespace {

using S = ImGuiShade;
using R = UiRole;
// Appendix B, every entry of imgui 1.92. Where the appendix names no role (an entry later than it,
// or one it leaves to ImGui), the row says why.
constexpr ImGuiColRole kRows[] = {
    {ImGuiCol_Text, "Text", R::text, S::base},
    {ImGuiCol_TextDisabled, "TextDisabled", R::muted, S::base},
    {ImGuiCol_WindowBg, "WindowBg", R::surface, S::base},
    // A child window and a table's plain row are see-through, as ImGui has them: the window's
    // surface shows. So is a border's shadow.
    {ImGuiCol_ChildBg, "ChildBg", R::surface, S::clear},
    {ImGuiCol_PopupBg, "PopupBg", R::raised, S::base},
    {ImGuiCol_Border, "Border", R::border, S::base},
    {ImGuiCol_BorderShadow, "BorderShadow", R::border, S::clear},
    {ImGuiCol_FrameBg, "FrameBg", R::control, S::base},
    {ImGuiCol_FrameBgHovered, "FrameBgHovered", R::control, S::hovered},
    {ImGuiCol_FrameBgActive, "FrameBgActive", R::control, S::active},
    {ImGuiCol_TitleBg, "TitleBg", R::title, S::base},
    {ImGuiCol_TitleBgActive, "TitleBgActive", R::title_active, S::base},
    {ImGuiCol_TitleBgCollapsed, "TitleBgCollapsed", R::title, S::base},
    {ImGuiCol_MenuBarBg, "MenuBarBg", R::raised, S::base},
    {ImGuiCol_ScrollbarBg, "ScrollbarBg", R::control, S::base},
    // The grip stands out from its track, a step further for each state.
    {ImGuiCol_ScrollbarGrab, "ScrollbarGrab", R::control, S::active},
    {ImGuiCol_ScrollbarGrabHovered, "ScrollbarGrabHovered", R::control, S::further},
    {ImGuiCol_ScrollbarGrabActive, "ScrollbarGrabActive", R::control, S::furthest},
    {ImGuiCol_CheckMark, "CheckMark", R::accent, S::base},
    // A ticked box (imgui 1.92.9, after the appendix): a field, as an unticked one is.
    {ImGuiCol_CheckboxSelectedBg, "CheckboxSelectedBg", R::control, S::base},
    {ImGuiCol_SliderGrab, "SliderGrab", R::accent, S::base},
    {ImGuiCol_SliderGrabActive, "SliderGrabActive", R::accent, S::active},
    {ImGuiCol_Button, "Button", R::accent, S::fill},
    {ImGuiCol_ButtonHovered, "ButtonHovered", R::accent, S::fill_hov},
    {ImGuiCol_ButtonActive, "ButtonActive", R::accent, S::fill_act},
    {ImGuiCol_Header, "Header", R::selection, S::base},
    {ImGuiCol_HeaderHovered, "HeaderHovered", R::accent, S::fill},
    {ImGuiCol_HeaderActive, "HeaderActive", R::accent, S::fill_hov},
    {ImGuiCol_Separator, "Separator", R::border, S::base},
    {ImGuiCol_SeparatorHovered, "SeparatorHovered", R::accent, S::hovered},
    {ImGuiCol_SeparatorActive, "SeparatorActive", R::accent, S::active},
    {ImGuiCol_ResizeGrip, "ResizeGrip", R::accent, S::faint},
    {ImGuiCol_ResizeGripHovered, "ResizeGripHovered", R::accent, S::hovered},
    {ImGuiCol_ResizeGripActive, "ResizeGripActive", R::accent, S::active},
    {ImGuiCol_InputTextCursor, "InputTextCursor", R::accent, S::base},
    {ImGuiCol_TabHovered, "TabHovered", R::accent, S::fill_hov},
    {ImGuiCol_Tab, "Tab", R::accent, S::fill},
    {ImGuiCol_TabSelected, "TabSelected", R::accent, S::fill_hov},
    {ImGuiCol_TabSelectedOverline, "TabSelectedOverline", R::accent, S::base},
    {ImGuiCol_TabDimmed, "TabDimmed", R::accent, S::faint},
    {ImGuiCol_TabDimmedSelected, "TabDimmedSelected", R::accent, S::fill},
    {ImGuiCol_TabDimmedSelectedOverline, "TabDimmedSelectedOverline", R::accent, S::faint},
    {ImGuiCol_PlotLines, "PlotLines", R::c0, S::base},
    {ImGuiCol_PlotLinesHovered, "PlotLinesHovered", R::c0, S::hovered},
    {ImGuiCol_PlotHistogram, "PlotHistogram", R::accent, S::base},
    {ImGuiCol_PlotHistogramHovered, "PlotHistogramHovered", R::accent, S::hovered},
    {ImGuiCol_TableHeaderBg, "TableHeaderBg", R::raised, S::base},
    {ImGuiCol_TableBorderStrong, "TableBorderStrong", R::border, S::base},
    {ImGuiCol_TableBorderLight, "TableBorderLight", R::border, S::faint},
    {ImGuiCol_TableRowBg, "TableRowBg", R::surface, S::clear},
    {ImGuiCol_TableRowBgAlt, "TableRowBgAlt", R::surface, S::hovered},
    {ImGuiCol_TextLink, "TextLink", R::link, S::base},
    {ImGuiCol_TextSelectedBg, "TextSelectedBg", R::selection, S::base},
    // Tree lines (1.92.9): a seam, as a border is.
    {ImGuiCol_TreeLines, "TreeLines", R::border, S::base},
    {ImGuiCol_DragDropTarget, "DragDropTarget", R::accent, S::base},
    // A drop target's background (1.92.9): what a selected row shows.
    {ImGuiCol_DragDropTargetBg, "DragDropTargetBg", R::selection, S::base},
    // The unsaved document's mark in a title (1.92.9): text.
    {ImGuiCol_UnsavedMarker, "UnsavedMarker", R::text, S::base},
    {ImGuiCol_NavCursor, "NavCursor", R::focus, S::base},
    {ImGuiCol_NavWindowingHighlight, "NavWindowingHighlight", R::focus, S::base},
    {ImGuiCol_NavWindowingDimBg, "NavWindowingDimBg", R::scrim, S::base},
    {ImGuiCol_ModalWindowDimBg, "ModalWindowDimBg", R::scrim, S::base},
};

} // namespace

std::span<const ImGuiColRole> imgui_col_roles() { return kRows; }

namespace {

void set_col(ImGuiStyle &st, int col, UiColor c) {
  float rgba[4];
  ui_color_rgba(c, rgba);
  st.Colors[col] = ImVec4(rgba[0], rgba[1], rgba[2], rgba[3]);
}

// Section 3.4's metrics onto the style's sizes, those the look gives.
void apply_metrics(ImGuiStyle &st, const ari::UiMetrics &m) {
  if (m.window_rounding)
    st.WindowRounding = st.ChildRounding = st.PopupRounding = *m.window_rounding;
  if (m.control_rounding)
    st.FrameRounding = st.GrabRounding = st.TabRounding = st.ScrollbarRounding =
        *m.control_rounding;
  if (m.window_border)
    st.WindowBorderSize = st.ChildBorderSize = st.PopupBorderSize = *m.window_border;
  if (m.control_border)
    st.FrameBorderSize = *m.control_border;
  if (m.window_padding)
    st.WindowPadding = ImVec2((*m.window_padding)[0], (*m.window_padding)[1]);
  if (m.control_padding)
    st.FramePadding = ImVec2((*m.control_padding)[0], (*m.control_padding)[1]);
  if (m.spacing)
    st.ItemSpacing = ImVec2((*m.spacing)[0], (*m.spacing)[1]);
  if (m.inner_spacing)
    st.ItemInnerSpacing = ImVec2((*m.inner_spacing)[0], (*m.inner_spacing)[1]);
  if (m.indent)
    st.IndentSpacing = *m.indent;
  if (m.scrollbar)
    st.ScrollbarSize = *m.scrollbar;
}

} // namespace

ImGuiStyle imgui_style_for_look(const ari::UiLook &look, const ImGuiStyle &host) {
  ImGuiStyle st = host;
  const Seen seen(look);
  if (look.native) {
    // `default`: ImGui's own colours for the variant, then only the roles changed above it. Its
    // dark variant is the host's own colours, which are StyleColorsDark() unless the host chose
    // others: today's look, whatever the host made it.
    if (look.variant == ari::UiVariant::light)
      ImGui::StyleColorsLight(&st);
    for (const ImGuiColRole &row : imgui_col_roles())
      if (look.overridden.test(static_cast<std::size_t>(row.role)))
        set_col(st, row.col, shade_of(seen, row));
  } else {
    for (const ImGuiColRole &row : imgui_col_roles())
      set_col(st, row.col, shade_of(seen, row));
  }
  // The theme's own `imgui:` table over that, by ImGui's names.
  if (!look.imgui.empty())
    for (const ImGuiColRole &row : imgui_col_roles())
      if (const auto it = look.imgui.find(row.name); it != look.imgui.end())
        set_col(st, row.col, it->second);
  apply_metrics(st, look.metrics);
  return st;
}

#else // !CVC_ENABLE_IMGUI

std::span<const ImGuiColRole> imgui_col_roles() { return {}; }

#endif

} // namespace gl
} // namespace cvc
