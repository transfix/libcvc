// The clew reader (docs/CLEW.md; the rules are "Clew" in docs/STATE_EXEC_GRAMMAR.md): classic data
// laid out in logical lines and indented blocks. It reads each item with the classic parser and
// adds only the lines and blocks around the items, so a parenthesized datum reads exactly as it
// does in classic text, and the classic path (parse() and parse_all() without the clew dialect)
// never runs any of this.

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

} // namespace

clew_reader::clew_reader(std::string_view input, const parse_options &opts)
    : _input(input), _opts(opts), _parser(input, opts) {}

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
      _parser.skip_whitespace_and_comments();
      if (_parser._pos >= _input.size()) {
        if (_open.empty())
          return parser::read_status::end;
        // The end of the text closes every open line. Only the outermost is a top-level form.
        std::optional<value_t> form;
        while (!_open.empty())
          form = close_line();
        out = std::move(*form);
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
  value_t v = line_value(l);
  if (_open.empty())
    return v;
  _open.back().block.push_back(std::move(v));
  return std::nullopt;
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
      return make_line_list(std::move(l.block), l.line_no, l.column);
    }

  // Rule 5: `first <- REST` is (<- first R), R being the rest of the line and its block read as
  // a line of its own; `<<-` likewise.
  if (l.items.size() >= 2 && (is_symbol(l.items[1], "<-") || is_symbol(l.items[1], "<<-"))) {
    const std::size_t rest = l.items.size() - 2;
    value_t value;
    if (rest == 1 && l.block.empty()) {
      value = std::move(l.items[2]);
    } else if (rest == 0 && l.block.size() == 1) {
      value = std::move(l.block[0]);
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
    }
    return make_line_list({std::move(l.items[1]), std::move(l.items[0]), std::move(value)},
                          l.line_no, l.column);
  }

  // Rule 3: one item and no block is the item; anything else is a list of the items, then one
  // element per line of the block.
  if (l.items.size() == 1 && l.block.empty())
    return std::move(l.items[0]);
  std::vector<value_t> elements = std::move(l.items);
  elements.reserve(elements.size() + l.block.size());
  for (value_t &v : l.block)
    elements.push_back(std::move(v));
  return make_line_list(std::move(elements), l.line_no, l.column);
}

} // namespace cvc::state_exec
