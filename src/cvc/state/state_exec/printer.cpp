// The printer (printer.h): code written as DSL text that reads back as the same values, as
// s-expressions or as clew. Every list is laid out the same way in both spellings: on one line
// when it fits, else its head and header arguments on the line and the rest below. Clew drops the
// parentheses of a list written as a line (docs/CLEW.md's rules 2-5), writes `(<- t v)` infix,
// and writes a call of a binary operator on two values infix where rule 7 reads it back: a whole
// line, a `<-` value, a head's only argument, an index or a path's segment, and as `{a + b}` among
// several arguments. Inside parentheses every call stays prefix.
//
// An atom, and a list that must keep its parentheses, is written by flat_writer, which is
// iterative: depth alone can't overflow the stack. The layout recurses once per block level, up
// to kMaxBlockDepth, and writes anything deeper on one line.

#include "infix.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/coverage.h> // text_remap, coverage_registry
#include <cvc/state/state_exec/data_kind.h> // "a volume", "a mesh"
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/printer.h>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cvc::state_exec {

namespace {

constexpr std::size_t kNoLimit = std::numeric_limits<std::size_t>::max();
constexpr std::size_t kMaxBlockDepth = 64;        // deeper blocks are written one line each
constexpr std::size_t kUnparseMaxBytes = 1 << 20; // (unparse ...): 1 MiB of text
constexpr const char *kEllipsis = "\xE2\x80\xA6"; // U+2026, a cycle when not strict

using list_t = std::vector<value_t>;

const list_t *as_list(const value_t &v) {
  const auto *l = std::get_if<list_ptr>(&v.v);
  return l && *l ? l->get() : nullptr;
}

const std::string *symbol_name(const value_t &v) {
  const auto *s = std::get_if<symbol>(&v.v);
  return s ? &s->name : nullptr;
}

bool is_symbol(const value_t &v, std::string_view name) {
  const std::string *n = symbol_name(v);
  return n && *n == name;
}

bool is_assign_symbol(const value_t &v) { return is_symbol(v, "<-") || is_symbol(v, "<<-"); }

// Whether `name` read as a token is that symbol: not empty; a first character the reader starts
// a token with (not a space or control byte, a bracket, `'`, `"`, `;`, `,` or `@`, nor a `~`
// with more after it, which would be (~ rest)); every other character a token character; and
// not a word the reader reads as something else (nil, a boolean, a number) or refuses (017).
bool symbol_reads_back(std::string_view name) {
  if (name.empty())
    return false;
  const unsigned char first = static_cast<unsigned char>(name[0]);
  if (first <= ' ' || first == 0x7F || std::strchr("()[]{}'\";,@", first) ||
      (first == '~' && name.size() > 1))
    return false;
  for (std::size_t i = 1; i < name.size(); ++i)
    if (!detail::token_char(name[i]))
      return false;
  if (name == "nil" || name == "#t" || name == "#f" || name == "true" || name == "false")
    return false;
  // ++x and x++ read as steps (parser.h, step_prefix_start and step_postfix_name).
  if (name.size() > 2 && (name.starts_with("++") || name.starts_with("--")) &&
      detail::step_prefix_start(name[2]))
    return false;
  if (detail::step_postfix_name(name))
    return false;
  return detail::read_token(name, nullptr, nullptr) == detail::token_reading::symbol;
}

// Whether `name` is a placeholder the reader keeps (parse_options::placeholders): `{`, a letter or
// `_`, then letters, digits, `_`, `-` or `.`, and `}`.
bool placeholder_symbol(std::string_view name) {
  if (name.size() < 3 || name.front() != '{' || name.back() != '}')
    return false;
  const auto letter = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
  };
  if (!letter(name[1]))
    return false;
  for (std::size_t i = 2; i + 1 < name.size(); ++i)
    if (!letter(name[i]) && !(name[i] >= '0' && name[i] <= '9') && name[i] != '-' && name[i] != '.')
      return false;
  return true;
}

// Whether `@` and then `path` reads as (ref "path"): a token after the `@`, which doesn't start
// with another `@` (that would be @@).
bool path_token(std::string_view path) {
  if (path.empty() || path[0] == '@')
    return false;
  for (char c : path)
    if (!detail::token_char(c))
      return false;
  return !detail::step_suffix(path); // @a.b++ is (post++ @a.b)
}

// `(quote x)`, written 'x.
bool quote_sugar(const list_t &l) { return l.size() == 2 && is_symbol(l[0], "quote"); }

// `(ref x)`, written @x: when x is a string (@tok or @"..."), or a list that isn't empty (its text
// starts with `(`, `'` or `@`). `(ref name)` keeps its parentheses: @name would read the node
// called "name".
bool ref_sugar(const list_t &l) {
  if (l.size() != 2 || !is_symbol(l[0], "ref"))
    return false;
  if (std::holds_alternative<std::string>(l[1].v))
    return true;
  const list_t *inner = as_list(l[1]);
  return inner && !inner->empty();
}

// `(at x i ...)`, written x[i, ...].
bool index_sugar(const list_t &l) { return l.size() >= 3 && is_symbol(l[0], "at"); }

// `(~ x)`, written ~x.
bool tilde_sugar(const list_t &l) { return l.size() == 2 && is_symbol(l[0], "~"); }

// `(++ p)` and `(-- p)`, written ++p and --p when p allows (step_place).
bool prefix_step(const list_t &l) {
  return l.size() == 2 && (is_symbol(l[0], "++") || is_symbol(l[0], "--"));
}

// `(post++ p)` and `(post-- p)`, written p++ and p-- when p allows (step_place).
bool postfix_step(const list_t &l) {
  return l.size() == 2 && (is_symbol(l[0], "post++") || is_symbol(l[0], "post--"));
}

// Whether `c` starts a name that a ++ or -- before it joins (step_prefix_start, not `@` or `(`).
bool step_name_start(char c) { return c != '@' && c != '(' && detail::step_prefix_start(c); }

// Whether `v` is written starting with what a ++ or -- before it joins: a name, an @path, or a
// list in parentheses; an index by what it indexes. A quote, a ~ or a step: no.
bool starts_step_place(const value_t &v) {
  if (const std::string *name = symbol_name(v))
    return symbol_reads_back(*name) && step_name_start((*name)[0]);
  const list_t *l = as_list(v);
  if (!l || quote_sugar(*l) || tilde_sugar(*l) || prefix_step(*l) || postfix_step(*l))
    return false;
  return l->empty() || !index_sugar(*l) || starts_step_place((*l)[1]);
}

// Whether a ++ or -- joined before `p` (prefix) or after it reads back as a step on p: a name, an
// @path, x[i ...], (nth xs i) or (get-attr d k), the places plan_step takes, when the ++ joins it.
bool step_place(const value_t &p, bool prefix) {
  if (const std::string *name = symbol_name(p))
    return symbol_reads_back(*name) &&
           (prefix ? step_name_start((*name)[0]) : detail::step_postfix_name(*name + "++"));
  const list_t *l = as_list(p);
  if (!l || l->empty())
    return false;
  if (is_symbol((*l)[0], "ref")) {
    if (prefix)
      return true;
    // @a.b++: a path's last text gives up the ++ only when it doesn't end in `+`, `-` or `.`
    const auto *text = std::get_if<std::string>(&l->back().v);
    return !text || !path_token(*text) ||
           (text->back() != '+' && text->back() != '-' && text->back() != '.');
  }
  if (is_symbol((*l)[0], "at"))
    return !prefix || !index_sugar(*l) || starts_step_place((*l)[1]);
  return (is_symbol((*l)[0], "nth") || is_symbol((*l)[0], "get-attr")) && l->size() == 3;
}

// `(ref seg ...)` that ref_sugar doesn't write, written as an @path with `{}` segments:
// (ref "a" i) is @a.{i}, (ref i) is @{i}.
bool path_sugar(const list_t &l) {
  return l.size() >= 2 && is_symbol(l[0], "ref") && !ref_sugar(l);
}

// Whether segment `s` of a path is written as its text: a string that is a token, with no `.` at
// either end, after a segment written in braces (two texts in a row would read as one).
bool text_segment(const value_t &s, bool after_text) {
  const auto *text = std::get_if<std::string>(&s.v);
  return text && !after_text && path_token(*text) && text->front() != '.' && text->back() != '.';
}

// Whether 'x or @x can't be written with its prefix because x is written with sugar the prefix
// would split: 'x[0] reads as (at 'x 0), and @~x as the path "~x".
bool prefix_splits(const list_t &l) {
  const list_t *x = as_list(l[1]);
  const bool ref = is_symbol(l[0], "ref");
  return x &&
         (index_sugar(*x) || postfix_step(*x) || (ref && (tilde_sugar(*x) || prefix_step(*x))));
}

// Lists written with sugar that the reader rebuilds whole, so never as a clew line.
bool item_sugar(const list_t &l) {
  return quote_sugar(l) || ref_sugar(l) || index_sugar(l) || tilde_sugar(l) || path_sugar(l) ||
         prefix_step(l) || postfix_step(l);
}

// Whether a value, as an item of a clew line, would change how the line reads: an operator (rule
// 7), `=` (an error after a head) or `<-` and `<<-` (rule 5).
bool steers_a_line(const value_t &v) {
  return infix::is_operator(v) || is_symbol(v, "=") || is_assign_symbol(v);
}

// `(op a b)`, a binary operator's call on two values, which clew writes `a op b` (rule 7), and
// `(.. a b c ...)`, which it writes `a .. b .. c`, since the reader makes one call of a chain. An
// operand that would steer the line keeps the call prefix.
bool infix_call(const list_t &l) {
  const infix::level lvl = l.empty() ? infix::not_binary : infix::binary_level(l[0]);
  if (lvl == infix::not_binary || l.size() < 3 || (l.size() > 3 && lvl != infix::concat))
    return false;
  return std::none_of(l.begin() + 1, l.end(), steers_a_line);
}

void write_hex_byte(std::string &out, unsigned char b) {
  static const char kHex[] = "0123456789abcdef";
  out += "\\x";
  out += kHex[b >> 4];
  out += kHex[b & 0x0F];
}

void write_string(std::string &out, std::string_view s) {
  out += '"';
  for (const char ch : s) {
    const unsigned char c = static_cast<unsigned char>(ch);
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\t':
      out += "\\t";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\0':
      out += "\\0";
      break;
    default:
      if (c < 0x20 || c == 0x7F)
        write_hex_byte(out, c); // \xNN is U+00NN, the same one byte below 0x80
      else
        out += ch; // UTF-8 (and any other byte at 0x80 and up) as it is
    }
  }
  out += '"';
}

