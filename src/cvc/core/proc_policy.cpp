// cvc::process — the programs a host allows: see inc/cvc/core/proc_policy.h.
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cvc/core/proc_policy.h>
#include <cvc/core/process.h> // find_program, is_windows_batch_file, path_utf8, utf8_path
#include <fstream>
#include <sstream>

namespace cvc {
namespace process {

namespace fs = std::filesystem;

namespace {

// Bounds on what a line may be, so a compiled word stays small.
constexpr std::size_t kMaxWordBytes = 1024;
constexpr std::size_t kMaxPlaceholders = 8;
constexpr std::size_t kMaxLineBytes = 4096;
constexpr std::size_t kMaxIntDigits = 18;

bool is_space(char c) { return c == ' ' || c == '\t'; }

std::vector<std::string_view> split_words(std::string_view s) {
  std::vector<std::string_view> out;
  std::size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && is_space(s[i]))
      ++i;
    const std::size_t start = i;
    while (i < s.size() && !is_space(s[i]))
      ++i;
    if (i > start)
      out.push_back(s.substr(start, i - start));
  }
  return out;
}

std::string trim(std::string_view s) {
  std::size_t b = 0, e = s.size();
  while (b < e && (is_space(s[b]) || s[b] == '\r'))
    ++b;
  while (e > b && (is_space(s[e - 1]) || s[e - 1] == '\r'))
    --e;
  return std::string(s.substr(b, e - b));
}

// A byte set.
struct Bytes {
  std::uint64_t w[4] = {0, 0, 0, 0};
  void add(unsigned char c) { w[c >> 6] |= std::uint64_t(1) << (c & 63); }
  void add_range(unsigned char lo, unsigned char hi) {
    for (unsigned c = lo; c <= hi; ++c)
      add(static_cast<unsigned char>(c));
  }
  void remove(unsigned char c) { w[c >> 6] &= ~(std::uint64_t(1) << (c & 63)); }
  static Bytes any() {
    Bytes b;
    b.add_range(0, 255);
    return b;
  }
  static Bytes one(unsigned char c) {
    Bytes b;
    b.add(c);
    return b;
  }
};

Bytes digits() {
  Bytes b;
  b.add_range('0', '9');
  return b;
}

Bytes word_bytes() {
  Bytes b;
  b.add_range('a', 'z');
  b.add_range('A', 'Z');
  b.add_range('0', '9');
  b.add('.');
  b.add('_');
  b.add('-');
  return b;
}

// {path}'s ordinary bytes: anything but a separator, '.', ':' (a drive or a stream) and NUL.
Bytes path_other() {
  Bytes b = Bytes::any();
  for (unsigned char c : {'/', '\\', '.', ':', '\0'})
    b.remove(c);
  return b;
}

Bytes separators() {
  Bytes b;
  b.add('/');
  b.add('\\');
  return b;
}

enum class Kind { literal, int_, word, path, text };

struct Segment {
  Kind kind = Kind::literal;
  std::string text; // a literal's bytes
};

// The word's segments, or why not.
std::string parse_segments(std::string_view word, std::vector<Segment> &out) {
  out.clear();
  std::string lit;
  const auto flush = [&] {
    if (!lit.empty()) {
      out.push_back({Kind::literal, lit});
      lit.clear();
    }
  };
  for (std::size_t i = 0; i < word.size();) {
    const char c = word[i];
    if (c == '{' && i + 1 < word.size() && word[i + 1] == '{') {
      lit.push_back('{');
      i += 2;
      continue;
    }
    if (c == '}' && i + 1 < word.size() && word[i + 1] == '}') {
      lit.push_back('}');
      i += 2;
      continue;
    }
    if (c == '}')
      return "a lone '}' (write }} for a brace)";
    if (c == '{') {
      const std::size_t end = word.find('}', i);
      if (end == std::string_view::npos)
        return "a '{' with no '}' (write {{ for a brace)";
      const std::string_view name = word.substr(i + 1, end - i - 1);
      Kind k;
      if (name == "int")
        k = Kind::int_;
      else if (name == "word")
        k = Kind::word;
      else if (name == "path")
        k = Kind::path;
      else if (name == "text")
        k = Kind::text;
      else
        return "{" + std::string(name) + "} is not a placeholder ({int}, {word}, {path}, {text})";
      flush();
      out.push_back({k, {}});
      i = end + 1;
      continue;
    }
    lit.push_back(c);
    ++i;
  }
  flush();
  return std::string();
}

// Decode one UTF-8 sequence at `s[i]`; its code point, or -1 when it is not one (overlong, a
// surrogate, past U+10FFFF, cut short). Advances `i`.
long decode_utf8(std::string_view s, std::size_t &i) {
  const unsigned char c = static_cast<unsigned char>(s[i]);
  if (c < 0x80) {
    ++i;
    return c;
  }
  int n;
  long cp;
  if (c >= 0xC2 && c <= 0xDF) {
    n = 1;
    cp = c & 0x1F;
  } else if (c >= 0xE0 && c <= 0xEF) {
    n = 2;
    cp = c & 0x0F;
  } else if (c >= 0xF0 && c <= 0xF4) {
    n = 3;
    cp = c & 0x07;
  } else {
    ++i;
    return -1;
  }
  if (s.size() - i <= static_cast<std::size_t>(n)) { // cut short
    i = s.size();
    return -1;
  }
  for (int k = 1; k <= n; ++k) {
    const unsigned char d = static_cast<unsigned char>(s[i + k]);
    if ((d & 0xC0) != 0x80) {
      i += k;
      return -1;
    }
    cp = (cp << 6) | (d & 0x3F);
  }
  i += n + 1;
  if ((n == 2 && cp < 0x800) || (n == 3 && (cp < 0x10000 || cp > 0x10FFFF)) ||
      (cp >= 0xD800 && cp <= 0xDFFF))
    return -1;
  return cp;
}

} // namespace

