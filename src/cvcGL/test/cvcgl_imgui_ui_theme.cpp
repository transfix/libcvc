// cvcgl_imgui_ui_theme — a look as Dear ImGui draws it (docs/roadmap/ARIADNE_THEMES.md 5.2, TH3).
// On a bare ImGui context (no window, no GL):
//   - every ImGuiCol_ has a row in the table, in ImGui's order and by ImGui's name;
//   - `default` is ImGui's own: its dark variant is StyleColorsDark() field by field, its light one
//     StyleColorsLight(), with the host's sizes;
//   - a user's override on `default` changes only the entries its role names;
//   - a premade theme's entries are its roles, and text reads on the fills ImGui draws it on
//     (section 9: 4.5:1, 7:1 for high_contrast); a hovered or pressed entry differs from its rest;
//   - a theme's imgui: table wins over the mapping, and the metrics land on the style's sizes;
//   - the page's variables in a browser (5.3).
// Through an offscreen overlay, where something rasterises:
//   - pixels sampled in a button, a field and a window's body are the colours slate gives them;
//   - applying a look five times at UI size 2 gives the sizes of applying it once;
//   - touch mode keeps its hit slop.
#include "streaming_test_util.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/ui_theme.h>
#include <cvc/ariadne/uri.h>
#include <cvc/core/app.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/gl/ariadne/ui_theme_imgui.h>
#include <memory>
#include <string>
#include <vector>

#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#endif

namespace ari = cvc::ariadne;
using ari::UiColor;
using ari::UiLook;
using ari::UiMode;
using ari::UiRole;

namespace {

int failures = 0;

void chk(bool ok, const std::string &what, const std::string &detail = std::string()) {
  std::printf("%s %s%s%s\n", ok ? "ok  " : "FAIL", what.c_str(), detail.empty() ? "" : ": ",
              detail.c_str());
  if (!ok)
    ++failures;
}

#ifdef CVC_ENABLE_IMGUI

std::string rgba_text(const ImVec4 &c) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.3f,%.3f,%.3f,%.3f", c.x, c.y, c.z, c.w);
  return buf;
}

bool same(const ImVec4 &a, const ImVec4 &b) {
  return a.x == b.x && a.y == b.y && a.z == b.z && a.w == b.w;
}
bool same(const ImVec2 &a, const ImVec2 &b) { return a.x == b.x && a.y == b.y; }

UiColor to_ui(const ImVec4 &c) {
  const auto b = [](float v) {
    return static_cast<std::uint8_t>(std::lround(std::fmin(std::fmax(v, 0.0f), 1.0f) * 255.0f));
  };
  return UiColor{b(c.x), b(c.y), b(c.z), b(c.w)};
}

// The sizes a look sets, and the host's that it keeps, field by field.
std::vector<std::pair<std::string, bool>> size_diffs(const ImGuiStyle &a, const ImGuiStyle &b) {
  return {
      {"Alpha", a.Alpha == b.Alpha},
      {"WindowPadding", same(a.WindowPadding, b.WindowPadding)},
      {"WindowRounding", a.WindowRounding == b.WindowRounding},
      {"WindowBorderSize", a.WindowBorderSize == b.WindowBorderSize},
      {"ChildRounding", a.ChildRounding == b.ChildRounding},
      {"ChildBorderSize", a.ChildBorderSize == b.ChildBorderSize},
      {"PopupRounding", a.PopupRounding == b.PopupRounding},
      {"PopupBorderSize", a.PopupBorderSize == b.PopupBorderSize},
      {"FramePadding", same(a.FramePadding, b.FramePadding)},
      {"FrameRounding", a.FrameRounding == b.FrameRounding},
      {"FrameBorderSize", a.FrameBorderSize == b.FrameBorderSize},
      {"ItemSpacing", same(a.ItemSpacing, b.ItemSpacing)},
      {"ItemInnerSpacing", same(a.ItemInnerSpacing, b.ItemInnerSpacing)},
      {"TouchExtraPadding", same(a.TouchExtraPadding, b.TouchExtraPadding)},
      {"IndentSpacing", a.IndentSpacing == b.IndentSpacing},
      {"ScrollbarSize", a.ScrollbarSize == b.ScrollbarSize},
      {"ScrollbarRounding", a.ScrollbarRounding == b.ScrollbarRounding},
      {"GrabMinSize", a.GrabMinSize == b.GrabMinSize},
      {"GrabRounding", a.GrabRounding == b.GrabRounding},
      {"TabRounding", a.TabRounding == b.TabRounding},
      {"FontSizeBase", a.FontSizeBase == b.FontSizeBase},
      {"FontScaleMain", a.FontScaleMain == b.FontScaleMain},
  };
}