void write_bytes(std::string &out, std::string_view data) {
  out += "b\"";
  for (const char ch : data) {
    const unsigned char b = static_cast<unsigned char>(ch);
    if (b == '"' || b == '\\') {
      out += '\\';
      out += ch;
    } else if (b >= 0x20 && b < 0x7F) {
      out += ch;
    } else {
      write_hex_byte(out, b); // in bytes, \xNN is the raw byte
    }
  }
  out += '"';
}

// A float's text, so that it reads back as a float: 2.0 is "2.0", not the integer 2.
std::string float_text(double d) {
  std::string t = format_number_shortest(d);
  if (t.find_first_not_of("+-0123456789") == std::string::npos)
    t += ".0";
  return t;
}

const char *no_text_kind(const value_t &v) {
  if (std::holds_alternative<closure_ptr>(v.v))
    return "a closure";
  if (std::holds_alternative<dict_ptr>(v.v))
    return "a dict";
  if (std::holds_alternative<native_fn>(v.v))
    return "a native function";
  if (const auto *d = std::get_if<data_object_ptr>(&v.v)) {
    switch (*d ? kind_of(**d) : data_kind::other) {
    case data_kind::volume:
      return "a volume";
    case data_kind::mesh:
      return "a mesh";
    case data_kind::mesh_view:
      return "a view of a mesh";
    case data_kind::other:
      break;
    }
    return "a data object";
  }
  if (std::holds_alternative<generator_ptr>(v.v))
    return "a generator";
  return nullptr;
}

// What a datum may not be written with where it stands: x[...] where a prefix before it would
// take x alone ('x[0] is (at 'x 0)), ~x where it is indexed or after an @ (~x[0] is (~ (at x 0));
// @~x is the path "~x"), ++x the same (pre: ++x[0] is (++ (at x 0)), @++x a path), and x++ after
// a ' or @ (post: 'x++ is (post++ 'x)). At namespace scope, not in flat_writer: GCC and Clang
// can't use a nested class's member initializers in a default argument of the class that
// encloses it.
struct no_sugar {
  bool index = false;
  bool tilde = false;
  bool pre = false;
  bool post = false;
};

// Writes a value on one line, iteratively.
// A literal's text as it was written (source_literal), by the element of the forms it was read
// into: convert_source and clew_to_sexp write each one back so.
using spelling_index = std::unordered_map<const value_t *, std::string_view>;