// ---- shapes and text
// -----------------------------------------------------------------------------

std::string check_arg_shape(const std::vector<std::string> &args) {
  if (args.size() > kMaxProcArgs)
    return std::to_string(args.size()) + " arguments, past the " + std::to_string(kMaxProcArgs) +
           " a call may pass";
  std::size_t total = 0;
  for (std::size_t i = 0; i < args.size(); ++i) {
    if (args[i].find('\0') != std::string::npos)
      return "argument " + std::to_string(i + 1) + " holds a NUL";
    total += args[i].size() + 1;
    if (total > kMaxProcArgBytes)
      return "its arguments are past the " + std::to_string(kMaxProcArgBytes / 1024) +
             " KiB a call may pass";
  }
  return std::string();
}

bool placeholder_text(std::string_view s) {
  for (std::size_t i = 0; i < s.size();) {
    const long cp = decode_utf8(s, i);
    if (cp < 0 || cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp <= 0x9F))
      return false;
  }
  return true;
}

bool parse_byte_size(std::string_view text, std::uint64_t &out) {
  std::size_t i = 0;
  std::uint64_t n = 0;
  while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) {
    if (n > (std::uint64_t(1) << 62) / 10)
      return false;
    n = n * 10 + static_cast<std::uint64_t>(text[i] - '0');
    ++i;
  }
  if (i == 0)
    return false;
  const std::string_view unit = text.substr(i);
  unsigned shift;
  if (unit.empty() || unit == "B")
    shift = 0;
  else if (unit == "KiB")
    shift = 10;
  else if (unit == "MiB")
    shift = 20;
  else if (unit == "GiB")
    shift = 30;
  else
    return false;
  if (n > ((std::uint64_t(1) << 62) >> shift))
    return false;
  out = n << shift;
  return true;
}

// ---- the automaton -----------------------------------------------------------------------------

// Builds a word's automaton, a segment at a time, each appended at the current end node.
class PatternBuilder {
public:
  explicit PatternBuilder(ArgPattern &p) : p_(p) {
    p_.nodes_.clear();
    p_.nodes_.emplace_back();
    end_ = 0;
  }

