/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// fuzz_rich_text: a rich text's layout (docs/roadmap/ARIADNE_CANVAS.md 13.3, CV9;
// inc/cvc/ariadne/rich_text.h), the runs a stranger's document or feed hands a `text:`, laid out
// at random widths. The input's first three bytes choose the width (0: no wrap), max_lines and
// the measure (cells, as a terminal's, or wider for bold, as a proportional font's); the rest is
// runs, split at 0x1E, each one's first byte its style (and whether it is a picture).
//
// What it holds, beyond not crashing:
//   - every piece is well-formed UTF-8 (a malformed byte drawn as U+FFFD);
//   - the pieces are the runs' text in order, with only spaces and line breaks left out, at the
//     places a line breaks; all of it, unless max_lines cut it, and then only the last line ends
//     in the ellipsis;
//   - a word cut because it is wider than the line is cut between grapheme clusters, never inside
//     one; and a line wider than the width holds one cluster or picture at most, besides spaces;
//   - max_lines is kept, pieces sit where the widths before them end, and a second layout of the
//     same runs is the same.

#include "fuzz_harness.h"

#include <cstdlib>
#include <cvc/ariadne/rich_text.h>
#include <cvc/core/text.h>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace ca = cvc::ariadne;
namespace tx = cvc::text;

void require(bool ok) {
  if (!ok)
    std::abort();
}

constexpr char kRunBreak = '\x1E';
constexpr std::size_t kMaxRuns = 4096;        // the core's caps (§5.20)
constexpr std::size_t kMaxBytes = 256 * 1024; // all the runs' text together

// The cells `t` takes in a terminal, by cluster, as the FTXUI backend's measure: a tab one.
float cells(const std::string &t) {
  int n = 0;
  for (std::size_t i = 0; i < t.size();) {
    const std::size_t j = tx::next_grapheme(t, i);
    n += t.compare(i, j - i, "\t") == 0 ? 1 : tx::grapheme_width(t.substr(i, j - i));
    i = j;
  }
  return static_cast<float>(n);
}

bool is_ws(char c) { return c == ' ' || c == '\t' || c == '\n'; }

// A run's text as the layout reads it: well formed, its line breaks '\n' (a CRLF one, a lone CR
// one).
std::string normalized(const std::string &raw) {
  const std::string s = tx::to_valid_utf8(raw);
  std::string out;
  for (std::size_t i = 0; i < s.size(); ++i) {
    if (s[i] == '\r' && i + 1 < s.size() && s[i + 1] == '\n')
      continue;
    out += s[i] == '\r' ? '\n' : s[i];
  }
  return out;
}

ca::RichLayout lay(const std::vector<ca::TextRun> &runs, float width, int max_lines, bool wide,
                   const std::string &ellipsis) {
  const ca::RichMeasure measure = [wide](const std::string &t, unsigned style) {
    const float n = cells(t);
    return wide && (style & ca::text_style::bold) ? n * 1.5f : n;
  };
  const ca::RichImageWidth picture = [](const ca::TextRun &r) {
    return 1.0f + static_cast<float>(r.text.size() % 3);
  };
  return ca::layout_rich_text(runs, width, max_lines, measure, picture, ellipsis);
}

