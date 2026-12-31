#include "infix.h"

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
  // Inside [ ] or { } (and an @path's segment), a blank line is dropped and a comment refused:
  // the printer writes them on one line, with nowhere to put it.
  for (const frame &f : _frames)
    if (f.kind == frame::index || f.kind == frame::brace || f.kind == frame::path) {
      if (t.kind == source_trivia::blank)
        return;
      throw parse_error("a comment inside [ ] or { } can't be kept when the text is rewritten; "
                        "move it out of the brackets",
                        t.line, t.column);
    }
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

void parser::note_literal(const list_span &at, const value_t &datum) {
  if (std::holds_alternative<list_ptr>(datum.v) || std::holds_alternative<symbol>(datum.v))
    return;
  source_literal lit;
  lit.text = std::string(_input.substr(at.offset, _pos - at.offset));
  lit.value = datum;
  lit.line = at.line;
  lit.column = at.column;
  _opts.literals->push_back(std::move(lit));
}

void parser::note_made(const value_t &v) {
  source_literal lit;
  lit.value = v;
  lit.line = static_cast<std::uint32_t>(_line);
  lit.column = static_cast<std::uint32_t>(_col);
  lit.made = true;
  _opts.literals->push_back(std::move(lit));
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
  _datum_at = span;
}

static bool is_symbol_char(char c); // with the atoms, below

// `@` at a datum's start (STATE_EXEC_GRAMMAR.md, "State references"). Before a token it makes
// (ref "text") at once from the token's text, taken verbatim (`@42` is (ref "42")), and returns
// true with it in `datum`. Before `"`, `(`, `'` or another `@` it opens a prefix frame, which
// closes as (ref datum) the way a quote's closes, and returns false. Before `{`, or a token that
// ends in `.` before a `{`, it opens a path frame and the segment's `{`, and returns false: the
// path closes as (ref seg ...) when its last segment does. Anything else after it (whitespace, a
// comment, a `)`, the end of the input) is an error at the `@`.
template <bool Coverage> bool parser::read_state_ref(value_t &datum) {
  const char next = _pos + 1 < _input.size() ? _input[_pos + 1] : '\0';
  if (next == '"' || next == '(' || next == '\'' || next == '@') {
    open_frame<Coverage>(frame::ref);
    advance();
    return false;
  }
  if (next == '{') { // @{e}: (ref e)
    open_frame<Coverage>(frame::path);
    advance();
    open_segment<Coverage>();
    return false;
  }
  if (!is_symbol_char(next))
    error("@ needs a path after it: @name, @a.{i}, @\"a path\" or @(expr)");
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
  if (end < _input.size() && _input[end] == '{') { // @a.b.{e}...: the text before `.{` is a segment
    if (_input[end - 1] != '.')
      throw parse_error("`{` in a path comes after a `.`: @a.{i}", _line, _col + (end - _pos));
    if (end - 1 == start || _input[end - 2] == '.') // @.{i} or @a..{i}: an empty segment
      throw parse_error("a path goes on after `.` with a name or a {", _line,
                        _col + (end - 1 - _pos));
    open_frame<Coverage>(frame::path); // at the `@`
    _frames.back().elements.push_back(value_t(std::string(_input.substr(start, end - 1 - start))));
    if constexpr (Coverage)
      if (_opts.literals)
        note_made(_frames.back().elements.back());
    _col += end - _pos;
    _pos = end;
    open_segment<Coverage>();
    return false;
  }
  if (detail::step_suffix(_input.substr(start, end - start)))
    end -= 2; // @a.b++: the path is a.b, and the ++ is read after it (x++)
  _col += end - _pos;
  _pos = end;
  datum =
      make_list({value_t(symbol{"ref"}), value_t(std::string(_input.substr(start, end - start)))});
  if constexpr (Coverage) {
    if (_opts.literals)
      note_made(std::get<list_ptr>(datum.v)->at(1));
    _spans.push_back({std::get<list_ptr>(datum.v).get(), line, column, offset,
                      static_cast<std::uint32_t>(_pos)});
    _datum_at = _spans.back();
  }
  return true;
}

