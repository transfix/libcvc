// Tooltips that stay on the screen: see imgui_tooltip.h.
#ifdef CVC_ENABLE_IMGUI
#define IMGUI_DEFINE_MATH_OPERATORS // must precede imgui.h (imgui_internal asserts it)
#include "imgui_tooltip.h"

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <imgui.h>
#include <imgui_internal.h> // GetPopupAllowedExtentRect, FindBestWindowPosForPopupEx, BeginTooltipEx
#include <string>

namespace cvc {
namespace gl {
namespace fit_tip {

namespace {

// Where ImGui lets a tooltip go: the main viewport less the safe-area margin.
ImRect allowed() { return ImGui::GetPopupAllowedExtentRect(ImGui::GetCurrentWindowRead()); }

// The window a tooltip holding `text` wrapped at `wrap` needs, no larger than `outer`.
ImVec2 size_for(const char *text, float wrap, const ImRect &outer) {
  const ImVec2 pad = ImGui::GetStyle().WindowPadding;
  const ImVec2 t = ImGui::CalcTextSize(text, nullptr, false, wrap);
  return ImVec2(std::min(t.x + 2.0f * pad.x, outer.GetWidth()),
                std::min(t.y + 2.0f * pad.y, outer.GetHeight()));
}

// ImGui puts a tooltip beside the pointer on a side with room for it, and when no side has room,
// just below and right of the pointer whatever its size, past the viewport's edge. That last case
// is the one moved here: as near that place as the viewport allows. A tooltip with room on a side
// is left to ImGui, so it goes where it always went. The rule is ImGui's own
// (FindBestWindowPosForPopup for a tooltip), asked with the size this frame's text needs.
void place(const ImVec2 &size) {
  const ImGuiContext &g = *GImGui;
  if (!ImGui::IsMousePosValid(&g.IO.MousePos))
    return; // no pointer: ImGui places it by the keyboard's item
  const ImRect outer = allowed();
  const float scale = g.Style.MouseCursorScale;
  const ImVec2 ref = g.IO.MousePos;
  const ImRect avoid(ref.x - 16.0f, ref.y - 8.0f, ref.x + 24.0f * scale, ref.y + 24.0f * scale);
  ImGuiDir dir = ImGuiDir_None;
  const ImVec2 at =
      ImGui::FindBestWindowPosForPopupEx(ref + ImVec2(16.0f, 10.0f) * scale, size, &dir, outer,
                                         avoid, ImGuiPopupPositionPolicy_Tooltip);
  if (dir != ImGuiDir_None)
    return; // a side has room
  ImGui::SetNextWindowPos(ImClamp(at, outer.Min, ImMax(outer.Min, outer.Max - size)));
}

// Before BeginTooltipEx: never wider or taller than the viewport. A tooltip has no scroll bar: it
// takes no input, and one would only narrow the text.
void bound(const ImRect &outer) {
  ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), outer.GetSize());
}

void text(const char *s, float wrap) {
  ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap);
  ImGui::TextUnformatted(s);
  ImGui::PopTextWrapPos();
}

} // namespace

float wrap_width(float cap) {
  const float w = allowed().GetWidth() - 2.0f * ImGui::GetStyle().WindowPadding.x;
  return std::max(1.0f, cap > 0.0f ? std::min(w, cap) : w);
}

void show(const char *s, float cap) {
  if (!s)
    return;
  const ImRect outer = allowed();
  const float wrap = wrap_width(cap);
  place(size_for(s, wrap, outer));
  bound(outer);
  if (!ImGui::BeginTooltipEx(ImGuiTooltipFlags_OverridePrevious, ImGuiWindowFlags_NoScrollbar))
    return;
  text(s, wrap);
  ImGui::EndTooltip();
}

void showf(const char *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  va_list again;
  va_copy(again, args);
  const int n = std::vsnprintf(nullptr, 0, fmt, args);
  va_end(args);
  std::string s;
  if (n > 0) {
    s.resize(static_cast<std::size_t>(n) + 1);
    std::vsnprintf(&s[0], s.size(), fmt, again);
    s.resize(static_cast<std::size_t>(n));
  }
  va_end(again);
  show(s.c_str());
}

bool begin(float cap) {
  bound(allowed());
  if (!ImGui::BeginTooltipEx(ImGuiTooltipFlags_None, ImGuiWindowFlags_NoScrollbar))
    return false;
  ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + wrap_width(cap));
  return true;
}