void check_same_style(const ImGuiStyle &got, const ImGuiStyle &want, const std::string &what) {
  int colors = 0;
  for (int i = 0; i < ImGuiCol_COUNT; ++i)
    if (!same(got.Colors[i], want.Colors[i])) {
      ++colors;
      chk(false, what + ": " + ImGui::GetStyleColorName(i),
          rgba_text(got.Colors[i]) + " want " + rgba_text(want.Colors[i]));
    }
  chk(colors == 0, what + ": every colour", std::to_string(colors) + " differ");
  for (const auto &[field, ok] : size_diffs(got, want))
    if (!ok)
      chk(false, what + ": " + field);
}

// The built-ins, from the source tree (src/cvc/ariadne/themes), on their bases.
ari::UiTheme builtin(cvc::app &app, const std::string &id, bool &ok) {
  ari::UiThemeReadOptions opt;
  opt.builtin = true;
  const ari::UiThemeLookup lookup = [](const std::string &id) -> std::optional<ari::UiThemeSource> {
    if (!ari::is_builtin_ui_theme(id))
      return std::nullopt;
    return ari::UiThemeSource{"cvc://themes/" + id + ".ari", true};
  };
  const ari::UiThemeRead r = ari::resolve_ui_theme_bases(
      app, ari::read_ui_theme(app, "cvc://themes/" + id + ".ari", opt), lookup);
  ok = r.ok;
  if (!r.ok)
    std::printf("note: %s: %s\n", id.c_str(), r.error.c_str());
  return r.theme;
}

// What ImGuiOverlay captures before any look: ImGui's dark colours, its sizes, the UI font's size.
ImGuiStyle host_style() {
  ImGuiStyle s;
  ImGui::StyleColorsDark(&s);
  s.FontSizeBase = 16.0f;
  return s;
}

void table_rows() {
  const std::span<const cvc::gl::ImGuiColRole> rows = cvc::gl::imgui_col_roles();
  chk(rows.size() == static_cast<std::size_t>(ImGuiCol_COUNT),
      "the table has a row for every ImGuiCol_",
      std::to_string(rows.size()) + " rows, " + std::to_string(ImGuiCol_COUNT) + " entries");
  for (std::size_t i = 0; i < rows.size() && i < static_cast<std::size_t>(ImGuiCol_COUNT); ++i) {
    if (rows[i].col != static_cast<int>(i))
      chk(false, "row " + std::to_string(i) + " is ImGui's entry " + std::to_string(i),
          rows[i].name);
    if (std::strcmp(rows[i].name, ImGui::GetStyleColorName(static_cast<int>(i))) != 0)
      chk(false, std::string("row ") + std::to_string(i) + " has ImGui's name",
          std::string(rows[i].name) + " vs " + ImGui::GetStyleColorName(static_cast<int>(i)));
  }
}

