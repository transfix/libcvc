#ifndef CVC_GL_ARIADNE_IMGUI_TOOLTIP_H
#define CVC_GL_ARIADNE_IMGUI_TOOLTIP_H

// Tooltips that stay on the screen (ARIADNE_SPEC.md §10.2 `tooltip:`). ImGui's own SetTooltip draws
// its text on one line as wide as the text, so a long tooltip ran past the viewport's edge, clipped
// there. These wrap the text at the widest the viewport allows (ImGui's safe-area margin and the
// tooltip's padding off each side) and keep the window inside the viewport. A tooltip that already
// fits is drawn as ImGui draws it: the same size, in the same place by the pointer.
//
// For cvcGL's ImGui code (the Ariadne backend, its widget emitters, ImGuiBinding); private to
// cvcGL. Only with CVC_ENABLE_IMGUI, and with an ImGui context current.

#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>

namespace cvc {
namespace gl {
namespace fit_tip {

// The widest a tooltip's text may be, in pixels: the viewport's width less the safe-area margin and
// the window padding on each side. A `cap` above zero narrows it further (never widens it).
float wrap_width(float cap = 0.0f);

// ImGui::SetTooltip("%s", text) kept on the screen: the text wraps at wrap_width(cap), and the
// window goes where ImGui puts a tooltip, or, when no side of the pointer has room for it, as near
// there as the viewport allows. Replaces a tooltip given earlier in the frame, as SetTooltip does.
void show(const char *text, float cap = 0.0f);
// printf-style, as ImGui::SetTooltip(fmt, ...).
void showf(const char *fmt, ...) IM_FMTARGS(1);

// ImGui::BeginTooltip / EndTooltip for a tooltip with contents of its own (a chart's rows, a
// transfer function handle's values): text in it wraps at wrap_width(cap), and its window is never
// wider or taller than the viewport. Appends to a tooltip given earlier in the frame. Call end()
// whenever begin() returned true.
bool begin(float cap = 0.0f);
// begin() at a place of the caller's: the tooltip that will hold `text` has its top-left corner at
// `at`, moved left and up only as far as it must to stay inside the viewport.
bool begin_at(const ImVec2 &at, const char *text);
void end();

// §10.2 a tooltip with a document's options, in ImGui's terms: every size in screen px (already
// scaled to the UI's size) but the font's, and a field left at its default the current style's.
struct Style {
  float width = 0.0f, height = 0.0f;         // that wide / tall (0: as its content)
  float max_width = 0.0f, max_height = 0.0f; // no wider / taller (0: the viewport's)
  ImFont *font = nullptr;                    // the face (null: the current font)
  float font_size = 0.0f; // px before the UI's scale, as PushFont takes it (0: the current size)
  bool has_text = false, has_fill = false, has_border = false, no_border = false;
  ImVec4 text, fill, border; // ImGuiCol_Text, PopupBg, Border
  bool has_padding = false;
  ImVec2 padding;
  // The picture above the text: its texture (0: none drawn, its room kept, as on a context with no
  // GL) and its own size, which it is never drawn larger than. No picture while that is 0 x 0.
  ImTextureID image = 0;
  ImVec2 image_size = ImVec2(0.0f, 0.0f);
};
// show() with the options: the text wraps at the inner width (width: else max_width:, within the
// viewport), the picture is scaled down to fit that width and the height the text leaves, its
// shape kept, and the window stays inside the viewport. `text` may be empty when there is a
// picture.
void show_styled(const char *text, const Style &style);

} // namespace fit_tip
} // namespace gl
} // namespace cvc
#endif // CVC_ENABLE_IMGUI

#endif // CVC_GL_ARIADNE_IMGUI_TOOLTIP_H