bool same(const ca::RichLayout &a, const ca::RichLayout &b) {
  if (a.cut != b.cut || a.width != b.width || a.lines.size() != b.lines.size())
    return false;
  for (std::size_t i = 0; i < a.lines.size(); ++i) {
    const ca::RichLine &x = a.lines[i], &y = b.lines[i];
    if (x.width != y.width || x.pieces.size() != y.pieces.size())
      return false;
    for (std::size_t k = 0; k < x.pieces.size(); ++k) {
      const ca::RichPiece &p = x.pieces[k], &q = y.pieces[k];
      if (p.run != q.run || p.text != q.text || p.image != q.image || p.x != q.x || p.w != q.w)
        return false;
    }
  }
  return true;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size < 3)
    return 0;
  const float width = data[0] == 0 ? 0.0f : static_cast<float>(1 + data[0] % 60);
  const int max_lines = data[1] % 5;
  const bool wide = (data[2] & 2) != 0;
  const std::string ellipsis = (data[2] & 1) ? "\xE2\x80\xA6" : "...";
  const std::string_view body(reinterpret_cast<const char *>(data + 3), size - 3);

  // The runs, as the core hands them over: at most 4096, at most 256 KiB of text.
  std::vector<ca::TextRun> runs;
  std::size_t bytes = 0;
  for (std::size_t at = 0; at < body.size() && runs.size() < kMaxRuns;) {
    std::size_t end = body.find(kRunBreak, at);
    if (end == std::string_view::npos)
      end = body.size();
    if (end > at) {
      const unsigned char head = static_cast<unsigned char>(body[at]);
      ca::TextRun r;
      r.text = std::string(body.substr(at + 1, end - at - 1));
      r.style = head & 7u;
      if ((head & 0x30) == 0x30)
        r.image = "media:pic";
      if (!r.text.empty() && (bytes += r.text.size()) <= kMaxBytes)
        runs.push_back(std::move(r));
    }
    at = end + 1;
  }

  const ca::RichLayout l = lay(runs, width, max_lines, wide, ellipsis);
  require(!l.lines.empty());
  require(same(l, lay(runs, width, max_lines, wide, ellipsis)));
  if (max_lines > 0)
    require(static_cast<int>(l.lines.size()) <= max_lines);

  bool pictures = false;
  for (const ca::TextRun &r : runs)
    pictures = pictures || !r.image.empty();
  // The runs' text in one: where each piece came from, and where a cut word was cut.
  std::string source;
  for (const ca::TextRun &r : runs)
    source += r.image.empty() ? normalized(r.text) : tx::to_valid_utf8(r.text);
  std::vector<bool> boundary(source.size() + 1, false);
  for (std::size_t a = 0; a < source.size(); a = tx::next_grapheme(source, a))
    boundary[a] = true;
  boundary[source.size()] = true;

  std::size_t at = 0; // how far into `source` the pieces have come
  float widest = 0.0f;
  for (std::size_t li = 0; li < l.lines.size(); ++li) {
    const ca::RichLine &line = l.lines[li];
    float x = 0.0f;
    int solid = 0; // clusters and pictures that take room, besides spaces
    for (std::size_t k = 0; k < line.pieces.size(); ++k) {
      const ca::RichPiece &p = line.pieces[k];
      require(tx::is_valid_utf8(p.text));
      require(p.x == x);
      x += p.w;
      if (p.run == ca::RichPiece::kEllipsisRun) {
        require(l.cut && li + 1 == l.lines.size() && k + 1 == line.pieces.size());
        require(p.text == ellipsis);
        continue;
      }
      require(p.run < runs.size());
      if (p.image) {
        ++solid;
      } else {
        for (std::size_t a = 0; a < p.text.size();) {
          const std::size_t b = tx::next_grapheme(p.text, a);
          const std::string g = p.text.substr(a, b - a);
          if (!(g.size() == 1 && is_ws(g[0])) && cells(g) > 0.0f)
            ++solid;
          a = b;
        }
      }
      if (pictures)
        continue; // a picture's text sits in `source` too, but no cluster runs across it
      // The piece is the source's next text, after only the spaces and breaks left out.
      std::size_t skip = 0;
      while (source.compare(at + skip, p.text.size(), p.text) != 0) {
        require(at + skip < source.size() && is_ws(source[at + skip]));
        ++skip;
      }
      if (k > 0)
        require(skip == 0); // nothing left out inside a line
      else if (li > 0 && skip == 0)
        require(boundary[at]); // a word cut between lines: between clusters
      at += skip + p.text.size();
    }
    require(line.width == x);
    if (width > 0.0f && line.width > width)
      require(solid <= 1);
    widest = line.width > widest ? line.width : widest;
  }
  require(l.width == widest);
  if (!pictures && !l.cut)
    for (std::size_t i = at; i < source.size(); ++i)
      require(is_ws(source[i])); // all of it was laid out
  return 0;
}

std::vector<std::string> cvc_fuzz_seeds() {
  const auto seed = [](unsigned char w, unsigned char lines, unsigned char flags,
                       const std::vector<std::string> &runs) {
    std::string s{static_cast<char>(w), static_cast<char>(lines), static_cast<char>(flags)};
    for (std::size_t i = 0; i < runs.size(); ++i) {
      if (i > 0)
        s += kRunBreak;
      s += runs[i];
    }
    return s;
  };
  const std::string plain(1, '\0'), bold(1, '\x01'), italic(1, '\x02'), pic(1, '\x30');
  // A family joined by ZWJ, a flag, two CJK characters, and a Devanagari conjunct (ksha + i).
  const std::string family = "\xF0\x9F\x91\xA8\xE2\x80\x8D\xF0\x9F\x91\xA9\xE2\x80\x8D"
                             "\xF0\x9F\x91\xA7";
  const std::string flag_cjk = "\xF0\x9F\x87\xBA\xF0\x9F\x87\xB8\xE6\x97\xA5\xE6\x9C\xAC";
  const std::string conjunct = "\xE0\xA4\x95\xE0\xA5\x8D\xE0\xA4\xB7\xE0\xA4\xBF";
  const std::string acute = "\xCC\x81"; // U+0301
  return {
      seed(20, 0, 1,
           {plain + "The quick brown fox ", bold + "jumps", plain + " over the lazy dog."}),
      seed(8, 2, 1, {plain + "one two three four five six seven"}),
      seed(5, 0, 0, {plain + "abcdefghijklmnop x\n  indented"}),
      seed(6, 0, 3, {plain + "bo", bold + "ld", italic + "ly", plain + " said"}),
      // e and its accent in two runs (the accent bold), then two accents on one e.
      seed(4, 0, 1, {plain + "e", bold + acute + "e" + acute + acute}),
      seed(3, 0, 1, {plain + family + flag_cjk}),
      seed(2, 0, 1, {plain + conjunct + conjunct}),
      // Malformed UTF-8, a lone CR and a CRLF; zero-width spaces after a long indent; a picture.
      seed(10, 3, 0, {plain + "bad \xFF\xC0\x80 bytes\rnext\r\nline"}),
      seed(4, 1, 1, {plain + std::string(64, ' ') + "\xE2\x80\x8B\xE2\x80\x8B\xE2\x80\x8B"}),
      seed(12, 0, 0, {plain + "a picture ", pic + ":party:", plain + " in a line"}),
      seed(0, 2, 1, {plain + "no wrap\nsecond\nthird\nfourth"}),
  };
}
