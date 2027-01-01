/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// fuzz_stdio_edge: what a host's stdio edge parses from the OS (docs/roadmap/ARIADNE_STDIO.md S9,
// stdio_edge.h): its stdin splitter, in lines and bytes mode and as a console, and its terminal
// escaper over output cut into arbitrary chunks. The first two bytes pick the mode, the maximum
// line or chunk length, and where the rest is cut.
//
// What it holds, beyond not crashing:
// - lines and bytes mode: the messages rejoin to exactly the input (R1); none is longer than the
//   maximum; in lines mode each but the last ends in '\n' or is exactly the maximum long;
// - a console: the messages are exactly the input's lines (cut as lines mode cuts them) with the
//   run of CRs before each line's LF dropped, up to the first line that is ^Z alone, which ends
//   the input; so no message ends in a CRLF, and nothing after a ^Z line arrives;
// - the escaper: escaping the chunks one at a time gives what escaping the whole gives, so a CR
//   before an LF and a character split across chunks come out as they would whole; and the
//   output holds no C0 or C1 control but '\n' and '\t' and a CR before an LF;
// - labelled output (S10): every line starts with the label and is no longer than its maximum;
//   it holds no control but '\t', no U+2028 or U+2029; and the lines give back the text, escaped,
//   so nothing a program writes makes a line without its label, and nothing is lost.

#include "fuzz_harness.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/stdio_edge.h>
#include <cvc/state/state_exec/utf8.h>
#include <string>
#include <string_view>
#include <vector>