template <bool Coverage> void parser::open_segment() {
  open_frame<Coverage>(frame::brace);
  advance(); // the `{`
}

// After a segment's `}`: `.{` opens the next segment, `.text` is a segment of its own (one string,
// its own dots kept) unless `.{` follows it; anything else ends the path.
template <bool Coverage> bool parser::continue_path(value_t &datum) {
  if (peek() == '.') {
    const char after = _pos + 1 < _input.size() ? _input[_pos + 1] : '\0';
    if (after == '{') {
      advance(); // the `.`
      open_segment<Coverage>();
      return false;
    }
    if (!is_symbol_char(after) || after == '.')
      error("a path goes on after `.` with a name or a {");
    advance(); // the `.`
    const std::size_t start = _pos;
    std::size_t end = start;
    while (end < _input.size() && is_symbol_char(_input[end]))
      ++end;
    const bool another = end < _input.size() && _input[end] == '{';
    if (another && _input[end - 1] != '.')
      throw parse_error("`{` in a path comes after a `.`: @a.{i}", _line, _col + (end - _pos));
    if (another && (end - 1 == start || _input[end - 2] == '.')) // .a..{i}: an empty segment
      throw parse_error("a path goes on after `.` with a name or a {", _line,
                        _col + (end - 1 - _pos));
    if (!another && detail::step_suffix(_input.substr(start, end - start)))
      end -= 2; // @t.{i}.n++: the path ends before the ++, which is read after it
    const std::size_t text_end = another ? end - 1 : end;
    _frames.back().elements.push_back(value_t(std::string(_input.substr(start, text_end - start))));
    if constexpr (Coverage)
      if (_opts.literals)
        note_made(_frames.back().elements.back());
    _col += end - _pos;
    _pos = end;
    if (another) {
      open_segment<Coverage>();
      return false;
    }
  } else if (_pos < _input.size() && is_symbol_char(peek())) {
    // @t.{i}++ (x++): the path ends, and the ++ or -- is read after it.
    const std::string_view rest = _input.substr(_pos);
    const bool step = (rest.starts_with("++") || rest.starts_with("--")) &&
                      (rest.size() == 2 || !is_symbol_char(rest[2]));
    if (!step)
      error("after a path's `}` comes a `.` and the next segment, or the path's end");
  }
  std::vector<value_t> elements;
  elements.reserve(_frames.back().elements.size() + 1);
  elements.push_back(value_t(symbol{"ref"}));
  for (value_t &v : _frames.back().elements)
    elements.push_back(std::move(v));
  _frames.pop_back();
  datum = make_list(std::move(elements));
  if constexpr (Coverage)
    record_span(datum);
  return true;
}

// The items of the part being read are one value, read as a clew line's are (docs/CLEW.md): one
// item is that item; several are a call, a list of them, unless operators stand among them (rule
// 7, infix.h); none is an error. An infix error is reported where the part ends.
template <bool Coverage> void parser::end_part(const char *what) {
  frame &f = _frames.back();
  const std::size_t begin = f.part_begin;
  const std::size_t n = f.elements.size() - begin;
  if (n == 0)
    error(std::string(what) + " needs a value here");
  if (n > 1) {
    const auto fail = [&](const std::string &msg, std::size_t) { error(msg); };
    // Coverage: a list made of items [first, last] spans from the first's start to the last's end.
    const auto spanned = [&](const value_t &list, std::size_t first, std::size_t last) {
      if constexpr (Coverage) {
        const std::size_t base = _part_at.size() - n; // the part's first item
        list_span s = _part_at[base + (first - begin)];
        s.list = std::get<list_ptr>(list.v).get();
        s.end = _part_at[base + (last - begin)].end;
        _spans.push_back(s);
      }
    };
    const std::size_t end = f.elements.size();
    const infix::shape shape = infix::shape_of(f.elements, begin, end, fail);
    if (shape != infix::shape::none) {
      const std::size_t from = shape == infix::shape::whole ? begin : begin + 1;
      value_t v = infix::read(f.elements, from, end, _opts.max_depth, spanned, fail);
      f.elements.resize(from);
      f.elements.push_back(std::move(v));
    }
    if (shape != infix::shape::whole) {
      std::vector<value_t> items(std::make_move_iterator(f.elements.begin() + begin),
                                 std::make_move_iterator(f.elements.end()));
      f.elements.resize(begin);
      value_t call = make_list(std::move(items));
      spanned(call, begin, end - 1);
      f.elements.push_back(std::move(call));
    }
  }
  if constexpr (Coverage)
    _part_at.resize(_part_at.size() - n);
  f.part_begin = static_cast<std::uint32_t>(f.elements.size());
}

