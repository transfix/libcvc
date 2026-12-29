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

} // namespace fit_tip
} // namespace gl
} // namespace cvc
#endif // CVC_ENABLE_IMGUI

#endif // CVC_GL_ARIADNE_IMGUI_TOOLTIP_H