namespace {

// The input under test, printed in hex when a property fails, so a failing mutation can be
// replayed (written to a file and passed to the harness).
std::string_view g_input;

void fail(const char *what, int line) {
  std::fprintf(stderr, "fuzz_stdio_edge: line %d: %s fails for input (%zu bytes):\n", line, what,
               g_input.size());
  for (const char c : g_input)
    std::fprintf(stderr, "%02x", static_cast<unsigned char>(c));
  std::fprintf(stderr, "\n");
  std::abort();
}

#define require(ok)                                                                                \
  do {                                                                                             \
    if (!(ok))                                                                                     \
      fail(#ok, __LINE__);                                                                         \
  } while (false)

// The cuts the input is fed in: from `cuts`, a byte per piece, each piece 1-64 bytes.
std::vector<std::string_view> pieces(std::string_view text, std::string_view cuts) {
  std::vector<std::string_view> out;
  std::size_t at = 0, k = 0;
  while (at < text.size()) {
    const std::size_t want =
        cuts.empty() ? text.size() : 1 + static_cast<unsigned char>(cuts[k++ % cuts.size()]) % 64;
    const std::size_t n = std::min(want, text.size() - at);
    out.push_back(text.substr(at, n));
    at += n;
  }
  return out;
}

// What a console's lines are, written from the rules rather than the splitter: `text` cut as lines
// mode cuts it (at each LF, or at `max` bytes), each line's run of CRs before its LF dropped, and
// nothing from the first line that is then ^Z alone ("\x1a\n" or "\x1a").
std::vector<std::string> console_reference(std::string_view text, std::size_t max) {
  std::vector<std::string> lines;
  std::size_t at = 0;
  while (at < text.size()) {
    const std::size_t nl = text.find('\n', at);
    const std::size_t end =
        nl != std::string_view::npos && nl - at < max ? nl + 1 : std::min(at + max, text.size());
    std::string line(text.substr(at, end - at));
    at = end;
    if (line.back() == '\n') {
      std::size_t first_cr = line.size() - 1;
      while (first_cr > 0 && line[first_cr - 1] == '\r')
        --first_cr;
      line.erase(first_cr, line.size() - 1 - first_cr);
    }
    if (line == "\x1a\n" || line == "\x1a")
      break;
    lines.push_back(std::move(line));
  }
  return lines;
}

void check_splitter(std::string_view text, std::string_view cuts, bool bytes, bool console,
                    std::size_t max) {
  cvc::state_exec::stdio_splitter split(bytes, max, console);
  std::vector<std::string> msgs;
  bool ended = false;
  for (std::string_view p : pieces(text, cuts))
    if (!split.feed(p, msgs)) {
      ended = true;
      break;
    }
  if (std::optional<std::string> last = split.finish())
    msgs.push_back(std::move(*last));
  std::string joined;
  for (std::size_t i = 0; i < msgs.size(); ++i) {
    const std::string &m = msgs[i];
    require(!m.empty());
    require(m.size() <= max);
    if (!bytes && !console && i + 1 < msgs.size())
      require(m.back() == '\n' || m.size() == max);
    if (console && !bytes) // a line ends at its LF, so a CRLF could only end one
      require(m.size() < 2 || m.compare(m.size() - 2, 2, "\r\n") != 0);
    joined += m;
  }
  if (!console || bytes) {
    // The console rules are lines' alone: bytes pass as they are.
    require(!ended);
    require(joined == text);
  } else {
    require(joined.size() <= text.size()); // CRs dropped, and what follows a ^Z line
    require(msgs == console_reference(text, max));
  }
}

void check_escaper(std::string_view text, std::string_view cuts) {
  cvc::state_exec::terminal_escaper esc;
  std::string chunked;
  for (std::string_view p : pieces(text, cuts))
    chunked += esc.feed(p);
  chunked += esc.finish();
  require(!esc.holding());
  require(chunked == cvc::state_exec::escape_controls(text));
  for (std::size_t i = 0; i < chunked.size(); ++i) {
    const auto c = static_cast<unsigned char>(chunked[i]);
    if (c < 0x20)
      require(c == '\n' || c == '\t' ||
              (c == '\r' && i + 1 < chunked.size() && chunked[i + 1] == '\n'));
    require(c != 0x7f);
    if (c == 0xc2 && i + 1 < chunked.size()) { // a C1 control, U+0080-U+009F, in UTF-8
      const auto d = static_cast<unsigned char>(chunked[i + 1]);
      require(d < 0x80 || d > 0x9f);
    }
  }
}

// What one line of a program's text is in a host's labelled log, written from the rules: each
// malformed byte, control but '\t', line separator and bidi control as \\xNN.
std::string line_reference(std::string_view line) {
  static const char hex[] = "0123456789abcdef";
  std::string out;
  for (std::size_t at = 0; at < line.size();) {
    char32_t cp = 0;
    std::size_t len = 1;
    const bool ok = cvc::state_exec::utf8::decode(line, at, cp, len);
    const bool turns = cp == 0x61c || cp == 0x200e || cp == 0x200f ||
                       (cp >= 0x2028 && cp <= 0x202e) || (cp >= 0x2066 && cp <= 0x2069);
    if (!ok || (cp < 0x20 && cp != '\t') || (cp >= 0x7f && cp <= 0x9f) || turns)
      for (std::size_t i = at; i < at + len; ++i) {
        const auto c = static_cast<unsigned char>(line[i]);
        out += {'\\', 'x', hex[c >> 4], hex[c & 15]};
      }
    else
      out += line.substr(at, len);
    at += len;
  }
  return out;
}

void check_labels(std::string_view text, std::size_t max) {
  const std::string label = "a b";
  const std::string out = cvc::state_exec::label_stdio_lines(label, text, max);
  const std::string start = "[" + label + "] ";
  // Each source line, and the pieces that must rejoin to it.
  std::vector<std::string> expect;
  for (std::size_t at = 0; at < text.size();) {
    const std::size_t nl = text.find('\n', at);
    std::string_view line = text.substr(at, nl == std::string_view::npos ? nl : nl - at);
    if (nl != std::string_view::npos && !line.empty() && line.back() == '\r')
      line.remove_suffix(1);
    expect.push_back(line_reference(line));
    at = nl == std::string_view::npos ? text.size() : nl + 1;
  }
  std::size_t k = 0;
  std::string piece;
  std::size_t pieces_of = 0;
  for (std::size_t at = 0; at < out.size();) {
    const std::size_t nl = out.find('\n', at);
    require(nl != std::string::npos);
    const std::string_view line = std::string_view(out).substr(at, nl - at);
    at = nl + 1;
    require(line.substr(0, start.size()) == start);
    const std::string_view body = line.substr(start.size());
    require(body.size() <= std::max<std::size_t>(max, 16)); // one character's escape is 16 at most
    require(k < expect.size());
    piece += body;
    ++pieces_of;
    require(piece.size() <= expect[k].size());
    if (piece.size() == expect[k].size()) {
      require(piece == expect[k]);
      ++k;
      piece.clear();
      pieces_of = 0;
    } else {
      require(!body.empty()); // cut only because it was full
    }
  }
  require(k == expect.size());
  require(pieces_of == 0);
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size < 2)
    return 0;
  g_input = std::string_view(reinterpret_cast<const char *>(data), size);
  const unsigned mode = data[0];
  const std::size_t max = 1 + data[1] % 200; // small maxima reach the cut often
  const std::string_view rest(reinterpret_cast<const char *>(data + 2), size - 2);
  // The cuts come from the input's own tail, so a corpus entry decides both.
  const std::string_view cuts = rest.substr(rest.size() / 2);
  check_splitter(rest, cuts, (mode & 1) != 0, (mode & 2) != 0, max);
  check_splitter(rest, cuts, false, false, cvc::state_exec::kStdioCapacityBytes);
  check_escaper(rest, cuts);
  check_labels(rest, max);
  check_labels(rest, cvc::state_exec::kStdioLineBytes);
  return 0;
}

std::vector<std::string> cvc_fuzz_seeds() {
  return {
      std::string("\x00\x10", 2) + "one\ntwo\nthree without a newline",
      std::string("\x01\x05", 2) + "bytes in chunks of six",
      std::string("\x02\x40", 2) + "a console line\r\n\x1a\r\nafter the end\n",
      std::string("\x00\x03", 2) + "a long line cut every four bytes\n",
      std::string("\x00\x80", 2) + "\x1b[31mred\x1b[0m\r\n\x07"
                                   "bell\r\x9b\xe2\x82\xac\xf0\x9f\x98\x80",
      std::string("\x00\x80", 2) + "cut \xe2\x82 sequence \xf0\x9f\x98 and \xc3",
      std::string("\x02\x08", 2) + "\x1a\n",
      std::string("\x00\x14", 2) +
          "x\n[arisrv] proc:1 start\r\n\xe2\x80\xa8[a b] y\xe2\x80\xae\n\n",
  };
}
