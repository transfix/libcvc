// The clew reader (docs/CLEW.md; the rules are "Clew" in docs/STATE_EXEC_GRAMMAR.md): classic data
// laid out in logical lines and indented blocks. It reads each item with the classic parser and
// adds only the lines and blocks around the items, so a parenthesized datum reads exactly as it
// does in classic text, and the classic path (parse() and parse_all() without the clew dialect)
// never runs any of this.

#include "infix.h"

#include <cvc/state/state_exec/parser.h>
#include <string>
#include <utility>

namespace cvc::state_exec {

namespace {

bool is_symbol(const value_t &v, std::string_view name) {
  const auto *s = std::get_if<symbol>(&v.v);
  return s && s->name == name;
}

std::uint32_t u32(std::size_t n) { return static_cast<std::uint32_t>(n); }

const std::vector<value_t> *list_of(const value_t &v) { return std::get<list_ptr>(v.v).get(); }

} // namespace

clew_reader::clew_reader(std::string_view input, const parse_options &opts)
    : _input(input), _opts(opts), _parser(input, opts) {
  _parser._clew_owned = true;
}

void clew_reader::error(const std::string &msg, std::size_t line_no, std::size_t column) const {
  throw parse_error(msg, line_no, column);
}

std::vector<list_span> clew_reader::take_spans() {
  std::vector<list_span> spans = _parser.take_spans();
  spans.insert(spans.end(), _spans.begin(), _spans.end());
  _spans.clear();
  return spans;
}

parser::read_status clew_reader::read(value_t &out, std::size_t &budget) {
  for (;;) {
    if (!_in_item) {
      _parser.skip_trivia();
      if (_opts.trivia)
        place_skipped_trivia();
      if (_parser._pos >= _input.size()) {
        if (_open.empty()) {
          for (std::size_t i : _before_next_line) // blank lines at the end: after the forms
            place(i, nullptr, _top_read, false);
          _before_next_line.clear();
          return parser::read_status::end;
        }
        // The end of the text closes every open line. Only the outermost is a top-level form.
        std::optional<value_t> form;
        while (!_open.empty())
          form = close_line();
        out = std::move(*form);
        ++_top_read;
        for (std::size_t i : _before_next_line)
          place(i, nullptr, _top_read, false);
        _before_next_line.clear();
        return parser::read_status::datum;
      }
      // Rule 1 keeps a `)` inside the parentheses it closes. Out here it closes nothing.
      if (_input[_parser._pos] == ')')
        error("unexpected ')' outside parentheses", _parser._line, _parser._col);
      _in_item = true;
      _item_line = u32(_parser._line);
      _item_column = u32(_parser._col);
      // Rule 2: an item that is the first on its physical line starts a logical line. One that
      // follows a datum ending on the same line, even one that began on an earlier line,
      // continues that datum's logical line.
      if (_last_end_line == 0 || _parser._line > _last_end_line)
        if (std::optional<value_t> form = start_line()) {
          out = std::move(*form);
          ++_top_read;
          return parser::read_status::datum;
        }
    }
    value_t item;
    switch (_parser.read(item, budget)) {
    case parser::read_status::datum: {
      _in_item = false;
      _last_end_line = _parser._line;
      line &l = _open.back();
      l.items.push_back(std::move(item));
      l.item_at.emplace_back(_item_line, _item_column);
      break;
    }
    case parser::read_status::more:
      return parser::read_status::more;
    case parser::read_status::end: // not reached: the item has a character to start it
      error("unexpected end of input", _parser._line, _parser._col);
    }
  }
}

// A logical line starts at the item about to be read. Rule 4: the lines it is at or left of are
// complete; it joins the block of the line it is right of, which must be at that block's column.
// Returns the top-level form that this completes, if it completes one.
std::optional<value_t> clew_reader::start_line() {
  // A tab in the indentation: the line's column would depend on the tab width. The parser counts
  // a column in bytes from the last newline, so the indentation is the column - 1 bytes before.
  const std::size_t line_start = _parser._pos - (_item_column - 1);
  for (std::size_t i = line_start; i < _parser._pos; ++i)
    if (_input[i] == '\t')
      error("tab in indentation", _item_line, i - line_start + 1);

  std::optional<value_t> form;
  while (!_open.empty() && _open.back().column >= _item_column)
    form = close_line(); // only the last line closed can be a top-level one
  if (!_open.empty()) {
    line &parent = _open.back();
    if (parent.block_column == 0)
      parent.block_column = _item_column;
    else if (parent.block_column != _item_column)
      error("dedent to column " + std::to_string(_item_column) + " matches no open block",
            _item_line, _item_column);
  }
  if (_open.size() >= _opts.max_depth)
    error("lines nested deeper than " + std::to_string(_opts.max_depth) +
              " levels (state_exec setting parser.max_depth)",
          _item_line, _item_column);
  // Blank lines before this line go before it, in the block it joins or among the forms.
  for (std::size_t i : _before_next_line)
    if (!_open.empty())
      _open.back().trivia.push_back({i, u32(_open.back().block.size()), true, false});
    else
      place(i, nullptr, _top_read + (form ? 1 : 0), false);
  _before_next_line.clear();
  line l;
  l.line_no = _item_line;
  l.column = _item_column;
  _open.push_back(std::move(l));
  return form;
}

// Close the innermost open line: its value joins its parent's block, or, for a top-level line,
// is returned.
std::optional<value_t> clew_reader::close_line() {
  line l = std::move(_open.back());
  _open.pop_back();
  infix_line(l);
  // Rule 3's line of one item and no block is that item, no list of its own: what the line holds
  // goes after it, in the block it joins or among the forms.
  // So does a comment after the last item of a line with no block: it follows the line's value.
  const bool lone = l.items.size() == 1 && l.block.empty() && !is_symbol(l.items[0], "\\");
  std::vector<line_trivia> after_value;
  for (std::size_t i = 0; i < l.trivia.size();) {
    const line_trivia &e = l.trivia[i];
    if (lone || (l.block.empty() && !e.block && e.pos == l.items.size())) {
      after_value.push_back(e);
      l.trivia.erase(l.trivia.begin() + static_cast<std::ptrdiff_t>(i));
    } else {
      ++i;
    }
  }
  value_t v = line_value(l);
  for (const line_trivia &e : after_value)
    if (!_open.empty())
      _open.back().trivia.push_back({e.index, u32(_open.back().block.size() + 1), true, !e.block});
    else
      place(e.index, nullptr, _top_read + 1, !e.block);
  if (_open.empty())
    return v;
  _open.back().block.push_back(std::move(v));
  return std::nullopt;
}

void clew_reader::place(std::size_t index, const std::vector<value_t> *container,
                        std::size_t before, bool trailing) {
  source_trivia &t = (*_opts.trivia)[index];
  t.container = container;
  t.before = u32(before);
  t.trailing = trailing;
}

// What the parser skipped between items is placed by the lines open around it. A blank line goes
// before the next line, wherever that starts, or before the next comment on a line of its own,
// wherever that goes. A comment after an item goes after the innermost
// line's last item. A comment on a line of its own goes in the block of the innermost line it is
// right of, after that block's lines so far (the one still open among them), or else among the
// forms. So a comment indented under a block's last line stays in that block, at its end.
void clew_reader::place_skipped_trivia() {
  std::vector<source_trivia> &all = *_opts.trivia;
  for (; _trivia_seen < all.size(); ++_trivia_seen) {
    const source_trivia &t = all[_trivia_seen];
    if (t.before != parser::kTriviaUnplaced)
      continue; // inside a parenthesized item: the parser placed it
    if (t.kind == source_trivia::blank) {
      _before_next_line.push_back(_trivia_seen);
      continue;
    }
    if (t.trailing && !_open.empty()) {
      line &l = _open.back();
      l.trivia.push_back({_trivia_seen, u32(l.items.size()), false, true});
      continue;
    }
    // The blank lines before it go where it goes, before it: at a block's end too.
    std::size_t d = _open.size();
    while (d > 0 && _open[d - 1].column >= t.column)
      --d;
    if (d > 0) {
      line &l = _open[d - 1];
      const std::uint32_t pos = u32(l.block.size() + (d < _open.size() ? 1 : 0));
      for (std::size_t i : _before_next_line)
        l.trivia.push_back({i, pos, true, false});
      l.trivia.push_back({_trivia_seen, pos, true, false});
    } else {
      const std::size_t before = _top_read + (_open.empty() ? 0 : 1);
      for (std::size_t i : _before_next_line)
        place(i, nullptr, before, false);
      place(_trivia_seen, nullptr, before, false);
    }
    _before_next_line.clear();
  }
}

// Rule 7 (STATE_EXEC_GRAMMAR.md, "Infix"): a binary operator right after the head makes the line,
// or a `<-` line's R, one infix expression; an operator further on makes the items after the head
// one, the head's only argument. The items are rewritten to what they read as, so the rules after
// this one see one item where the expression was, and a comment after it follows it.
void clew_reader::infix_line(line &l) {
  const std::size_t begin =
      l.items.size() >= 2 && (is_symbol(l.items[1], "<-") || is_symbol(l.items[1], "<<-")) ? 2 : 0;
  const std::size_t end = l.items.size();
  const auto fail = [&](const std::string &msg, std::size_t i) {
    error(msg, l.item_at[i].first, l.item_at[i].second);
  };
  const infix::shape shape = infix::shape_of(l.items, begin, end, fail);
  if (shape == infix::shape::none)
    return;
  if (shape == infix::shape::whole && !l.block.empty())
    error("a line that is an infix expression has no block: to write one over lines, put it in { }",
          l.item_at[begin].first, l.item_at[begin].second);
  const std::size_t from = shape == infix::shape::whole ? begin : begin + 1;
  value_t v = infix::read(
      l.items, from, end, _opts.max_depth,
      [&](const value_t &list, std::size_t first, std::size_t) {
        if (_opts.coverage) // a call made of items starts where its first item does
          _spans.push_back({list_of(list), l.item_at[first].first, l.item_at[first].second});
      },
      fail);
  l.items.erase(l.items.begin() + static_cast<std::ptrdiff_t>(from + 1), l.items.end());
  l.items[from] = std::move(v);
  l.item_at.erase(l.item_at.begin() + static_cast<std::ptrdiff_t>(from + 1), l.item_at.end());
  for (line_trivia &e : l.trivia)
    if (!e.block && e.pos > from + 1)
      e.pos = u32(from + 1);
}

value_t clew_reader::make_line_list(std::vector<value_t> elements, std::uint32_t line_no,
                                    std::uint32_t column) {
  value_t list = make_list(std::move(elements));
  if (_opts.coverage) // a list made from a line starts where its first item does
    _spans.push_back({std::get<list_ptr>(list.v).get(), line_no, column});
  return list;
}

// A complete line's value (rules 3, 5 and 6).
value_t clew_reader::line_value(line &l) {
  // Rule 6: a line holding only `\` is a list of its block's lines, with no head.
  for (std::size_t i = 0; i < l.items.size(); ++i)
    if (is_symbol(l.items[i], "\\")) {
      if (l.items.size() != 1)
        error("`\\` (a group) must be alone on its line", l.item_at[i].first, l.item_at[i].second);
      value_t group = make_line_list(std::move(l.block), l.line_no, l.column);
      for (const line_trivia &e : l.trivia) // after the `\`: before the group's first line
        place(e.index, list_of(group), e.block ? e.pos : 0, e.block && e.trailing);
      return group;
    }

  // Rule 5: `first <- REST` is (<- first R), R being the rest of the line and its block read as
  // a line of its own; `<<-` likewise.
  if (l.items.size() >= 2 && (is_symbol(l.items[1], "<-") || is_symbol(l.items[1], "<<-"))) {
    const std::size_t rest = l.items.size() - 2;
    value_t value;
    const std::vector<value_t> *r = nullptr; // R, when it is a list made here
    bool value_is_block = false;
    if (rest == 1 && l.block.empty()) {
      value = std::move(l.items[2]);
    } else if (rest == 0 && l.block.size() == 1) {
      value = std::move(l.block[0]);
      value_is_block = true;
    } else if (rest == 0 && l.block.empty()) {
      error(std::get<symbol>(l.items[1].v).name + " with no value", l.item_at[1].first,
            l.item_at[1].second);
    } else {
      std::vector<value_t> elements;
      elements.reserve(rest + l.block.size());
      for (std::size_t i = 2; i < l.items.size(); ++i)
        elements.push_back(std::move(l.items[i]));
      for (value_t &v : l.block)
        elements.push_back(std::move(v));
      // R starts at its first item; with none, at the line.
      const auto [at_line, at_column] =
          rest > 0 ? l.item_at[2] : std::pair<std::uint32_t, std::uint32_t>{l.line_no, l.column};
      value = make_line_list(std::move(elements), at_line, at_column);
      r = list_of(value);
    }
    value_t a = make_line_list({std::move(l.items[1]), std::move(l.items[0]), std::move(value)},
                               l.line_no, l.column);
    // (<- first value): item 0 is its element 1, item 1 (the arrow) its element 0, the rest R's.
    const std::vector<value_t> *al = list_of(a);
    for (const line_trivia &e : l.trivia) {
      if (!e.block) { // after item e.pos - 1
        const std::size_t k = e.pos - 1;
        if (k == 0)
          place(e.index, al, 2, true);
        else if (k == 1)
          place(e.index, al, 1, true);
        else if (r)
          place(e.index, r, k - 1, true);
        else
          place(e.index, al, 3, true);
      } else if (r) {
        place(e.index, r, rest + e.pos, e.trailing);
      } else {
        place(e.index, al, value_is_block ? 2 + e.pos : 3, e.trailing);
      }
    }
    return a;
  }

  // Rule 3: one item and no block is the item; anything else is a list of the items, then one
  // element per line of the block.
  if (l.items.size() == 1 && l.block.empty())
    return std::move(l.items[0]);
  const std::size_t items = l.items.size();
  std::vector<value_t> elements = std::move(l.items);
  elements.reserve(elements.size() + l.block.size());
  for (value_t &v : l.block)
    elements.push_back(std::move(v));
  value_t list = make_line_list(std::move(elements), l.line_no, l.column);
  for (const line_trivia &e : l.trivia)
    place(e.index, list_of(list), e.block ? items + e.pos : e.pos, e.trailing);
  return list;
}

} // namespace cvc::state_exec
