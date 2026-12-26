/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// fuzz_proc_pattern: a host's program lines and the arguments a document sends against them
// (cvc/core/proc_policy.h, docs/roadmap/ARIADNE_STDIO.md 5.10, S16). Under arisrv the arguments
// can come from a relay's clients, so the parser and the matcher meet untrusted text. The input's
// first line is a line's argument words, the rest the call's arguments, split at each 0x01 byte.
// What it holds, beyond not crashing:
//   - the whole input as a policy file parses or refuses, without crashing;
//   - check_arg_shape is applied first, as the verb applies it;
//   - each word that compiles matches as a plain backtracking matcher of the same rules does, for
//     arguments short enough for that one to be quick (the automaton is checked, not trusted);
//   - a literal word matches only itself; a word that starts with a placeholder never matches an
//     argument starting with '-'; no placeholder word matches a control character;
//   - a line built from the words matches the arguments exactly when each word matches its one.

#include "fuzz_harness.h"

#include <cstdlib>
#include <cvc/core/proc_policy.h>
#include <cvc/core/process.h>
#include <string>
#include <string_view>
#include <vector>

namespace pr = cvc::process;

namespace {

void require(bool ok) {
  if (!ok)
    std::abort();
}

// The rules, again, as segments and a recursive matcher: slow, and plainly right.
enum class K { lit, int_, word, path, text };
struct Seg {
  K k;
  std::string s;
};

bool parse(std::string_view w, std::vector<Seg> &out) {
  std::string lit;
  for (std::size_t i = 0; i < w.size();) {
    if (w.compare(i, 2, "{{") == 0) {
      lit += '{';
      i += 2;
    } else if (w.compare(i, 2, "}}") == 0) {
      lit += '}';
      i += 2;
    } else if (w[i] == '{') {
      const std::size_t e = w.find('}', i);
      if (e == std::string_view::npos)
        return false;
      const std::string_view n = w.substr(i + 1, e - i - 1);
      K k = n == "int" ? K::int_ : n == "word" ? K::word : n == "path" ? K::path : K::text;
      if (n != "int" && n != "word" && n != "path" && n != "text")
        return false;
      if (!lit.empty())
        out.push_back({K::lit, lit});
      lit.clear();
      out.push_back({k, {}});
      i = e + 1;
    } else if (w[i] == '}') {
      return false;
    } else {
      lit += w[i++];
    }
  }
  if (!lit.empty())
    out.push_back({K::lit, lit});
  return true;
}

bool digit(char c) { return c >= '0' && c <= '9'; }
bool wordc(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || digit(c) || c == '.' || c == '_' ||
         c == '-';
}

bool holder_ok(K k, std::string_view t, bool first) {
  if (t.empty())
    return false;
  switch (k) {
  case K::int_: {
    std::size_t i = 0;
    if (!first && t[0] == '-')
      i = 1;
    const std::size_t n = t.size() - i;
    if (n < 1 || n > 18)
      return false;
    for (; i < t.size(); ++i)
      if (!digit(t[i]))
        return false;
    return true;
  }
  case K::word:
    if (t[0] == '-')
      return false;
    for (char c : t)
      if (!wordc(c))
        return false;
    return true;
  case K::text:
    return t[0] != '-';
  case K::path: {
    if (t[0] == '/' || t[0] == '\\' || t[0] == '-')
      return false;
    std::string seg;
    for (std::size_t i = 0; i <= t.size(); ++i) {
      if (i == t.size() || t[i] == '/' || t[i] == '\\') {
        if (seg == ".." || seg.rfind(". ", 0) == 0 || seg.rfind(".. ", 0) == 0)
          return false;
        seg.clear();
        continue;
      }
      if (t[i] == ':' || t[i] == '\0')
        return false;
      seg += t[i];
    }
    return true;
  }
  case K::lit:
    break;
  }
  return false;
}

bool ref_match(const std::vector<Seg> &segs, std::size_t si, std::string_view a, std::size_t at) {
  if (si == segs.size())
    return at == a.size();
  const Seg &s = segs[si];
  if (s.k == K::lit)
    return a.compare(at, s.s.size(), s.s) == 0 && ref_match(segs, si + 1, a, at + s.s.size());
  for (std::size_t end = at + 1; end <= a.size(); ++end)
    if (holder_ok(s.k, a.substr(at, end - at), si == 0) && ref_match(segs, si + 1, a, end))
      return true;
  return false;
}

bool reference(std::string_view word, std::string_view arg) {
  std::vector<Seg> segs;
  if (!parse(word, segs))
    return false;
  bool holders = false;
  for (const Seg &s : segs)
    holders = holders || s.k != K::lit;
  if (!holders)
    return arg == (segs.empty() ? std::string() : segs[0].s);
  if (!pr::placeholder_text(arg))
    return false;
  if (segs[0].k != K::lit && !arg.empty() && arg[0] == '-')
    return false;
  return ref_match(segs, 0, arg, 0);
}

std::vector<std::string_view> words_of(std::string_view s) {
  std::vector<std::string_view> out;
  std::size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
      ++i;
    const std::size_t b = i;
    while (i < s.size() && s[i] != ' ' && s[i] != '\t')
      ++i;
    if (i > b)
      out.push_back(s.substr(b, i - b));
  }
  return out;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const std::string_view in(reinterpret_cast<const char *>(data), size);
  static const std::string self = cvc::process::self_path().string();