  std::uint32_t node() {
    p_.nodes_.emplace_back();
    return static_cast<std::uint32_t>(p_.nodes_.size() - 1);
  }
  void edge(std::uint32_t from, const Bytes &b, std::uint32_t to) {
    ArgPattern::Edge e;
    for (int k = 0; k < 4; ++k)
      e.bytes[k] = b.w[k];
    e.to = to;
    p_.nodes_[from].edges.push_back(e);
  }
  void eps(std::uint32_t from, std::uint32_t to) { p_.nodes_[from].eps.push_back(to); }

  void literal(const std::string &s) {
    for (unsigned char c : s) {
      const std::uint32_t n = node();
      edge(end_, Bytes::one(c), n);
      end_ = n;
    }
  }
  // One or more bytes: the first from `first`, the rest from `rest`.
  void run(const Bytes &first, const Bytes &rest) {
    const std::uint32_t a = node();
    edge(end_, first, a);
    edge(a, rest, a);
    end_ = a;
  }
  // {int}: an optional '-' (only when `sign`), then 1-18 digits.
  void integer(bool sign) {
    const std::uint32_t start = end_;
    const std::uint32_t after_sign = node();
    eps(start, after_sign);
    if (sign)
      edge(start, Bytes::one('-'), after_sign);
    const std::uint32_t out = node();
    std::uint32_t at = after_sign;
    for (std::size_t k = 0; k < kMaxIntDigits; ++k) {
      const std::uint32_t d = node();
      edge(at, digits(), d);
      eps(d, out);
      at = d;
    }
    end_ = out;
  }
  // {path}: segments with no '..', not starting with a separator or '-'. A segment that starts
  // '. ' or '.. ' is refused too: Windows drops a name's trailing spaces, so '.. ' could be '..'.
  void path() {
    const std::uint32_t entry = end_;
    const std::uint32_t seg = node(), d1 = node(), d2 = node(), mid = node(), out = node();
    Bytes first_other = path_other();
    first_other.remove('-');
    Bytes after_dots = path_other();
    after_dots.remove(' ');
    edge(entry, Bytes::one('.'), d1);
    edge(entry, first_other, mid);
    edge(seg, separators(), seg);
    edge(seg, Bytes::one('.'), d1);
    edge(seg, path_other(), mid);
    edge(d1, Bytes::one('.'), d2);
    edge(d1, separators(), seg);
    edge(d1, after_dots, mid);
    // d2 (a '..' so far) takes no separator: that would end a '..' segment.
    edge(d2, Bytes::one('.'), mid);
    edge(d2, after_dots, mid);
    edge(mid, separators(), seg);
    edge(mid, Bytes::one('.'), mid);
    edge(mid, path_other(), mid);
    eps(seg, out);
    eps(d1, out);
    eps(mid, out);
    end_ = out;
  }

  std::uint32_t end() const { return end_; }

private:
  ArgPattern &p_;
  std::uint32_t end_;
};

