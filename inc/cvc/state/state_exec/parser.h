/**
 * @file parser.h
 * @brief S-expression parser for the state_exec DSL.
 *
 * Converts source text into a tree of value_t nodes. Supports atoms (integers, floats, strings,
 * byte strings, symbols), lists, quote ('x), state references (@path reads as (ref "path"),
 * @a.{i} as (ref "a" i)), indexing (x[i, j] reads as (at x i j)), groups ({f x} reads as (f x)),
 * ~x (reads as (~ x)) and line comments. Reports parse errors with line/column information. The
 * syntax is specified in docs/STATE_EXEC_GRAMMAR.md, which also lists where this parser still
 * differs from it.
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

/// A comment or a run of blank lines that a reader skipped, and where it sits among the data read
/// (parse_options::trivia). convert_source (printer.h) writes it back there, so a text converted
/// between s-expressions and clew keeps its comments.
struct source_trivia {
  enum kind_t : std::uint8_t {
    comment, ///< a `;` comment: `text` runs from the `;` to its line's end, end spaces dropped
    blank,   ///< one or more empty lines (nothing but spaces between two newlines)
  };
  kind_t kind = comment;
  std::string text;
  std::uint32_t line = 0; ///< where it starts (a blank: its first empty line)
  std::uint32_t column = 0;
  /// A comment that follows code on its line. It belongs after element `before - 1` of
  /// `container`, at the end of that element's last line, rather than on a line of its own
  /// before element `before`.
  bool trailing = false;
  /// The list it sits in, by its element vector's identity (as list_span keys it); null: the top
  /// level, among the forms of the text.
  const std::vector<value_t> *container = nullptr;
  /// The element of `container` it comes before (the form, at the top level). The list's size
  /// (the number of forms): after the last.
  std::uint32_t before = 0;
};

/// A literal the reader read (parse_options::literals): a number, string, byte string, `#t`,
/// `true`, `#f`, `false` or `nil`, with its text as written (`0xFF`, `1.50`, `"\x41"`). A path
/// segment that the reader makes from an `@` path's text (`@a.b` is (ref "a.b")) is recorded too,
/// with `made` set and no text, and so is the nil a quote at the end of the text quotes. The order
/// is the text's, which is also the order in which a walk of the forms read, each list's elements
/// in turn and depth first, meets every value that is neither a list nor a symbol: convert_source
/// and clew_to_sexp (printer.h) pair them up that way to write each literal back as it was written.
struct source_literal {
  std::string text; ///< as written; empty when `made`
  value_t value;    ///< what it reads as
  std::uint32_t line = 0;
  std::uint32_t column = 0;
  bool made = false; ///< made by the reader, not read from a token of its own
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

  /// When set, the reader appends each comment and each run of blank lines it skips, in the
  /// order of the text, with where it sits (source_trivia). The parse then takes the reader's
  /// coverage path, which records list spans as well; it registers nothing unless `coverage` is
  /// set too. The caller owns the vector. Null (the default) records nothing. Not a state-tree
  /// setting.
  std::vector<source_trivia> *trivia = nullptr;

  /// When set, the reader appends each literal it reads (source_literal), in the order of the
  /// text, and takes the coverage path as `trivia` does. The caller owns the vector. Null (the
  /// default) records nothing. Not a state-tree setting.
  std::vector<source_literal> *literals = nullptr;

  /// Read a `{name}` that stands alone (a letter or `_`, then letters, digits, `_`, `-` or `.`,
  /// and nothing a token goes on with after the `}`) as the symbol `{name}`, not as the group
  /// that reads as `name`. An `.ari` template's placeholder (`(shell-open {i})`) is filled in in
  /// the text before the text is read, so a converter (convert_source, clew_to_sexp) reads with
  /// this and writes the placeholder back as it was (print_options::placeholders). Not a
  /// state-tree setting.
  bool placeholders = false;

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
  /// An open list (`(` read, `)` not yet), or a prefix waiting for its datum: a quote (`'`), a
  /// state reference (`@` before a string, a list, a quote or another `@`), a `~`, or a ++ or --
  /// (incr, decr). Or an open `[` (index), `{` (brace) or @path whose `{` segment is being read
  /// (path).
  struct frame {
    enum kind_t : std::uint8_t { list, quote, ref, tilde, index, brace, path, incr, decr };
    kind_t kind = list;
    // A list's elements so far. An index: what it indexes and its parts read, then the items of
    // the part being read (from part_begin). A brace: its items. A path: its segments.
    std::vector<value_t> elements;
    std::uint32_t part_begin = 0;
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
  // Coverage only: where the datum read last starts (its `(`, prefix or first character), for
  // the (at ...) that a `[` after it makes and a part it starts.
  list_span _datum_at;
  // Coverage only: where each item of the parts being read starts and ends, innermost last, for
  // the calls a part's items make.
  std::vector<list_span> _part_at;
  // Trivia only (parse_options::trivia): what was skipped inside a list that is still open (its
  // index in the trivia and the depth of that list's frame), placed when the list closes; how
  // many top-level data read() has returned; and whether a clew_reader owns this parser, which
  // places what is skipped outside every list itself (the before it is given is kTriviaUnplaced).
  struct pending_trivia {
    std::size_t index;
    std::size_t depth;
  };
  std::vector<pending_trivia> _pending_trivia;
  std::uint32_t _top_read = 0;
  bool _clew_owned = false;
  static constexpr std::uint32_t kTriviaUnplaced = 0xffffffffu;

  char peek() const;
  char advance();
  void skip_whitespace_and_comments();
  // skip_whitespace_and_comments, recording each comment and run of blank lines when
  // parse_options::trivia is set. Only the coverage loop calls it.
  void skip_trivia();
  void note_trivia(source_trivia t);
  // A list is about to close: what was skipped in it belongs to it.
  void place_trivia(const std::vector<value_t> *list);
  // parse_options::literals: the datum just read, from `at` (_datum_at) to here, when it is
  // neither a list nor a symbol; and a value the reader made itself (source_literal::made).
  void note_literal(const list_span &at, const value_t &datum);
  void note_made(const value_t &v);
  [[noreturn]] void error(const std::string &msg);
  // read() picks one of two loops by parse_options::coverage (or ::trivia), once a call: without
  // them the loop has no coverage code in it at all, so a parse costs what it did before coverage
  // existed.
  template <bool Coverage> read_status read_loop(value_t &out, std::size_t &budget);
  template <bool Coverage> void open_frame(frame::kind_t kind);
  void record_span(const value_t &list);
  // `@` at a datum's start: a prefix frame before `"`, `(`, `'` or `@`; a path frame before a
  // `{` or a token that a `.{` ends; at once (ref "text") before any other token; an error before
  // anything else.
  template <bool Coverage> bool read_state_ref(value_t &datum);
  // Open a `{`, a segment of the path frame on top.
  template <bool Coverage> void open_segment();
  // The `}` of a path's segment closed: another segment after a `.` (false: its `{` opened), or
  // the path is (ref seg ...) in `datum` (true).
  template <bool Coverage> bool continue_path(value_t &datum);
  // End the part being read in the [ ] or { } on top: one item is that item; several are a call,
  // or, with operators among them, what they read as infix (rule 7).
  template <bool Coverage> void end_part(const char *what);
  // `[` right after `base`: open an index frame on it.
  template <bool Coverage> void open_index(value_t base);

  value_t parse_atom();
  // parse_options::placeholders: the length of the `{name}` at the reader's place, or 0.
  std::size_t placeholder_length() const;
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
  /// `<-` with no value, an infix expression that doesn't read (an operator with no value on a
  /// side, two values with none between, a chained comparison, `=` after a line's head, a block
  /// under a line that is one), and lines nested past parse_options::max_depth.
  parser::read_status read(value_t &out, std::size_t &budget);

  /// With parse_options::coverage set: where each list read so far starts, the parenthesized ones
  /// and the ones made from lines. Take them out (the reader's lists are left empty).
  std::vector<list_span> take_spans();

private:
  /// Trivia (parse_options::trivia) a line holds until its value is made: after its item `pos - 1`
  /// (`block` false: a comment that follows the line's last item), or before its block's line
  /// `pos` (`block` true; trailing: after the block's line `pos - 1`).
  struct line_trivia {
    std::size_t index; ///< in the trivia
    std::uint32_t pos;
    bool block;
    bool trailing; ///< after what precedes `pos`, on its last line
  };
  /// An open logical line: its items so far and the values of its block's lines.
  struct line {
    std::uint32_t line_no = 0; ///< where its first item starts
    std::uint32_t column = 0;
    std::uint32_t block_column = 0; ///< its block's column; 0 until its block has a line
    std::vector<value_t> items;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> item_at; ///< (line, column) per item
    std::vector<value_t> block;
    std::vector<line_trivia> trivia;
  };

  std::string_view _input;
  parse_options _opts;
  parser _parser;
  std::vector<line> _open; // innermost last; its size is how deep the lines nest
  bool _in_item = false;   // an item has started and the parser is reading it
  std::uint32_t _item_line = 0, _item_column = 0; // where that item starts
  std::size_t _last_end_line = 0; // the line the last item ended on; 0 before the first item
  std::vector<list_span> _spans;  // coverage only: the lists made from lines
  // Trivia only: how many top-level forms read() has returned, how much of the trivia is placed,
  // and the blank lines that go before the next line, wherever it starts.
  std::uint32_t _top_read = 0;
  std::size_t _trivia_seen = 0;
  std::vector<std::size_t> _before_next_line;

  std::optional<value_t> start_line();
  std::optional<value_t> close_line();
  // Rule 7: the line's operators read infix, its items (or a `<-` line's R) rewritten to the
  // calls they make.
  void infix_line(line &l);
  value_t line_value(line &l);
  // Place what the parser skipped between items: by the lines open around it.
  void place_skipped_trivia();
  // Set trivia `index`'s place: in `container` (null: the top level) before element `before`.
  void place(std::size_t index, const std::vector<value_t> *container, std::size_t before,
             bool trailing);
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
/// Decimal number text: the whole of `token` as an int64 (std::from_chars), else as a double
/// (strtod, for a token that may be one), else nothing. state-incr reads a node's text with it;
/// the parser reads number literals with read_token, which adds 0x, 0o and 0b integers to it.
std::optional<value_t> read_number_text(std::string_view token);
/// How the parser reads a token (symbol characters only, not a boolean or nil): as a number,
/// which it puts in `*number`; as a symbol; or not at all, a parse error whose message it puts in
/// `*why`. 0x, 0o and 0b integers are 64-bit patterns (0xFFFFFFFFFFFFFFFF is -1); a decimal
/// integer with a leading zero (017) is refused. Either pointer may be null.
enum class token_reading { symbol, number, refused };
token_reading read_token(std::string_view token, value_t *number, std::string *why);
/// ++x and x++ (docs/STATE_EXEC_GRAMMAR.md, "Increment and decrement"): whether `c`, right after a
/// ++ or -- at a datum's start, makes it a prefix on the datum that follows (++x is (++ x)): a
/// name's first character (a letter, `_`, `*` or a byte >= 0x80), `@` or `(`.
bool step_prefix_start(char c);
/// Whether `text`, a token or a path's text, ends in a ++ or -- that the reader reads as x++ after
/// what comes before it: something does, and it doesn't end in `+`, `-` or `.`.
bool step_suffix(std::string_view text);
/// Whether the token `token` is a name with ++ or -- joined after it, x++, read as (post++ x):
/// step_suffix, and the name starts as step_prefix_start says (not `@` or `(`) and reads as a
/// symbol other than post (post++ is the form's own name), nil or a boolean.
bool step_postfix_name(std::string_view token);
/// Whether the reader takes `c` as part of a token (a symbol or number) after its first character:
/// an ASCII letter or digit, one of `_-+*/%<>=!?.&|@#$^~:`, or any byte of 0x80 and up. The
/// printer (printer.h) asks it whether a symbol's name reads back as that symbol.
bool token_char(char c);
} // namespace detail

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_PARSER_H
