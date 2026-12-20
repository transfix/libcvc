#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstring>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/coverage.h> // parse_options::coverage
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/scheduler.h> // defaults_prefix / sched_prefix
#include <cvc/state/state_exec/utf8.h> // SE-2: \u/\x escapes -> UTF-8, and UTF-8 identifier bytes
#include <iterator>
#include <optional>
#include <sstream>

namespace cvc::state_exec {

// -- Free functions ----------------------------------------------------------

value_t parse(const std::string &input, const parse_options &opts) {
  if (opts.dialect == text_dialect::clew) { // the first top-level form, as for s-expressions
    clew_reader r(input, opts);
    std::size_t unlimited = static_cast<std::size_t>(-1);
    value_t result;
    if (r.read(result, unlimited) != parser::read_status::datum)
      result = nil_value();
    if (opts.coverage)
      opts.coverage->register_program({result}, input, r.take_spans(), opts.origin);
    return result;
  }
  parser p(input, opts);
  auto result = p.parse_expr();
  if (opts.coverage)
    opts.coverage->register_program({result}, input, p.take_spans(), opts.origin);
  return result;
}

std::vector<value_t> parse_all(const std::string &input, const parse_options &opts) {
  if (opts.dialect == text_dialect::clew) {
    clew_reader r(input, opts);
    std::vector<value_t> results;
    std::size_t unlimited = static_cast<std::size_t>(-1);
    for (value_t form; r.read(form, unlimited) == parser::read_status::datum;)
      results.push_back(std::move(form));
    if (opts.coverage)
      opts.coverage->register_program(results, input, r.take_spans(), opts.origin);
    return results;
  }
  parser p(input, opts);
  std::vector<value_t> results;
  if (opts.trivia) { // read() to the end, so it records the comments after the last form too
    std::size_t unlimited = static_cast<std::size_t>(-1);
    for (value_t form; p.read(form, unlimited) == parser::read_status::datum;)
      results.push_back(std::move(form));
  } else {
    while (!p.at_end()) {
      results.push_back(p.parse_expr());
    }
  }
  if (opts.coverage)
    opts.coverage->register_program(results, input, p.take_spans(), opts.origin);
  return results;
}

// A non-negative integer setting at `path` (positive unless `allow_zero`), or nullopt when it is
// missing, empty, malformed or out of range, so the caller falls through to the next place in
// the resolution order.
static std::optional<std::size_t> read_size_setting(cvc::state &root, const std::string &path,
                                                    bool allow_zero) {
  const std::optional<std::string> value = detail::setting_value(root, path); // held (R0-mid)
  if (!value)
    return std::nullopt;
  const std::string &v = *value;
  std::size_t n = 0;
  const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
  if (ec != std::errc{} || end != v.data() + v.size() || v.empty() || (n == 0 && !allow_zero))
    return std::nullopt;
  return n;
}

parse_options parse_options_from_state(cvc::state &root, const std::string &scheduler_id,
                                       const parse_options &base) {
  parse_options opts = base;
  const auto resolve = [&](const char *key, bool allow_zero, std::size_t &out) {
    const std::string suffix = std::string(".parser.") + key;
    if (auto v =
            read_size_setting(root, std::string(scheduler::defaults_prefix) + suffix, allow_zero))
      out = *v;
    if (!scheduler_id.empty())
      if (auto v = read_size_setting(
              root, std::string(scheduler::sched_prefix) + "." + scheduler_id + suffix, allow_zero))
        out = *v;
  };
  resolve("max_depth", /*allow_zero=*/false, opts.max_depth);
  resolve("step_tokens", /*allow_zero=*/true, opts.step_tokens); // 0 = parse at submit
  return opts;
}

// -- parser ------------------------------------------------------------------

parser::parser(std::string_view input, const parse_options &opts) : _input(input), _opts(opts) {
  _frames.reserve(32); // one allocation covers real scripts (the corpus nests at most 13 deep)
}

bool parser::at_end() const {
  // Skip whitespace conceptually
  auto pos = _pos;
  while (pos < _input.size()) {
    char c = _input[pos];
    if (c == ';') {
      while (pos < _input.size() && _input[pos] != '\n')
        ++pos;
    } else if (std::isspace(static_cast<unsigned char>(c))) {
      ++pos;
    } else {
      return false;
    }
  }
  return true;
}

char parser::peek() const {
  if (_pos >= _input.size())
    return '\0';
  return _input[_pos];
}

char parser::advance() {
  if (_pos >= _input.size())
    error("unexpected end of input");
  char c = _input[_pos++];
  if (c == '\n') {
    ++_line;
    _col = 1;
  } else {
    ++_col;
  }
  return c;
}

void parser::skip_whitespace_and_comments() {
  while (_pos < _input.size()) {
    char c = _input[_pos];
    if (c == ';') {
      // Line comment — skip to end of line
      while (_pos < _input.size() && _input[_pos] != '\n')
        advance();
    } else if (std::isspace(static_cast<unsigned char>(c))) {
      advance();
    } else {
      break;
    }
  }
}

// skip_whitespace_and_comments, recording what it skips for parse_options::trivia: each comment,
// and each run of blank lines once. Only the coverage loop (and a clew_reader) calls it, so a
// parse without coverage or trivia never runs it.
void parser::skip_trivia() {
  if (!_opts.trivia) {
    skip_whitespace_and_comments();
    return;
  }
  std::size_t newlines = 0; // since the last code or comment ended
  bool blank_noted = false;
  while (_pos < _input.size()) {
    const char c = _input[_pos];
    if (c == ';') {
      source_trivia t;
      t.line = static_cast<std::uint32_t>(_line);
      t.column = static_cast<std::uint32_t>(_col);
      std::size_t line_start = _pos;
      while (line_start > 0 && _input[line_start - 1] != '\n')
        --line_start;
      for (std::size_t i = line_start; i < _pos && !t.trailing; ++i)
        t.trailing = !std::isspace(static_cast<unsigned char>(_input[i]));
      const std::size_t start = _pos;
      while (_pos < _input.size() && _input[_pos] != '\n')
        advance();
      std::size_t end = _pos;
      while (end > start && std::isspace(static_cast<unsigned char>(_input[end - 1])))
        --end;
      t.text.assign(_input.substr(start, end - start));
      note_trivia(std::move(t));
      newlines = 0;
      blank_noted = false;
    } else if (c == '\n') {
      if (++newlines == 2 && !blank_noted) {
        source_trivia t;
        t.kind = source_trivia::blank;
        t.line = static_cast<std::uint32_t>(_line);
        t.column = 1;
        note_trivia(std::move(t));
        blank_noted = true;
      }
      advance();
    } else if (std::isspace(static_cast<unsigned char>(c))) {
      advance();
    } else {
      break;
    }
  }
}

// `t` comes before the element the innermost open list is about to collect (that list is placed
// when it closes), or before the next top-level datum. A clew_reader places what is skipped
// outside every list itself.
void parser::note_trivia(source_trivia t) {
  for (std::size_t d = _frames.size(); d-- > 0;)
    if (_frames[d].kind == frame::list) {
      t.before = static_cast<std::uint32_t>(_frames[d].elements.size());
      _pending_trivia.push_back({_opts.trivia->size(), d});
      _opts.trivia->push_back(std::move(t));
      return;
    }
  t.before = _clew_owned ? kTriviaUnplaced : _top_read;
  _opts.trivia->push_back(std::move(t));
}

void parser::place_trivia(const std::vector<value_t> *list) {
  const std::size_t depth = _frames.size() - 1;
  while (!_pending_trivia.empty() && _pending_trivia.back().depth == depth) {
    (*_opts.trivia)[_pending_trivia.back().index].container = list;
    _pending_trivia.pop_back();
  }
}

void parser::error(const std::string &msg) { throw parse_error(msg, _line, _col); }

value_t parser::parse_expr() {
  _frames.clear(); // a datum left half-read by an earlier parse_error is abandoned
  _open_at.clear();
  std::size_t unlimited = static_cast<std::size_t>(-1);
  value_t out;
  return read(out, unlimited) == read_status::datum ? out : nil_value();
}

// Push an open list, quote or state reference. The depth check comes first, so the error points
// at the `(`, `'` or `@` that would go one level too deep.
template <bool Coverage> void parser::open_frame(frame::kind_t kind) {
  if (_frames.size() >= _opts.max_depth)
    error("nesting deeper than " + std::to_string(_opts.max_depth) +
          " levels (state_exec setting parser.max_depth)");
  if constexpr (Coverage) // where the `(`, `'` or `@` (not yet read) is
    _open_at.push_back({nullptr, static_cast<std::uint32_t>(_line),
                        static_cast<std::uint32_t>(_col), static_cast<std::uint32_t>(_pos), 0});
  frame f{kind, {}};
  if (kind == frame::list) {
    // Collect the elements in a kept vector, or one with room for a typical form's, so that
    // collecting doesn't grow it an element at a time.
    if (!_spare_elements.empty()) {
      f.elements = std::move(_spare_elements.back());
      _spare_elements.pop_back();
    } else {
      f.elements.reserve(8);
    }
  }
  _frames.push_back(std::move(f));
}

// Coverage: `list`, just made from the innermost frame, which is about to close, starts where
// that frame opened and ends here.
void parser::record_span(const value_t &list) {
  list_span span = _open_at.back();
  _open_at.pop_back();
  span.list = std::get<list_ptr>(list.v).get();
  span.end = static_cast<std::uint32_t>(_pos);
  _spans.push_back(span);
}

static bool is_symbol_char(char c); // with the atoms, below

// `@` at a datum's start (STATE_EXEC_GRAMMAR.md, "State references"). Before a token it makes
// (ref "text") at once from the token's text, taken verbatim (`@42` is (ref "42")), and returns
// true with it in `datum`. Before `"`, `(`, `'` or another `@` it opens a prefix frame, which
// closes as (ref datum) the way a quote's closes, and returns false. Anything else after it
// (whitespace, a comment, a `)`, the end of the input) is an error at the `@`.
template <bool Coverage> bool parser::read_state_ref(value_t &datum) {
  const char next = _pos + 1 < _input.size() ? _input[_pos + 1] : '\0';
  if (next == '"' || next == '(' || next == '\'' || next == '@') {
    open_frame<Coverage>(frame::ref);
    advance();
    return false;
  }
  if (!is_symbol_char(next))
    error("@ needs a path after it: @name, @\"a path\" or @(expr)");
  if (_frames.size() >= _opts.max_depth) // (ref "text") is one level, as a quote is
    error("nesting deeper than " + std::to_string(_opts.max_depth) +
          " levels (state_exec setting parser.max_depth)");
  const auto line = static_cast<std::uint32_t>(_line);
  const auto column = static_cast<std::uint32_t>(_col);
  const auto offset = static_cast<std::uint32_t>(_pos);
  // The token after the `@`: symbol characters only, so no newline, and the column moves on by
  // the token's length. `@` inside it is a symbol character as anywhere in a token.
  const std::size_t start = _pos + 1;
  std::size_t end = start;
  while (end < _input.size() && is_symbol_char(_input[end]))
    ++end;
  _col += end - _pos;
  _pos = end;
  datum =
      make_list({value_t(symbol{"ref"}), value_t(std::string(_input.substr(start, end - start)))});
  if constexpr (Coverage)
    _spans.push_back({std::get<list_ptr>(datum.v).get(), line, column, offset,
                      static_cast<std::uint32_t>(_pos)});
  return true;
}

// Coverage is decided once a call, not at each list or quote, so a parse without it runs the loop
// the parser ran before coverage existed, with no coverage code in it.
parser::read_status parser::read(value_t &out, std::size_t &budget) {
  return _opts.coverage || _opts.trivia ? read_loop<true>(out, budget)
                                        : read_loop<false>(out, budget);
}

template <bool Coverage> parser::read_status parser::read_loop(value_t &out, std::size_t &budget) {
  while (budget > 0) {
    if constexpr (Coverage)
      skip_trivia();
    else
      skip_whitespace_and_comments();
    value_t datum;
    if (_pos >= _input.size()) {
      if (_frames.empty())
        return read_status::end;
      if (_frames.back().kind == frame::list)
        error("unclosed parenthesis");
      // A quote at end of input quotes nil (the pre-grammar behavior). A state reference's frame
      // is never innermost here: it opens only before a `"`, `(`, `'` or `@`.
      datum = nil_value();
    } else {
      --budget;
      const char c = peek();
      if (c == '(') {
        open_frame<Coverage>(frame::list);
        advance();
        continue;
      }
      if (c == '\'') { // 'expr -> (quote expr)
        open_frame<Coverage>(frame::quote);
        advance();
        continue;
      }
      if (c == '@') { // @path -> (ref "path"); @"p", @(e), @'x and @@p -> (ref datum)
        if (!read_state_ref<Coverage>(datum))
          continue;
      } else if (c == ')' && !_frames.empty() && _frames.back().kind == frame::list) {
        advance();
        // A short list gets a vector of its exact size, and the one it was collected in is kept
        // for the next list; a long one takes the vector it was collected in, as it always did,
        // so that the parser keeps no more than a few short vectors.
        std::vector<value_t> &elements = _frames.back().elements;
        if (elements.capacity() > kSpareElements) {
          datum = make_list(std::move(elements));
        } else {
          datum = make_list(std::vector<value_t>(std::make_move_iterator(elements.begin()),
                                                 std::make_move_iterator(elements.end())));
          elements.clear();
          if (_spare_elements.size() < _frames.capacity())
            _spare_elements.push_back(std::move(elements));
        }
        if constexpr (Coverage) {
          record_span(datum);
          if (_opts.trivia)
            place_trivia(std::get<list_ptr>(datum.v).get());
        }
        _frames.pop_back();
      } else if (c == '"') {
        datum = parse_string();
      } else if (c == 'b' && _pos + 1 < _input.size() && _input[_pos + 1] == '"') {
        // SE-3: a `b` immediately followed by `"` (no space) is a bytes literal b"...". A lone
        // `b`, or `b` followed by anything else, stays an ordinary symbol.
        advance(); // consume the 'b' prefix
        datum = parse_bytes_string();
      } else {
        // Everything else is an atom, including a `)` with no open list around it (it reads as
        // a symbol until the grammar's P2 makes it an error).
        datum = parse_atom();
      }
    }

    // A complete datum closes every quote and state reference waiting on it, then joins the
    // innermost open list, or is the result when nothing is open.
    while (!_frames.empty() && _frames.back().kind != frame::list) {
      const char *head = _frames.back().kind == frame::quote ? "quote" : "ref";
      _frames.pop_back();
      datum = make_list({value_t(symbol{head}), std::move(datum)});
      if constexpr (Coverage)
        record_span(datum);
    }
    if (_frames.empty()) {
      out = std::move(datum);
      if constexpr (Coverage)
        ++_top_read;
      return read_status::datum;
    }
    _frames.back().elements.push_back(std::move(datum));
  }
  return read_status::more;
}

// -- script_reader -------------------------------------------------------------

script_reader::script_reader(std::string source, const parse_options &opts)
    : _source(std::move(source)), _opts(opts), _parser(_source, opts) {
  if (opts.dialect == text_dialect::clew)
    _clew = std::make_unique<clew_reader>(_source, opts);
}

bool script_reader::step(std::size_t budget) {
  for (;;) {
    value_t form;
    switch (_clew ? _clew->read(form, budget) : _parser.read(form, budget)) {
    case parser::read_status::datum:
      _forms.push_back(std::move(form));
      break;
    case parser::read_status::end:
      if (_opts.coverage && !_registered) {
        _registered = true;
        _opts.coverage->register_program(
            _forms, _source, _clew ? _clew->take_spans() : _parser.take_spans(), _opts.origin);
      }
      return true;
    case parser::read_status::more:
      return false;
    }
  }
}

value_t parser::parse_string() {
  advance(); // consume opening '"'
  std::string result;

  while (_pos < _input.size()) {
    char c = _input[_pos];
    if (c == '"') {
      advance(); // consume closing '"'
      return value_t(std::move(result));
    }
    if (c == '\\') {
      advance(); // consume backslash
      if (_pos >= _input.size())
        error("unexpected end of input in string escape");
      char esc = advance();
      // SE-2 (A8): read one hex digit, or fail. `error()` is [[noreturn]].
      auto hex1 = [&]() -> unsigned {
        if (_pos >= _input.size())
          error("unexpected end of input in numeric string escape");
        const char h = advance();
        if (h >= '0' && h <= '9')
          return static_cast<unsigned>(h - '0');
        if (h >= 'a' && h <= 'f')
          return static_cast<unsigned>(h - 'a' + 10);
        if (h >= 'A' && h <= 'F')
          return static_cast<unsigned>(h - 'A' + 10);
        error("invalid hex digit in string escape");
      };
      switch (esc) {
      case 'n':
        result += '\n';
        break;
      case 't':
        result += '\t';
        break;
      case 'r':
        result += '\r';
        break;
      case '\\':
        result += '\\';
        break;
      case '"':
        result += '"';
        break;
      case '0': // NUL
        result += '\0';
        break;
      case 'x': { // \xNN -> codepoint U+00NN, encoded UTF-8 (text semantics, like Python 3 str)
        char32_t cp = static_cast<char32_t>((hex1() << 4) | hex1());
        utf8::encode(cp, result);
        break;
      }
      case 'u': { // \uXXXX (exactly 4 hex) or \u{H..H} (1-6 hex) -> codepoint, encoded UTF-8
        char32_t cp = 0;
        if (_pos < _input.size() && _input[_pos] == '{') {
          advance(); // consume '{'
          int ndig = 0;
          while (_pos < _input.size() && _input[_pos] != '}') {
            cp = (cp << 4) | hex1();
            if (++ndig > 6)
              error("\\u{...} has more than 6 hex digits");
          }
          if (_pos >= _input.size())
            error("unterminated \\u{...} escape");
          advance(); // consume '}'
          if (ndig == 0)
            error("empty \\u{} escape");
        } else {
          for (int i = 0; i < 4; ++i)
            cp = (cp << 4) | hex1();
        }
        utf8::encode(cp, result); // out-of-range / surrogate -> U+FFFD (see utf8::encode)
        break;
      }
      default:
        result += '\\';
        result += esc;
        break;
      }
    } else {
      // A run of plain characters up to the next quote or escape, added at once.
      std::size_t stop = _pos + 1;
      while (stop < _input.size() && _input[stop] != '"' && _input[stop] != '\\')
        ++stop;
      skip_run(stop, result);
    }
  }
  error("unterminated string literal");
}

void parser::skip_run(std::size_t stop, std::string &into) {
  const std::string_view run = _input.substr(_pos, stop - _pos);
  into.append(run);
  // The line and column advance() would have left.
  const std::size_t last_newline = run.rfind('\n');
  if (last_newline == std::string_view::npos) {
    _col += run.size();
  } else {
    _line += static_cast<std::size_t>(std::count(run.begin(), run.end(), '\n'));
    _col = 1 + (run.size() - last_newline - 1);
  }
  _pos = stop;
}

// SE-3: b"..." bytes literal. Unlike parse_string (text), escapes are BYTE-valued: \xNN is a raw
// byte (0-255), NOT a codepoint, and there is no \u (codepoints are meaningless for opaque octets).
// Raw source bytes (incl. >= 0x80) are taken verbatim.
value_t parser::parse_bytes_string() {
  advance(); // consume opening '"'
  std::string bytes;
  auto hex1 = [&]() -> unsigned {
    if (_pos >= _input.size())
      error("unexpected end of input in bytes escape");
    const char h = advance();
    if (h >= '0' && h <= '9')
      return static_cast<unsigned>(h - '0');
    if (h >= 'a' && h <= 'f')
      return static_cast<unsigned>(h - 'a' + 10);
    if (h >= 'A' && h <= 'F')
      return static_cast<unsigned>(h - 'A' + 10);
    error("invalid hex digit in bytes escape");
  };
  while (_pos < _input.size()) {
    char c = _input[_pos];
    if (c == '"') {
      advance(); // consume closing '"'
      return make_bytes(std::move(bytes));
    }
    if (c == '\\') {
      advance();
      if (_pos >= _input.size())
        error("unexpected end of input in bytes escape");
      char esc = advance();
      switch (esc) {
      case 'n':
        bytes += '\n';
        break;
      case 't':
        bytes += '\t';
        break;
      case 'r':
        bytes += '\r';
        break;
      case '\\':
        bytes += '\\';
        break;
      case '"':
        bytes += '"';
        break;
      case '0':
        bytes += '\0';
        break;
      case 'x':
        bytes += static_cast<char>((hex1() << 4) | hex1()); // a raw byte, not a codepoint
        break;
      default:
        bytes += '\\';
        bytes += esc;
        break;
      }
    } else {
      std::size_t stop = _pos + 1;
      while (stop < _input.size() && _input[stop] != '"' && _input[stop] != '\\')
        ++stop;
      skip_run(stop, bytes);
    }
  }
  error("unterminated bytes literal");
}

value_t parser::parse_atom() {
  char first = advance();
  return parse_number_or_symbol(first);
}

static bool is_symbol_char(char c) {
  const unsigned char uc = static_cast<unsigned char>(c);
  // SE-2 (A7): any byte >= 0x80 is a UTF-8 lead/continuation byte — accept it as an identifier
  // constituent so symbols/variable/function names may contain non-ASCII letters (e.g. `café`),
  // instead of being truncated at the first high byte.
  if (uc >= 0x80)
    return true;
  // SE-2 (A11): classify ASCII locale-INDEPENDENTLY (not std::isalnum, whose result for bytes
  // 0x80-0xFF is locale-dependent — moot now that >=0x80 is handled above, but this also pins the
  // ASCII set regardless of the process locale).
  if ((uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z') || (uc >= '0' && uc <= '9'))
    return true;
  switch (c) {
  case '_':
  case '-':
  case '+':
  case '*':
  case '/':
  case '%':
  case '<':
  case '>':
  case '=':
  case '!':
  case '?':
  case '.':
  case '&':
  case '@':
  case '#':
  case '$':
  case '^':
  case '~':
  case ':':
    return true;
  default:
    return false;
  }
}

// Whether strtod could read a number from the whole of `token` (symbol characters only): it
// reads an optional sign, then digits, a '.', "inf"/"infinity" or "nan" (any case), or a hex
// "0x" number, so a token starting otherwise is a symbol without asking it.
static bool may_be_float(std::string_view token) {
  std::size_t i = token[0] == '+' || token[0] == '-' ? 1 : 0;
  if (i >= token.size())
    return false;
  const char c = token[i];
  return (c >= '0' && c <= '9') || c == '.' || c == 'i' || c == 'I' || c == 'n' || c == 'N';
}

namespace detail {

bool token_char(char c) { return cvc::state_exec::is_symbol_char(c); }

std::optional<value_t> read_number_text(std::string_view token) {
  if (token.empty())
    return std::nullopt;
  // An integer: the whole token, in int64 range.
  {
    int64_t ival = 0;
    auto [ptr, ec] = std::from_chars(token.data(), token.data() + token.size(), ival);
    if (ec == std::errc{} && ptr == token.data() + token.size())
      return value_t(ival);
  }
  // A float: the whole token. std::from_chars for double may not be available everywhere; strtod
  // is.
  if (may_be_float(token)) {
    const std::string text(token);
    char *stop = nullptr;
    const double dval = std::strtod(text.c_str(), &stop);
    if (stop == text.c_str() + text.size() && stop != text.c_str())
      return value_t(dval);
  }
  return std::nullopt;
}

} // namespace detail

value_t parser::parse_number_or_symbol(char first) {
  // The token is `first` (just read) and the symbol characters after it, read in one go: none is
  // a newline, so the column moves on by the token's length.
  (void)first;
  const std::size_t start = _pos - 1;
  std::size_t end = _pos;
  while (end < _input.size() && is_symbol_char(_input[end]))
    ++end;
  _col += end - _pos;
  _pos = end;
  const std::string_view token = _input.substr(start, end - start);

  // Check for boolean literals
  if (token == "#t" || token == "true")
    return value_t(true);
  if (token == "#f" || token == "false" || token == "nil")
    return nil_value();

  // A number (an integer, else a float), or a symbol.
  if (auto number = detail::read_number_text(token))
    return std::move(*number);
  return value_t(symbol{std::string(token)});
}

} // namespace cvc::state_exec