void default_is_imgui() {
  const ari::UiTheme def = ari::default_ui_theme();
  const ImGuiStyle host = host_style();
  {
    const UiLook look = ari::resolve_ui_look(def, UiMode::dark, {}, {});
    chk(look.native, "default's look is native");
    ImGuiStyle want = host;
    ImGui::StyleColorsDark(&want);
    check_same_style(cvc::gl::imgui_style_for_look(look, host), want, "default dark");
  }
  {
    const UiLook look = ari::resolve_ui_look(def, UiMode::light, {}, {});
    ImGuiStyle want = host;
    ImGui::StyleColorsLight(&want);
    check_same_style(cvc::gl::imgui_style_for_look(look, host), want, "default light");
  }
  // A user's accent: only the entries the table gives accent change.
  ari::UiOverrides o;
  o.colors[UiRole::accent] = UiColor{224, 112, 32, 255};
  const UiLook look = ari::resolve_ui_look(def, UiMode::dark, o, {});
  ImGuiStyle dark = host;
  ImGui::StyleColorsDark(&dark);
  const ImGuiStyle got = cvc::gl::imgui_style_for_look(look, host);
  int others = 0, mine = 0, mine_changed = 0;
  for (const cvc::gl::ImGuiColRole &row : cvc::gl::imgui_col_roles()) {
    const bool changed = !same(got.Colors[row.col], dark.Colors[row.col]);
    if (row.role == UiRole::accent) {
      ++mine;
      mine_changed += changed ? 1 : 0;
    } else if (changed) {
      ++others;
      chk(false, std::string("an accent override leaves ") + row.name);
    }
  }
  chk(others == 0, "an accent override on default changes no other role's entries");
  chk(mine_changed == mine, "... and changes every accent entry",
      std::to_string(mine_changed) + " of " + std::to_string(mine));
  chk(same(got.Colors[ImGuiCol_CheckMark], ImVec4(224 / 255.0f, 112 / 255.0f, 32 / 255.0f, 1.0f)),
      "the check mark is the user's accent", rgba_text(got.Colors[ImGuiCol_CheckMark]));
  check_same_style(
      cvc::gl::imgui_style_for_look(ari::resolve_ui_look(def, UiMode::dark, {}, {}), host), dark,
      "default dark again");
}