std::string ArgPattern::compile(std::string_view word, ArgPattern &out) {
  out = ArgPattern();
  if (word.empty())
    return "an empty word";
  if (word.size() > kMaxWordBytes)
    return "a word longer than " + std::to_string(kMaxWordBytes) + " bytes";
  for (unsigned char c : word)
    if (c < 0x20 || c == 0x7F)
      return "a control character in a word";
  std::vector<Segment> segs;
  if (std::string why = parse_segments(word, segs); !why.empty())
    return why;
  std::size_t holders = 0;
  for (std::size_t i = 0; i < segs.size(); ++i) {
    if (segs[i].kind == Kind::literal)
      continue;
    ++holders;
    if (segs[i].kind == Kind::path) {
      if (i + 1 != segs.size())
        return "{path} must end its word";
      // Only literal text before it, so the path starts at a fixed offset (path_offset), and no
      // separator in that text: the host checks the argument from each place in it
      // (check_path_under), which a folder named there would escape.
      for (std::size_t j = 0; j < i; ++j) {
        if (segs[j].kind != Kind::literal)
          return "{path} must follow literal text only, or stand alone";
        if (segs[j].text.find_first_of("/\\") != std::string::npos)
          return "the text before {path} may not hold '/' or '\\' (name the folder by cwd "
                 "instead)";
#if defined(_WIN32)
        // Checked from each place in it, "png:" would give 'g:out.png', a drive; and "v1:" names
        // a stream of v1, where a link v1 leads.
        if (segs[j].text.find(':') != std::string::npos)
          return "the text before {path} may not hold ':' on Windows, where it names a drive or "
                 "a stream";
#endif
      }
    }
    if (i > 0 && segs[i - 1].kind != Kind::literal)
      return "two placeholders side by side (" + std::string(word) +
             "): put a literal between them";
  }
  if (holders > kMaxPlaceholders)
    return "more than " + std::to_string(kMaxPlaceholders) + " placeholders in a word";
  if (!placeholder_text(word))
    return "a word that is not UTF-8, or holds a control character";
  out.text_ = std::string(word);
  for (const Segment &s : segs)
    if (s.kind == Kind::literal)
      out.literal_ += s.text;
  out.placeholders_ = holders;
  out.starts_with_placeholder_ = !segs.empty() && segs[0].kind != Kind::literal;
  PatternBuilder b(out);
  std::size_t lit_len = 0;
  for (std::size_t i = 0; i < segs.size(); ++i) {
    const Segment &s = segs[i];
    switch (s.kind) {
    case Kind::literal:
      b.literal(s.text);
      lit_len += s.text.size();
      break;
    case Kind::int_:
      b.integer(i > 0); // at the word's start a '-' would make it an option
      break;
    case Kind::word: {
      Bytes first = word_bytes();
      first.remove('-');
      b.run(first, word_bytes());
      break;
    }
    case Kind::text: {
      Bytes first = Bytes::any();
      first.remove('-');
      b.run(first, Bytes::any());
      break;
    }
    case Kind::path:
      out.path_offset_ = lit_len;
      b.path();
      break;
    }
  }
  out.accept_ = b.end();
  return std::string();
}

bool ArgPattern::matches(std::string_view arg) const {
  if (nodes_.empty())
    return false;
  if (placeholders_ > 0) {
    // No placeholder takes a control character or text that is not UTF-8, and no literal holds
    // one, so such an argument matches no word with a placeholder; and a word that starts with a
    // placeholder never matches an option.
    if (!placeholder_text(arg))
      return false;
    if (starts_with_placeholder_ && !arg.empty() && arg[0] == '-')
      return false;
  } else {
    return arg == literal_;
  }
  // The set of states, kept sparse: `active` lists them, `mark` says which are in it this step.
  std::vector<std::uint32_t> active, next, stack;
  std::vector<std::size_t> mark(nodes_.size(), static_cast<std::size_t>(-1));
  std::size_t step = 0;
  const auto close = [&](std::vector<std::uint32_t> &set) {
    // Epsilon closure, in place.
    stack.assign(set.begin(), set.end());
    while (!stack.empty()) {
      const std::uint32_t n = stack.back();
      stack.pop_back();
      for (std::uint32_t t : nodes_[n].eps)
        if (mark[t] != step) {
          mark[t] = step;
          set.push_back(t);
          stack.push_back(t);
        }
    }
  };
  mark[0] = step;
  active.push_back(0);
  close(active);
  for (unsigned char c : arg) {
    ++step;
    next.clear();
    for (std::uint32_t n : active)
      for (const Edge &e : nodes_[n].edges)
        if (e.has(c) && mark[e.to] != step) {
          mark[e.to] = step;
          next.push_back(e.to);
        }
    if (next.empty())
      return false;
    close(next);
    active.swap(next);
  }
  return std::find(active.begin(), active.end(), accept_) != active.end();
}

// ---- lines ------------------------------------------------------------------------------------

bool ProcLine::matches(const std::vector<std::string> &args, std::string *why) const {
  if (any)
    return true;
  if (args.size() < words.size() || (!rest && args.size() > words.size())) {
    if (why)
      *why = std::to_string(args.size()) + " argument" + (args.size() == 1 ? "" : "s") +
             ", where '" + text + "' takes " + (rest ? "at least " : "") +
             std::to_string(words.size());
    return false;
  }
  for (std::size_t i = 0; i < words.size(); ++i)
    if (!words[i].matches(args[i])) {
      if (why)
        *why = "argument " + std::to_string(i + 1) + " does not match " + words[i].text() +
               " in '" + text + "'";
      return false;
    }
  for (std::size_t i = words.size(); i < args.size(); ++i) {
    const std::string &a = args[i];
    if (a.empty() || a[0] == '-' || !placeholder_text(a)) {
      if (why)
        *why = "argument " + std::to_string(i + 1) + " does not match {text}... in '" + text + "'";
      return false;
    }
  }
  return true;
}