// The values of `forms` that are neither lists nor symbols, in the order the reader records its
// literals (source_literal): depth first, each list's elements in turn.
std::vector<const value_t *> literal_atoms(const std::vector<value_t> &forms) {
  std::vector<const value_t *> atoms;
  std::vector<std::pair<const list_t *, std::size_t>> stack;
  const auto take = [&](const value_t &v) -> const list_t * {
    if (const list_t *l = as_list(v))
      return l;
    if (!std::holds_alternative<list_ptr>(v.v) && !std::holds_alternative<symbol>(v.v))
      atoms.push_back(&v);
    return nullptr;
  };
  for (const value_t &f : forms) {
    if (const list_t *l = take(f))
      stack.push_back({l, 0});
    while (!stack.empty()) {
      const list_t *l = stack.back().first;
      const std::size_t k = stack.back().second++;
      if (k == l->size()) {
        stack.pop_back();
        continue;
      }
      if (const list_t *c = take((*l)[k]))
        stack.push_back({c, 0});
    }
  }
  return atoms;
}

bool same_literal(const value_t &a, const value_t &b) {
  if (a.v.index() != b.v.index())
    return false;
  if (const auto *x = std::get_if<bool>(&a.v))
    return *x == std::get<bool>(b.v);
  if (const auto *x = std::get_if<int64_t>(&a.v))
    return *x == std::get<int64_t>(b.v);
  if (const auto *x = std::get_if<double>(&a.v)) // bit for bit: -0.0 is not 0.0
    return std::memcmp(x, &std::get<double>(b.v), sizeof(double)) == 0;
  if (const auto *x = std::get_if<std::string>(&a.v))
    return *x == std::get<std::string>(b.v);
  if (const auto *x = std::get_if<bytes_value>(&a.v))
    return x->data == std::get<bytes_value>(b.v).data;
  return std::holds_alternative<std::monostate>(a.v);
}

// Whether the literals `lits` that the reader recorded pair up, one for one and in order, with
// `atoms`, the forms' literal_atoms.
bool literals_pair_up(const std::vector<const value_t *> &atoms,
                      const std::vector<source_literal> &lits) {
  if (atoms.size() != lits.size())
    return false;
  for (std::size_t k = 0; k < atoms.size(); ++k)
    if (!same_literal(*atoms[k], lits[k].value))
      return false;
  return true;
}

// The spellings to write `forms` with, which a text recorded as `lits` read as; none when they
// don't pair up.
spelling_index spellings_of(const std::vector<value_t> &forms,
                            const std::vector<source_literal> &lits, bool *paired = nullptr) {
  spelling_index spell;
  const std::vector<const value_t *> atoms = literal_atoms(forms);
  const bool ok = literals_pair_up(atoms, lits);
  if (paired)
    *paired = ok;
  if (ok)
    for (std::size_t k = 0; k < atoms.size(); ++k)
      if (!lits[k].made)
        spell.emplace(atoms[k], lits[k].text);
  return spell;
}

class flat_writer {
public:
  explicit flat_writer(const print_options &opts) : _opts(opts) {}

  // Write each literal that `spell` has as it was written in the text it was read from.
  void spell_with(const spelling_index *spell) { _spell = spell; }

  // Append `v` to `out`. Returns false, having stopped, once `out` passes `limit` bytes.
  bool write(std::string &out, const value_t &v, std::size_t limit) {
    _stack.clear();
    _open.clear();
    visit(out, v);
    return run(out, limit);
  }

  // Append the items of `l`, a list that isn't empty, with a space between them and no
  // parentheses: a clew line. In clew, a binary operator's call is written infix instead (rule
  // 7). Returns false as write() does.
  bool write_items(std::string &out, const list_t &l, std::size_t limit) {
    _stack.clear();
    _open.clear();
    if (clew() && infix_call(l))
      infix(out, &l, false);
    else
      open(&l, 0, mode::bare);
    return run(out, limit);
  }

  // Append `v`, an argument of a clew line whose head and other inline arguments are written
  // apart: a binary operator's call infix, bare when it is the head's only argument on the line
  // (`alone`), else in { }. Returns false as write() does.
  bool write_arg(std::string &out, const value_t &v, bool alone, std::size_t limit) {
    _stack.clear();
    _open.clear();
    argument(out, v, alone);
    return run(out, limit);
  }

private:
  enum class mode : std::uint8_t {
    paren,   // (a b c)
    bare,    // a line's items: no ")" after them
    prefix,  // 'x, @x or ~x: one datum after the prefix
    index,   // x[i, j]
    path,    // @a.{i}.b
    infix,   // a op b (clew), in { } when grouped
    postfix, // p++ or p--: the place, then the ++ or --
  };
  struct frame {
    const list_t *list;
    std::size_t next;
    mode kind;
    bool after_text = false; // a path: the last segment was written as text
    bool brace_open = false; // a path: a segment's `{` is written, its `}` not yet
    bool grouped = false;    // infix: written in { }
  };

  bool clew() const { return _opts.dialect == text_dialect::clew; }