// Text on what ImGui draws it on, composited over the window's body (section 9).
void premade(cvc::app &app, const std::string &id, UiMode mode, double need) {
  bool ok = false;
  const ari::UiTheme theme = builtin(app, id, ok);
  if (!ok) {
    chk(false, id + " reads");
    return;
  }
  const UiLook look = ari::resolve_ui_look(theme, mode, {}, {});
  const std::string name = id + (mode == UiMode::light ? " light" : " dark");
  const ImGuiStyle st = cvc::gl::imgui_style_for_look(look, host_style());
  chk(!look.native, name + " is not native");
  // A plain entry is its role.
  for (const cvc::gl::ImGuiColRole &row : cvc::gl::imgui_col_roles())
    if (row.shade == cvc::gl::ImGuiShade::base) {
      const UiColor want = look.role(row.role);
      if (to_ui(st.Colors[row.col]) != want)
        chk(false, name + ": " + row.name + " is its role", rgba_text(st.Colors[row.col]));
    }
  const std::array<UiColor, ari::kUiRoleCount> seen = ari::ui_opaque_roles(look.roles);
  const UiColor surface = seen[static_cast<std::size_t>(UiRole::surface)];
  const UiColor text = seen[static_cast<std::size_t>(UiRole::text)];
  chk(cvc::gl::imgui_text_contrast_needed(look) == need, name + " needs " + std::to_string(need));
  const int fills[] = {
      ImGuiCol_Button,      ImGuiCol_ButtonHovered,  ImGuiCol_ButtonActive,  ImGuiCol_FrameBg,
      ImGuiCol_Header,      ImGuiCol_HeaderHovered,  ImGuiCol_HeaderActive,  ImGuiCol_Tab,
      ImGuiCol_TabSelected, ImGuiCol_TabHovered,     ImGuiCol_TitleBgActive, ImGuiCol_PopupBg,
      ImGuiCol_MenuBarBg,   ImGuiCol_TextSelectedBg, ImGuiCol_TableHeaderBg, ImGuiCol_TableRowBgAlt,
      ImGuiCol_WindowBg};
  for (const int col : fills) {
    const UiColor under = ari::ui_over(to_ui(st.Colors[col]), surface);
    const double ratio = ari::ui_contrast(text, under);
    chk(ratio >= need - 0.01, name + ": text reads on " + ImGui::GetStyleColorName(col),
        std::to_string(ratio).substr(0, 5));
  }
  // A hovered or pressed entry shows.
  const int pairs[][2] = {{ImGuiCol_Button, ImGuiCol_ButtonHovered},
                          {ImGuiCol_ButtonHovered, ImGuiCol_ButtonActive},
                          {ImGuiCol_FrameBg, ImGuiCol_FrameBgHovered},
                          {ImGuiCol_FrameBgHovered, ImGuiCol_FrameBgActive},
                          {ImGuiCol_SliderGrab, ImGuiCol_SliderGrabActive},
                          {ImGuiCol_ScrollbarGrab, ImGuiCol_ScrollbarGrabHovered}};
  for (const auto &p : pairs)
    chk(!same(st.Colors[p[0]], st.Colors[p[1]]), name + ": " + ImGui::GetStyleColorName(p[1]) +
                                                     " differs from " +
                                                     ImGui::GetStyleColorName(p[0]));
  // The theme's metrics on the style's sizes.
  if (theme.metrics.window_rounding)
    chk(st.WindowRounding == *theme.metrics.window_rounding &&
            st.ChildRounding == *theme.metrics.window_rounding &&
            st.PopupRounding == *theme.metrics.window_rounding,
        name + ": window_rounding is the windows', children's and popups' rounding");
}

void imgui_table_and_metrics(cvc::app &app) {
  const std::string doc = R"(meta:
  name: Exact
  min_libcvc: 4.0.22
theme:
  license: CC0-1.0
  base: slate
  imgui:
    colors: { Button: "#123456", PlotLines: "#abcdef80" }
  variants:
    dark:
      colors: { accent: "#ff8800" }
)";
  const ari::UiThemeLookup lookup = [](const std::string &id) -> std::optional<ari::UiThemeSource> {
    if (!ari::is_builtin_ui_theme(id))
      return std::nullopt;
    return ari::UiThemeSource{"cvc://themes/" + id + ".ari", true};
  };
  const ari::UiThemeRead r =
      ari::resolve_ui_theme_bases(app, ari::read_ui_theme_text(app, doc, "exact"), lookup);
  chk(r.ok, "a theme with an imgui: table reads", r.error);
  if (!r.ok)
    return;
  ari::UiOverrides o;
  o.metrics.control_padding = std::array<float, 2>{9.0f, 5.0f};
  o.metrics.scrollbar = 18.0f;
  o.metrics.window_border = 2.0f;
  const UiLook look = ari::resolve_ui_look(r.theme, UiMode::dark, o, {});
  const ImGuiStyle st = cvc::gl::imgui_style_for_look(look, host_style());
  chk(same(st.Colors[ImGuiCol_Button], ImVec4(0x12 / 255.0f, 0x34 / 255.0f, 0x56 / 255.0f, 1.0f)),
      "the imgui: table wins over the mapping", rgba_text(st.Colors[ImGuiCol_Button]));
  chk(std::fabs(st.Colors[ImGuiCol_PlotLines].w - 0x80 / 255.0f) < 1e-6f, "... with its opacity",
      rgba_text(st.Colors[ImGuiCol_PlotLines]));
  chk(same(st.Colors[ImGuiCol_CheckMark], ImVec4(1.0f, 0x88 / 255.0f, 0.0f, 1.0f)),
      "the rest follow the roles", rgba_text(st.Colors[ImGuiCol_CheckMark]));
  chk(same(st.FramePadding, ImVec2(9.0f, 5.0f)), "control_padding is FramePadding");
  chk(st.ScrollbarSize == 18.0f, "scrollbar is ScrollbarSize");
  chk(st.WindowBorderSize == 2.0f && st.ChildBorderSize == 2.0f && st.PopupBorderSize == 2.0f,
      "window_border is the windows', children's and popups' border");
  chk(st.FrameRounding == 4.0f && st.GrabRounding == 4.0f && st.TabRounding == 4.0f &&
          st.ScrollbarRounding == 4.0f,
      "slate's control_rounding, from its base, on every control");
  chk(same(st.ItemSpacing, host_style().ItemSpacing), "a metric nobody gives keeps the host's");
}