std::string ProcPolicy::allow(std::string_view line_text, const std::string &path_list) {
  if (line_text.size() > kMaxLineBytes)
    return "a line longer than " + std::to_string(kMaxLineBytes) + " bytes";
  const std::vector<std::string_view> words = split_words(line_text);
  if (words.empty())
    return "an empty line: name a program";
  ProcLine line;
  line.program = std::string(words[0]);
  for (std::size_t i = 0; i < words.size(); ++i) {
    if (i)
      line.text += ' ';
    line.text += words[i];
  }
  if (line.program.find('{') != std::string::npos || line.program.find('}') != std::string::npos)
    return "'" + line.program + "': a program is a name or an absolute path, with no placeholder";
  if (!placeholder_text(line.program))
    return "a program name that is not UTF-8, or holds a control character";
  line.path = find_program(line.program, path_list);
  if (line.path.empty()) {
    const bool has_sep =
        line.program.find('/') != std::string::npos || line.program.find('\\') != std::string::npos;
    if (has_sep && !utf8_path(line.program).is_absolute())
      return "'" + line.program + "': a program is a name on PATH or an absolute path";
    return "'" + line.program + "': " + (has_sep ? "no such file" : "not found on PATH");
  }
#if defined(_WIN32)
  if (is_windows_batch_file(line.path))
    return "'" + line.program + "' is a batch file (" + path_utf8(line.path) +
           "): cmd.exe would parse its arguments again; refused";
#endif
  for (std::size_t i = 1; i < words.size(); ++i) {
    const std::string_view w = words[i];
    if (w == "*") {
      if (words.size() != 2)
        return "'" + line.text + "': a * stands alone after the program ('" + line.program +
               " *'), taking any arguments";
      line.any = true;
      break;
    }
    if (w == "{text}...") {
      if (i + 1 != words.size())
        return "'" + line.text + "': {text}... must be the last word";
      line.rest = true;
      break;
    }
    ArgPattern p;
    if (std::string why = ArgPattern::compile(w, p); !why.empty())
      return "'" + line.text + "': " + why;
    line.words.push_back(std::move(p));
  }
  lines_.push_back(std::move(line));
  return std::string();
}

std::string ProcPolicy::add_env(std::string_view spec) {
  const std::size_t eq = spec.find('=');
  const std::string_view name = spec.substr(0, eq);
  if (!valid_env_name(name))
    return "'" + std::string(name) +
           "' is not an environment name (1-128 of A-Z a-z 0-9 _ . ( ) -, not starting with a "
           "digit, '.' or '-')";
  std::optional<std::string> value;
  if (eq != std::string_view::npos) {
    value = std::string(spec.substr(eq + 1));
    if (value->find('\0') != std::string::npos)
      return "an environment value holding a NUL";
    // UTF-8, as the program gets it (Windows widens it): text in another encoding would arrive
    // changed, as a host's narrow argv on Windows is (the ANSI code page).
    for (std::size_t i = 0; i < value->size();)
      if (decode_utf8(*value, i) < 0)
        return "an environment value that is not UTF-8";
  }
  for (auto &e : env_)
    if (e.first == name) {
      e.second = value; // the later line wins
      return std::string();
    }
  env_.emplace_back(std::string(name), std::move(value));
  return std::string();
}

std::string ProcPolicy::load_file(const std::string &file, const std::string &path_list) {
  std::ifstream in(file, std::ios::binary);
  if (!in)
    return file + ": cannot be read";
  std::ostringstream ss;
  ss << in.rdbuf();
  return load_text(ss.str(), file, path_list);
}