  bool run(std::string &out, std::size_t limit) {
    const std::size_t cap =
        _opts.max_bytes != 0 && _opts.max_bytes < limit ? _opts.max_bytes : limit;
    while (!_stack.empty()) {
      if (out.size() > cap)
        break;
      frame &f = _stack.back();
      if (f.kind == mode::postfix) { // p++: the place, then the ++ or -- joined to it
        if (f.next == 1) {
          f.next = 2;
          visit(out, (*f.list)[1]); // may push, invalidating f
        } else {
          out += symbol_name((*f.list)[0])->substr(4); // post++ -> ++
          close();
        }
        continue;
      }
      if (f.kind == mode::prefix) { // 'x, @x, ~x or ++x: the one datum after the prefix, then done
        if (f.next == 1) {
          f.next = 2;
          const bool at = is_symbol((*f.list)[0], "ref");
          const bool quote = is_symbol((*f.list)[0], "quote");
          const no_sugar ns{quote || at, at, at, quote || at};
          visit(out, (*f.list)[1], ns); // may push, invalidating f
        } else {
          close();
        }
        continue;
      }
      if (f.kind == mode::index) { // x[i, j]
        if (f.next >= f.list->size()) {
          out += ']';
          close();
          continue;
        }
        const std::size_t i = f.next++;
        if (i == 2)
          out += '[';
        else if (i > 2)
          out += ", ";
        if (i == 1)
          visit(out, (*f.list)[i], no_sugar{false, true, true}); // may push
        else
          part(out, (*f.list)[i]); // may push
        continue;
      }
      if (f.kind == mode::infix) { // a op b, or a .. b .. c
        const list_t *l = f.list;
        const auto lvl = infix::binary_level((*l)[0]);
        if (f.next < l->size()) {
          const std::size_t i = f.next++;
          if (i > 1) {
            out += ' ';
            out += *symbol_name((*l)[0]);
            out += ' ';
          }
          operand(out, (*l)[i], lvl, i == 1); // may push, invalidating f
        } else {
          const bool grouped = f.grouped;
          close();
          if (grouped)
            out += '}';
        }
        continue;
      }
      if (f.kind == mode::path) { // @a.{i}.b
        if (f.brace_open) {       // the segment's value is written
          out += '}';
          f.brace_open = false;
          continue;
        }
        if (f.next >= f.list->size()) {
          close();
          continue;
        }
        const std::size_t i = f.next++;
        if (i > 1)
          out += '.';
        const value_t &seg = (*f.list)[i];
        if (text_segment(seg, f.after_text)) {
          out += std::get<std::string>(seg.v);
          f.after_text = true;
        } else {
          f.after_text = false;
          f.brace_open = true;
          out += '{';
          part(out, seg); // may push, invalidating f
        }
        continue;
      }
      if (f.next >= f.list->size()) {
        if (f.kind == mode::paren)
          out += ')';
        close();
        continue;
      }
      if (f.next > 0)
        out += ' ';
      const std::size_t k = f.next++;
      if (f.kind == mode::bare && k >= 1)
        argument(out, (*f.list)[k], f.list->size() == 2); // may push, invalidating f
      else
        visit(out, (*f.list)[k]); // may push, invalidating f
    }
    if (out.size() <= cap && _stack.empty())
      return true;
    if (cap < limit) // the text passed max_bytes, not just the room asked for
      throw std::length_error("the text is longer than " + std::to_string(_opts.max_bytes) +
                              " bytes");
    return false;
  }

  void open(const list_t *l, std::size_t next, mode kind) {
    _stack.push_back({l, next, kind});
    _open.insert(l);
  }

  void close() {
    _open.erase(_stack.back().list);
    _stack.pop_back();
  }

  // Whether `v` is a list that clew writes infix where it stands: a binary operator's call, not
  // one already being written (that one is written as the ellipsis).
  const list_t *infix_list(const value_t &v) const {
    const list_t *l = as_list(v);
    return clew() && l && !_open.count(l) && infix_call(*l) ? l : nullptr;
  }

  // `(op a b)` as `a op b`, in { } when `grouped`.
  void infix(std::string &out, const list_t *l, bool grouped) {
    if (grouped)
      out += '{';
    open(l, 1, mode::infix);
    _stack.back().grouped = grouped;
  }

  // An argument of a clew line: infix, bare when it is the head's only argument, else in { }.
  void argument(std::string &out, const value_t &v, bool alone) {
    if (const list_t *l = infix_list(v))
      infix(out, l, !alone);
    else
      visit(out, v);
  }

  // An index's part or a path's segment: read as a clew line is, so an infix call is bare there.
  void part(std::string &out, const value_t &v) {
    if (const list_t *l = infix_list(v))
      infix(out, l, false);
    else
      visit(out, v);
  }

  // An operand of an infix call at level `parent`: an infix call itself, in { } when it binds
  // looser than `parent` (on the right, no tighter, since every operator is left-associative; a
  // comparison in a comparison either way, since they don't chain; a `..` in a `..` either way,
  // since the reader makes one call of a chain), else as an item.
  void operand(std::string &out, const value_t &v, infix::level parent, bool left) {
    if (const list_t *l = infix_list(v)) {
      const infix::level lvl = infix::binary_level((*l)[0]);
      const bool same_kept_apart = lvl == parent && (lvl == infix::compare || lvl == infix::concat);
      const bool group = (left ? lvl < parent : lvl <= parent) || same_kept_apart;
      infix(out, l, group);
      return;
    }
    visit(out, v);
  }

  void visit(std::string &out, const value_t &v, no_sugar ns = {}) {
    if (const list_t *l = as_list(v)) {
      if (_open.count(l)) {
        if (_opts.strict)
          throw std::invalid_argument("a list that contains itself can't be written as text");
        out += kEllipsis;
        return;
      }
      if (l->empty()) {
        out += "()";
      } else if (quote_sugar(*l)) {
        out += '\'';
        open(l, 1, mode::prefix);
      } else if (index_sugar(*l) && !ns.index) {
        open(l, 1, mode::index);
      } else if (prefix_step(*l) && !ns.pre && step_place((*l)[1], true)) {
        out += *symbol_name((*l)[0]);
        open(l, 1, mode::prefix);
      } else if (postfix_step(*l) && !ns.post && step_place((*l)[1], false)) {
        open(l, 1, mode::postfix);
      } else if (tilde_sugar(*l) && !ns.tilde) {
        out += '~';
        open(l, 1, mode::prefix);
      } else if (path_sugar(*l)) {
        out += '@';
        open(l, 1, mode::path);
      } else if (ref_sugar(*l)) {
        out += '@';
        if (const auto *path = std::get_if<std::string>(&(*l)[1].v)) {
          if (path_token(*path))
            out += *path;
          else if (!spelled(out, (*l)[1]))
            write_string(out, *path);
        } else {
          open(l, 1, mode::prefix);
        }
      } else {
        out += '(';
        open(l, 0, mode::paren);
      }
      return;
    }
    if (std::holds_alternative<list_ptr>(v.v)) { // a null list
      out += "()";
      return;
    }
    atom(out, v);
  }

  // `v` as it was written, when it is a literal with a spelling. Whether it was.
  bool spelled(std::string &out, const value_t &v) const {
    if (!_spell)
      return false;
    const auto it = _spell->find(&v);
    if (it == _spell->end())
      return false;
    out += it->second;
    return true;
  }

