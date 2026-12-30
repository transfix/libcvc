// infix.h — clew's infix operators (STATE_EXEC_GRAMMAR.md, "Infix"; Joe, 2026-12-20): where they
// stand among a line's items or a [ ] or { } part's, and the calls they make. The clew reader and
// the parser both read with it, and the printer asks it which calls it can write infix.
#ifndef CVC_STATE_EXEC_INFIX_H
#define CVC_STATE_EXEC_INFIX_H

#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/types.h>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cvc::state_exec::infix {

/// How tightly a binary operator binds, tightest highest (Rust's and Python's order, not C's: `&`,
/// `^` and `|` bind tighter than the comparisons). All are left-associative; a chain of `..` is
/// one call, `(.. a b c)`, since joining is associative.
enum level : int {
  not_binary = 0,
  logical_or,     // ||
  logical_and,    // &&
  compare,        // < <= > >= == !=   (they don't chain)
  concat,         // ..   (Joe, 2026-12-25: below every number operator, as Lua's and Haskell's)
  bit_or,         // |
  bit_xor,        // ^
  bit_and,        // &
  shift,          // << >>
  additive,       // + -
  multiplicative, // * / %
  unary,          // - ~ before a value
};

/// The level of the binary operator called `name`, or not_binary.
inline level binary_level(std::string_view name) {
  switch (name.size()) {
  case 1:
    switch (name[0]) {
    case '*':
    case '/':
    case '%':
      return multiplicative;
    case '+':
    case '-':
      return additive;
    case '&':
      return bit_and;
    case '^':
      return bit_xor;
    case '|':
      return bit_or;
    case '<':
    case '>':
      return compare;
    default:
      return not_binary;
    }
  case 2:
    if (name == "<<" || name == ">>")
      return shift;
    if (name == "<=" || name == ">=" || name == "==" || name == "!=")
      return compare;
    if (name == "&&")
      return logical_and;
    if (name == "..")
      return concat;
    if (name == "||")
      return logical_or;
    return not_binary;
  default:
    return not_binary;
  }
}

inline const std::string *symbol_name(const value_t &v) {
  const auto *s = std::get_if<symbol>(&v.v);
  return s ? &s->name : nullptr;
}

/// The level of `v` as a binary operator: a symbol named one, else not_binary.
inline level binary_level(const value_t &v) {
  const std::string *name = symbol_name(v);
  return name ? binary_level(std::string_view(*name)) : not_binary;
}

/// Whether `v` is `-` or `~`, which come before a value as well.
inline bool is_unary(const value_t &v) {
  const std::string *name = symbol_name(v);
  return name && (*name == "-" || *name == "~");
}

/// Whether `v` is an operator: binary, or `~`. Where one stands after a line's head, the line is
/// read infix.
inline bool is_operator(const value_t &v) { return binary_level(v) != not_binary || is_unary(v); }

/// How a line's items, or a part's, from `begin` stand toward the operators among them.
enum class shape {
  none,       // no operator after the head: read as before
  whole,      // the item after the head is a binary operator: all of them are one expression
  after_head, // an operator further on: the head, then one expression of the rest
};

/// The shape of items[begin, end). `fail(message, item)` throws: a `=` right after the head is an
/// error with a hint, since it neither assigns nor compares in clew.
template <class Fail>
shape shape_of(const std::vector<value_t> &items, std::size_t begin, std::size_t end, Fail &&fail) {
  if (end - begin < 2)
    return shape::none;
  const std::string *second = symbol_name(items[begin + 1]);
  if (second && *second == "=")
    fail("`=` doesn't assign or compare here: write <- to assign, == to compare, or the call in "
         "parentheses",
         begin + 1);
  if (binary_level(items[begin + 1]) != not_binary)
    return shape::whole;
  for (std::size_t k = begin + 1; k < end; ++k)
    if (is_operator(items[k]))
      return shape::after_head;
  return shape::none;
}

