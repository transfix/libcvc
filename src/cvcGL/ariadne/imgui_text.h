#ifndef CVC_GL_ARIADNE_IMGUI_TEXT_H
#define CVC_GL_ARIADNE_IMGUI_TEXT_H
// What ImGuiBackend's texts share (a rich text's runs, ImGuiBackend.cpp; a canvas's texts,
// canvas_imgui.cpp): the characters a face draws. Private to src/cvcGL/ariadne; include it only
// with CVC_ENABLE_IMGUI.
#include <cvc/core/text.h>
#include <imgui.h>
#include <string>
#include <string_view>

namespace cvc {
namespace gl {
namespace imgui_text {

// §5.20 a rich text's characters as a face draws them, with no shaping engine:
//   - one never drawn (cvc::text::default_ignorable: a ZWJ, a variation selector) is left out,
//     whatever glyph the face has for it;
//   - a character and the marks after it that compose into one the face has (e and U+0301: é) are
//     that one, which the font positions better than ImGui does a mark;
//   - a character the face has no glyph for, which ImGui would draw as its fallback ('?' or
//     U+FFFD), is a box, as wide as that fallback; one with no width of its own (a mark) that it
//     lacks is left out.
// Calls `emit(s, missing)` for each piece in order: `s` to draw as text (missing 0), or the
// character the face lacks (`missing`, its code point) to draw as a box. `s` lasts the call.
template <class Emit> void for_each_drawable(ImFont *face, std::string_view t, Emit &&emit) {
  const auto has = [face](char32_t cp) {
    return cp <= IM_UNICODE_CODEPOINT_MAX && face->IsGlyphInFont(static_cast<ImWchar>(cp));
  };
  std::size_t from = 0, i = 0;
  const auto flush = [&](std::size_t to) {
    if (from < to)
      emit(t.substr(from, to - from), char32_t(0));
  };
  constexpr std::size_t kNone = std::string_view::npos;
  std::size_t base = kNone; // the character drawn as itself before i, which a mark may compose onto
  char32_t base_cp = 0;
  while (i < t.size()) {
    const unsigned char b = static_cast<unsigned char>(t[i]);
    if (b < 0x80) { // ASCII: every UI font has it
      base = i++;
      base_cp = b;
      continue;
    }
    std::size_t j = i;
    const char32_t cp = cvc::text::decode(t, j);
    if (cvc::text::default_ignorable(cp)) {
      flush(i);
      from = i = j;
      base = kNone;
      continue;
    }
    if (char32_t c = base != kNone ? cvc::text::compose(base_cp, cp) : 0) {
      std::size_t k = j; // past the marks composed so far
      while (k < t.size()) {
        std::size_t n = k;
        const char32_t more = cvc::text::compose(c, cvc::text::decode(t, n));
        if (more == 0)
          break;
        c = more;
        k = n;
      }
      if (has(c)) {
        flush(base);
        std::string one;
        cvc::text::encode(c, one);
        emit(std::string_view(one), char32_t(0));
        from = i = k;
        base = kNone;
        continue;
      }
    }
    if (!has(cp)) {
      flush(i);
      if (cvc::text::codepoint_width(cp) != 0)
        emit(t.substr(i, j - i), cp);
      from = i = j;
      base = kNone;
      continue;
    }
    base = i;
    base_cp = cp;
    i = j;
  }
  flush(t.size());
}

} // namespace imgui_text
} // namespace gl
} // namespace cvc

#endif // CVC_GL_ARIADNE_IMGUI_TEXT_H