  void atom(std::string &out, const value_t &v) {
    if (spelled(out, v))
      return;
    if (std::holds_alternative<std::monostate>(v.v)) {
      out += "nil";
    } else if (const bool *b = std::get_if<bool>(&v.v)) {
      out += *b ? "#t" : "#f";
    } else if (const auto *i = std::get_if<int64_t>(&v.v)) {
      out += std::to_string(*i);
    } else if (const double *d = std::get_if<double>(&v.v)) {
      out += float_text(*d);
    } else if (const auto *s = std::get_if<std::string>(&v.v)) {
      write_string(out, *s);
    } else if (const auto *bytes = std::get_if<bytes_value>(&v.v)) {
      write_bytes(out, bytes->data);
    } else if (const std::string *name = symbol_name(v)) {
      if (_opts.strict && !symbol_reads_back(*name) &&
          !(_opts.placeholders && placeholder_symbol(*name)))
        throw std::invalid_argument("the symbol `" + *name +
                                    "` can't be written as text that reads back as it");
      out += *name;
    } else {
      if (_opts.strict) {
        const char *kind = no_text_kind(v);
        throw std::invalid_argument(std::string(kind ? kind : "a value of this type") +
                                    " can't be written as text");
      }
      out += to_string(v);
    }
  }

  const print_options &_opts;
  const spelling_index *_spell = nullptr;
  std::vector<frame> _stack;
  std::unordered_set<const list_t *> _open;
};

// How many of a form's arguments stay on its first line when the rest go below.
std::size_t header_count(const list_t &l) {
  const std::string *head = symbol_name(l[0]);
  if (!head)
    return 0;
  struct entry {
    std::string_view name;
    std::size_t count;
  };
  static constexpr entry kHeader[] = {
      {"defun", 2},   {"defmacro", 2}, {"for", 2}, {"begin", 0}, {"try", 0},
      {"finally", 0}, {"and", 0},      {"or", 0},  {"&&", 0},    {"||", 0},
  };
  for (const entry &e : kHeader)
    if (e.name == *head)
      return e.count < l.size() - 1 ? e.count : l.size() - 1;
  return 1;
}

// Whether `v` can be written over several lines: a list of two or more, or 'x or @x of one.
bool breakable(const value_t &v) {
  const list_t *l = as_list(v);
  if (!l || l->size() < 2)
    return false;
  if (quote_sugar(*l) || ref_sugar(*l)) {
    const list_t *inner = as_list((*l)[1]);
    return inner && inner->size() >= 2;
  }
  return true;
}

// How many arguments of `l`, a list that doesn't fit on its line, stay on its first line. When
// the header would hold them all and the last can break, it goes below instead, so that
// (print (str-concat ...)) breaks inside the call.
std::size_t first_line_count(const list_t &l) {
  const std::size_t n = header_count(l);
  if (n + 1 >= l.size() && breakable(l.back()))
    return l.size() - 2;
  return n;
}

// Forms whose arguments after the header are a body: in clew one with a call in its body is
// written as a block, one call a line.
bool body_form(const list_t &l) {
  const std::string *head = symbol_name(l[0]);
  if (!head)
    return false;
  static constexpr std::string_view kBody[] = {"defun", "defmacro", "defclass", "lambda", "let",
                                               "if",    "while",    "for",      "begin",  "try",
                                               "catch", "finally",  "with-lock"};
  for (std::string_view b : kBody)
    if (b == *head)
      return true;
  return false;
}

// Comments and blank lines to write back (convert_source): each list's own, in text order, by the
// list (null: the top level), and every list that has some in it or in a list inside it.
struct trivia_index {
  std::unordered_map<const list_t *, std::vector<const source_trivia *>> at;
  std::unordered_set<const list_t *> holds;
};

class layout {
public:
  explicit layout(const print_options &opts, const trivia_index *trivia = nullptr,
                  const spelling_index *spell = nullptr)
      : _opts(opts), _flat(opts), _trivia(trivia) {
    _flat.spell_with(spell);
  }

  // `forms` as a script, with the top level's trivia between them.
  void script(const std::vector<value_t> &forms) {
    const auto *tv = trivia_in(nullptr);
    _top_count = forms.size();
    for (std::size_t i = 0; i < forms.size(); ++i) {
      top_lines_before(tv, i);
      form(forms[i]);
      after(tv, i + 1);
      newline();
    }
    top_lines_before(tv, forms.size());
  }

  void form(const value_t &v) {
    if (_opts.dialect == text_dialect::clew)
      clew_line(v, 0);
    else
      sexp_form(v, 0);
    check_size();
  }

  void newline() { _out += '\n'; }

  std::string take() { return std::move(_out); }

private:
  std::string flat_text(const value_t &v) {
    std::string s;
    _flat.write(s, v, kNoLimit);
    return s;
  }

  // v's one-line text, if it is at most `room` bytes.
  std::optional<std::string> flat_within(const value_t &v, std::size_t room) {
    std::string s;
    if (_flat.write(s, v, room) && s.size() <= room)
      return s;
    return std::nullopt;
  }

  // An argument written with its head apart (flat_writer::write_arg).
  std::string arg_text(const value_t &v, bool alone) {
    std::string s;
    _flat.write_arg(s, v, alone, kNoLimit);
    return s;
  }

  // The items of `l` on one line, if they take at most `room` bytes (kNoLimit: any).
  std::optional<std::string> items_within(const list_t &l, std::size_t room) {
    std::string s;
    if (_flat.write_items(s, l, room) && s.size() <= room)
      return s;
    return std::nullopt;
  }

  // -- Trivia (convert_source) -----------------------------------------------------------------

  const std::vector<const source_trivia *> *trivia_in(const list_t *l) const {
    if (!_trivia)
      return nullptr;
    const auto it = _trivia->at.find(l);
    return it == _trivia->at.end() ? nullptr : &it->second;
  }

  // Whether `v` is a list with trivia in it or in a list inside it.
  bool kept(const value_t &v) const {
    const list_t *l = as_list(v);
    return _trivia && l && _trivia->holds.count(l) != 0;
  }

  // How many arguments of `l`, a list with trivia, stay on its first line: none from one that a
  // comment precedes on a line of its own, or past one that a comment follows on its line, or
  // from one that has trivia inside it (it is written over several lines).
  std::size_t kept_first_line_count(const list_t &l,
                                    const std::vector<const source_trivia *> *tv) const {
    if (l.size() < 2)
      return 0;
    std::size_t n = first_line_count(l);
    if (tv)
      for (const source_trivia *t : *tv)
        if (t->before >= 1 && t->before - 1 < n)
          n = t->before - 1;
    for (std::size_t i = 0; i <= n; ++i)
      if (kept(l[i])) {
        n = i == 0 ? 0 : i - 1;
        break;
      }
    return n;
  }

  // Whether a comment on a line of its own comes after the trivia `tv[k]`, before element `i`.
  static bool comment_after(const std::vector<const source_trivia *> &tv, std::size_t k,
                            std::size_t i) {
    for (std::size_t j = k + 1; j < tv.size(); ++j)
      if (tv[j]->before == i && !tv[j]->trailing && tv[j]->kind == source_trivia::comment)
        return true;
    return false;
  }