std::string ProcPolicy::load_text(std::string_view text, const std::string &where,
                                  const std::string &path_list) {
  ProcPolicy staged = *this;
  std::size_t at = 0, number = 0;
  while (at <= text.size()) {
    const std::size_t nl = std::min(text.find('\n', at), text.size());
    const std::string raw = trim(text.substr(at, nl - at));
    at = nl + 1;
    ++number;
    if (raw.empty() || raw[0] == '#')
      continue;
    const std::string loc = where + ":" + std::to_string(number) + ": ";
    const std::vector<std::string_view> words = split_words(raw);
    const std::string_view key = words[0];
    const std::string rest = trim(std::string_view(raw).substr(key.size()));
    std::string why;
    const auto number_arg = [&](double lo, double &out) {
      if (words.size() != 2)
        return std::string(key) + " takes one number";
      char *end = nullptr;
      const std::string s(words[1]);
      out = std::strtod(s.c_str(), &end);
      if (end != s.c_str() + s.size() || !(out >= lo) || out > 1e9)
        return std::string(key) + " takes a number of at least " + std::to_string(int(lo));
      return std::string();
    };
    const auto size_arg = [&](std::uint64_t &out) {
      if (words.size() != 2 || !parse_byte_size(words[1], out) || out == 0)
        return std::string(key) + " takes a size (512, 64KiB, 1MiB)";
      return std::string();
    };
    if (key == "allow") {
      why = staged.allow(rest, path_list);
    } else if (key == "env") {
      why = words.size() == 2 ? staged.add_env(words[1]) : "env takes NAME or NAME=VALUE";
    } else if (key == "max-live" || key == "rate") {
      double v = 0;
      why = number_arg(1, v);
      if (why.empty() && v != static_cast<int>(v))
        why = std::string(key) + " takes a whole number";
      if (why.empty())
        (key == "rate" ? staged.limits_.rate : staged.limits_.max_live) = static_cast<int>(v);
    } else if (key == "timeout" || key == "kill-grace") {
      double v = 0;
      why = number_arg(key == "timeout" ? 0.001 : 0, v);
      if (why.empty())
        (key == "timeout" ? staged.limits_.timeout : staged.limits_.kill_grace) = v;
    } else if (key == "max-output" || key == "channel-capacity") {
      std::uint64_t v = 0;
      why = size_arg(v);
      if (why.empty())
        (key == "max-output" ? staged.limits_.max_output : staged.limits_.channel_capacity) = v;
    } else {
      why = "'" + std::string(key) +
            "' is not a policy line (allow, env, max-live, timeout, max-output, "
            "channel-capacity, kill-grace, rate)";
    }
    if (!why.empty())
      return loc + why;
  }
  *this = std::move(staged);
  return std::string();
}

std::size_t ProcPolicy::unbounded() const {
  return static_cast<std::size_t>(
      std::count_if(lines_.begin(), lines_.end(), [](const ProcLine &l) { return l.any; }));
}

const ProcLine *ProcPolicy::match(const std::string &program, const std::vector<std::string> &args,
                                  std::string *why) const {
  std::string first_why;
  bool named = false;
  for (const ProcLine &l : lines_) {
    if (l.program != program)
      continue;
    named = true;
    std::string w;
    if (l.matches(args, &w))
      return &l;
    if (first_why.empty())
      first_why = w;
  }
  if (why)
    *why = named ? "no line for " + program + " takes these arguments (" + first_why + ")"
                 : program + " is not a program this host allows";
  return nullptr;
}

// ---- the environment ---------------------------------------------------------------------------

std::vector<std::string> clean_env_names() {
#if defined(_WIN32)
  return {"PATH", "PATHEXT", "SystemRoot",  "SystemDrive", "windir",
          "TEMP", "TMP",     "USERPROFILE", "LANG"};
#else
  return {"PATH", "HOME", "TMPDIR", "LANG", "LC_ALL", "TZ"};
#endif
}

bool valid_env_name(std::string_view name) {
  if (name.empty() || name.size() > 128)
    return false;
  const unsigned char first = static_cast<unsigned char>(name[0]);
  if (std::isdigit(first) || first == '.' || first == '-')
    return false;
  for (unsigned char c : name)
    if (!(std::isalnum(c) || c == '_' || c == '.' || c == '(' || c == ')' || c == '-'))
      return false;
  return true;
}