  // The whole input as a policy file: an allow line names a program PATH (empty) can't find, so
  // also as one whose program is this harness, by its absolute path.
  {
    pr::ProcPolicy pol;
    (void)pol.load_text(in, "fuzz", "");
  }
  const std::size_t nl = in.find('\n');
  const std::string_view head = in.substr(0, nl);
  const std::string_view tail =
      nl == std::string_view::npos ? std::string_view() : in.substr(nl + 1);
  std::vector<std::string> args(1);
  for (char c : tail) {
    if (c == '\x01')
      args.emplace_back();
    else
      args.back().push_back(c);
  }
  if (tail.empty())
    args.clear();
  if (!pr::check_arg_shape(args).empty())
    return 0; // the verb refuses it before any line

  const std::vector<std::string_view> words = words_of(head);
  std::vector<pr::ArgPattern> compiled;
  bool all_compiled = true;
  for (std::string_view w : words) {
    pr::ArgPattern p;
    if (!pr::ArgPattern::compile(w, p).empty()) {
      all_compiled = false;
      continue;
    }
    for (const std::string &a : args) {
      const bool m = p.matches(a);
      if (p.literal())
        require(m == reference(w, a)); // cheap for a literal, at any length
      if (m && !p.literal() && !a.empty() && a[0] == '-' && w[0] == '{' &&
          w.compare(0, 2, "{{") != 0)
        require(false); // a word that starts with a placeholder took an option
      if (m && !p.literal())
        require(pr::placeholder_text(a));
      if (a.size() <= 12 && w.size() <= 40)
        require(m == reference(w, a));
    }
    compiled.push_back(std::move(p));
  }

  if (all_compiled && !words.empty() && !self.empty()) {
    std::string line = self;
    for (std::string_view w : words) {
      line += ' ';
      line += w;
    }
    pr::ProcPolicy pol;
    if (pol.allow(line, "").empty() && !pol.lines().empty()) {
      const pr::ProcLine &l = pol.lines()[0];
      const bool m = pol.match(self, args) != nullptr;
      if (!l.any && !l.rest) {
        bool each = args.size() == compiled.size();
        for (std::size_t i = 0; each && i < args.size(); ++i)
          each = compiled[i].matches(args[i]);
        require(m == each);
      }
    }
  }
  return 0;
}

std::vector<std::string> cvc_fuzz_seeds() {
  return {
      std::string("log --oneline -n {int}\nlog\x01--oneline\x01-n\x01"
                  "5"),
      std::string("{path} -resize {int}x{int} {path}\na/b.png\x01-resize\x01"
                  "640x480\x01out.png"),
      std::string("--check {text}...\n--check\x01hello world\x01--evil"),
      std::string("{word} {path}\n-rf\x01../../etc"),
      std::string("--level={int} --out={path}\n--level=-3\x01--out=a/../b"),
      std::string("*\n-x\x01\x1b[2J"),
      std::string("allow x {int}\nenv LANG\nmax-live 4\nmax-output 64KiB\nrate 0\n{{x}} {bogus}"),
      std::string("{text}x{text}x{text}\nxxxxxxxxxxxx"),
  };
}