  // The trivia of `tv` before element `i` on lines of their own, at `column`. A blank line at a
  // list's end (`end`) is dropped, unless a comment comes after it.
  void lines_before(const std::vector<const source_trivia *> *tv, std::size_t i, std::size_t column,
                    bool end = false) {
    if (!tv)
      return;
    for (std::size_t k = 0; k < tv->size(); ++k) {
      const source_trivia *t = (*tv)[k];
      if (t->before != i || t->trailing)
        continue;
      if (t->kind == source_trivia::blank) {
        if ((!end || comment_after(*tv, k, i)) && !_out.empty() && _out.back() != '\n')
          _out += '\n'; // the next line starts below an empty one
        continue;
      }
      break_line(column);
      _out += t->text;
      _ended_below = true;
    }
  }

  // The comment after element `i - 1`, at the end of its line. True if there is one.
  bool after(const std::vector<const source_trivia *> *tv, std::size_t i) {
    bool any = false;
    if (tv)
      for (const source_trivia *t : *tv)
        if (t->before == i && t->trailing && t->kind == source_trivia::comment) {
          _out += ' ';
          _out += t->text;
          any = true;
        }
    return any;
  }

  // The top level's trivia before form `i`, each comment a line at column 1. A blank line at the
  // end is dropped, unless a comment comes after it.
  void top_lines_before(const std::vector<const source_trivia *> *tv, std::size_t i) {
    if (!tv)
      return;
    const bool end = _trivia && i == _top_count;
    for (std::size_t k = 0; k < tv->size(); ++k) {
      const source_trivia *t = (*tv)[k];
      if (t->before != i || t->trailing)
        continue;
      if (t->kind == source_trivia::blank) {
        if ((!end || comment_after(*tv, k, i)) && _out.size() >= 1 &&
            !(_out.size() >= 2 && _out.ends_with("\n\n")))
          _out += '\n';
        continue;
      }
      _out += t->text;
      _out += '\n';
    }
  }

  // `l`, a list with trivia in it, with its parentheses, starting at `column`: over several
  // lines, each comment where it was.
  void kept_sexp_form(const list_t &l, std::size_t column) {
    const auto *tv = trivia_in(&l);
    if (!tv && l.size() == 2 && (quote_sugar(l) || ref_sugar(l)) &&
        !prefix_splits(l)) { // trivia in the datum only
      _out += quote_sugar(l) ? '\'' : '@';
      ++_depth;
      sexp_form(l[1], column + 1);
      --_depth;
      return;
    }
    ++_depth;
    _out += '(';
    bool ends_below = false;
    if (!l.empty()) {
      const std::size_t n = kept_first_line_count(l, tv);
      if (kept(l[0]))
        sexp_form(l[0], column + 1);
      else
        _out += flat_text(l[0]);
      for (std::size_t i = 1; i <= n; ++i) {
        _out += ' ';
        _out += flat_text(l[i]);
      }
      ends_below = after(tv, n + 1);
      for (std::size_t i = n + 1; i < l.size(); ++i) {
        lines_before(tv, i, column + 2);
        break_line(column + 2);
        sexp_form(l[i], column + 2);
        ends_below = after(tv, i + 1);
      }
    }
    _ended_below = false;
    lines_before(tv, l.size(), column + 2, true);
    if (ends_below || _ended_below)
      break_line(column);
    _out += ')';
    --_depth;
  }

  // The items of `l`, a list with trivia in it, from `at` on a clew line that starts at
  // `line_column`, its block under it: each comment where it was.
  void kept_items(const list_t &l, std::size_t at, std::size_t line_column) {
    const auto *tv = trivia_in(&l);
    ++_depth;
    const std::size_t n = kept_first_line_count(l, tv);
    if (kept(l[0]))
      sexp_form(l[0], at);
    else
      _out += flat_text(l[0]);
    for (std::size_t i = 1; i <= n; ++i) {
      _out += ' ';
      _out += arg_text(l[i], n == 1);
    }
    after(tv, n + 1);
    for (std::size_t i = n + 1; i < l.size(); ++i) {
      lines_before(tv, i, line_column + 2);
      break_line(line_column + 2);
      clew_line(l[i], line_column + 2);
      after(tv, i + 1);
    }
    lines_before(tv, l.size(), line_column + 2, true);
    --_depth;
  }

  void check_size() {
    if (_opts.max_bytes != 0 && _out.size() > _opts.max_bytes)
      throw std::length_error("the text is longer than " + std::to_string(_opts.max_bytes) +
                              " bytes");
  }

  void break_line(std::size_t column) {
    check_size();
    _out += '\n';
    _out.append(column, ' ');
  }

  std::size_t room(std::size_t column) const {
    return column < _opts.width ? _opts.width - column : 0;
  }

  // Whether `l` can be written as a clew line, without its parentheses, and read back as itself.
  // `()` and `(x)` can't: a line of one item is that item. Nor can 'x, @x, ~x, x[i] and @a.{i},
  // which are written as they are, nor a list whose second item is <- or <<- (it would read as an
  // assignment) unless it is the assignment, which is written infix. Nor can one with an operator
  // after its head, which would read infix (rule 7), or `=` (an error there): `(reduce + 0 xs)`.
  static bool line_able(const list_t &l) {
    if (l.size() < 2 || item_sugar(l))
      return false;
    if (is_assign_symbol(l[1]))
      return infix(l);
    for (std::size_t k = 1; k < l.size(); ++k)
      if (steers_a_line(l[k]))
        return false;
    return true;
  }

  static bool infix(const list_t &l) { return l.size() == 3 && is_assign_symbol(l[0]); }

  // In clew, whether a body form's body holds a call, so that it is written as a block.
  static bool body_holds_call(const list_t &l) {
    if (!body_form(l))
      return false;
    for (std::size_t i = 1 + header_count(l); i < l.size(); ++i)
      if (const list_t *x = as_list(l[i]); x && line_able(*x))
        return true;
    return false;
  }