namespace {
bool same_name(const std::string &a, const std::string &b) {
#if defined(_WIN32)
  return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
           return std::tolower(static_cast<unsigned char>(x)) ==
                  std::tolower(static_cast<unsigned char>(y));
         });
#else
  return a == b;
#endif
}
} // namespace

std::vector<std::pair<std::string, std::string>> ProcPolicy::environment(
    const std::function<std::optional<std::string>(const std::string &)> &getenv) const {
  std::vector<std::pair<std::string, std::string>> out;
  const auto put = [&out](const std::string &k, std::string v) {
    for (auto &e : out)
      if (same_name(e.first, k)) {
        e.second = std::move(v);
        return;
      }
    out.emplace_back(k, std::move(v));
  };
  for (const std::string &n : clean_env_names())
    if (std::optional<std::string> v = getenv ? getenv(n) : std::nullopt)
      put(n, std::move(*v));
  for (const auto &[n, v] : env_) {
    if (v)
      put(n, *v);
    else if (std::optional<std::string> h = getenv ? getenv(n) : std::nullopt)
      put(n, std::move(*h));
  }
  return out;
}

std::vector<std::pair<std::string, std::string>>
choose_env(const std::vector<std::pair<std::string, std::string>> &snapshot,
           const std::vector<std::string> *only, std::string &why) {
  why.clear();
  if (!only)
    return snapshot;
  std::vector<std::pair<std::string, std::string>> out;
  for (const std::string &name : *only) {
    const auto it = std::find_if(snapshot.begin(), snapshot.end(),
                                 [&name](const auto &e) { return same_name(e.first, name); });
    if (it == snapshot.end()) {
      why = "'" + name + "' is not an environment name this host passes to programs";
      return {};
    }
    if (std::none_of(out.begin(), out.end(),
                     [&name](const auto &e) { return same_name(e.first, name); }))
      out.push_back(*it);
  }
  return out;
}

namespace {
// Whether `p` (lexically normal, absolute) is `base` or under it.
bool is_under(const fs::path &p, const fs::path &base) {
  const fs::path within = p.lexically_relative(base);
  if (within.empty())
    return false;
  const auto first = within.begin();
  return first == within.end() || *first != "..";
}

#if defined(_WIN32)
// `p` for a lookup past MAX_PATH: with '\\?\' first. Without it Windows reads a longer path as
// one not there (the host has no longPathAware manifest), while the program opens its own shorter
// text through the same links. '\\?\' also turns off Windows' own rewriting of the text ('/' as
// '\', '.' and doubled separators dropped), so that is done first, by GetFullPathNameW, as an
// open without the prefix would: the root is a folder and a cwd as written ('assets/icons').
// A device or NT path ('\\.\', '\??\') is kept as it is.
fs::path long_form(const fs::path &p) {
  const auto device = [](const std::wstring &w) {
    return w.rfind(L"\\\\?\\", 0) == 0 || w.rfind(L"\\\\.\\", 0) == 0 || w.rfind(L"\\??\\", 0) == 0;
  };
  if (!p.is_absolute() || device(p.native()))
    return p;
  std::error_code ec;
  const fs::path full = fs::absolute(p, ec); // GetFullPathNameW
  const std::wstring &w = full.native();
  if (ec || device(w)) // a device name: 'C:\x\COM3' reads as '\\.\COM3' (refused before the walk)
    return p;
  if (w.rfind(L"\\\\", 0) == 0)
    return fs::path(L"\\\\?\\UNC\\" + w.substr(2));
  return fs::path(L"\\\\?\\" + w);
}

// Whether a component names a DOS device (CON, PRN, AUX, NUL, COM0-9, LPT0-9, COM or LPT and a
// superscript 1, 2 or 3, CONIN$, CONOUT$), with any extension and trailing spaces: opened as the
// program's relative text, "COM3" is the serial port, not a file under the folder, while the walk
// looks up a file.
bool dos_device(std::wstring_view name) {
  std::wstring stem(name.substr(0, name.find(L'.')));
  while (!stem.empty() && stem.back() == L' ')
    stem.pop_back();
  for (wchar_t &c : stem)
    if (c >= L'a' && c <= L'z')
      c = static_cast<wchar_t>(c - L'a' + L'A');
  if (stem == L"CON" || stem == L"PRN" || stem == L"AUX" || stem == L"NUL" || stem == L"CONIN$" ||
      stem == L"CONOUT$")
    return true;
  if (stem.size() != 4 || (stem.compare(0, 3, L"COM") != 0 && stem.compare(0, 3, L"LPT") != 0))
    return false;
  const wchar_t d = stem[3];
  return (d >= L'0' && d <= L'9') || d == L'\u00b9' || d == L'\u00b2' || d == L'\u00b3';
}
#else
const fs::path &long_form(const fs::path &p) { return p; }
#endif
} // namespace