template <bool Coverage> void parser::open_index(value_t base) {
  open_frame<Coverage>(frame::index);
  if constexpr (Coverage) // (at ...) starts where what it indexes does
    _open_at.back() = _datum_at;
  frame &f = _frames.back();
  f.elements.push_back(std::move(base));
  f.part_begin = 1;
  advance(); // the `[`
}

// Whether `c` can start a datum, so that a `~` before it is a prefix: not the end of the input, a
// space, a closing bracket, a `,` or a comment.
static bool starts_datum(char c) {
  return c != '\0' && !std::isspace(static_cast<unsigned char>(c)) && c != ')' && c != ']' &&
         c != '}' && c != ',' && c != ';';
}

// Coverage is decided once a call, not at each list or quote, so a parse without it runs the loop
// the parser ran before coverage existed, with no coverage code in it.
parser::read_status parser::read(value_t &out, std::size_t &budget) {
  return _opts.coverage || _opts.trivia || _opts.literals ? read_loop<true>(out, budget)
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
      switch (_frames.back().kind) {
      case frame::list:
        error("unclosed parenthesis");
      case frame::index:
        error("unclosed [");
      case frame::brace:
        error("unclosed {");
      default:
        break;
      }
      // A quote at end of input quotes nil (the pre-grammar behavior). A state reference's, a
      // `~`'s or a ++'s frame is never innermost here: each opens only before a datum's first
      // character.
      datum = nil_value();
      if constexpr (Coverage)
        if (_opts.literals)
          note_made(datum);
    } else {
      --budget;
      if constexpr (Coverage)
        _datum_at = {nullptr, static_cast<std::uint32_t>(_line), static_cast<std::uint32_t>(_col),
                     static_cast<std::uint32_t>(_pos), 0};
      const char c = peek();
      const frame::kind_t top = _frames.empty() ? frame::list : _frames.back().kind;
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
      if ((c == '+' || c == '-') && _pos + 2 < _input.size() && _input[_pos + 1] == c &&
          detail::step_prefix_start(_input[_pos + 2])) { // ++x -> (++ x), --x -> (-- x)
        open_frame<Coverage>(c == '+' ? frame::incr : frame::decr);
        advance();
        advance();
        continue;
      }
      if (c == '~' && starts_datum(_pos + 1 < _input.size() ? _input[_pos + 1] : '\0')) {
        open_frame<Coverage>(frame::tilde); // ~expr -> (~ expr); a lone ~ is a symbol
        advance();
        continue;
      }
      if (c == '{') { // {items}: one item, or a call
        if (_pos > 0 && _input[_pos - 1] == '.')
          error("`{` after `.` is a path's segment only in an @path: @a.{i}");
        if (placeholder_length() == 0) {
          open_frame<Coverage>(frame::brace);
          advance();
          continue;
        } // else a placeholder, read below as a token
      }
      if (c == '[')
        error("`[` indexes what is right before it, with no space between: row[0]");
      if (c == ',') {
        if (_frames.empty() || top != frame::index)
          error("`,` separates the indices in [ ]: raster[x, y]");
        end_part<Coverage>("an index in [ ]");
        advance();
        continue;
      }
      if (c == ']') {
        if (_frames.empty() || top != frame::index)
          error(_frames.empty() || top != frame::list
                    ? "`]` with no `[` open"
                    : "`]` inside parentheses: close the ( first");
        end_part<Coverage>("[ ]");
        advance();
        std::vector<value_t> &parts = _frames.back().elements;
        std::vector<value_t> elements;
        elements.reserve(parts.size() + 1);
        elements.push_back(value_t(symbol{"at"}));
        for (value_t &v : parts)
          elements.push_back(std::move(v));
        _frames.pop_back();
        datum = make_list(std::move(elements));
        if constexpr (Coverage)
          record_span(datum);
      } else if (c == '}') {
        if (_frames.empty() || top != frame::brace)
          error(_frames.empty() || top != frame::list
                    ? "`}` with no `{` open"
                    : "`}` inside parentheses: close the ( first");
        end_part<Coverage>("{ }");
        advance();
        value_t v = std::move(_frames.back().elements[0]);
        _frames.pop_back();
        if constexpr (Coverage) { // no list of its own: the value starts at the `{`
          _datum_at = _open_at.back();
          _open_at.pop_back();
        }
        if (!_frames.empty() && _frames.back().kind == frame::path) {
          _frames.back().elements.push_back(std::move(v));
          if (!continue_path<Coverage>(datum))
            continue;
        } else {
          datum = std::move(v);
        }
      } else if (c == '@') { // @path -> (ref "path"); @"p", @(e), @'x and @@p -> (ref datum)
        if (!read_state_ref<Coverage>(datum))
          continue;
      } else if (c == ')' && !_frames.empty() && top == frame::list) {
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
      } else if (c == ')' && (top == frame::index || top == frame::brace)) {
        error(top == frame::index ? "`)` inside [ ]: close the [ first"
                                  : "`)` inside { }: close the { first");
      } else {
        if (c == '"') {
          datum = parse_string();
        } else if (c == 'b' && _pos + 1 < _input.size() && _input[_pos + 1] == '"') {
          // SE-3: a `b` immediately followed by `"` (no space) is a bytes literal b"...". A lone
          // `b`, or `b` followed by anything else, stays an ordinary symbol.
          advance(); // consume the 'b' prefix
          datum = parse_bytes_string();
        } else if (c == '{') { // parse_options::placeholders: `{name}` is the symbol `{name}`
          const std::size_t n = placeholder_length();
          std::string name(_input.substr(_pos, n));
          for (std::size_t k = 0; k < n; ++k)
            advance();
          datum = value_t(symbol{std::move(name)});
        } else {
          // Everything else is an atom, including a `)` with no open list around it (it reads
          // as a symbol until the grammar's P2 makes it an error).
          datum = parse_atom();
        }
        if constexpr (Coverage) // a token: _datum_at is where it starts
          if (_opts.literals)
            note_literal(_datum_at, datum);
      }
    }

    // A complete datum closes every quote and state reference waiting on it. A ++ or -- right
    // after it, with no token character after that, makes it (post++ datum) or (post-- datum),
    // x++; a `[` right after it indexes it; else each `~`, ++ or -- waiting on it closes, and the
    // prefixes before that in turn. So 'x[0] is (at 'x 0), ~x[0] is (~ (at x 0)), and ++x[0] is
    // (++ (at x 0)) and -x++ (- (post++ x)), as in C.
    for (;;) {
      while (!_frames.empty() &&
             (_frames.back().kind == frame::quote || _frames.back().kind == frame::ref)) {
        const char *head = _frames.back().kind == frame::quote ? "quote" : "ref";
        _frames.pop_back();
        datum = make_list({value_t(symbol{head}), std::move(datum)});
        if constexpr (Coverage)
          record_span(datum);
      }
      if (_pos + 1 < _input.size() && (_input[_pos] == '+' || _input[_pos] == '-') &&
          _input[_pos + 1] == _input[_pos] &&
          (_pos + 2 >= _input.size() || !is_symbol_char(_input[_pos + 2]))) {
        if (_frames.size() >= _opts.max_depth) // (post++ x) is one level, as a quote is
          error("nesting deeper than " + std::to_string(_opts.max_depth) +
                " levels (state_exec setting parser.max_depth)");
        const char *head = _input[_pos] == '+' ? "post++" : "post--";
        advance();
        advance();
        datum = make_list({value_t(symbol{head}), std::move(datum)});
        if constexpr (Coverage) { // from where the datum starts to the end of the ++
          list_span span = _datum_at;
          span.list = std::get<list_ptr>(datum.v).get();
          span.end = static_cast<std::uint32_t>(_pos);
          _spans.push_back(span);
          _datum_at = span;
        }
        continue;
      }
      if (_pos < _input.size() && _input[_pos] == '[')
        break;
      if (_frames.empty())
        break;
      const frame::kind_t kind = _frames.back().kind;
      if (kind != frame::tilde && kind != frame::incr && kind != frame::decr)
        break;
      _frames.pop_back();
      datum = make_list({value_t(symbol{kind == frame::tilde  ? "~"
                                        : kind == frame::incr ? "++"
                                                              : "--"}),
                         std::move(datum)});
      if constexpr (Coverage)
        record_span(datum);
    }
    if (_pos < _input.size() && _input[_pos] == '[') {
      open_index<Coverage>(std::move(datum));
      continue;
    }
    if (_frames.empty()) {
      out = std::move(datum);
      if constexpr (Coverage)
        ++_top_read;
      return read_status::datum;
    }
    frame &f = _frames.back();
    if constexpr (Coverage)
      if (f.kind == frame::index || f.kind == frame::brace) {
        list_span item = _datum_at;
        item.end = static_cast<std::uint32_t>(_pos);
        _part_at.push_back(item);
      }
    f.elements.push_back(std::move(datum));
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