  // `v` with its parentheses, starting at `column` (the text so far ends there). A list that
  // doesn't fit puts its head and header arguments on its first line and each of the rest on a
  // line of its own, 2 columns right of its `(`; its `)` ends its last line.
  void sexp_form(const value_t &v, std::size_t column) {
    if (kept(v) && _depth < kMaxBlockDepth) {
      kept_sexp_form(*as_list(v), column);
      return;
    }
    if (auto s = flat_within(v, room(column))) {
      _out += *s;
      return;
    }
    const list_t *l = as_list(v);
    if (!l || l->size() < 2 || _depth >= kMaxBlockDepth ||
        (ref_sugar(*l) && std::holds_alternative<std::string>((*l)[1].v))) {
      _out += flat_text(v);
      return;
    }
    if ((quote_sugar(*l) || ref_sugar(*l)) && !prefix_splits(*l)) {
      _out += quote_sugar(*l) ? '\'' : '@';
      ++_depth;
      sexp_form((*l)[1], column + 1);
      --_depth;
      return;
    }
    ++_depth;
    _out += '(';
    const std::size_t n = first_line_count(*l);
    _out += flat_text((*l)[0]);
    for (std::size_t i = 1; i <= n; ++i) {
      _out += ' ';
      _out += flat_text((*l)[i]);
    }
    for (std::size_t i = n + 1; i < l->size(); ++i) {
      break_line(column + 2);
      sexp_form((*l)[i], column + 2);
    }
    _out += ')';
    --_depth;
  }

  // `v` as a clew line whose first item is at `column` (the text so far ends there), with its
  // block under it.
  void clew_line(const value_t &v, std::size_t column) {
    const list_t *l = as_list(v);
    if (!l || !line_able(*l) || _depth >= kMaxBlockDepth) {
      sexp_form(v, column);
      return;
    }
    // An assignment with trivia in it, or in its target, is written as a line of its own:
    // `<- t` with the value under it.
    if (!infix(*l) || trivia_in(l) || kept((*l)[1])) {
      items(*l, column, column);
      return;
    }
    // t <- v: the value's items carry on the line, and its block goes under the line.
    std::string lead = flat_text((*l)[1]);
    lead += ' ';
    lead += *symbol_name((*l)[0]);
    lead += ' ';
    _out += lead;
    const value_t &value = (*l)[2];
    const list_t *vl = as_list(value);
    if (!vl || !line_able(*vl) || is_assign_symbol((*vl)[0])) {
      sexp_form(value, column + lead.size());
      return;
    }
    items(*vl, column + lead.size(), column);
  }

  // The items of `l`, from `at` on a line that starts at `line_column`: on the line when they fit
  // and, for a body form, its body holds no call; else the head and header arguments, with each
  // other item a line of the block, 2 columns right of the line.
  void items(const list_t &l, std::size_t at, std::size_t line_column) {
    if (_trivia && _trivia->holds.count(&l)) {
      kept_items(l, at, line_column);
      return;
    }
    if (!body_holds_call(l))
      if (auto s = items_within(l, room(at))) {
        _out += *s;
        return;
      }
    const std::size_t n = first_line_count(l);
    if (n + 1 >= l.size()) { // nothing to put in a block
      _out += *items_within(l, kNoLimit);
      return;
    }
    ++_depth;
    _out += flat_text(l[0]);
    for (std::size_t i = 1; i <= n; ++i) {
      _out += ' ';
      _out += arg_text(l[i], n == 1);
    }
    for (std::size_t i = n + 1; i < l.size(); ++i) {
      break_line(line_column + 2);
      clew_line(l[i], line_column + 2);
    }
    --_depth;
  }

  const print_options &_opts;
  flat_writer _flat;
  const trivia_index *_trivia;
  std::string _out;
  std::size_t _depth = 0;
  std::size_t _top_count = 0;
  bool _ended_below = false; // a comment line was written since this was last cleared
};

} // namespace

std::string print_source(const value_t &form, const print_options &opts) {
  layout out(opts);
  out.form(form);
  return out.take();
}

std::string print_script(const std::vector<value_t> &forms, const print_options &opts) {
  layout out(opts);
  for (const value_t &f : forms) {
    out.form(f);
    out.newline();
  }
  return out.take();
}

std::string to_clew(const value_t &form, std::size_t width) {
  print_options opts;
  opts.dialect = text_dialect::clew;
  opts.width = width;
  return print_source(form, opts);
}

std::string clew_to_sexp(const std::string &clew, std::vector<text_remap> *remap) {
  parse_options read;
  read.dialect = text_dialect::clew;
  read.placeholders = true; // a template's {i} stays {i}: it is filled in before the text runs
  std::vector<source_literal> literals;
  read.literals = &literals;
  // Each literal as it was written in the clew text (none, when they don't pair up with the forms:
  // the text then still runs, as the printer writes it).
  const auto written_as = [&](const std::vector<value_t> &forms) {
    const spelling_index spell = spellings_of(forms, literals);
    print_options opts;
    opts.placeholders = true;
    layout out(opts, nullptr, &spell);
    for (const value_t &f : forms) {
      out.form(f);
      out.newline();
    }
    return out.take();
  };
  if (!remap)
    return written_as(parse_all(clew, read));
  // Both texts read as the same forms (the printer's round trip), so their lists, as a coverage
  // registry lists them in the order the classifier walks the forms, pair up one for one.
  coverage_registry written;
  read.coverage = &written;
  std::string text = written_as(parse_all(clew, read));
  coverage_registry ran;
  parse_options again;
  again.coverage = &ran;
  (void)parse_all(text, again);
  remap->clear();
  if (written.programs() == 0 || ran.programs() == 0)
    return text;
  const std::vector<coverage_registry::list_info> from = written.lists(written.programs() - 1);
  const std::vector<coverage_registry::list_info> to = ran.lists(ran.programs() - 1);
  for (std::size_t i = 0; i < from.size() && i < to.size(); ++i)
    if (from[i].line != 0 && to[i].line != 0)
      remap->push_back({to[i].line, to[i].column, from[i].line, from[i].column});
  // The result's start, when its first form is no list (an atom): where the clew text's is.
  if (std::none_of(remap->begin(), remap->end(),
                   [](const text_remap &r) { return r.run_line == 1 && r.run_column == 1; })) {
    std::uint32_t line = 1, column = 1;
    for (std::size_t i = 0; i < clew.size(); ++i) {
      if (clew[i] == ';') {
        while (i + 1 < clew.size() && clew[i + 1] != '\n')
          ++i;
      } else if (clew[i] == '\n') {
        ++line;
        column = 1;
      } else if (clew[i] == ' ' || clew[i] == '\t' || clew[i] == '\r') {
        ++column;
      } else {
        remap->push_back({1, 1, line, column});
        break;
      }
    }
  }
  std::sort(remap->begin(), remap->end(), [](const text_remap &a, const text_remap &b) {
    return std::pair{a.run_line, a.run_column} < std::pair{b.run_line, b.run_column};
  });
  return text;
}