bool begin_at(const ImVec2 &at, const char *s) {
  const ImRect outer = allowed();
  const ImVec2 size = size_for(s ? s : "", wrap_width(), outer);
  ImGui::SetNextWindowPos(ImClamp(at, outer.Min, ImMax(outer.Min, outer.Max - size)));
  return begin();
}

void end() {
  ImGui::PopTextWrapPos();
  ImGui::EndTooltip();
}

void show_styled(const char *s, const Style &st) {
  const std::string body = s ? s : "";
  if (body.empty() && !(st.image_size.x > 0.0f && st.image_size.y > 0.0f))
    return;
  // The style first: the font and padding size the text and the window, the colours draw them.
  int colours = 0, vars = 0;
  const bool font = st.font != nullptr || st.font_size > 0.0f;
  if (font)
    ImGui::PushFont(st.font, st.font_size);
  if (st.has_padding) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, st.padding);
    ++vars;
  }
  if (st.no_border) {
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 0.0f);
    ++vars;
  } else if (st.has_border) {
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize,
                        std::max(1.0f, ImGui::GetStyle().PopupBorderSize));
    ImGui::PushStyleColor(ImGuiCol_Border, st.border);
    ++vars;
    ++colours;
  }
  if (st.has_fill) {
    ImGui::PushStyleColor(ImGuiCol_PopupBg, st.fill);
    ++colours;
  }
  if (st.has_text) {
    ImGui::PushStyleColor(ImGuiCol_Text, st.text);
    ++colours;
  }
  const ImRect outer = allowed();
  const ImVec2 pad = ImGui::GetStyle().WindowPadding;
  const float gap = ImGui::GetStyle().ItemSpacing.y;
  const float most_w =
      st.max_width > 0.0f ? std::min(st.max_width, outer.GetWidth()) : outer.GetWidth();
  const float most_h =
      st.max_height > 0.0f ? std::min(st.max_height, outer.GetHeight()) : outer.GetHeight();
  const float fixed_w = st.width > 0.0f ? std::min(st.width, most_w) : 0.0f;
  const float fixed_h = st.height > 0.0f ? std::min(st.height, most_h) : 0.0f;
  const float wrap = std::max(1.0f, (fixed_w > 0.0f ? fixed_w : most_w) - 2.0f * pad.x);
  const float room_h = (fixed_h > 0.0f ? fixed_h : most_h) - 2.0f * pad.y;
  const ImVec2 words =
      body.empty() ? ImVec2(0.0f, 0.0f) : ImGui::CalcTextSize(body.c_str(), nullptr, false, wrap);
  // The picture: no larger than its own size, the inner width, or the height the text leaves.
  ImVec2 picture(0.0f, 0.0f);
  if (st.image_size.x > 0.0f && st.image_size.y > 0.0f) {
    const float left = room_h - (body.empty() ? 0.0f : words.y + gap);
    const float k =
        std::min({1.0f, wrap / st.image_size.x, std::max(0.0f, left) / st.image_size.y});
    if (k * st.image_size.x >= 1.0f && k * st.image_size.y >= 1.0f)
      picture = ImVec2(std::floor(st.image_size.x * k), std::floor(st.image_size.y * k));
  }
  const bool has_picture = picture.x > 0.0f;
  const ImVec2 content(std::max(words.x, picture.x),
                       picture.y + (has_picture && !body.empty() ? gap : 0.0f) + words.y);
  const ImVec2 size(fixed_w > 0.0f ? fixed_w : std::min(content.x + 2.0f * pad.x, most_w),
                    fixed_h > 0.0f ? fixed_h : std::min(content.y + 2.0f * pad.y, most_h));
  place(size);
  if (fixed_w > 0.0f || fixed_h > 0.0f)
    ImGui::SetNextWindowSize(ImVec2(fixed_w, fixed_h)); // 0 on an axis: fitted to the content
  ImGui::SetNextWindowSizeConstraints(ImVec2(0.0f, 0.0f), ImVec2(most_w, most_h));
  if (ImGui::BeginTooltipEx(ImGuiTooltipFlags_OverridePrevious, ImGuiWindowFlags_NoScrollbar)) {
    if (has_picture) {
      if (st.image)
        ImGui::Image(st.image, picture);
      else
        ImGui::Dummy(picture);
    }
    if (!body.empty())
      text(body.c_str(), wrap);
    ImGui::EndTooltip();
  }
  ImGui::PopStyleColor(colours);
  ImGui::PopStyleVar(vars);
  if (font)
    ImGui::PopFont();
}

} // namespace fit_tip
} // namespace gl
} // namespace cvc
#endif // CVC_ENABLE_IMGUI