std::size_t parser::placeholder_length() const {
  if (!_opts.placeholders || _pos >= _input.size() || _input[_pos] != '{')
    return 0;
  const auto letter = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
  };
  std::size_t i = _pos + 1;
  if (i >= _input.size() || !letter(_input[i]))
    return 0;
  while (i < _input.size() && (letter(_input[i]) || (_input[i] >= '0' && _input[i] <= '9') ||
                               _input[i] == '-' || _input[i] == '.'))
    ++i;
  if (i >= _input.size() || _input[i] != '}')
    return 0;
  ++i;
  // Alone: what follows ends the token (a space, a bracket, `;`, `,`, the end), and isn't a quote.
  if (i < _input.size() && (detail::token_char(_input[i]) || _input[i] == '"' ||
                            _input[i] == '\'' || _input[i] == '{' || _input[i] == '('))
    return 0;
  return i - _pos;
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
  case '|':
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

bool step_prefix_start(char c) {
  const unsigned char uc = static_cast<unsigned char>(c);
  return (uc >= 'a' && uc <= 'z') || (uc >= 'A' && uc <= 'Z') || c == '_' || c == '*' ||
         uc >= 0x80 || c == '@' || c == '(';
}

bool step_suffix(std::string_view text) {
  if (text.size() < 3 || !(text.ends_with("++") || text.ends_with("--")))
    return false;
  const char before = text[text.size() - 3];
  return before != '+' && before != '-' && before != '.';
}