namespace {

// The comments of `trivia`, in order.
std::vector<const source_trivia *> comments_of(const std::vector<source_trivia> &trivia) {
  std::vector<const source_trivia *> out;
  for (const source_trivia &t : trivia)
    if (t.kind == source_trivia::comment)
      out.push_back(&t);
  return out;
}

} // namespace

std::string convert_source(const std::string &text, text_dialect from, const print_options &to) {
  std::vector<source_trivia> trivia;
  std::vector<source_literal> literals;
  parse_options in;
  in.dialect = from;
  in.trivia = &trivia;
  in.literals = &literals;
  in.placeholders = true; // a template's {i} is written back as {i}
  const std::vector<value_t> forms = parse_all(text, in);
  // Each literal is written as it was: 0xFF stays 0xFF, and 1.50 stays 1.50.
  bool paired = false;
  const spelling_index spell = spellings_of(forms, literals, &paired);
  if (!paired)
    throw std::runtime_error("convert_source: the text's literals don't pair up with its forms");

  // Each list's place: the list it is in (null: the top level) and its index there.
  struct place_t {
    const list_t *parent;
    std::size_t index;
  };
  std::unordered_map<const list_t *, place_t> where;
  std::vector<std::pair<const list_t *, std::size_t>> stack; // a list and its next element
  for (std::size_t i = 0; i < forms.size(); ++i) {
    const list_t *l = as_list(forms[i]);
    if (!l || !where.emplace(l, place_t{nullptr, i}).second)
      continue;
    stack.push_back({l, 0});
    while (!stack.empty()) {
      const list_t *cur = stack.back().first;
      const std::size_t k = stack.back().second++;
      if (k == cur->size()) {
        stack.pop_back();
        continue;
      }
      if (const list_t *c = as_list((*cur)[k]); c && where.emplace(c, place_t{cur, k}).second)
        stack.push_back({c, 0});
    }
  }

  // What comes before a list's head comes before the list, where the list is. Then each item of
  // trivia must have a place among the forms or in its list.
  trivia_index index;
  for (source_trivia &t : trivia) {
    while (t.container && t.before == 0 && !t.container->empty()) {
      const auto it = where.find(t.container);
      if (it == where.end())
        break;
      t.container = it->second.parent;
      t.before = static_cast<std::uint32_t>(it->second.index);
      t.trailing = false;
    }
    const std::size_t size = t.container ? t.container->size() : forms.size();
    if (t.before > size || (t.container && !where.count(t.container)))
      throw std::runtime_error("convert_source: the comment at line " + std::to_string(t.line) +
                               " has no place among the forms");
  }
  for (const source_trivia &t : trivia) {
    index.at[t.container].push_back(&t);
    for (const list_t *l = t.container; l && index.holds.insert(l).second; l = where.at(l).parent) {
    }
  }

  print_options how = to;
  how.placeholders = true;
  layout out(how, &index, &spell);
  out.script(forms);
  std::string result = out.take();

  // The check: the text reads back, in its dialect, as the same forms with the same comments.
  std::vector<source_trivia> back;
  std::vector<source_literal> literals_back;
  parse_options re;
  re.dialect = to.dialect;
  re.trivia = &back;
  re.literals = &literals_back;
  re.placeholders = true;
  std::vector<value_t> forms_back;
  try {
    forms_back = parse_all(result, re);
  } catch (const parse_error &e) {
    throw std::runtime_error(std::string("convert_source: the result does not read back: ") +
                             e.what() + " at line " + std::to_string(e.line()));
  }
  print_options canon;
  canon.width = kNoLimit / 2;
  canon.strict = to.strict;
  canon.placeholders = true;
  if (print_script(forms_back, canon) != print_script(forms, canon))
    throw std::runtime_error("convert_source: the result reads back as other forms");
  // The same forms, so the same literals in the same order: each written as it was, unless it is
  // a path's text on one side (@a.b, the reader's own (ref "a.b")).
  if (!literals_pair_up(literal_atoms(forms_back), literals_back))
    throw std::runtime_error("convert_source: the result's literals don't pair up with its forms");
  for (std::size_t k = 0; k < literals.size(); ++k)
    if (!literals[k].made && !literals_back[k].made && literals_back[k].text != literals[k].text)
      throw std::runtime_error("convert_source: the literal " + literals[k].text + " at line " +
                               std::to_string(literals[k].line) + " could not be kept: it was " +
                               "written " + literals_back[k].text);
  const auto want = comments_of(trivia);
  const auto got = comments_of(back);
  for (std::size_t i = 0; i < want.size(); ++i)
    if (i >= got.size() || got[i]->text != want[i]->text)
      throw std::runtime_error("convert_source: the comment at line " +
                               std::to_string(want[i]->line) + " (" + want[i]->text +
                               ") could not be kept");
  if (got.size() != want.size())
    throw std::runtime_error("convert_source: the result has a comment the text doesn't");
  return result;
}

value_t builtin_unparse(call_args args) {
  if (args.size() < 1 || args.size() > 3)
    throw dsl_error("TypeError",
                    "unparse: expected 1 to 3 argument(s), got " + std::to_string(args.size()));
  print_options opts;
  opts.max_bytes = kUnparseMaxBytes;
  if (args.size() >= 2) {
    const auto *dialect = std::get_if<std::string>(&args[1].v);
    if (!dialect)
      throw dsl_error("TypeError", "unparse: expected a dialect, \"sexp\" or \"clew\", got " +
                                       args[1].type_name());
    if (*dialect == "clew")
      opts.dialect = text_dialect::clew;
    else if (*dialect != "sexp")
      throw dsl_error("ValueError", "unparse: unknown dialect \"" + *dialect +
                                        "\": expected \"sexp\" or \"clew\"");
  }
  if (args.size() == 3) {
    const auto *width = std::get_if<int64_t>(&args[2].v);
    if (!width)
      throw dsl_error("TypeError",
                      "unparse: expected a width (an int), got " + args[2].type_name());
    if (*width < 0)
      throw dsl_error("ValueError",
                      "unparse: the width can't be negative, got " + std::to_string(*width));
    opts.width = static_cast<std::size_t>(*width);
  }
  std::string text;
  try {
    text = print_source(args[0], opts);
  } catch (const std::invalid_argument &e) {
    throw dsl_error("ValueError", std::string("unparse: ") + e.what());
  } catch (const std::length_error &e) {
    throw dsl_error("ValueError", std::string("unparse: ") + e.what());
  }
  eval_alloc_check(args.context(), text.size(), "unparse");
  return value_t(std::move(text));
}

} // namespace cvc::state_exec