void page_look(cvc::app &app) {
  bool ok = false;
  const ari::UiTheme slate = builtin(app, "slate", ok);
  if (!ok)
    return;
  const UiLook dark = ari::resolve_ui_look(slate, UiMode::dark, {}, {});
  const cvc::gl::UiPageLook page = cvc::gl::ui_page_look(dark);
  chk(page.color_scheme == "dark", "slate dark's page is dark");
  chk(!page.vars.empty() && page.vars[0].first == "--bg" && page.vars[0].second == "#0f1419",
      "--bg is slate's background", page.vars.empty() ? "" : page.vars[0].second);
  chk(cvc::gl::ui_page_vars_text(page).rfind("--bg=#0f1419;--fg=#d9e1ea;", 0) == 0,
      "the page's line", cvc::gl::ui_page_vars_text(page));
  const UiLook light = ari::resolve_ui_look(slate, UiMode::light, {}, {});
  chk(cvc::gl::ui_page_look(light).color_scheme == "light", "slate light's page is light");
  const UiLook def = ari::resolve_ui_look(ari::default_ui_theme(), UiMode::dark, {}, {});
  bool translucent = false;
  for (const auto &[name, value] : cvc::gl::ui_page_look(def).vars)
    if (name == "--line")
      translucent = value == "#6e6e8080";
  chk(translucent, "a colour that is not opaque keeps its opacity (#rrggbbaa)");
}

// ---- through an offscreen overlay ---------------------------------------------------------------

constexpr int kWidth = 640, kHeight = 480;

struct Host {
  cvc::app app;
  std::unique_ptr<cvc::gl::SceneGraph> sg;
  std::unique_ptr<cvc::gl::SceneRenderer> view;
  std::unique_ptr<cvc::gl::CameraController> cam;
  std::unique_ptr<cvc::gl::ImGuiOverlay> ui;
  Host() {
    app.properties("system.log_verbosity", "0");
    sg = std::make_unique<cvc::gl::SceneGraph>(app, "look");
    sg->setDiagnosticChromeVisible(false);
    view = std::make_unique<cvc::gl::SceneRenderer>(*sg, kWidth, kHeight, true, "main");
    view->setBackground(0.0, 0.0, 0.0);
    cam = std::make_unique<cvc::gl::CameraController>(*view);
    ui = std::make_unique<cvc::gl::ImGuiOverlay>(*view);
    if (!ui->enabled())
      return;
    ui->attachCamera(*cam);
    ui->setVisible(true);
    ui->setTouchMode(false);
    ui->setUiScale(1.0f);
    ui->setToggleButtonEnabled(false);
    ui->setPanelsOpen(true);
    ui->setFixedDeltaTime(1.0f / 30.0f);
  }
  // The overlay goes first, with its context still current: where this executable's ImGui is
  // cvcGL's own (Linux, macOS), its shutdown needs one. Then a second copy of ImGui (Windows)
  // forgets that context: a CreateContext after it reads the current context's allocation log.
  ~Host() {
    ui.reset();
    ImGui::SetCurrentContext(nullptr);
  }
};

