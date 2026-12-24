// cvc::text — UTF-8 utilities (see the header). Roadmap §17 phase 1.
//
// The width classification is wcwidth-style, and the grapheme clusters are UAX #29's. Both read
// Unicode's tables, generated (text_tables.inc, by tools/unicode/gen_text_tables.pl): a new
// Unicode is a data refresh, not a code change (§17.3). Each lookup is a binary search over
// sorted, non-overlapping ranges.

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cvc/core/text.h>
#include <iterator> // compose's search
#include <locale>
#include <sstream>
#include <system_error>
#include <utility>

namespace cvc {
namespace text {

namespace {

struct Range {
  char32_t lo, hi;
};

// UAX #29's Grapheme_Cluster_Break values, and the Indic_Conjunct_Break ones its rule GB9c reads.
enum class Gcb : unsigned char {
  Other,
  CR,
  LF,
  Control,
  Extend,
  ZWJ,
  RegionalIndicator,
  Prepend,
  SpacingMark,
  L,
  V,
  T,
  LV,
  LVT
};
enum class Incb : unsigned char { None, Consonant, Linker, Extend };
struct GcbRange {
  char32_t lo, hi;
  Gcb v;
};
struct IncbRange {
  char32_t lo, hi;
  Incb v;
};
struct Composition {
  char32_t first, second, composite;
};

#include "text_tables.inc"

// The range of `table` (sorted, non-overlapping) holding `cp`, or null.
template <class R, std::size_t N> const R *find_range(const R (&table)[N], char32_t cp) {
  std::size_t lo = 0, hi = N;
  while (lo < hi) {
    const std::size_t mid = lo + (hi - lo) / 2;
    if (cp < table[mid].lo)
      hi = mid;
    else if (cp > table[mid].hi)
      lo = mid + 1;
    else
      return &table[mid];
  }
  return nullptr;
}

Gcb gcb_of(char32_t cp) {
  if (cp >= 0xAC00 && cp <= 0xD7A3) // a Hangul syllable: LV every 28th, LVT between
    return (cp - 0xAC00) % 28 == 0 ? Gcb::LV : Gcb::LVT;
  const GcbRange *r = find_range(kGcb, cp);
  return r ? r->v : Gcb::Other;
}
Incb incb_of(char32_t cp) {
  const IncbRange *r = find_range(kIncb, cp);
  return r ? r->v : Incb::None;
}
bool pictographic(char32_t cp) { return find_range(kPictographic, cp) != nullptr; }
bool skin_tone(char32_t cp) { return cp >= 0x1F3FB && cp <= 0x1F3FF; } // emoji modifiers

} // namespace

char32_t decode(std::string_view s, std::size_t &pos) {
  if (pos >= s.size())
    return 0;
  const auto b0 = static_cast<unsigned char>(s[pos]);
  auto cont = [&](std::size_t k) -> int {
    if (pos + k >= s.size())
      return -1;
    const auto b = static_cast<unsigned char>(s[pos + k]);
    return (b & 0xC0) == 0x80 ? (b & 0x3F) : -1;
  };
  if (b0 < 0x80) {
    pos += 1;
    return b0;
  }
  if ((b0 & 0xE0) == 0xC0) {
    const int c1 = cont(1);
    const char32_t cp = (static_cast<char32_t>(b0 & 0x1F) << 6) | static_cast<char32_t>(c1);
    if (c1 < 0 || cp < 0x80) { // bad continuation / overlong
      pos += 1;
      return kReplacement;
    }
    pos += 2;
    return cp;
  }
  if ((b0 & 0xF0) == 0xE0) {
    const int c1 = cont(1), c2 = cont(2);
    const char32_t cp = (static_cast<char32_t>(b0 & 0x0F) << 12) |
                        (static_cast<char32_t>(c1) << 6) | static_cast<char32_t>(c2);
    if (c1 < 0 || c2 < 0 || cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) {
      pos += 1; // bad continuation / overlong / surrogate
      return kReplacement;
    }
    pos += 3;
    return cp;
  }
  if ((b0 & 0xF8) == 0xF0) {
    const int c1 = cont(1), c2 = cont(2), c3 = cont(3);
    const char32_t cp = (static_cast<char32_t>(b0 & 0x07) << 18) |
                        (static_cast<char32_t>(c1) << 12) | (static_cast<char32_t>(c2) << 6) |
                        static_cast<char32_t>(c3);
    if (c1 < 0 || c2 < 0 || c3 < 0 || cp < 0x10000 || cp > 0x10FFFF) {
      pos += 1; // bad continuation / overlong / out of range
      return kReplacement;
    }
    pos += 4;
    return cp;
  }
  pos += 1; // invalid lead byte (0x80..0xBF or 0xF8..0xFF)
  return kReplacement;
}

void encode(char32_t cp, std::string &out) {
  if (cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
    cp = kReplacement;
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

int codepoint_width(char32_t cp) {
  if (cp == 0)
    return 0;
  if (cp < 0x20 || (cp >= 0x7F && cp < 0xA0))
    return 0; // C0 / DEL / C1 control chars
  if (find_range(kZeroWidth, cp))
    return 0;
  if (find_range(kWide, cp))
    return 2;
  return 1;
}

bool default_ignorable(char32_t cp) { return find_range(kIgnorable, cp) != nullptr; }

char32_t compose(char32_t first, char32_t second) {
  const auto less = [](const Composition &c, std::pair<char32_t, char32_t> k) {
    return c.first < k.first || (c.first == k.first && c.second < k.second);
  };
  const auto it = std::lower_bound(std::begin(kCompose), std::end(kCompose),
                                   std::make_pair(first, second), less);
  return it != std::end(kCompose) && it->first == first && it->second == second ? it->composite : 0;
}

std::size_t display_width(std::string_view s) {
  std::size_t w = 0;
  for (std::size_t pos = 0; pos < s.size();) {
    const std::size_t end = next_grapheme(s, pos);
    w += static_cast<std::size_t>(grapheme_width(s.substr(pos, end - pos)));
    pos = end;
  }
  return w;
}

std::size_t next_grapheme(std::string_view s, std::size_t pos) {
  if (pos >= s.size())
    return s.size();
  std::size_t p = pos;
  char32_t cp = decode(s, p);
  Gcb prev = gcb_of(cp);
  int ri = prev == Gcb::RegionalIndicator ? 1 : 0; // regional indicators ending here (GB12, GB13)
  int pict = pictographic(cp) ? 1 : 0;             // GB11: 1 after ExtPict Extend*, 2 after its ZWJ
  int conj = incb_of(cp) == Incb::Consonant ? 1 : 0; // GB9c: 1 after a consonant, 2 after a linker
  const auto control = [](Gcb g) { return g == Gcb::Control || g == Gcb::CR || g == Gcb::LF; };
  while (p < s.size()) {
    std::size_t q = p;
    cp = decode(s, q);
    const Gcb next = gcb_of(cp);
    const Incb nc = incb_of(cp);
    bool join;
    if (prev == Gcb::CR && next == Gcb::LF) // GB3
      join = true;
    else if (control(prev) || control(next)) // GB4, GB5
      join = false;
    else if (prev == Gcb::L &&
             (next == Gcb::L || next == Gcb::V || next == Gcb::LV || next == Gcb::LVT)) // GB6
      join = true;
    else if ((prev == Gcb::LV || prev == Gcb::V) && (next == Gcb::V || next == Gcb::T)) // GB7
      join = true;
    else if ((prev == Gcb::LVT || prev == Gcb::T) && next == Gcb::T) // GB8
      join = true;
    else if (next == Gcb::Extend || next == Gcb::ZWJ || next == Gcb::SpacingMark) // GB9, GB9a
      join = true;
    else if (prev == Gcb::Prepend) // GB9b
      join = true;
    else if (conj == 2 && nc == Incb::Consonant) // GB9c
      join = true;
    else if (pict == 2 && pictographic(cp)) // GB11
      join = true;
    else // GB12, GB13: a flag is a pair
      join = prev == Gcb::RegionalIndicator && next == Gcb::RegionalIndicator && ri % 2 == 1;
    if (!join)
      return p;
    if (nc == Incb::Consonant)
      conj = 1;
    else if (conj != 0 && nc == Incb::Linker)
      conj = 2;
    else if (conj == 0 || nc != Incb::Extend)
      conj = 0;
    if (pictographic(cp))
      pict = 1;
    else if (pict == 1 && next == Gcb::ZWJ)
      pict = 2;
    else if (pict != 1 || next != Gcb::Extend)
      pict = 0;
    ri = next == Gcb::RegionalIndicator ? ri + 1 : 0;
    prev = next;
    p = q;
  }
  return p;
}

std::size_t prev_grapheme(std::string_view s, std::size_t pos) {
  if (pos > s.size())
    pos = s.size();
  std::size_t start = 0;
  while (start < pos) {
    const std::size_t end = next_grapheme(s, start);
    if (end >= pos)
      break;
    start = end;
  }
  return start;
}

int grapheme_width(std::string_view g) {
  std::size_t pos = 0;
  if (g.empty())
    return 0;
  const char32_t first = decode(g, pos);
  int sum = codepoint_width(first);
  bool vs15 = false, vs16 = false, zwj = false, tone = false;
  int flags = first >= 0x1F1E6 && first <= 0x1F1FF ? 1 : 0;
  while (pos < g.size()) {
    const char32_t cp = decode(g, pos);
    sum += codepoint_width(cp);
    vs15 = vs15 || cp == 0xFE0E;
    vs16 = vs16 || cp == 0xFE0F;
    zwj = zwj || cp == 0x200D;
    tone = tone || skin_tone(cp);
    flags += cp >= 0x1F1E6 && cp <= 0x1F1FF ? 1 : 0;
  }
  if (skin_tone(first)) // a skin tone alone: its swatch
    return 2;
  const bool emoji = vs16 || (pictographic(first) && (zwj || tone)) || flags >= 2;
  return emoji && !vs15 ? 2 : sum;
}

bool joins_previous(std::string_view g) {
  std::size_t pos = 0;
  if (g.empty())
    return false;
  const Gcb first = gcb_of(decode(g, pos));
  return first == Gcb::Extend || first == Gcb::ZWJ || first == Gcb::SpacingMark;
}

std::string to_valid_utf8(std::string_view s) {
  if (is_valid_utf8(s))
    return std::string(s);
  std::string out;
  out.reserve(s.size() + 8);
  for (std::size_t pos = 0; pos < s.size();)
    encode(decode(s, pos), out);
  return out;
}

std::size_t codepoint_count(std::string_view s) {
  std::size_t n = 0, pos = 0;
  while (pos < s.size()) {
    decode(s, pos);
    ++n;
  }
  return n;
}

bool is_valid_utf8(std::string_view s) {
  std::size_t pos = 0;
  while (pos < s.size()) {
    const std::size_t start = pos;
    const char32_t cp = decode(s, pos);
    // A genuine U+FFFD in the input advances by 3 bytes; a malformed byte that
    // decode() replaced advances by 1 — that single-byte replacement is the tell.
    if (cp == kReplacement && pos - start == 1)
      return false;
  }
  return true;
}

std::size_t prev_codepoint(std::string_view s, std::size_t pos) {
  if (pos == 0)
    return 0;
  if (pos > s.size())
    pos = s.size();
  // Step back over any continuation bytes (0x80..0xBF) to the lead byte.
  std::size_t i = pos - 1;
  while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80)
    --i;
  return i;
}

std::size_t next_codepoint(std::string_view s, std::size_t pos) {
  if (pos >= s.size())
    return s.size();
  std::size_t p = pos;
  decode(s, p); // advances p by the codepoint (or 1 for a malformed byte)
  return p;
}

std::string truncate_to_width(std::string_view s, std::size_t max_cols, std::string_view ellipsis) {
  if (display_width(s) <= max_cols)
    return std::string(s);
  const std::size_t ell_w = display_width(ellipsis);
  // Room for content once the ellipsis is reserved (if it fits at all).
  const std::size_t budget = (ell_w <= max_cols) ? max_cols - ell_w : max_cols;
  std::string out;
  std::size_t w = 0;
  for (std::size_t pos = 0; pos < s.size();) {
    const std::size_t end = next_grapheme(s, pos);
    const std::size_t cw = static_cast<std::size_t>(grapheme_width(s.substr(pos, end - pos)));
    if (w + cw > budget)
      break;
    out.append(s.substr(pos, end - pos));
    w += cw;
    pos = end;
  }
  if (ell_w <= max_cols)
    out.append(ellipsis);
  return out;
}

std::string pad_to_width(std::string_view s, std::size_t cols, char fill) {
  std::string out(s);
  const std::size_t w = display_width(s);
  if (w < cols)
    out.append(cols - w, fill);
  return out;
}

std::size_t read_number(std::string_view s, double &out) {
  // The grammar is scanned here, so every platform accepts the same text; the digits are then
  // converted by a correctly rounded reader that ignores the locale.
  std::size_t i = 0;
  const bool neg = i < s.size() && s[i] == '-';
  if (i < s.size() && (s[i] == '-' || s[i] == '+'))
    ++i;
  const std::size_t first = i;
  const auto digit = [&](std::size_t k) { return k < s.size() && s[k] >= '0' && s[k] <= '9'; };
  std::size_t mantissa = 0;
  while (digit(i))
    ++i, ++mantissa;
  if (i < s.size() && s[i] == '.') {
    ++i;
    while (digit(i))
      ++i, ++mantissa;
  }
  if (mantissa == 0)
    return 0;
  if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
    std::size_t k = i + 1;
    if (k < s.size() && (s[k] == '-' || s[k] == '+'))
      ++k;
    if (digit(k)) {
      while (digit(k))
        ++k;
      i = k;
    }
  }
  const std::string_view body = s.substr(first, i - first);
  double v = 0.0;
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
  const std::from_chars_result r = std::from_chars(body.data(), body.data() + body.size(), v);
  if (r.ec != std::errc() || r.ptr != body.data() + body.size())
    return 0;
#else
  std::istringstream in{std::string(body)};
  in.imbue(std::locale::classic());
  if (!(in >> v) || in.peek() != std::char_traits<char>::eof() || !std::isfinite(v))
    return 0;
#endif
  out = neg ? -v : v;
  return i;
}

bool parse_number(std::string_view s, double &out) {
  double v = 0.0;
  if (s.empty() || read_number(s, v) != s.size())
    return false;
  out = v;
  return true;
}

} // namespace text
} // namespace cvc
