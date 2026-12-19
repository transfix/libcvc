/**
 * @file parser.h
 * @brief S-expression parser for the state_exec DSL.
 *
 * Converts source text into a tree of value_t nodes. Supports atoms (integers, floats, strings,
 * byte strings, symbols), lists, quote ('x), state references (@path reads as (ref "path")) and
 * line comments. Reports parse errors with line/column information. The syntax is specified in
 * docs/STATE_EXEC_GRAMMAR.md, which also lists where this parser still differs from it.
 *
 * The same data can also be written as clew (docs/CLEW.md), with lines and
 * indentation in place of most parentheses; clew_reader reads it, and
 * parse_options::dialect selects it.
 */
#ifndef CVC_STATE_EXEC_PARSER_H
#define CVC_STATE_EXEC_PARSER_H

#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/types.h>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cvc {
class state;
}

namespace cvc::state_exec {

class coverage_registry; // coverage.h

/// Where a parsed list is in the text it was read from: the line and column (1-based, a column
/// counted in bytes) of its `(`, or of the `'` that made a (quote x) or the `@` that made a
/// (ref x), and the byte offsets of that character and of the one after the list's end. The parser
/// records these only for a parse with parse_options::coverage set.
struct list_span {
  const std::vector<value_t> *list = nullptr; ///< the list's element vector (its identity)
  std::uint32_t line = 0;
  std::uint32_t column = 0;
  std::uint32_t offset = 0; ///< where it starts in the text
  std::uint32_t end = 0;    ///< one past its last character
};

/// Parse error with location information.
class parse_error : public std::runtime_error {
public:
  parse_error(const std::string &msg, std::size_t line, std::size_t col)
      : std::runtime_error(msg), _line(line), _col(col) {}

  std::size_t line() const { return _line; }
  std::size_t col() const { return _col; }

private:
  std::size_t _line;
  std::size_t _col;
};

/// How a text is written: classic s-expressions, or clew (docs/CLEW.md), which reads into the same
/// forms.
enum class text_dialect {
  sexp, ///< s-expressions (docs/STATE_EXEC_GRAMMAR.md)
  clew, ///< lines and indented blocks around classic data (clew_reader)
};

/// Parser settings ("Parser settings" in docs/STATE_EXEC_GRAMMAR.md). Hosts keep them on the
/// state tree under `parser.*`; parse_options_from_state() reads them from there.
struct parse_options {
  /// How many lists, quotes and state references may nest (`'x` reads as `(quote x)` and `@x` as
  /// `(ref "x")`, one level each); deeper input is a parse_error. The parser is stackless, and so
  /// is what walks parsed data in libcvc (freeing, printing, comparing, copying, macro expansion,
  /// the snapshot codec, the Ariadne channel lint), each tested 100000 levels deep on a 64 KiB
  /// stack. So the default is that depth: a bound on runaway input, not a guard for the native
  /// stack. (Values crossing into Python go through pycvc's converter, which has its own depth
  /// limit.) State-tree key: `parser.max_depth`.
  std::size_t max_depth = 100000;

  /// How a scheduler parses a submitted script. 0 parses all of it when it is submitted, so
  /// execute() throws a parse_error. N > 0 parses it inside the new process, N tokens per
  /// scheduler step, before evaluation starts. Those steps count against the process's max_steps
  /// and max_time, and a syntax error then surfaces like a runtime error. State-tree key:
  /// `parser.step_tokens`.
  std::size_t step_tokens = 0;

  /// DSL coverage (coverage.h). When set, the parser records where each list starts and registers
  /// each program it reads with this registry: parse() and parse_all() when they return, a
  /// script_reader when it has read the whole script. The host owns the registry and keeps it alive
  /// while any parse that names it runs. Null (the default) records nothing: the parse and its
  /// allocations are what they were without coverage. Not a state-tree setting.
  coverage_registry *coverage = nullptr;

  /// Where the text comes from, for `coverage`: an id from coverage_registry::add_origin(). 0
  /// (none) lets the registry find the text's origins by the text itself
  /// (coverage_registry::add_text()).
  std::uint32_t origin = 0;