bool step_postfix_name(std::string_view token) {
  if (!step_suffix(token) || token[0] == '@' || token[0] == '(' || !step_prefix_start(token[0]))
    return false;
  const std::string_view name = token.substr(0, token.size() - 2);
  if (name == "post" || name == "nil" || name == "true" || name == "false")
    return false;
  return read_token(name, nullptr, nullptr) == token_reading::symbol;
}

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

token_reading read_token(std::string_view token, value_t *number, std::string *why) {
  const auto refuse = [&](std::string msg) {
    if (why)
      *why = std::move(msg);
    return token_reading::refused;
  };
  const std::size_t sign = !token.empty() && (token[0] == '+' || token[0] == '-') ? 1 : 0;
  const std::string_view body = token.substr(sign);
  // 0x, 0o and 0b: C's hex, and Python's octal and binary. The digits are a 64-bit pattern, so
  // 0xFFFFFFFFFFFFFFFF is -1; after a `-` they are at most 2^63, negated.
  if (body.size() >= 2 && body[0] == '0' && std::strchr("xXoObB", body[1])) {
    const int base = body[1] == 'x' || body[1] == 'X'   ? 16
                     : body[1] == 'o' || body[1] == 'O' ? 8
                                                        : 2;
    const char *kind = base == 16 ? "hex" : base == 8 ? "octal" : "binary";
    const char *a_kind = base == 8 ? "an octal" : base == 16 ? "a hex" : "a binary";
    const std::string_view digits = body.substr(2);
    if (digits.empty())
      return refuse(std::string(a_kind) + " number needs digits after " +
                    std::string(body.substr(0, 2)));
    std::uint64_t u = 0;
    const auto [ptr, ec] = std::from_chars(digits.data(), digits.data() + digits.size(), u, base);
    if (ec == std::errc::result_out_of_range)
      return refuse(std::string("the ") + kind + " number " + std::string(token) +
                    " doesn't fit in 64 bits");
    if (ec != std::errc{} || ptr != digits.data() + digits.size()) {
      if (base == 16) // a hex float, as strtod reads it: 0x1p-2
        if (auto f = read_number_text(token); f && std::holds_alternative<double>(f->v)) {
          if (number)
            *number = std::move(*f);
          return token_reading::number;
        }
      return refuse(std::string("`") + (ec == std::errc{} ? *ptr : digits[0]) + "` isn't " +
                    a_kind + " digit, in " + std::string(token));
    }
    constexpr std::uint64_t kMinMagnitude = std::uint64_t{1} << 63;
    if (token[0] == '-' && u > kMinMagnitude)
      return refuse(std::string(token) + " is below the smallest int, -2^63");
    if (number)
      *number = value_t(token[0] == '-' ? static_cast<int64_t>(~u + 1) : static_cast<int64_t>(u));
    return token_reading::number;
  }
  // 017: C reads octal, Python refuses. So does this, rather than read it as decimal 17.
  if (body.size() >= 2 && body[0] == '0' &&
      std::all_of(body.begin(), body.end(), [](char c) { return c >= '0' && c <= '9'; }))
    return refuse("an integer can't start with 0: write 0o" +
                  std::string(body.substr(body.find_first_not_of('0') == std::string_view::npos
                                              ? body.size() - 1
                                              : body.find_first_not_of('0'))) +
                  " for octal, or drop the zeros for decimal");
  if (auto n = read_number_text(token)) {
    if (number)
      *number = std::move(*n);
    return token_reading::number;
  }
  return token_reading::symbol;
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
  if (detail::step_postfix_name(_input.substr(start, end - start)))
    end -= 2; // x++: the token is x, and the ++ is read after it
  _col += end - _pos;
  _pos = end;
  const std::string_view token = _input.substr(start, end - start);

  // The booleans, and nil: neither `#f` nor `false` is nil.
  if (token == "#t" || token == "true")
    return value_t(true);
  if (token == "#f" || token == "false")
    return value_t(false);
  if (token == "nil")
    return nil_value();

  // A number (an integer, else a float), or a symbol.
  value_t number;
  std::string why;
  switch (detail::read_token(token, &number, &why)) {
  case detail::token_reading::number:
    return number;
  case detail::token_reading::refused:
    throw parse_error(why, _line, _col - token.size());
  case detail::token_reading::symbol:
    break;
  }
  return value_t(symbol{std::string(token)});
}

} // namespace cvc::state_exec