const unsigned char *px(const cvcgl_test::Frame &f, float x, float ydown) {
  return f.at(static_cast<int>(x), f.h - 1 - static_cast<int>(ydown));
}

bool near_rgb(const unsigned char *p, UiColor c, int tol = 3) {
  return std::abs(p[0] - c.r) <= tol && std::abs(p[1] - c.g) <= tol && std::abs(p[2] - c.b) <= tol;
}

std::string rgb_text(const unsigned char *p) {
  return std::to_string(p[0]) + "," + std::to_string(p[1]) + "," + std::to_string(p[2]);
}
std::string rgb_text(UiColor c) {
  return std::to_string(c.r) + "," + std::to_string(c.g) + "," + std::to_string(c.b);
}

// Returns false when nothing rasterises here.
bool through_the_overlay(bool require) {
  Host h;
  if (!h.ui->enabled()) {
    std::printf("SKIP: no ImGui overlay\n");
    return !require;
  }
  // This executable's ImGui and cvcGL's are two copies: the test's calls go to the overlay's
  // context too.
  ImGui::SetCurrentContext(h.ui->imguiContext());
  ari::register_cvc_uri_handler(h.app, {CVCGL_UI_THEME_ARIADNE_DIR});
  bool ok = false;
  const ari::UiTheme slate = builtin(h.app, "slate", ok);
  if (!ok)
    return false;
  ari::Runtime rt(h.app);
  cvc::gl::ImGuiBackend backend;
  backend.install(rt, *h.ui);
  // A window with a button and an empty field, their places kept for the samples.
  ImVec2 button[2], field[2], body[2];
  h.ui->setDrawCallback([&] {
    ImGui::SetNextWindowPos(ImVec2(40, 40), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(420, 320), ImGuiCond_Always);
    ImGui::Begin("Look", nullptr, ImGuiWindowFlags_NoSavedSettings);
    ImGui::Button("Go", ImVec2(200, 48));
    button[0] = ImGui::GetItemRectMin();
    button[1] = ImGui::GetItemRectMax();
    char buf[8] = "";
    ImGui::SetNextItemWidth(220);
    ImGui::InputText("##field", buf, sizeof buf);
    field[0] = ImGui::GetItemRectMin();
    field[1] = ImGui::GetItemRectMax();
    body[0] = ImGui::GetWindowPos();
    body[1] = ImVec2(body[0].x + ImGui::GetWindowWidth(), body[0].y + ImGui::GetWindowHeight());
    ImGui::End();
  });
  const auto frames = [&](int n) {
    for (int i = 0; i < n; ++i)
      h.view->render();
    return cvcgl_test::grab(*h.view);
  };
  cvcgl_test::Frame f = frames(3);
  if (cvcgl_test::litPixels(f) == 0) {
    std::printf("SKIP: nothing rasterises\n");
    return !require;
  }
  const UiLook look = ari::resolve_ui_look(slate, UiMode::dark, {}, {});
  backend.apply_ui_look(look);
  f = frames(3);
  const ImGuiStyle &st = ImGui::GetStyle();
  const UiColor black{0, 0, 0, 255};
  const UiColor surface = ari::ui_over(look.role(UiRole::surface), black);
  const UiColor btn = ari::ui_over(to_ui(st.Colors[ImGuiCol_Button]), surface);
  const UiColor fld = ari::ui_over(to_ui(st.Colors[ImGuiCol_FrameBg]), surface);
  const unsigned char *pb = px(f, button[0].x + 6, (button[0].y + button[1].y) * 0.5f);
  const unsigned char *pf = px(f, field[0].x + 6, (field[0].y + field[1].y) * 0.5f);
  const unsigned char *pw = px(f, body[1].x - 40, body[1].y - 40);
  chk(near_rgb(pw, surface), "slate: a window's body is its surface",
      rgb_text(pw) + " want " + rgb_text(surface));
  chk(near_rgb(pb, btn), "slate: a button is its Button colour over the surface",
      rgb_text(pb) + " want " + rgb_text(btn));
  chk(near_rgb(pf, fld), "slate: a field is its control over the surface",
      rgb_text(pf) + " want " + rgb_text(fld));
  chk(!near_rgb(pb, ari::ui_over(UiColor{66, 150, 250, 102}, surface), 6),
      "slate: the button is not ImGui's own blue");

  // Five times at UI size 2: the sizes of once.
  h.ui->setUiScale(2.0f);
  backend.apply_ui_look(look);
  frames(2);
  const ImGuiStyle once = ImGui::GetStyle();
  for (int i = 0; i < 4; ++i) {
    backend.apply_ui_look(look);
    frames(1);
  }
  const ImGuiStyle five = ImGui::GetStyle();
  int diffs = 0;
  for (const auto &[field_name, same_size] : size_diffs(five, once))
    if (!same_size) {
      ++diffs;
      chk(false, "five looks at size 2: " + field_name + " as once");
    }
  chk(diffs == 0, "applying a look five times at UI size 2 gives the sizes of once");
  chk(std::fabs(once.WindowRounding - 2.0f * *slate.metrics.window_rounding) < 0.01f,
      "slate's window_rounding at UI size 2", std::to_string(once.WindowRounding));
  chk(std::fabs(once.ScrollbarSize - 2.0f * h.ui->hostStyle()->ScrollbarSize) < 0.01f,
      "the host's scrollbar at UI size 2", std::to_string(once.ScrollbarSize));

  // Touch mode's hit slop stays.
  h.ui->setUiScale(1.0f);
  h.ui->setTouchMode(true);
  frames(2);
  const ImVec2 slop = ImGui::GetStyle().TouchExtraPadding;
  backend.apply_ui_look(look);
  frames(2);
  chk(slop.x > 0.0f && same(ImGui::GetStyle().TouchExtraPadding, slop),
      "touch mode keeps its hit slop under a look",
      std::to_string(ImGui::GetStyle().TouchExtraPadding.x));

  // A `scale` leaf sets the UI's size; when it goes, the host's own size again.
  h.ui->setTouchMode(false);
  h.ui->setUiScale(1.25f);
  UiLook sized = look;
  sized.scale = 1.5f;
  sized.scale_chosen = true;
  backend.apply_ui_look(sized);
  chk(h.ui->uiScale() == 1.5f, "a scale leaf sets the UI's size", std::to_string(h.ui->uiScale()));
  backend.apply_ui_look(look);
  chk(h.ui->uiScale() == 1.25f, "... and the host's size is back when it goes",
      std::to_string(h.ui->uiScale()));
  return true;
}

