#ifndef CVC_CORE_TEXT_H
#define CVC_CORE_TEXT_H

// cvc::text — UTF-8 text utilities (roadmap §17, phase 1). The one place the
// byte-vs-column truth lives: codepoint iteration + display width (a wcwidth-style
// classification), shared by every UI backend and by layout so Unicode renders
// correctly regardless of backend.
//
// The encoding contract (§17.2): every text std::string crossing a libcvc/pycvc
// boundary is UTF-8. These utilities treat input as UTF-8; a malformed byte
// decodes to U+FFFD (the replacement character) and never crashes or loops.

#include <cstddef>
#include <string>
#include <string_view>

namespace cvc {
namespace text {

constexpr char32_t kReplacement = 0xFFFD; // U+FFFD REPLACEMENT CHARACTER

// Decode the UTF-8 codepoint at byte offset `pos` in `s`, advancing `pos` past
// it. A malformed lead/continuation byte, an overlong form, a surrogate, or an
// out-of-range value yields kReplacement and advances by exactly one byte — so a
// `while (pos < s.size()) decode(s, pos);` loop always terminates. Returns 0 and
// leaves `pos` unchanged when `pos >= s.size()`.
char32_t decode(std::string_view s, std::size_t &pos);

// Append the UTF-8 encoding of `cp` to `out`. A value that is not a valid Unicode
// scalar (> U+10FFFF or a surrogate) is encoded as kReplacement.
void encode(char32_t cp, std::string &out);

// Display width, in terminal columns, of one codepoint: 0 for a control, a combining mark (Mn,
// Me), a format character (Cf, but not the soft hyphen) or a Hangul medial vowel or final; 2 for
// East Asian Wide and Fullwidth (most emoji among them); 1 otherwise (§17.3). The tables are
// Unicode's (src/cvc/core/text_tables.inc, from tools/unicode/gen_text_tables.pl).
int codepoint_width(char32_t cp);

// Display width of a UTF-8 string: the sum of its grapheme clusters' (grapheme_width).
std::size_t display_width(std::string_view s);

// Grapheme clusters (UAX #29's extended clusters: what a reader takes for one character, such as
// e and a combining accent, a flag's two regional indicators, or emoji joined by ZWJ). Text is
// measured and cut by cluster, never between the code points of one.
//
// next_grapheme: the byte just past the cluster that starts at `pos` (s.size() at the end). A
// malformed byte is a cluster of its own (U+FFFD's), so a loop over it always ends.
std::size_t next_grapheme(std::string_view s, std::size_t pos);
// prev_grapheme: the start of the cluster that ends at or holds the byte before `pos` (0 at the
// start). It reads `s` from its start, so a loop that walks back over a long text should collect
// the boundaries once instead.
std::size_t prev_grapheme(std::string_view s, std::size_t pos);
// grapheme_width: the cells one cluster takes in a terminal. The sum of its code points' widths,
// which is what a terminal that knows nothing of clusters moves past, except an emoji sequence
// (one with U+FE0F, emoji joined by ZWJ or given a skin tone, a flag's pair), which is 2.
int grapheme_width(std::string_view cluster);
// joins_previous: `cluster` starts with a code point UAX #29 never breaks before (a combining mark,
// ZWJ, a spacing vowel sign): an accent cut from its letter, which a terminal draws with the cell
// before it. Not a control or format character (a ZWSP, a bidi override): those start their own.
bool joins_previous(std::string_view cluster);

// `s` with each malformed byte replaced by U+FFFD (its UTF-8, three bytes); `s` itself when it is
// well formed.
std::string to_valid_utf8(std::string_view s);

// For a renderer that draws glyph by glyph, with no shaping engine (ImGui):
// default_ignorable: a character never drawn, whatever glyph a font has for it
// (Default_Ignorable_Code_Point: ZWJ, ZWNJ, variation selectors, bidi controls, the soft hyphen,
// tags).
bool default_ignorable(char32_t cp);
// compose: the one character canonical composition (UAX #15, NFC) makes of `first` and `second`,
// such as U+00E9 of e and U+0301, or 0 where it makes none (a composition exclusion such as
// U+0958 among them). Composing a cluster's marks onto its base one at a time, while they
// compose, gives a character a font more likely has than it positions the marks. Hangul
// syllables are not composed.
char32_t compose(char32_t first, char32_t second);
// for_each_drawable: `t` in the pieces such a renderer draws, given `has(cp)`: whether its face
// has a glyph for `cp`.
//   - a character never drawn (default_ignorable) is left out, whatever glyph the face has for it;
//   - a character and the marks after it that compose into one the face has (e and U+0301: é) are
//     that one, which the font positions better than the renderer does a mark;
//   - a character the face has no glyph for, which the renderer would draw as its fallback ('?' or
//     U+FFFD), is a box, as wide as that fallback; one with no width of its own (a mark) that it
//     lacks is left out.
// Calls `emit(s, missing)` for each piece in order: `s` to draw as text (missing 0), or the
// character the face lacks (`missing`, its code point) to draw as a box. `s` lasts the call.
// ASCII is taken as drawn: every UI font has it, so `has` is asked only past it.
template <class Has, class Emit>
void for_each_drawable(std::string_view t, Has &&has, Emit &&emit) {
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
    if (b < 0x80) {
      base = i++;
      base_cp = b;
      continue;
    }
    std::size_t j = i;
    const char32_t cp = decode(t, j);
    if (default_ignorable(cp)) {
      flush(i);
      from = i = j;
      base = kNone;
      continue;
    }
    if (char32_t c = base != kNone ? compose(base_cp, cp) : 0) {
      std::size_t k = j; // past the marks composed so far
      while (k < t.size()) {
        std::size_t n = k;
        const char32_t more = compose(c, decode(t, n));
        if (more == 0)
          break;
        c = more;
        k = n;
      }
      if (has(c)) {
        flush(base);
        std::string one;
        encode(c, one);
        emit(std::string_view(one), char32_t(0));
        from = i = k;
        base = kNone;
        continue;
      }
    }
    if (!has(cp)) {
      flush(i);
      if (codepoint_width(cp) != 0)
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

// Number of codepoints in a UTF-8 string (a malformed byte counts as one).
std::size_t codepoint_count(std::string_view s);

// Whether `s` is entirely well-formed UTF-8.
bool is_valid_utf8(std::string_view s);

// Byte offset of the start of the codepoint at or before `pos`, moving left (for
// cursor-left / backspace). Snaps `pos` back onto a boundary; returns 0 at start.
std::size_t prev_codepoint(std::string_view s, std::size_t pos);

// Byte offset just past the codepoint at `pos`, moving right (cursor-right /
// delete). Returns s.size() at the end.
std::size_t next_codepoint(std::string_view s, std::size_t pos);

// Truncate `s` to at most `max_cols` display columns on a grapheme cluster boundary
// (never mid-cluster, never splitting a wide glyph). When truncation happens
// and `ellipsis` fits within `max_cols`, it is appended and counted toward the
// width. Returns `s` unchanged when it already fits.
std::string truncate_to_width(std::string_view s, std::size_t max_cols,
                              std::string_view ellipsis = std::string_view());

// Right-pad `s` with `fill` (a single-column ASCII char) to exactly `cols`
// display columns. A no-op when display_width(s) >= cols.
std::string pad_to_width(std::string_view s, std::size_t cols, char fill = ' ');

// A decimal number in the C form, whatever the process's locale: an optional sign, digits with
// an optional '.', and an optional exponent (e or E, an optional sign, digits). strtod, stod and
// a stream's >> read the decimal point of the locale the process (or a GUI toolkit) set, so
// "1.5" reads as 1 where the point is a comma; these never do. The value is the correctly
// rounded double, so every platform reads the same bits. No space, hex, "inf" or "nan".
// read_number: the longest prefix of `s` that is a number, into `out`; returns its length in
// bytes, 0 when `s` does not start with one (or it is past a double's range).
std::size_t read_number(std::string_view s, double &out);
// parse_number: all of `s` as a number; false (and `out` unchanged) when it is not one.
bool parse_number(std::string_view s, double &out);

} // namespace text
} // namespace cvc

#endif // CVC_CORE_TEXT_H