  /// How the text is written. text_dialect::clew reads it with clew_reader: parse(), parse_all()
  /// and script_reader alike. Clew is opt-in per text, so this is not a state-tree setting: a host
  /// sets it for a text it knows is clew (a `.clew` file, an `.ari` field marked for it).
  text_dialect dialect = text_dialect::sexp;
};

/// Resolve parser settings from a state tree, per key: `state_exec.schedulers.<scheduler_id>.
/// parser.<key>` (when scheduler_id is not empty), then `state_exec.defaults.parser.<key>`, then
/// `base` (a host's built-in defaults; parse_options{} unless it has its own). A value that is
/// missing, empty, malformed or out of range is skipped; max_depth must also be positive.
parse_options parse_options_from_state(cvc::state &root, const std::string &scheduler_id = {},
                                       const parse_options &base = {});

/// Parse a single S-expression from the input string.
/// Returns the parsed value_t.
/// @throws parse_error on syntax errors.
value_t parse(const std::string &input, const parse_options &opts = {});

/// Parse all S-expressions from the input string.
/// Returns a vector of parsed value_t values.
/// @throws parse_error on syntax errors.
std::vector<value_t> parse_all(const std::string &input, const parse_options &opts = {});

/// Internal tokenizer/parser — exposed for testing.
///
/// Stackless: lists and quotes are tracked on a heap stack of open frames, not by native
/// recursion, so the native stack depth is constant however deeply the input nests. Reading is
/// also resumable (read() with a token budget), which lets a scheduler parse a script a slice at
/// a time inside a process's steps.
class parser {
public:
  explicit parser(std::string_view input, const parse_options &opts = {});

  /// Parse one expression.  Returns nil if at end-of-input.
  value_t parse_expr();

  /// What read() stopped at.
  enum class read_status {
    datum, ///< a top-level datum is complete; it is in `out`
    end,   ///< only whitespace and comments remain; nothing is open
    more,  ///< the token budget ran out; call read() again to continue
  };

  /// Read until a top-level datum completes, the input ends, or `budget` tokens (parens, quotes,
  /// atoms, strings) have been read; `budget` is decremented by the tokens read. Open lists and
  /// quotes carry over between calls.
  /// @throws parse_error on syntax errors, including nesting past parse_options::max_depth.
  read_status read(value_t &out, std::size_t &budget);

  /// True if all input has been consumed.
  bool at_end() const;

  std::size_t line() const { return _line; }
  std::size_t col() const { return _col; }

  /// With parse_options::coverage set: where each list read so far starts, in the order the lists
  /// closed. Empty without coverage. A list of a datum a parse_error abandoned stays listed.
  const std::vector<list_span> &spans() const { return _spans; }
  /// Take the spans out (the parser's list is left empty).
  std::vector<list_span> take_spans() { return std::move(_spans); }

private:
  /// An open list (`(` read, `)` not yet), or a prefix waiting for its datum: a quote (`'`) or a
  /// state reference (`@` before a string, a list, a quote or another `@`).
  struct frame {
    enum kind_t : std::uint8_t { list, quote, ref };
    kind_t kind = list;
    std::vector<value_t> elements; // a list's elements so far
  };

  std::string_view _input;
  parse_options _opts;
  std::size_t _pos = 0;
  std::size_t _line = 1;
  std::size_t _col = 1;
  std::vector<frame> _frames; // innermost last; its size is the current nesting depth
  // Element vectors of closed lists, emptied, for the next lists to collect into: a list is
  // then made with one allocation of its exact size, not grown an element at a time. Only
  // vectors of up to kSpareElements values are kept (a longer list takes its own).
  static constexpr std::size_t kSpareElements = 64;
  std::vector<std::vector<value_t>> _spare_elements;
  // Coverage only (parse_options::coverage; untouched, so never allocated, without it): where
  // each open frame started, beside _frames, and the spans of the lists closed so far.
  std::vector<list_span> _open_at;
  std::vector<list_span> _spans;

  char peek() const;
  char advance();
  void skip_whitespace_and_comments();
  [[noreturn]] void error(const std::string &msg);
  // read() picks one of two loops by parse_options::coverage, once a call: without coverage the
  // loop has no coverage code in it at all, so a parse costs what it did before coverage existed.
  template <bool Coverage> read_status read_loop(value_t &out, std::size_t &budget);
  template <bool Coverage> void open_frame(frame::kind_t kind);
  void record_span(const value_t &list);
  // `@` at a datum's start: a prefix frame before `"`, `(`, `'` or `@`; at once (ref "text")
  // before a token; an error before anything else.
  template <bool Coverage> bool read_state_ref(value_t &datum);

  value_t parse_atom();
  value_t parse_string();
  value_t parse_bytes_string(); // SE-3: b"..." byte-string literal (\xNN = a raw byte, no \u)
  value_t parse_number_or_symbol(char first);
  // Append the input from here up to `stop` (no quote or escape in it) to `into`, moving past it.
  void skip_run(std::size_t stop, std::string &into);