// Two apps, two looks (section 13: each phase in two cvc::apps with different themes). A draws
// through an overlay; B is a host with a context of its own and no overlay (setImGuiContext), in
// sand's light look. A look for A that comes while B's context is current leaves B's style alone,
// and A draws its own. (ImGuiOverlay makes no context current itself, so it is the only one
// drawing in its process: B draws nothing here.)
bool two_apps(bool require) {
  Host a;
  if (!a.ui->enabled()) {
    std::printf("SKIP: no ImGui overlay\n");
    return !require;
  }
  cvc::app b_app;
  ari::register_cvc_uri_handler(a.app, {CVCGL_UI_THEME_ARIADNE_DIR});
  ari::register_cvc_uri_handler(b_app, {CVCGL_UI_THEME_ARIADNE_DIR});
  bool ok = false;
  const ari::UiTheme slate = builtin(a.app, "slate", ok);
  if (!ok)
    return false;
  const ari::UiTheme sand = builtin(b_app, "sand", ok);
  if (!ok)
    return false;
  ari::Runtime ra(a.app);
  cvc::gl::ImGuiBackend ba, bb; // bb: B's, with no overlay
  ba.install(ra, *a.ui);
  ImVec2 body[2];
  a.ui->setDrawCallback([&] {
    ImGui::SetNextWindowPos(ImVec2(40, 40), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(420, 320), ImGuiCond_Always);
    ImGui::Begin("Look", nullptr, ImGuiWindowFlags_NoSavedSettings);
    body[0] = ImGui::GetWindowPos();
    body[1] = ImVec2(body[0].x + ImGui::GetWindowWidth(), body[0].y + ImGui::GetWindowHeight());
    ImGui::End();
  });
  ImGuiContext *const actx = a.ui->imguiContext();
  ImGuiContext *const bctx = ImGui::CreateContext();
  ImGui::SetCurrentContext(bctx); // this executable's ImGui
  const UiLook lookA = ari::resolve_ui_look(slate, UiMode::dark, {}, {});
  const UiLook lookB = ari::resolve_ui_look(sand, UiMode::light, {}, {});
  cvc::gl::ImGuiBackend::setImGuiContext(bctx); // cvcGL's ImGui too: B's context is current
  bb.apply_ui_look(lookB);
  const ImGuiStyle bBefore = ImGui::GetStyle();
  ba.apply_ui_look(lookA); // B's context still current
  const ImGuiStyle bAfter = ImGui::GetStyle();
  bool same_colors = true;
  for (int i = 0; i < ImGuiCol_COUNT; ++i)
    same_colors = same_colors && same(bAfter.Colors[i], bBefore.Colors[i]);
  chk(same_colors, "two apps: A's look leaves B's style alone");
  chk(same(bBefore.Colors[ImGuiCol_WindowBg],
           cvc::gl::imgui_style_for_look(lookB, ImGuiStyle()).Colors[ImGuiCol_WindowBg]),
      "two apps: B's window is sand's light surface");
  // A draws in its own context, made current again for its overlay.
  cvc::gl::ImGuiBackend::setImGuiContext(actx);
  ImGui::SetCurrentContext(actx);
  ImGui::DestroyContext(bctx);
  for (int i = 0; i < 3; ++i)
    a.view->render();
  const cvcgl_test::Frame f = cvcgl_test::grab(*a.view);
  if (cvcgl_test::litPixels(f) == 0) {
    std::printf("SKIP: nothing rasterises\n");
    return !require;
  }
  const UiColor surf = ari::ui_over(lookA.role(UiRole::surface), UiColor{0, 0, 0, 255});
  const unsigned char *pa = px(f, body[1].x - 40, body[1].y - 40);
  chk(near_rgb(pa, surf), "two apps: A's window is slate's surface",
      rgb_text(pa) + " want " + rgb_text(surf));
  return true;
}

#endif // CVC_ENABLE_IMGUI

} // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0); // every line out before a crash
  const bool require = std::getenv("CVC_REQUIRE_RENDER") != nullptr;
#ifndef CVC_ENABLE_IMGUI
  std::printf("SKIP: no ImGui\n");
  return 0;
#else
  {
    cvc::app app;
    ari::register_cvc_uri_handler(app, {CVCGL_UI_THEME_ARIADNE_DIR});
    ImGuiContext *ctx = ImGui::CreateContext();
    table_rows();
    default_is_imgui();
    premade(app, "slate", UiMode::dark, 4.5);
    premade(app, "slate", UiMode::light, 4.5);
    premade(app, "sand", UiMode::light, 4.5);
    premade(app, "high_contrast", UiMode::dark, 7.0);
    premade(app, "high_contrast", UiMode::light, 7.0);
    imgui_table_and_metrics(app);
    page_look(app);
    ImGui::DestroyContext(ctx);
  }
  if (!through_the_overlay(require))
    ++failures;
  if (!two_apps(require))
    ++failures;
  std::printf("%d failure(s)\n", failures);
  return failures == 0 ? 0 : 1;
#endif
}