/// Read items[begin, end) as one infix expression, moving the items into the calls it makes, and
/// return its value. `on_list(list, first, last)` is called for each call made, with the indices
/// of the first and last items it is made of (a span starts at the first); `fail(message, item)`
/// throws. Iterative (operator precedence by two stacks), so a long chain costs no native stack;
/// a chain nested past `max_depth` is an error.
template <class OnList, class Fail>
value_t read(std::vector<value_t> &items, std::size_t begin, std::size_t end, std::size_t max_depth,
             OnList &&on_list, Fail &&fail) {
  struct operand {
    value_t v;
    std::size_t first, last; // the items it is made of
    std::size_t depth;       // how deeply calls made here nest in it
    bool comparison;         // a comparison made here
    bool chain;              // a `..` call made here, which a `..` after it extends
  };
  struct pending {
    value_t op;
    level lvl; // unary for a prefix `-` or `~`
    std::size_t at;
  };
  std::vector<operand> values;
  std::vector<pending> ops;
  const auto reduce = [&] {
    pending p = std::move(ops.back());
    ops.pop_back();
    operand made;
    if (p.lvl == unary) {
      operand x = std::move(values.back());
      values.pop_back();
      made = {
          make_list({std::move(p.op), std::move(x.v)}), p.at, x.last, x.depth + 1, false, false};
    } else {
      operand b = std::move(values.back());
      values.pop_back();
      operand a = std::move(values.back());
      values.pop_back();
      if (p.lvl == compare && (a.comparison || b.comparison))
        fail("comparisons don't chain: write a < b && b < c", p.at);
      if (p.lvl == concat && a.chain) { // a .. b .. c: one call, the operand added to it
        std::get<list_ptr>(a.v.v)->push_back(std::move(b.v));
        a.last = b.last;
        if (b.depth + 1 > a.depth)
          a.depth = b.depth + 1;
        if (a.depth > max_depth)
          fail("an infix expression nested deeper than " + std::to_string(max_depth) +
                   " levels (state_exec setting parser.max_depth)",
               p.at);
        values.push_back(std::move(a));
        return;
      }
      made = {make_list({std::move(p.op), std::move(a.v), std::move(b.v)}),
              a.first,
              b.last,
              (a.depth > b.depth ? a.depth : b.depth) + 1,
              p.lvl == compare,
              p.lvl == concat};
    }
    if (made.depth > max_depth)
      fail("an infix expression nested deeper than " + std::to_string(max_depth) +
               " levels (state_exec setting parser.max_depth)",
           p.at);
    on_list(made.v, made.first, made.last);
    values.push_back(std::move(made));
  };

  bool want_value = true; // a value comes next (or a `-` or `~` before one)
  for (std::size_t i = begin; i < end; ++i) {
    value_t &item = items[i];
    if (want_value) {
      if (is_unary(item)) {
        ops.push_back({std::move(item), unary, i});
        continue;
      }
      if (binary_level(item) != not_binary)
        fail("`" + *symbol_name(item) + "` needs a value before it", i);
      values.push_back({std::move(item), i, i, 0, false, false});
      want_value = false;
      continue;
    }
    const level lvl = binary_level(item);
    if (lvl == not_binary) {
      if (is_unary(item)) // `~` after a value
        fail("`~` goes before the value it inverts: a & ~b", i);
      fail("two values with no operator between them: an infix expression is a whole line or a "
           "head's only argument, so group an argument in { }, and write a call that passes an "
           "operator as a value in parentheses",
           i);
    }
    while (!ops.empty() && ops.back().lvl >= lvl) // left-associative: an equal level goes first
      reduce();
    ops.push_back({std::move(item), lvl, i});
    want_value = true;
  }
  if (want_value) // the last item is an operator
    fail("`" + *symbol_name(ops.back().op) + "` needs a value after it", ops.back().at);
  while (!ops.empty())
    reduce();
  return std::move(values.back().v);
}

} // namespace cvc::state_exec::infix

#endif // CVC_STATE_EXEC_INFIX_H