  // The clew reader reads each item with a parser and needs where the next one starts: it skips
  // atmosphere and reads the position between items, never inside read().
  friend class clew_reader;
};

/// Reads clew (docs/CLEW.md; the rules are "Clew" in docs/STATE_EXEC_GRAMMAR.md): classic data,
/// laid out in logical lines and indented blocks. Each item is a classic datum, read by a
/// `parser` over the same text; the reader adds only the lines and blocks around them, so the
/// classic path is unchanged. Like the parser it is stackless (open lines are a heap stack) and
/// resumable: read() stops after `budget` tokens, and open lines carry over between calls. A
/// top-level form is complete when the next line at its column or to its left starts, or at the
/// end of the text.
class clew_reader {
public:
  explicit clew_reader(std::string_view input, const parse_options &opts = {});

  /// Read until a top-level form completes, the input ends, or `budget` tokens have been read, as
  /// parser::read() does.
  /// @throws parse_error on syntax errors: the classic ones, a tab in indentation, a dedent to a
  /// column that no open block uses, a `)` outside parentheses, `\` with other items on its line,
  /// `<-` with no value, and lines nested past parse_options::max_depth.
  parser::read_status read(value_t &out, std::size_t &budget);

  /// With parse_options::coverage set: where each list read so far starts, the parenthesized ones
  /// and the ones made from lines. Take them out (the reader's lists are left empty).
  std::vector<list_span> take_spans();

private:
  /// An open logical line: its items so far and the values of its block's lines.
  struct line {
    std::uint32_t line_no = 0; ///< where its first item starts
    std::uint32_t column = 0;
    std::uint32_t block_column = 0; ///< its block's column; 0 until its block has a line
    std::vector<value_t> items;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> item_at; ///< (line, column) per item
    std::vector<value_t> block;
  };

  std::string_view _input;
  parse_options _opts;
  parser _parser;
  std::vector<line> _open; // innermost last; its size is how deep the lines nest
  bool _in_item = false;   // an item has started and the parser is reading it
  std::uint32_t _item_line = 0, _item_column = 0; // where that item starts
  std::size_t _last_end_line = 0; // the line the last item ended on; 0 before the first item
  std::vector<list_span> _spans;  // coverage only: the lists made from lines

  std::optional<value_t> start_line();
  std::optional<value_t> close_line();
  value_t line_value(line &l);
  value_t make_line_list(std::vector<value_t> elements, std::uint32_t line_no,
                         std::uint32_t column);
  [[noreturn]] void error(const std::string &msg, std::size_t line_no, std::size_t column) const;
};

/// Reads a whole script a slice at a time. A scheduler drives it from a process's steps when
/// parse_options::step_tokens is set. It owns its copy of the source, which its parser views, so
/// it can be neither copied nor moved; hold it by pointer. A clew script (parse_options::dialect)
/// is read with a clew_reader.
class script_reader {
public:
  script_reader(std::string source, const parse_options &opts);
  script_reader(const script_reader &) = delete;
  script_reader &operator=(const script_reader &) = delete;

  /// Read up to `budget` more tokens. Returns true once the whole script has been read; forms()
  /// then holds every top-level datum, as parse_all() would return them.
  /// @throws parse_error on syntax errors.
  bool step(std::size_t budget);

  std::vector<value_t> &forms() { return _forms; }
  const std::string &source() const { return _source; }
  const parse_options &options() const { return _opts; }

private:
  std::string _source; // declared before _parser, which views it
  parse_options _opts;
  parser _parser;
  std::unique_ptr<clew_reader> _clew; // a clew script's reader (it views _source too); else null
  std::vector<value_t> _forms;
  bool _registered = false; // with coverage: the script went to the registry (once)
};

namespace detail {
/// The DSL's number tokens: the whole of `token` as an int64 (std::from_chars), else as a double
/// (strtod, for a token that may be one), else nothing. The parser reads number literals with it,
/// and state-incr reads a node's text with it, so both agree on what a number is.
std::optional<value_t> read_number_text(std::string_view token);
/// Whether the reader takes `c` as part of a token (a symbol or number) after its first character:
/// an ASCII letter or digit, one of `_-+*/%<>=!?.&@#$^~:`, or any byte of 0x80 and up. The printer
/// (printer.h) asks it whether a symbol's name reads back as that symbol.
bool token_char(char c);
} // namespace detail

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_PARSER_H