std::string check_path_under(const fs::path &root, std::string_view rel) {
  const std::string quoted = "'" + std::string(rel) + "'";
  std::error_code ec;
  const fs::path base = fs::canonical(long_form(root), ec);
  if (ec)
    return path_utf8(root) + ": " + ec.message();
  // UTF-8 on every platform: POSIX would look other bytes up as a name as they are.
  for (std::size_t i = 0; i < rel.size();)
    if (decode_utf8(rel, i) < 0)
      return "a path that is not UTF-8";
  fs::path p;
  try {
    p = utf8_path(rel); // the argument is UTF-8, on Windows too
  } catch (const std::exception &) {
    return "a path that is not UTF-8";
  }
  if (p.is_absolute() || p.has_root_name() || p.has_root_directory())
    return quoted + " is not a relative path";
  // No '..': after a link the system climbs from where the link led, while Windows drops `x\..`
  // as text first; and past a component that is not there nothing is looked up.
  for (const fs::path &part : p) {
    if (part == "..")
      return quoted + " holds '..'";
#if defined(_WIN32)
    // ':' names a drive or a stream: "j::$INDEX_ALLOCATION" opens j itself (and so where a
    // junction j leads), while a join reads "j:" as a drive and the walk below would look on it.
    if (part.native().find(L':') != std::wstring::npos)
      return quoted + " holds ':' (a drive or a stream)";
    if (dos_device(part.native()))
      return quoted + " names a device ('" + path_utf8(part) + "')";
    for (const std::string &read : narrow_readings(path_utf8(part)))
      if (dos_device(utf8_path(read).native()))
        return quoted + " names a device as a program with a C main() reads it ('" + read + "')";
#endif
    if (part.has_root_name() || part.has_root_directory())
      return quoted + " is not a relative path";
#if defined(_WIN32)
    // Windows drops a trailing space from the last component only, and a trailing dot from every
    // one, so the program and a check of one component at a time would read different names.
    const std::wstring &w = part.native();
    if (w != L"." && !w.empty() && (w.back() == L' ' || w.back() == L'.'))
      return quoted + " has a name that ends in a space or a dot";
#endif
  }
  // One component at a time: one that is there is resolved (a link followed); one that is a link
  // to nothing is refused, since the program would create its target, wherever that is; past the
  // first that is not there, the rest names what is not there yet, under the last that is.
  fs::path at = base;
  bool there = true;
  for (const fs::path &part : p) {
    if (part.empty() || part == ".")
      continue;
    fs::path next = at / part;
    if (there) {
      const fs::file_status st = fs::symlink_status(long_form(next), ec); // not there: ec too
      if (st.type() == fs::file_type::not_found) {
        there = false;
      } else if (ec) {
        return quoted + ": " + ec.message();
      } else {
        next = fs::canonical(long_form(next), ec);
        bool link = fs::is_symlink(st);
#if defined(_MSC_VER)
        link = link || st.type() == fs::file_type::junction;
#endif
        if (ec)
          return ec == std::errc::no_such_file_or_directory && link
                     ? quoted + " holds a link to something not there: where it leads can't be "
                                "checked"
                     : quoted + ": " + ec.message();
        if (!is_under(next, base))
          return quoted + " leads out of the working folder";
      }
    }
    at = next;
  }
  return std::string();
}

} // namespace process
} // namespace cvc
