#if defined(_WIN32) && !defined(_CRT_RAND_S)
#define _CRT_RAND_S // rand_s: the CRT's CSPRNG (RtlGenRandom), for random-token
#endif
#include "assign_forms.h" // join_state_path
#include "builtin_class.h"
#include "closure_body.h"
#include "number_compare.h"
#include "special_forms.h" // special_form_of

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cvc/core/app.h>
#include <cvc/state/state.h>            // state::normalize_path
#include <cvc/state/state_blob_store.h> // sha256_hex
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/coverage.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/generator.h>
#include <cvc/state/state_exec/heap.h>
#include <cvc/state/state_exec/parser.h> // detail::read_token: int and float read text
#include <cvc/state/state_exec/stdlib.h>
#include <cvc/state/state_exec/utf8.h> // SE-1: (length "...") counts codepoints for a string
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#if defined(_WIN32)
#include <stdlib.h> // rand_s
#elif defined(__APPLE__)
#include <sys/random.h> // getentropy
#include <unistd.h>
#else
#include <unistd.h> // getentropy (glibc 2.25+, musl, Emscripten: crypto.getRandomValues)
#endif

namespace cvc::state_exec {

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

namespace {

/// Extract a numeric value as double, supporting int64 and double.
double as_double(const value_t &v) {
  if (auto *i = std::get_if<int64_t>(&v.v))
    return static_cast<double>(*i);
  if (auto *d = std::get_if<double>(&v.v))
    return *d;
  throw dsl_error("TypeError", "expected number, got " + v.type_name());
}

/// True when the value is an integer.
bool is_int(const value_t &v) { return std::holds_alternative<int64_t>(v.v); }

/// True when the value can hold other values, so storing it in a container in place may close a
/// reference cycle (heap.h): the cycle collector then tracks that container.
bool can_close_cycle(const value_t &v) {
  return std::holds_alternative<list_ptr>(v.v) || std::holds_alternative<dict_ptr>(v.v) ||
         std::holds_alternative<closure_ptr>(v.v) || std::holds_alternative<generator_ptr>(v.v) ||
         std::holds_alternative<native_fn>(v.v);
}

/// True when every arg in [first, last) is integral (recurses into lists).
bool all_int(std::span<const value_t> args) {
  for (auto &a : args) {
    if (auto *lp = std::get_if<list_ptr>(&a.v)) {
      for (auto &item : **lp)
        if (!is_int(item))
          return false;
    } else if (!is_int(a)) {
      return false;
    }
  }
  return true;
}

void expect_min(std::span<const value_t> args, size_t n, const char *name) {
  if (args.size() < n)
    throw dsl_error("TypeError", std::string(name) + ": expected at least " + std::to_string(n) +
                                     " argument(s), got " + std::to_string(args.size()));
}

void expect_exact(std::span<const value_t> args, size_t n, const char *name) {
  if (args.size() != n)
    throw dsl_error("TypeError", std::string(name) + ": expected " + std::to_string(n) +
                                     " argument(s), got " + std::to_string(args.size()));
}

const std::vector<value_t> &as_list(const value_t &v, const char *name) {
  if (auto *p = std::get_if<list_ptr>(&v.v))
    return **p;
  throw dsl_error("TypeError", std::string(name) + ": expected list, got " + v.type_name());
}

std::vector<value_t> &as_list_mut(const value_t &v, const char *name) {
  if (auto *p = std::get_if<list_ptr>(&v.v))
    return **p;
  throw dsl_error("TypeError", std::string(name) + ": expected list, got " + v.type_name());
}

using dict_type = std::vector<std::pair<std::string, value_t>>;

dict_type &as_dict_mut(const value_t &v, const char *name) {
  if (auto *p = std::get_if<dict_ptr>(&v.v))
    return **p;
  throw dsl_error("TypeError", std::string(name) + ": expected dict, got " + v.type_name());
}

const dict_type &as_dict(const value_t &v, const char *name) { return as_dict_mut(v, name); }

/// The built-in exception classes are read-only (td 5 item 1): `who` may not change `d`, the
/// dict `v` holds, when it is one.
void refuse_builtin_class(const value_t &v, const dict_type &d, const char *who) {
  if (detail::is_builtin_class(d))
    throw dsl_error("TypeError", std::string(who) + ": built-in class is read-only: " +
                                     class_name(std::get<dict_ptr>(v.v)));
}

const std::string &as_string(const value_t &v, const char *name) {
  if (auto *s = std::get_if<std::string>(&v.v))
    return *s;
  throw dsl_error("TypeError", std::string(name) + ": expected string, got " + v.type_name());
}

int64_t as_int(const value_t &v, const char *name) {
  if (auto *i = std::get_if<int64_t>(&v.v))
    return *i;
  throw dsl_error("TypeError", std::string(name) + ": expected integer, got " + v.type_name());
}

/// Find an entry in a dict by key; returns nullptr if not found.
value_t *dict_find(dict_type &d, const std::string &key) {
  for (auto &[k, v] : d)
    if (k == key)
      return &v;
  return nullptr;
}

/// Walk the __class__ / __super__ chain to find a method.
value_t dispatch_method(exec_context *ctx, const value_t &obj, const std::string &method,
                        std::span<const value_t> args, bool super) {
  auto &obj_dict = as_dict_mut(obj, "send");
  // find __class__
  value_t *cls_val = dict_find(obj_dict, "__class__");
  if (!cls_val)
    throw dsl_error("TypeError", "send: object has no __class__");

  auto *cls_dict = &as_dict_mut(*cls_val, "send");

  if (super) {
    // skip to __super__
    value_t *sp = dict_find(*cls_dict, "__super__");
    if (!sp)
      throw dsl_error("TypeError", "send: no super class");
    cls_dict = &as_dict_mut(*sp, "send");
  }

  while (cls_dict) {
    if (value_t *m = dict_find(*cls_dict, method)) {
      if (!std::holds_alternative<native_fn>(m->v) && !std::holds_alternative<closure_ptr>(m->v))
        throw dsl_error("TypeError", "send: method is not callable");
      // Invoke: first arg is self. A closure runs as the program's own frames, and a native
      // method nests no deeper than one level (call_function).
      std::vector<value_t> call_args;
      call_args.reserve(1 + args.size());
      call_args.push_back(obj);
      call_args.insert(call_args.end(), args.begin(), args.end());
      const value_t fn = *m; // the dict may change while a closure runs
      return call_function(ctx, fn, call_args, "send");
    }
    // walk __super__
    value_t *sp = dict_find(*cls_dict, "__super__");
    if (!sp)
      break;
    cls_dict = &as_dict_mut(*sp, "send");
  }
  throw dsl_error("KeyError", "send: method '" + method + "' not found");
}

} // anonymous namespace

// ---------------------------------------------------------------------------
// Arithmetic
// ---------------------------------------------------------------------------

value_t builtin_add(std::span<const value_t> args) {
  if (args.empty())
    return value_t{int64_t{0}};
  if (all_int(args)) {
    int64_t r = 0;
    for (auto &a : args) {
      // flatten lists
      if (auto *lp = std::get_if<list_ptr>(&a.v)) {
        for (auto &item : **lp)
          r += std::get<int64_t>(item.v);
      } else {
        r += std::get<int64_t>(a.v);
      }
    }
    return value_t{r};
  }
  double r = 0.0;
  for (auto &a : args) {
    if (auto *lp = std::get_if<list_ptr>(&a.v)) {
      for (auto &item : **lp)
        r += as_double(item);
    } else {
      r += as_double(a);
    }
  }
  return value_t{r};
}

value_t builtin_sub(std::span<const value_t> args) {
  if (args.empty())
    return value_t{int64_t{0}};
  if (args.size() == 1) {
    if (is_int(args[0]))
      return value_t{-std::get<int64_t>(args[0].v)};
    return value_t{-as_double(args[0])};
  }
  if (all_int(args)) {
    int64_t r = std::get<int64_t>(args[0].v);
    for (size_t i = 1; i < args.size(); ++i)
      r -= std::get<int64_t>(args[i].v);
    return value_t{r};
  }
  double r = as_double(args[0]);
  for (size_t i = 1; i < args.size(); ++i)
    r -= as_double(args[i]);
  return value_t{r};
}

value_t builtin_mul(std::span<const value_t> args) {
  if (args.empty())
    return value_t{int64_t{1}};
  if (all_int(args)) {
    int64_t r = 1;
    for (auto &a : args) {
      if (auto *lp = std::get_if<list_ptr>(&a.v)) {
        for (auto &item : **lp)
          r *= std::get<int64_t>(item.v);
      } else {
        r *= std::get<int64_t>(a.v);
      }
    }
    return value_t{r};
  }
  double r = 1.0;
  for (auto &a : args) {
    if (auto *lp = std::get_if<list_ptr>(&a.v)) {
      for (auto &item : **lp)
        r *= as_double(item);
    } else {
      r *= as_double(a);
    }
  }
  return value_t{r};
}

value_t builtin_div(std::span<const value_t> args) {
  if (args.empty())
    return value_t{int64_t{1}};
  if (args.size() == 1) { // the reciprocal; of 0 an error, as (/ x 0) is
    const double d = as_double(args[0]);
    if (d == 0.0)
      throw dsl_error("ArithmeticError", "/: division by zero");
    return value_t{1.0 / d};
  }
  // Division always produces double (like Python3)
  double r = as_double(args[0]);
  for (size_t i = 1; i < args.size(); ++i) {
    double d = as_double(args[i]);
    if (d == 0.0)
      throw dsl_error("ArithmeticError", "/: division by zero");
    r /= d;
  }
  return value_t{r};
}

value_t builtin_mod(std::span<const value_t> args) {
  expect_exact(args, 2, "%");
  if (all_int(args)) {
    int64_t b = std::get<int64_t>(args[1].v);
    if (b == 0)
      throw dsl_error("ArithmeticError", "%: division by zero");
    return value_t{std::get<int64_t>(args[0].v) % b};
  }
  double b = as_double(args[1]);
  if (b == 0.0)
    throw dsl_error("ArithmeticError", "%: division by zero");
  return value_t{std::fmod(as_double(args[0]), b)};
}

// ---------------------------------------------------------------------------
// Bits: ints as 64-bit two's complement (a key or a checksum computed byte by byte)
// ---------------------------------------------------------------------------

int64_t bit_operand(const value_t &v, const char *name) {
  if (const auto *i = std::get_if<int64_t>(&v.v))
    return *i;
  throw dsl_error("TypeError", std::string(name) + ": expected an int, got " + v.type_name());
}

// bit-and, bit-or and bit-xor: two or more ints, folded from the left.
template <typename Op> value_t bit_fold(std::span<const value_t> args, const char *name, Op op) {
  expect_min(args, 2, name);
  auto r = static_cast<uint64_t>(bit_operand(args[0], name));
  for (std::size_t i = 1; i < args.size(); ++i)
    r = op(r, static_cast<uint64_t>(bit_operand(args[i], name)));
  return value_t{static_cast<int64_t>(r)};
}

value_t builtin_bit_and(std::span<const value_t> args) {
  return bit_fold(args, "bit-and", [](uint64_t a, uint64_t b) { return a & b; });
}

value_t builtin_bit_or(std::span<const value_t> args) {
  return bit_fold(args, "bit-or", [](uint64_t a, uint64_t b) { return a | b; });
}

value_t builtin_bit_xor(std::span<const value_t> args) {
  return bit_fold(args, "bit-xor", [](uint64_t a, uint64_t b) { return a ^ b; });
}

value_t builtin_bit_not(std::span<const value_t> args) {
  expect_exact(args, 1, "bit-not");
  return value_t{~bit_operand(args[0], "bit-not")};
}

// The shift count: 0 to 63.
int shift_count(const value_t &v, const char *name) {
  const int64_t n = bit_operand(v, name);
  if (n < 0 || n > 63)
    throw dsl_error("ValueError",
                    std::string(name) + ": a shift is 0 to 63, not " + std::to_string(n));
  return static_cast<int>(n);
}

// (shift-left x n): x times 2^n, the bits past 64 dropped.
value_t builtin_shift_left(std::span<const value_t> args) {
  expect_exact(args, 2, "shift-left");
  const auto x = static_cast<uint64_t>(bit_operand(args[0], "shift-left"));
  return value_t{static_cast<int64_t>(x << shift_count(args[1], "shift-left"))};
}

// (shift-right x n): x divided by 2^n, rounded down (the sign kept: -1 stays -1).
value_t builtin_shift_right(std::span<const value_t> args) {
  expect_exact(args, 2, "shift-right");
  return value_t{bit_operand(args[0], "shift-right") >> shift_count(args[1], "shift-right")};
}

// ---------------------------------------------------------------------------
// Comparison
// ---------------------------------------------------------------------------

/// How two numbers compare, by their exact values: -1, 0 or 1 as `a` is below, at or above `b`,
/// or nothing when either is NaN (which compares false every way). An int against a float goes
/// by compare_int_float, not a cast: as doubles, 2^53 and 2^53 + 1 are equal.
std::optional<int> compare_numbers(const value_t &a, const value_t &b) {
  const auto *ai = std::get_if<int64_t>(&a.v);
  const double ad = ai ? 0.0 : as_double(a); // a TypeError for a non-number
  const auto *bi = std::get_if<int64_t>(&b.v);
  const double bd = bi ? 0.0 : as_double(b);
  if (ai && bi)
    return *ai < *bi ? -1 : (*ai > *bi ? 1 : 0);
  if ((!ai && std::isnan(ad)) || (!bi && std::isnan(bd)))
    return std::nullopt;
  if (ai)
    return detail::compare_int_float(*ai, bd);
  if (bi)
    return -detail::compare_int_float(*bi, ad);
  return ad < bd ? -1 : (ad > bd ? 1 : 0);
}

value_t builtin_lt(std::span<const value_t> args) {
  expect_exact(args, 2, "<");
  const std::optional<int> c = compare_numbers(args[0], args[1]);
  return value_t{c && *c < 0};
}

value_t builtin_gt(std::span<const value_t> args) {
  expect_exact(args, 2, ">");
  const std::optional<int> c = compare_numbers(args[0], args[1]);
  return value_t{c && *c > 0};
}

value_t builtin_le(std::span<const value_t> args) {
  expect_exact(args, 2, "<=");
  const std::optional<int> c = compare_numbers(args[0], args[1]);
  return value_t{c && *c <= 0};
}

value_t builtin_ge(std::span<const value_t> args) {
  expect_exact(args, 2, ">=");
  const std::optional<int> c = compare_numbers(args[0], args[1]);
  return value_t{c && *c >= 0};
}

value_t builtin_eq(call_args args) {
  expect_exact(args, 2, "=");
  if (!is_compound(args[0]) || !is_compound(args[1]))
    return value_t{values_equal(args[0], args[1])};
  return run_data_job(args.context(), make_equal_job(args[0], args[1]));
}

value_t builtin_ne(call_args args) {
  expect_exact(args, 2, "!=");
  if (!is_compound(args[0]) || !is_compound(args[1]))
    return value_t{!values_equal(args[0], args[1])};
  return run_data_job(args.context(), make_equal_job(args[0], args[1]),
                      [](value_t equal) { return value_t{!std::get<bool>(equal.v)}; });
}

// ---------------------------------------------------------------------------
// String
// ---------------------------------------------------------------------------

// `parts` joined: a string as its raw text, anything else as to_string() prints it. `who` names the
// builtin in an allocation-limit error.
static value_t concat_parts(std::span<const value_t> parts, exec_context *ctx, const char *who) {
  if (std::any_of(parts.begin(), parts.end(), is_compound))
    return run_data_job(ctx, make_concat_job({parts.begin(), parts.end()}, "", who));
  // The same string may be passed many times, so the result can outgrow every argument: check
  // each part against the allocation limit before appending it.
  std::string result;
  const auto add = [&result, ctx, who](const std::string &part) {
    eval_alloc_check(
        ctx, result.size() > SIZE_MAX - part.size() ? SIZE_MAX : result.size() + part.size(), who);
    result += part;
  };
  for (auto &a : parts) {
    if (auto *s = std::get_if<std::string>(&a.v))
      add(*s); // raw string, no quoting
    else
      add(to_string(a));
  }
  return value_t{std::move(result)};
}

value_t builtin_str_concat(call_args args) {
  return concat_parts(args.span(), args.context(), "str-concat");
}

// (str x): x as text. A string is itself, so (str (str s)) is s; a number prints as the reader
// reads it back, so (int (str n)) is n and (float (str x)) is x; a bool is #t or #f, which
// (bool ...) reads back. A list or dict prints as print shows it, its strings quoted. Until
// 2026-12 a string came back quoted too; (unparse s) still gives that form.
value_t builtin_str(call_args args) {
  expect_exact(args, 1, "str");
  if (std::holds_alternative<std::string>(args[0].v))
    return args[0];
  if (is_compound(args[0]))
    return run_data_job(args.context(), make_print_job(args[0]));
  return value_t{to_string(args[0])};
}

// (str-fmt format arg...): `format` with each %N (N decimal digits) replaced by argument N,
// counted from 0, as str writes it (a string as its text). %% is a %, and a % not followed by a
// digit stays as written, so "50%" needs no escape. A marker past the last argument is a
// ValueError; an argument no marker names is left out.
value_t builtin_str_fmt(call_args args) {
  if (args.empty())
    throw dsl_error("TypeError", "str-fmt: expected a format string and its arguments");
  const auto *format = std::get_if<std::string>(&args[0].v);
  if (!format)
    throw dsl_error("TypeError",
                    "str-fmt: the format must be a string, not " + args[0].type_name());
  const std::size_t given = args.size() - 1;
  std::vector<value_t> parts;
  std::string text;
  const std::string &f = *format;
  for (std::size_t i = 0; i < f.size();) {
    if (f[i] != '%' || i + 1 == f.size()) {
      text += f[i++];
      continue;
    }
    if (f[i + 1] == '%') {
      text += '%';
      i += 2;
      continue;
    }
    std::size_t end = i + 1;
    while (end < f.size() && f[end] >= '0' && f[end] <= '9')
      ++end;
    if (end == i + 1) { // a % with no digit after it
      text += f[i++];
      continue;
    }
    std::size_t n = 0;
    const auto [ptr, ec] = std::from_chars(f.data() + i + 1, f.data() + end, n);
    if (ec != std::errc{} || n >= given)
      throw dsl_error("ValueError", "str-fmt: " + f.substr(i, end - i) + " names argument " +
                                        f.substr(i + 1, end - i - 1) + ", but " +
                                        std::to_string(given) +
                                        (given == 1 ? " was given" : " were given"));
    if (!text.empty())
      parts.emplace_back(std::move(text));
    text.clear();
    parts.push_back(args[1 + n]);
    i = end;
  }
  if (!text.empty() || parts.empty())
    parts.emplace_back(std::move(text));
  return concat_parts(parts, args.context(), "str-fmt");
}

std::string percent_encode(const std::string &s) {
  static const char *const kHex = "0123456789ABCDEF";
  std::string out;
  out.reserve(s.size() * 3);
  for (unsigned char c : s) {
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
        c == '_' || c == '.' || c == '~') {
      out.push_back(static_cast<char>(c));
    } else {
      out.push_back('%');
      out.push_back(kHex[c >> 4]);
      out.push_back(kHex[c & 0x0F]);
    }
  }
  return out;
}

std::string percent_decode(const std::string &s) {
  const auto nibble = [](char c) -> int {
    if (c >= '0' && c <= '9')
      return c - '0';
    if (c >= 'a' && c <= 'f')
      return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
      return c - 'A' + 10;
    return -1;
  };
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (c == '%' && i + 2 < s.size()) {
      const int hi = nibble(s[i + 1]);
      const int lo = nibble(s[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    out.push_back(c == '+' ? ' ' : c); // '+' is space in form-encoded strings
  }
  return out;
}

value_t builtin_url_encode(std::span<const value_t> args) {
  expect_exact(args, 1, "url-encode");
  const std::string *s = std::get_if<std::string>(&args[0].v);
  return value_t{percent_encode(s ? *s : to_string(args[0]))};
}

value_t builtin_url_decode(std::span<const value_t> args) {
  expect_exact(args, 1, "url-decode");
  const std::string *s = std::get_if<std::string>(&args[0].v);
  return value_t{percent_decode(s ? *s : to_string(args[0]))};
}

// The number `text` reads as, for (int s) and (float s): the whole text but for spaces around it,
// in the reader's number syntax (0x, 0o and 0b, exponents, inf and nan), except that leading
// zeros are decimal ("08" is 8, as Python's int("08") is), since text is often a date or a time.
// Anything else is a ValueError naming `who` and the `kind` asked for.
static value_t read_number_from_text(const std::string &text, const char *who, const char *kind) {
  const auto space = [](char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f' || c == '\v';
  };
  std::size_t b = 0, e = text.size();
  while (b < e && space(text[b]))
    ++b;
  while (e > b && space(text[e - 1]))
    --e;
  const std::string_view t(text.data() + b, e - b);
  const auto refuse = [&](const std::string &why) -> value_t {
    throw dsl_error("ValueError", std::string(who) + ": cannot convert string \"" + text +
                                      "\" to " + kind + (why.empty() ? "" : ": " + why));
  };
  if (t.empty())
    return refuse("");
  const std::size_t sign = t[0] == '+' || t[0] == '-' ? 1 : 0;
  const std::string_view body = t.substr(sign);
  if (!body.empty() &&
      std::all_of(body.begin(), body.end(), [](char c) { return c >= '0' && c <= '9'; })) {
    int64_t n = 0;
    const char *first = t[0] == '+' ? body.data() : t.data(); // from_chars takes no '+'
    const auto [ptr, ec] = std::from_chars(first, t.data() + t.size(), n);
    if (ec == std::errc{} && ptr == t.data() + t.size())
      return value_t{n};
  }
  value_t number;
  std::string why;
  switch (detail::read_token(t, &number, &why)) {
  case detail::token_reading::number:
    return number;
  case detail::token_reading::refused:
    return refuse(why);
  case detail::token_reading::symbol:
    break;
  }
  return refuse("");
}

// A float as an int, truncated toward zero; nan, an infinity or a value outside the int range is
// a ValueError (the cast is undefined in C++).
static value_t float_to_int(double d, const char *who) {
  if (!(d >= -9223372036854775808.0 && d < 9223372036854775808.0))
    throw dsl_error("ValueError", std::string(who) + ": " + format_number_shortest(d) +
                                      " is outside the int range");
  return value_t{static_cast<int64_t>(d)};
}

value_t builtin_int(std::span<const value_t> args) {
  expect_exact(args, 1, "int");
  auto &a = args[0];
  if (auto *i = std::get_if<int64_t>(&a.v))
    return a;
  if (auto *d = std::get_if<double>(&a.v))
    return float_to_int(*d, "int");
  if (auto *b = std::get_if<bool>(&a.v))
    return value_t{int64_t{*b ? 1 : 0}};
  if (auto *s = std::get_if<std::string>(&a.v)) {
    value_t n = read_number_from_text(*s, "int", "integer");
    if (const auto *d = std::get_if<double>(&n.v))
      return float_to_int(*d, "int");
    return n;
  }
  throw dsl_error("TypeError", "int: cannot convert " + a.type_name() + " to integer");
}

value_t builtin_float(std::span<const value_t> args) {
  expect_exact(args, 1, "float");
  auto &a = args[0];
  if (auto *d = std::get_if<double>(&a.v))
    return a;
  if (auto *i = std::get_if<int64_t>(&a.v))
    return value_t{static_cast<double>(*i)};
  if (auto *b = std::get_if<bool>(&a.v))
    return value_t{*b ? 1.0 : 0.0};
  if (auto *s = std::get_if<std::string>(&a.v)) {
    value_t n = read_number_from_text(*s, "float", "float");
    if (const auto *i = std::get_if<int64_t>(&n.v))
      return value_t{static_cast<double>(*i)};
    return n;
  }
  throw dsl_error("TypeError", "float: cannot convert " + a.type_name() + " to float");
}

// (bool x): x as a bool, as C converts a value: the bool false for nil, false, 0, 0.0, "", b"",
// an empty list and an empty dict, and true for every other value. A string that spells a bool
// as the reader does is that bool, so (bool (str b)) is b: "#t" and "true" are true, "#f" and
// "false" are false.
value_t builtin_bool(std::span<const value_t> args) {
  expect_exact(args, 1, "bool");
  const value_t &a = args[0];
  if (a.is_nil())
    return value_t{false};
  if (std::holds_alternative<bool>(a.v))
    return a;
  if (const auto *i = std::get_if<int64_t>(&a.v))
    return value_t{*i != 0};
  if (const auto *d = std::get_if<double>(&a.v))
    return value_t{*d != 0.0};
  if (const auto *s = std::get_if<std::string>(&a.v)) {
    if (*s == "#f" || *s == "false")
      return value_t{false};
    return value_t{!s->empty()};
  }
  if (const auto *b = std::get_if<bytes_value>(&a.v))
    return value_t{!b->data.empty()};
  if (const auto *l = std::get_if<list_ptr>(&a.v))
    return value_t{*l && !(*l)->empty()};
  if (const auto *d = std::get_if<dict_ptr>(&a.v))
    return value_t{*d && !(*d)->empty()};
  return value_t{true};
}

value_t builtin_is_int(std::span<const value_t> args) {
  expect_exact(args, 1, "is-int");
  return value_t{std::holds_alternative<int64_t>(args[0].v)};
}

value_t builtin_is_float(std::span<const value_t> args) {
  expect_exact(args, 1, "is-float");
  return value_t{std::holds_alternative<double>(args[0].v)};
}

value_t builtin_is_string(std::span<const value_t> args) {
  expect_exact(args, 1, "is-string");
  return value_t{std::holds_alternative<std::string>(args[0].v)};
}

value_t builtin_is_bytes(std::span<const value_t> args) { // SE-3
  expect_exact(args, 1, "is-bytes");
  return value_t{std::holds_alternative<bytes_value>(args[0].v)};
}

// ---------------------------------------------------------------------------
// List
// ---------------------------------------------------------------------------

value_t builtin_list(std::span<const value_t> args) {
  return make_list(std::vector<value_t>(args.begin(), args.end()));
}

value_t builtin_car(std::span<const value_t> args) {
  expect_exact(args, 1, "car");
  auto &lst = as_list(args[0], "car");
  if (lst.empty())
    throw dsl_error("IndexError", "car: empty list");
  return lst.front();
}

value_t builtin_cdr(std::span<const value_t> args) {
  expect_exact(args, 1, "cdr");
  auto &lst = as_list(args[0], "cdr");
  if (lst.empty())
    return make_list();
  return make_list(std::vector<value_t>(lst.begin() + 1, lst.end()));
}

value_t builtin_cons(call_args args) {
  expect_exact(args, 2, "cons");
  auto &lst = as_list(args[1], "cons");
  eval_alloc_note(args.context(),
                  alloc_bytes(lst.size() + 1, sizeof(value_t))); // a copy: heap accounting
  std::vector<value_t> result;
  result.reserve(1 + lst.size());
  result.push_back(args[0]);
  result.insert(result.end(), lst.begin(), lst.end());
  return make_list(std::move(result));
}

value_t builtin_nth(std::span<const value_t> args) {
  expect_exact(args, 2, "nth");
  auto &lst = as_list(args[0], "nth");
  int64_t idx = as_int(args[1], "nth");
  if (idx < 0 || static_cast<size_t>(idx) >= lst.size())
    throw dsl_error("IndexError", "nth: index out of range");
  return lst[static_cast<size_t>(idx)];
}

value_t builtin_set_nth(call_args args) {
  expect_exact(args, 3, "set-nth");
  auto &lst = as_list_mut(args[0], "set-nth");
  int64_t idx = as_int(args[1], "set-nth");
  if (idx < 0 || static_cast<size_t>(idx) >= lst.size())
    throw dsl_error("IndexError", "set-nth: index out of range");
  lst[static_cast<size_t>(idx)] = args[2];
  if (can_close_cycle(args[2]))
    track_mutated(args.context(), std::get<list_ptr>(args[0].v));
  return args[2];
}

value_t builtin_length(std::span<const value_t> args) {
  expect_exact(args, 1, "length");
  if (auto *lp = std::get_if<list_ptr>(&args[0].v))
    return value_t{static_cast<int64_t>((*lp)->size())};
  if (auto *s = std::get_if<std::string>(&args[0].v))
    return value_t{static_cast<int64_t>(utf8::count(*s))}; // SE-1 (A6): codepoints, not bytes
  if (auto *dp = std::get_if<dict_ptr>(&args[0].v))
    return value_t{static_cast<int64_t>((*dp)->size())};
  throw dsl_error("TypeError", "length: expected list, string, or dict");
}

value_t builtin_append(call_args args) {
  expect_exact(args, 2, "append");
  auto &lst = as_list_mut(args[0], "append");
  lst.push_back(args[1]);
  if (can_close_cycle(args[1]))
    track_mutated(args.context(), std::get<list_ptr>(args[0].v));
  return args[0];
}

value_t builtin_slice(call_args args) {
  if (args.size() < 2 || args.size() > 3)
    throw dsl_error("TypeError", "slice: expected 2 or 3 arguments");
  auto &lst = as_list(args[0], "slice");
  int64_t start = as_int(args[1], "slice");
  int64_t end = (args.size() == 3) ? as_int(args[2], "slice") : static_cast<int64_t>(lst.size());
  if (start < 0)
    start = 0;
  if (end < 0)
    end = 0;
  if (static_cast<size_t>(start) > lst.size())
    start = static_cast<int64_t>(lst.size());
  if (static_cast<size_t>(end) > lst.size())
    end = static_cast<int64_t>(lst.size());
  if (start >= end)
    return make_list();
  eval_alloc_note(args.context(),
                  alloc_bytes(static_cast<size_t>(end - start), sizeof(value_t))); // a copy
  return make_list(std::vector<value_t>(lst.begin() + start, lst.begin() + end));
}

value_t builtin_del_nth(std::span<const value_t> args) {
  expect_exact(args, 2, "del-nth");
  auto &lst = as_list_mut(args[0], "del-nth");
  int64_t idx = as_int(args[1], "del-nth");
  if (idx < 0 || static_cast<size_t>(idx) >= lst.size())
    throw dsl_error("IndexError", "del-nth: index out of range");
  value_t removed = lst[static_cast<size_t>(idx)];
  lst.erase(lst.begin() + idx);
  return removed;
}

// ---------------------------------------------------------------------------
// Dict
// ---------------------------------------------------------------------------

value_t builtin_dict(std::span<const value_t> args) {
  if (args.size() % 2 != 0)
    throw dsl_error("TypeError", "dict: expected even number of arguments");
  std::vector<std::pair<std::string, value_t>> entries;
  entries.reserve(args.size() / 2);
  for (size_t i = 0; i < args.size(); i += 2) {
    std::string key;
    if (auto *s = std::get_if<std::string>(&args[i].v))
      key = *s;
    else
      key = to_string(args[i]);
    entries.emplace_back(std::move(key), args[i + 1]);
  }
  return make_dict(std::move(entries));
}

value_t builtin_get_attr(std::span<const value_t> args) {
  expect_exact(args, 2, "get-attr");
  auto &d = as_dict(args[0], "get-attr");
  const std::string &key = as_string(args[1], "get-attr");
  for (auto &[k, v] : d)
    if (k == key)
      return v;
  throw dsl_error("KeyError", "get-attr: key '" + key + "' not found");
}

value_t builtin_set_attr(call_args args) {
  expect_exact(args, 3, "set-attr");
  auto &d = as_dict_mut(args[0], "set-attr");
  // Refused before track_mutated, so a built-in class never enters a cycle registry.
  refuse_builtin_class(args[0], d, "set-attr");
  const std::string &key = as_string(args[1], "set-attr");
  if (can_close_cycle(args[2]))
    track_mutated(args.context(), std::get<dict_ptr>(args[0].v));
  for (auto &[k, v] : d) {
    if (k == key) {
      v = args[2];
      return args[2];
    }
  }
  d.emplace_back(key, args[2]);
  return args[2];
}

// (.. a b ...): the strings joined, the lists' elements in one new list, the byte strings joined,
// or the dicts merged into a new one: a later dict's value wins, and a key keeps the place where it
// first appeared (Joe, 2026-12-25). Clew writes it `a .. b` (infix, below every number operator and
// above the comparisons; a chain is one call). Every argument must be of the first one's kind, so
// (.. "n=" 5) is a TypeError, never "n=5": str-concat and str-fmt are the calls that convert. No
// argument changes; an element or value that is a list or dict is the same one, not a copy.
value_t builtin_join(call_args args) {
  if (args.empty())
    throw dsl_error("TypeError",
                    "..: expected a string, list, byte string or dict, and more of that kind");
  const value_t &first = args[0];
  const auto check = [&](bool same, const value_t &v) {
    if (!same)
      throw dsl_error("TypeError", "..: joins strings, lists, byte strings or dicts of one kind, "
                                   "not " +
                                       first.type_name() + " and " + v.type_name() +
                                       ": write (str x) or str-fmt to make text of a value");
  };
  if (std::holds_alternative<std::string>(first.v)) {
    std::size_t size = 0;
    for (const value_t &a : args) {
      const auto *s = std::get_if<std::string>(&a.v);
      check(s != nullptr, a);
      size = s->size() > SIZE_MAX - size ? SIZE_MAX : size + s->size();
    }
    eval_alloc_check(args.context(), size, "..");
    std::string out;
    out.reserve(size);
    for (const value_t &a : args)
      out += std::get<std::string>(a.v);
    return value_t{std::move(out)};
  }
  if (std::holds_alternative<list_ptr>(first.v)) {
    std::size_t count = 0;
    for (const value_t &a : args) {
      check(std::holds_alternative<list_ptr>(a.v), a);
      const std::size_t n = as_list(a, "..").size();
      count = n > SIZE_MAX - count ? SIZE_MAX : count + n;
    }
    eval_alloc_check(args.context(), alloc_bytes(count, sizeof(value_t)), "..");
    std::vector<value_t> out;
    out.reserve(count);
    for (const value_t &a : args) {
      const auto &l = as_list(a, "..");
      out.insert(out.end(), l.begin(), l.end());
    }
    return make_list(std::move(out));
  }
  if (std::holds_alternative<bytes_value>(first.v)) {
    std::size_t size = 0;
    for (const value_t &a : args) {
      const auto *b = std::get_if<bytes_value>(&a.v);
      check(b != nullptr, a);
      size = b->data.size() > SIZE_MAX - size ? SIZE_MAX : size + b->data.size();
    }
    eval_alloc_check(args.context(), size, "..");
    bytes_value out;
    out.data.reserve(size);
    for (const value_t &a : args) {
      const auto &d = std::get<bytes_value>(a.v).data;
      out.data.insert(out.data.end(), d.begin(), d.end());
    }
    return value_t{std::move(out)};
  }
  if (std::holds_alternative<dict_ptr>(first.v)) {
    std::size_t count = 0;
    for (const value_t &a : args) {
      check(std::holds_alternative<dict_ptr>(a.v), a);
      const std::size_t n = as_dict(a, "..").size();
      count = n > SIZE_MAX - count ? SIZE_MAX : count + n;
    }
    eval_alloc_check(args.context(), alloc_bytes(count, sizeof(dict_type::value_type)), "..");
    dict_type out;
    out.reserve(count);
    // Each key's entry in `out`, viewed in the argument it came from (they outlive the call), and
    // the argument that set it: a dict's later duplicate of a key is not what it holds (get-attr
    // reads the first), so only a later argument replaces a value.
    std::unordered_map<std::string_view, std::size_t> entry;
    std::vector<std::size_t> set_by;
    entry.reserve(count);
    set_by.reserve(count);
    for (std::size_t i = 0; i < args.size(); ++i)
      for (const auto &[k, v] : as_dict(args[i], "..")) {
        const auto [it, fresh] = entry.try_emplace(std::string_view(k), out.size());
        if (fresh) {
          out.emplace_back(k, v);
          set_by.push_back(i);
        } else if (set_by[it->second] != i) {
          out[it->second].second = v;
          set_by[it->second] = i;
        }
      }
    return make_dict(std::move(out));
  }
  throw dsl_error("TypeError", "..: joins strings, lists, byte strings or dicts, not " +
                                   first.type_name() +
                                   ": write (str x) or str-fmt to make text of a value");
}

// ---------------------------------------------------------------------------
// Indexing: x[i, j] reads as (at x i j) (docs/STATE_EXEC_GRAMMAR.md, "Indexing")
// ---------------------------------------------------------------------------

// c[k]: a list's element at an int index (as nth), or a dict's entry at a string key (as
// get-attr).
const value_t &index_one(const value_t &c, const value_t &k, const char *name) {
  if (std::holds_alternative<list_ptr>(c.v)) {
    const auto &lst = as_list(c, name);
    const int64_t idx = as_int(k, name);
    if (idx < 0 || static_cast<size_t>(idx) >= lst.size())
      throw dsl_error("IndexError", std::string(name) + ": index " + std::to_string(idx) +
                                        " is out of range for a list of " +
                                        std::to_string(lst.size()));
    return lst[static_cast<size_t>(idx)];
  }
  if (std::holds_alternative<dict_ptr>(c.v)) {
    const std::string &key = as_string(k, name);
    for (const auto &[kk, v] : as_dict(c, name))
      if (kk == key)
        return v;
    throw dsl_error("KeyError", std::string(name) + ": key '" + key + "' not found");
  }
  throw dsl_error("TypeError", std::string(name) + ": can't index " + c.type_name() +
                                   ": a list takes an int index, a dict a string key");
}

// (at x i j ...): x[i][j]...: each index taken in the container the one before it gave.
value_t builtin_at(std::span<const value_t> args) {
  expect_min(args, 2, "at");
  const value_t *c = &args[0];
  for (std::size_t i = 1; i < args.size(); ++i)
    c = &index_one(*c, args[i], "at");
  return *c;
}

// (set-at x i ... k v): the container x[i]... (as at reaches it) gets v at k, as set-nth sets a
// list's element and set-attr a dict's entry; returns v. (<- (at x i ... k) v) calls it.
value_t builtin_set_at(call_args args) {
  const std::span<const value_t> a = args;
  expect_min(a, 3, "set-at");
  const value_t *c = &a[0];
  for (std::size_t i = 1; i + 2 < a.size(); ++i)
    c = &index_one(*c, a[i], "set-at");
  const std::array<value_t, 3> last{*c, a[a.size() - 2], a.back()};
  if (std::holds_alternative<list_ptr>(c->v))
    return builtin_set_nth(call_args(std::span<const value_t>(last), args.context()));
  if (std::holds_alternative<dict_ptr>(c->v))
    return builtin_set_attr(call_args(std::span<const value_t>(last), args.context()));
  throw dsl_error("TypeError", "set-at: can't index " + c->type_name() +
                                   ": a list takes an int index, a dict a string key");
}

// (incr-at x i ... delta) and (fetch-incr-at x i ... delta): add `delta` to the number at x[i]...
// (as at reaches it) and store the sum there, as set-at does; incr-at returns the sum,
// fetch-incr-at the number that was there. ++x[i] and x[i]++ call them, and so do ++(nth xs i) and
// the rest. An int plus an int stays an int (an overflow is an ArithmeticError); anything but a
// number there is a TypeError.
static value_t add_at(call_args args, const char *who, bool fetch) {
  const std::span<const value_t> a = args;
  expect_min(a, 3, who);
  const value_t old = builtin_at(a.first(a.size() - 1));
  const value_t sum = detail::add_number(old, a.back(), who);
  std::vector<value_t> set(a.begin(), a.end() - 1);
  set.push_back(sum);
  builtin_set_at(call_args(set, args.context()));
  return fetch ? old : sum;
}

value_t builtin_incr_at(call_args args) { return add_at(args, "incr-at", false); }

value_t builtin_fetch_incr_at(call_args args) { return add_at(args, "fetch-incr-at", true); }

value_t builtin_del_attr(std::span<const value_t> args) {
  expect_exact(args, 2, "del-attr");
  auto &d = as_dict_mut(args[0], "del-attr");
  refuse_builtin_class(args[0], d, "del-attr");
  const std::string &key = as_string(args[1], "del-attr");
  for (auto it = d.begin(); it != d.end(); ++it) {
    if (it->first == key) {
      value_t removed = it->second;
      d.erase(it);
      return removed;
    }
  }
  throw dsl_error("KeyError", "del-attr: key '" + key + "' not found");
}

// ---------------------------------------------------------------------------
// OOP
// ---------------------------------------------------------------------------

value_t builtin_send(call_args args) {
  expect_min(args, 2, "send");
  const std::string &method = as_string(args[1], "send");
  auto method_args = args.subspan(2);
  return dispatch_method(args.context(), args[0], method, method_args, /*super=*/false);
}

// ---------------------------------------------------------------------------
// Higher-order
// ---------------------------------------------------------------------------

value_t builtin_apply(call_args args) {
  expect_exact(args, 2, "apply");
  auto &arg_list = as_list(args[1], "apply");
  // A closure runs as the program's own frames; a native function is called here, unless this
  // apply was itself called by a native function, when the evaluator calls it (call_function).
  return call_function(args.context(), args[0], arg_list, "apply");
}

// ---------------------------------------------------------------------------
// Type predicates
// ---------------------------------------------------------------------------

value_t builtin_is_null(std::span<const value_t> args) {
  expect_exact(args, 1, "is-null");
  return value_t{args[0].is_nil()};
}

value_t builtin_is_list(std::span<const value_t> args) {
  expect_exact(args, 1, "is-list");
  return value_t{std::holds_alternative<list_ptr>(args[0].v)};
}

value_t builtin_type_of(std::span<const value_t> args) {
  expect_exact(args, 1, "type-of");
  return value_t{args[0].type_name()};
}

value_t builtin_isinstance(std::span<const value_t> args) {
  expect_exact(args, 2, "isinstance");
  // The class is its constructor (what `Name` is bound to), or its class dict.
  dict_ptr cls = class_of_constructor(args[1]);
  if (!cls)
    if (const auto *d = std::get_if<dict_ptr>(&args[1].v); d && field(args[1], "__name__"))
      cls = *d;
  if (!cls)
    throw dsl_error("TypeError", "isinstance: not a class: " + args[1].type_name());
  return value_t{is_instance(args[0], cls)};
}

// ---------------------------------------------------------------------------
// Exceptions
// ---------------------------------------------------------------------------

value_t builtin_error(std::span<const value_t> args) {
  if (args.empty() || args.size() > 2)
    throw dsl_error("TypeError", "error: expected a message and optional data, got " +
                                     std::to_string(args.size()) + " args");
  const std::string message = std::holds_alternative<std::string>(args[0].v)
                                  ? std::get<std::string>(args[0].v)
                                  : to_string(args[0]);
  throw dsl_exception(make_exception(exception_class("RuntimeError"), message,
                                     args.size() > 1 ? args[1] : nil_value(), "dsl"));
}

// (assert cond [message [data]]): nil when cond is truthy, else raises an AssertionError. The
// message is "assertion failed", or "assertion failed: <message>"; the exception's traceback ends
// at the (assert ...) form, so an uncaught one reports the condition that failed.
value_t builtin_assert(std::span<const value_t> args) {
  if (args.empty() || args.size() > 3)
    throw dsl_error("TypeError",
                    "assert: expected a condition, an optional message and data, got " +
                        std::to_string(args.size()) + " args");
  if (args[0].is_truthy())
    return nil_value();
  std::string message = "assertion failed";
  if (args.size() > 1)
    message +=
        ": " + (std::holds_alternative<std::string>(args[1].v) ? std::get<std::string>(args[1].v)
                                                               : to_string(args[1]));
  throw dsl_exception(make_exception(exception_class("AssertionError"), message,
                                     args.size() > 2 ? args[2] : nil_value(), "dsl"));
}

// ---------------------------------------------------------------------------
// Hashing and secure randomness
// ---------------------------------------------------------------------------

namespace {

// The octets a hash reads: a string's UTF-8 bytes, or a bytes value's.
const std::string &hash_input(std::span<const value_t> args, const char *name) {
  if (args.size() != 1)
    throw dsl_error("TypeError", std::string(name) + ": expected 1 argument, got " +
                                     std::to_string(args.size()));
  if (const auto *s = std::get_if<std::string>(&args[0].v))
    return *s;
  if (const auto *b = std::get_if<bytes_value>(&args[0].v))
    return b->data;
  throw dsl_error("TypeError",
                  std::string(name) + ": expected a string or bytes, got " + args[0].type_name());
}

std::string sha256_of(const std::string &data) {
  return cvc::sha256_hex(reinterpret_cast<const unsigned char *>(data.data()), data.size());
}

// `n` bytes from the operating system's CSPRNG. Throws when it cannot supply them.
std::string os_random_bytes(std::size_t n) {
  std::string out(n, '\0');
#if defined(_WIN32)
  for (std::size_t i = 0; i < n; i += 4) {
    unsigned int word = 0;
    if (rand_s(&word) != 0)
      throw std::runtime_error("random-token: the system's random source failed");
    for (std::size_t k = 0; k < 4 && i + k < n; ++k)
      out[i + k] = static_cast<char>((word >> (8 * k)) & 0xff);
  }
#else
  for (std::size_t i = 0; i < n; i += 256) { // getentropy hands out at most 256 bytes a call
    const std::size_t chunk = std::min<std::size_t>(256, n - i);
    if (getentropy(out.data() + i, chunk) != 0)
      throw std::runtime_error("random-token: the system's random source failed");
  }
#endif
  return out;
}

} // namespace

value_t builtin_sha256_hex(std::span<const value_t> args) {
  return value_t(sha256_of(hash_input(args, "sha256-hex")));
}

value_t builtin_sha256(std::span<const value_t> args) {
  const std::string hex = sha256_of(hash_input(args, "sha256"));
  std::string raw(hex.size() / 2, '\0');
  for (std::size_t i = 0; i < raw.size(); ++i)
    raw[i] = static_cast<char>(std::stoi(hex.substr(2 * i, 2), nullptr, 16));
  return make_bytes(std::move(raw));
}

value_t builtin_random_token(std::span<const value_t> args) {
  if (args.empty() || args.size() > 2)
    throw dsl_error("TypeError", "random-token: expected a byte count and an optional encoding, "
                                 "got " +
                                     std::to_string(args.size()) + " args");
  const auto *n = std::get_if<int64_t>(&args[0].v);
  if (!n)
    throw dsl_error("TypeError",
                    "random-token: the byte count is an integer, not " + args[0].type_name());
  if (*n < 1 || *n > kRandomTokenMaxBytes)
    throw dsl_error("ValueError", "random-token: the byte count is 1.." +
                                      std::to_string(kRandomTokenMaxBytes) + ", not " +
                                      std::to_string(*n));
  std::string encoding = "base64url";
  if (args.size() > 1) {
    const auto *e = std::get_if<std::string>(&args[1].v);
    if (!e)
      throw dsl_error("TypeError",
                      "random-token: the encoding is a string, not " + args[1].type_name());
    encoding = *e;
  }
  if (encoding != "base64url" && encoding != "hex")
    throw dsl_error("ValueError", "random-token: the encoding is \"base64url\" or \"hex\", not \"" +
                                      encoding + "\"");
  const std::string raw = os_random_bytes(static_cast<std::size_t>(*n));
  std::string out;
  if (encoding == "hex") {
    static const char kHex[] = "0123456789abcdef";
    for (unsigned char c : raw) {
      out += kHex[c >> 4];
      out += kHex[c & 0xf];
    }
    return value_t(std::move(out));
  }
  // RFC 4648 §5 base64url, unpadded (as a PKCE verifier is written).
  static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::size_t i = 0;
  for (; i + 3 <= raw.size(); i += 3) {
    const unsigned v = (static_cast<unsigned char>(raw[i]) << 16) |
                       (static_cast<unsigned char>(raw[i + 1]) << 8) |
                       static_cast<unsigned char>(raw[i + 2]);
    for (int k = 18; k >= 0; k -= 6)
      out += kB64[(v >> k) & 0x3f];
  }
  if (const std::size_t rest = raw.size() - i; rest > 0) {
    unsigned v = static_cast<unsigned char>(raw[i]) << 16;
    if (rest == 2)
      v |= static_cast<unsigned char>(raw[i + 1]) << 8;
    out += kB64[(v >> 18) & 0x3f];
    out += kB64[(v >> 12) & 0x3f];
    if (rest == 2)
      out += kB64[(v >> 6) & 0x3f];
  }
  return value_t(std::move(out));
}

// ---------------------------------------------------------------------------
// I/O
// ---------------------------------------------------------------------------

namespace {
// print writes whole lines (td 4.11): the line is made first, outside any lock, then written with
// its newline in one call, holding stdout's own lock (the C library's, which nests, and which
// std::cout's own writes to stdout take too). The lock is held for that write only, never across a
// data job or DSL code, so lines printed from several threads, by any app, never interleave. The C
// library's lock outlives static destruction: a thread can still print then (a daemon Python
// thread inside Exec.run).
// eprint's lines to stderr take stderr's lock the same way.
struct stream_lock {
#ifdef _WIN32
  explicit stream_lock(FILE *f) : f_(f) { _lock_file(f_); }
  ~stream_lock() { _unlock_file(f_); }
#elif defined(__wasi__) && !defined(_REENTRANT)
  // wasip1 is single-threaded and its libc has no stdio locks: no other thread can print.
  explicit stream_lock(FILE *f) : f_(f) {}
  ~stream_lock() {}
#else
  explicit stream_lock(FILE *f) : f_(f) { flockfile(f_); }
  ~stream_lock() { funlockfile(f_); }
#endif
  stream_lock(const stream_lock &) = delete;
  stream_lock &operator=(const stream_lock &) = delete;

private:
  [[maybe_unused]] FILE *f_;
};

// Whether escape_controls would change `line`: a byte below 0x20 or DEL, or any byte of a
// multi-byte sequence (a C1 control or a malformed one may be among them). Plain ASCII text, the
// common line, asks nothing of the OS.
bool may_need_escape(std::string_view line) {
  return std::any_of(line.begin(), line.end(), [](char ch) {
    const auto c = static_cast<unsigned char>(ch);
    return (c < 0x20 && c != '\n' && c != '\t') || c >= 0x7f;
  });
}

} // namespace

value_t print_line(call_args args, print_sink sink) {
  if (std::any_of(args.begin(), args.end(), is_compound)) {
    // The line goes out once all of it is printed. A string prints quoted here, as to_string
    // prints it, so it goes in already printed.
    std::vector<value_t> parts;
    parts.reserve(args.size());
    for (auto &a : args)
      parts.push_back(std::holds_alternative<std::string>(a.v) ? value_t{to_string(a)} : a);
    return run_data_job(args.context(), make_concat_job(std::move(parts), " ", "print"),
                        [sink = std::move(sink)](value_t line) {
                          sink(std::move(std::get<std::string>(line.v)));
                          return nil_value();
                        });
  }
  std::string line;
  for (size_t i = 0; i < args.size(); ++i) {
    if (i > 0)
      line += ' ';
    line += to_string(args[i]);
  }
  sink(std::move(line));
  return nil_value();
}

std::string escape_controls(std::string_view text) {
  constexpr char hex[] = "0123456789abcdef";
  std::string out;
  out.reserve(text.size());
  std::size_t pos = 0;
  while (pos < text.size()) {
    char32_t cp = 0;
    std::size_t len = 1;
    const bool well_formed = utf8::decode(text, pos, cp, len);
    const bool control = cp < 0x20
                             ? !(cp == '\n' || cp == '\t' ||
                                 (cp == '\r' && pos + 1 < text.size() && text[pos + 1] == '\n'))
                             : cp >= 0x7f && cp <= 0x9f;
    if (!well_formed || control) {
      for (std::size_t i = pos; i < pos + len; ++i) {
        const auto c = static_cast<unsigned char>(text[i]);
        out += "\\x";
        out += hex[c >> 4];
        out += hex[c & 0xf];
      }
    } else {
      out.append(text.substr(pos, len));
    }
    pos += len;
  }
  return out;
}

// Whether stdout or stderr is a terminal is asked at each line that needs it (fd_is_terminal): a
// host may redirect a stream while it runs, and nothing is kept between calls.
void print_to_stdout(std::string line, bool raw) {
  if (!raw && may_need_escape(line) && fd_is_terminal(1))
    line = escape_controls(line);
  line += '\n';
  stream_lock lock(stdout);
  std::cout.write(line.data(), static_cast<std::streamsize>(line.size()));
}

void print_to_stderr(std::string line, bool raw) {
  if (!raw && may_need_escape(line) && fd_is_terminal(2))
    line = escape_controls(line);
  line += '\n';
  stream_lock lock(stderr);
  std::cerr.write(line.data(), static_cast<std::streamsize>(line.size()));
  std::cerr.flush(); // unitbuf already, unless a host changed it: a line is whole on arrival
}

native_fn make_print(print_sink sink) {
  return [sink = std::move(sink)](call_args args) { return print_line(args, sink); };
}

value_t builtin_print(call_args args) {
  return print_line(args, [](std::string line) { print_to_stdout(std::move(line)); });
}

value_t builtin_eprint(call_args args) {
  return print_line(args, [](std::string line) { print_to_stderr(std::move(line)); });
}

// ---------------------------------------------------------------------------
// Generators
// ---------------------------------------------------------------------------

value_t builtin_generator(call_args args) {
  expect_exact(args, 1, "generator");
  auto *cp = std::get_if<closure_ptr>(&args[0].v);
  if (!cp || !*cp)
    throw dsl_error("TypeError", "generator: expected closure");
  auto &cls = **cp;
  if (exec_context *cx = args.context(); cx && cx->coverage) [[unlikely]]
    cx->coverage->call(cls); // DSL coverage: its body runs from here, as a call's would

  auto gen = std::make_shared<generator>(cls.env_snapshot ? cls.env_snapshot
                                                          : std::make_shared<environment>());

  // Set up evaluator state to run the closure body
  auto env = environment::extend(cls.env_snapshot);
  // A body of its own: (root) in the generator returns it, and a program may change it.
  gen->state = gen->evaluator.create_state(
      cls.body.size() == 1 ? cls.body[0] : detail::begin_of(cls.body), env);
  gen->state.in_generator = true; // with-lock refuses here (docs/STATE_EXEC_LOCKS.md 5.3)
  gen->state.stats.start();
  track_captured_env(args.context(), env); // bound back where the closure can reach, it is a cycle

  return value_t{std::move(gen)};
}

value_t builtin_next(call_args args) {
  expect_exact(args, 1, "next");
  auto *gp = std::get_if<generator_ptr>(&args[0].v);
  if (!gp || !*gp)
    throw dsl_error("TypeError", "next: expected generator");
  if ((*gp)->native_step) { // range and friends: one cheap value (no evaluator step)
    std::optional<value_t> result;
    if (exec_context *cx = args.context()) {
      result = generator_next(*cx, **gp);
    } else {
      exec_context own;
      result = generator_next(own, **gp);
    }
    return result ? *result : nil_value();
  }
  // A DSL generator's body runs as a job, a slice per step when the process slices.
  return run_data_job(args.context(), make_generator_job(*gp), [](value_t got) {
    const auto &l = *std::get<list_ptr>(got.v);
    return l.empty() ? nil_value() : l.front();
  });
}

value_t builtin_is_generator(std::span<const value_t> args) {
  expect_exact(args, 1, "generator?");
  return value_t{std::holds_alternative<generator_ptr>(args[0].v)};
}

value_t builtin_gen_done(std::span<const value_t> args) {
  expect_exact(args, 1, "gen-done?");
  auto *gp = std::get_if<generator_ptr>(&args[0].v);
  if (!gp || !*gp)
    throw dsl_error("TypeError", "gen-done?: expected generator");
  return value_t{(*gp)->exhausted};
}

value_t builtin_range(std::span<const value_t> args) {
  if (args.size() < 1 || args.size() > 3)
    throw dsl_error("TypeError", "range: expected 1-3 arguments (end) or (start end [step])");

  int64_t start = 0, end = 0, step = 1;
  if (args.size() == 1) {
    if (auto *i = std::get_if<int64_t>(&args[0].v))
      end = *i;
    else
      throw dsl_error("TypeError", "range: expected integer argument");
  } else {
    if (auto *i = std::get_if<int64_t>(&args[0].v))
      start = *i;
    else
      throw dsl_error("TypeError", "range: expected integer start");
    if (auto *i = std::get_if<int64_t>(&args[1].v))
      end = *i;
    else
      throw dsl_error("TypeError", "range: expected integer end");
    if (args.size() == 3) {
      if (auto *i = std::get_if<int64_t>(&args[2].v))
        step = *i;
      else
        throw dsl_error("TypeError", "range: expected integer step");
      if (step == 0)
        throw dsl_error("ValueError", "range: step must be non-zero");
    }
  }

  auto gen = std::make_shared<generator>(std::make_shared<environment>());
  // A named step, which the snapshot codec reads and rebuilds (detail::range_step, MC.5).
  gen->native_step = detail::range_step{start, end, step};

  return value_t{std::move(gen)};
}

value_t builtin_collect(call_args args) {
  expect_exact(args, 1, "collect");
  auto *gp = std::get_if<generator_ptr>(&args[0].v);
  if (!gp || !*gp)
    throw dsl_error("TypeError", "collect: expected generator");
  // Draining a generator is a job: a value (or a step of a DSL generator's body) is a node, so
  // a huge or unbounded one (e.g. (collect (range 0 1e11))) spreads over the process's steps,
  // within its budget, and the allocation limit checks every value kept.
  return run_data_job(args.context(), make_generator_job(*gp, true));
}

// ---------------------------------------------------------------------------
// Logic
// ---------------------------------------------------------------------------

value_t builtin_not(std::span<const value_t> args) {
  expect_exact(args, 1, "not");
  return value_t{!args[0].is_truthy()};
}

value_t builtin_and(std::span<const value_t> args) {
  for (auto &a : args)
    if (!a.is_truthy())
      return false_value();
  return args.empty() ? true_value() : args.back();
}

value_t builtin_or(std::span<const value_t> args) {
  for (auto &a : args)
    if (a.is_truthy())
      return a;
  return false_value();
}

// ---------------------------------------------------------------------------
// Registry
// ---------------------------------------------------------------------------

void builtins::register_fn(environment_ptr env, const std::string &name, native_fn fn) {
  env->set(name, value_t{std::move(fn)});
}

void builtins::mark_path_args(environment_ptr env, const std::string &name, std::uint32_t paths) {
  const value_t *bound = env->lookup(name);
  const native_fn *fn = bound ? std::get_if<native_fn>(&bound->v) : nullptr;
  if (!fn || paths == 0)
    return;
  native_fn marked = with_path_args(*fn, paths); // a copy: set() may replace the binding
  env->set(name, value_t{std::move(marked)});
}

std::optional<std::string> literal_state_path(const value_t &arg) {
  if (const auto *s = std::get_if<std::string>(&arg.v))
    return *s;
  const auto *form = std::get_if<list_ptr>(&arg.v);
  if (!form || !*form || (*form)->size() < 2)
    return std::nullopt;
  const auto *head = std::get_if<symbol>(&(**form)[0].v);
  if (!head || detail::special_form_of(head->name) != detail::special_form::ref)
    return std::nullopt;
  const std::span<const value_t> segments((*form)->data() + 1, (*form)->size() - 1);
  for (const value_t &s : segments)
    if (!std::holds_alternative<std::string>(s.v) && !std::holds_alternative<int64_t>(s.v))
      return std::nullopt;
  return detail::join_state_path(segments, "ref");
}

namespace {
// The name an `@name` parameter binds: `p` is `(ref "name")`, `name` one token that reads as a
// symbol (no dots, not a number, nil or a boolean). Else nothing.
std::optional<std::string> path_param_name(const value_t &p) {
  const auto *form = std::get_if<list_ptr>(&p.v);
  if (!form || !*form || (*form)->size() != 2)
    return std::nullopt;
  const auto *head = std::get_if<symbol>(&(**form)[0].v);
  const auto *name = std::get_if<std::string>(&(**form)[1].v);
  if (!head || detail::special_form_of(head->name) != detail::special_form::ref || !name)
    return std::nullopt;
  return *name;
}

bool symbol_name(std::string_view name) {
  if (name.empty() || name.front() == '@' || name.front() == '~' || name == "nil" ||
      name == "true" || name == "false" || name == "#t" || name == "#f")
    return false;
  for (const char c : name)
    if (c == '.' || std::string_view(" \t\r\n\"'(),;[]{}\\`").find(c) != std::string_view::npos)
      return false;
  return detail::read_token(name, nullptr, nullptr) == detail::token_reading::symbol;
}
} // namespace

void read_closure_params(const value_t &params, const char *form, closure &cls) {
  const auto *pl = std::get_if<list_ptr>(&params.v);
  if (!pl || !*pl)
    return;
  for (const value_t &p : **pl) {
    if (const auto *ps = std::get_if<symbol>(&p.v)) {
      if (ps->name == "&rest")
        cls.variadic = true;
      else
        cls.params.push_back(*ps);
      continue;
    }
    const std::optional<std::string> name = path_param_name(p);
    if (!name)
      throw dsl_error("TypeError", std::string(form) + ": param must be a symbol or @name");
    if (!symbol_name(*name))
      throw dsl_error("TypeError", std::string(form) + ": @" + *name +
                                       ": a path parameter is @ and a name, such as @in");
    if (cls.params.size() >= 31)
      throw dsl_error("TypeError", std::string(form) + ": @" + *name +
                                       ": only the first 31 parameters can take paths");
    cls.path_params |= std::uint32_t{1} << cls.params.size();
    cls.params.push_back(symbol{*name});
  }
  if (cls.variadic && cls.path_params != 0)
    throw dsl_error("TypeError", std::string(form) + ": &rest and @name parameters don't mix");
}

std::uint32_t callee_path_args(const value_t &callee) noexcept {
  if (const auto *fn = std::get_if<native_fn>(&callee.v))
    return path_args_of(*fn);
  if (const auto *cls = std::get_if<closure_ptr>(&callee.v))
    return *cls ? (*cls)->path_params : 0;
  return 0;
}

void check_path_params(const closure &cls, std::span<const value_t> args) {
  if (cls.path_params == 0)
    return;
  for (std::size_t i = 0; i < cls.params.size() && i < args.size(); ++i) {
    if (((cls.path_params >> i) & 1u) == 0)
      continue;
    const std::string at = "@" + cls.params[i].name;
    const auto *path = std::get_if<std::string>(&args[i].v);
    if (!path)
      throw dsl_error("TypeError",
                      at + ": expected a state path (a string), got " + args[i].type_name());
    // A string the tree would read as another path: "" is the scope root, and the walk drops
    // empty and space-padded segments, so an empty key widens @cache.{k} to all of cache.
    if (path->empty())
      throw dsl_error("ValueError", at + ": \"\" is the scope root, not a node's path");
    if (const std::string normal = state::normalize_path(*path); normal != *path)
      throw dsl_error("ValueError",
                      at + ": \"" + *path +
                          "\" is not a well-formed state path (an empty or space-padded " +
                          "segment): the tree would read it as " +
                          (normal.empty() ? std::string("the scope root") : '"' + normal + '"'));
  }
}

namespace {
bool msg_verb(std::string_view name) {
  return name == "msg-send" || name == "msg-recv" || name == "msg-pending" || name == "msg-close" ||
         name == "msg-stats";
}

// Each list in `v` given to `visit`, depth first in source order. The open lists are on a heap
// stack, so any depth the parser accepts is walked.
template <class Visit> void each_list(const value_t &v, Visit &&visit) {
  std::vector<std::pair<const std::vector<value_t> *, std::size_t>> stack;
  const auto enter = [&](const value_t &e) {
    const auto *lp = std::get_if<list_ptr>(&e.v);
    if (!lp || !*lp)
      return;
    // Quoted data is not code: '(msg-send "x" 1) sends nothing and defines nothing.
    const auto *head = (*lp)->empty() ? nullptr : std::get_if<symbol>(&(**lp)[0].v);
    if (head && head->name == "quote")
      return;
    visit(**lp);
    stack.emplace_back(lp->get(), 0);
  };
  enter(v);
  while (!stack.empty()) {
    auto &[elems, next] = stack.back();
    if (next == elems->size()) {
      stack.pop_back();
      continue;
    }
    enter((*elems)[next++]); // may push, invalidating the reference
  }
}
} // namespace

value_t parse_program(const std::string &text) { return make_list(parse_all(text)); }

std::vector<std::vector<std::string>> static_channel_refs(std::span<const value_t> programs) {
  // The defuns with @name parameters, by name (a later one replaces an earlier one).
  struct path_defun {
    const std::vector<value_t> *form;
    std::vector<std::string> params;
    std::uint32_t paths;
  };
  std::unordered_map<std::string, path_defun> defuns;
  for (const value_t &program : programs)
    each_list(program, [&](const std::vector<value_t> &l) {
      const auto *head = l.size() >= 4 ? std::get_if<symbol>(&l[0].v) : nullptr;
      const auto *name = head ? std::get_if<symbol>(&l[1].v) : nullptr;
      if (!name || head->name != "defun")
        return;
      closure c;
      try {
        read_closure_params(l[2], "defun", c);
      } catch (const std::exception &) {
        return; // its error shows when it runs
      }
      if (c.path_params == 0)
        return;
      path_defun d{&l, {}, c.path_params};
      for (const symbol &s : c.params)
        d.params.push_back(s.name);
      defuns.insert_or_assign(name->name, std::move(d));
    });
  // Which of those parameters are channels: the body passes the parameter, as a name, to a msg-*
  // verb's first argument or to another defun's channel parameter. Until nothing changes, so a
  // defun that hands its channel to another is seen however they are ordered.
  std::unordered_map<std::string, std::uint32_t> channels;
  for (bool changed = !defuns.empty(); changed;) {
    changed = false;
    for (const auto &[fname, d] : defuns)
      for (std::size_t i = 0; i < d.params.size(); ++i) {
        std::uint32_t &mask = channels[fname];
        if (((d.paths >> i) & 1u) == 0 || ((mask >> i) & 1u) != 0)
          continue;
        // The parameter by name, or as @{in}: (ref in), which a path place takes as the path.
        const auto names_param = [&](const value_t &a) {
          if (const auto *s = std::get_if<symbol>(&a.v))
            return s->name == d.params[i];
          const auto *l = std::get_if<list_ptr>(&a.v);
          if (!l || !*l || (*l)->size() != 2)
            return false;
          const auto *h = std::get_if<symbol>(&(**l)[0].v);
          const auto *s = std::get_if<symbol>(&(**l)[1].v);
          return h && s && s->name == d.params[i] &&
                 detail::special_form_of(h->name) == detail::special_form::ref;
        };
        bool used = false;
        for (std::size_t b = 3; b < d.form->size() && !used; ++b)
          each_list((*d.form)[b], [&](const std::vector<value_t> &l) {
            const auto *head = !used && l.size() >= 2 ? std::get_if<symbol>(&l[0].v) : nullptr;
            if (!head)
              return;
            if (msg_verb(head->name)) {
              used = names_param(l[1]);
              return;
            }
            const auto callee = channels.find(head->name);
            if (callee != channels.end())
              for (std::size_t j = 1; j < l.size() && j <= 31 && !used; ++j)
                used = ((callee->second >> (j - 1)) & 1u) != 0 && names_param(l[j]);
          });
        if (used) {
          mask |= std::uint32_t{1} << i;
          changed = true;
        }
      }
  }
  std::vector<std::vector<std::string>> out(programs.size());
  for (std::size_t p = 0; p < programs.size(); ++p)
    each_list(programs[p], [&](const std::vector<value_t> &l) {
      const auto *head = l.size() >= 2 ? std::get_if<symbol>(&l[0].v) : nullptr;
      if (!head)
        return;
      if (msg_verb(head->name)) {
        if (std::optional<std::string> s = literal_state_path(l[1]))
          out[p].push_back(std::move(*s)); // "chan" or @chan
        return;
      }
      const auto callee = channels.find(head->name);
      if (callee != channels.end())
        for (std::size_t j = 1; j < l.size() && j <= 31; ++j)
          if (((callee->second >> (j - 1)) & 1u) != 0)
            if (std::optional<std::string> s = literal_state_path(l[j]))
              out[p].push_back(std::move(*s)); // (relay @p.in @p.up f)
    });
  return out;
}

std::vector<std::string> path_param_warnings(std::span<const value_t> programs) {
  std::vector<std::string> out;
  // The parameter list of a (lambda params ...) or (defun name params ...) form, else null.
  const auto params_of = [](const std::vector<value_t> &l) -> const value_t * {
    const auto *head = l.empty() ? nullptr : std::get_if<symbol>(&l[0].v);
    if (head && head->name == "lambda" && l.size() >= 3)
      return &l[1];
    if (head && head->name == "defun" && l.size() >= 4)
      return &l[2];
    return nullptr;
  };
  for (const value_t &program : programs)
    each_list(program, [&](const std::vector<value_t> &fn) {
      const value_t *params = params_of(fn);
      if (!params)
        return;
      closure c;
      try {
        read_closure_params(*params, "defun", c);
      } catch (const std::exception &) {
        return; // its error shows when it runs
      }
      if (c.path_params == 0)
        return;
      const auto *name = std::get_if<symbol>(&fn[1].v);
      const std::string who =
          name && name->name != "lambda" && params != &fn[1] ? name->name : std::string("a lambda");
      std::vector<std::string> said;
      // The body, depth first, past each nested function's parameter list.
      std::vector<std::pair<const std::vector<value_t> *, std::size_t>> stack{
          {&fn, static_cast<std::size_t>(params - fn.data()) + 1}};
      while (!stack.empty()) {
        auto [elems, next] = stack.back();
        if (next == elems->size()) {
          stack.pop_back();
          continue;
        }
        stack.back().second = next + 1;
        const value_t &e = (*elems)[next];
        const auto *lp = std::get_if<list_ptr>(&e.v);
        if (!lp || !*lp)
          continue;
        const std::vector<value_t> &l = **lp;
        const auto *head = l.size() == 2 ? std::get_if<symbol>(&l[0].v) : nullptr;
        const auto *path = head ? std::get_if<std::string>(&l[1].v) : nullptr;
        if (path && detail::special_form_of(head->name) == detail::special_form::ref) {
          for (std::size_t i = 0; i < c.params.size(); ++i) {
            const std::string &p = c.params[i].name;
            if (((c.path_params >> i) & 1u) == 0 || path->compare(0, p.size(), p) != 0 ||
                (path->size() > p.size() && (*path)[p.size()] != '.'))
              continue;
            if (std::find(said.begin(), said.end(), *path) != said.end())
              break;
            said.push_back(*path);
            const std::string rest = path->substr(p.size()); // "" or ".x"
            out.push_back(who + ": @" + *path + " in the body is the state node \"" + *path +
                          "\", not " + (rest.empty() ? "" : "one under ") + "the parameter @" + p +
                          ": write " +
                          (rest.empty() ? p + " for its path, or @{" + p + "} for its node"
                                        : "@{" + p + "}" + rest));
            break;
          }
          continue;
        }
        if (const auto *q = l.empty() ? nullptr : std::get_if<symbol>(&l[0].v);
            q && q->name == "quote")
          continue; // data, not code
        const value_t *inner = params_of(l);
        stack.emplace_back(&l, inner ? static_cast<std::size_t>(inner - l.data()) + 1 : 0);
      }
    });
  return out;
}

environment_ptr builtins::make_default_environment() {
  auto env = std::make_shared<environment>();
  // The stdlib modules (string.*, bytes.*, math.*, collections.*) are reached through a frozen
  // stdlib scope of the environment's own (frozen_builtins shares one per app), not bound here.
  env->outer = stdlib_registry::make_scope();

  // Arithmetic
  register_fn(env, "+", builtin_add);
  register_fn(env, "-", builtin_sub);
  register_fn(env, "*", builtin_mul);
  register_fn(env, "/", builtin_div);
  register_fn(env, "%", builtin_mod);

  // Bits
  register_fn(env, "bit-and", builtin_bit_and);
  register_fn(env, "bit-or", builtin_bit_or);
  register_fn(env, "bit-xor", builtin_bit_xor);
  register_fn(env, "bit-not", builtin_bit_not);
  register_fn(env, "shift-left", builtin_shift_left);
  register_fn(env, "shift-right", builtin_shift_right);
  // C's spellings of the same (Joe, 2026-12-20). In clew they are infix as well.
  register_fn(env, "&", builtin_bit_and);
  register_fn(env, "|", builtin_bit_or);
  register_fn(env, "^", builtin_bit_xor);
  register_fn(env, "~", builtin_bit_not);
  register_fn(env, "<<", builtin_shift_left);
  register_fn(env, ">>", builtin_shift_right);

  // Comparison
  register_fn(env, "<", builtin_lt);
  register_fn(env, ">", builtin_gt);
  register_fn(env, "<=", builtin_le);
  register_fn(env, ">=", builtin_ge);
  register_fn(env, "=", builtin_eq);
  register_fn(env, "==", builtin_eq); // C's spelling
  register_fn(env, "!=", builtin_ne);

  // String / conversion
  register_fn(env, "str-concat", builtin_str_concat);
  register_fn(env, "str-fmt", builtin_str_fmt);
  register_fn(env, "str", builtin_str);
  register_fn(env, "url-encode", builtin_url_encode);
  register_fn(env, "url-decode", builtin_url_decode);
  register_fn(env, "json-parse", builtin_json_parse);
  register_fn(env, "json-encode", builtin_json_encode);
  register_fn(env, "parse", builtin_parse); // DSL text as code (parse_text.cpp)
  register_fn(env, "unparse", builtin_unparse); // code as DSL text (printer.cpp)
  register_fn(env, "int", builtin_int);
  register_fn(env, "float", builtin_float);
  register_fn(env, "bool", builtin_bool);
  register_fn(env, "is-int", builtin_is_int);
  register_fn(env, "is-float", builtin_is_float);
  register_fn(env, "is-string", builtin_is_string);
  register_fn(env, "is-bytes", builtin_is_bytes);

  // List
  register_fn(env, "list", builtin_list);
  register_fn(env, "car", builtin_car);
  register_fn(env, "cdr", builtin_cdr);
  register_fn(env, "cons", builtin_cons);
  register_fn(env, "nth", builtin_nth);
  register_fn(env, "set-nth", builtin_set_nth);
  register_fn(env, "length", builtin_length);
  register_fn(env, "..", builtin_join);
  register_fn(env, "append", builtin_append);
  register_fn(env, "slice", builtin_slice);
  register_fn(env, "del-nth", builtin_del_nth);

  // Dict
  register_fn(env, "dict", builtin_dict);
  register_fn(env, "get-attr", builtin_get_attr);
  register_fn(env, "set-attr", builtin_set_attr);

  // Indexing: x[i] is (at x i)
  register_fn(env, "at", builtin_at);
  register_fn(env, "set-at", builtin_set_at);
  register_fn(env, "incr-at", builtin_incr_at);
  register_fn(env, "fetch-incr-at", builtin_fetch_incr_at);
  register_fn(env, "del-attr", builtin_del_attr);

  // OOP
  register_fn(env, "send", builtin_send);

  // Higher-order
  register_fn(env, "apply", builtin_apply);

  // Type predicates
  register_fn(env, "is-null", builtin_is_null);
  register_fn(env, "is-list", builtin_is_list);
  register_fn(env, "type-of", builtin_type_of);
  register_fn(env, "isinstance", builtin_isinstance);

  // Exceptions: the built-in classes, and (error message [data])
  register_exception_classes(env);
  register_fn(env, "error", builtin_error);
  register_fn(env, "assert", builtin_assert);

  // Hashing and secure randomness
  register_fn(env, "sha256", builtin_sha256);
  register_fn(env, "sha256-hex", builtin_sha256_hex);
  register_fn(env, "random-token", builtin_random_token);

  // Generators
  register_fn(env, "generator", builtin_generator);
  register_fn(env, "next", builtin_next);
  register_fn(env, "generator?", builtin_is_generator);
  register_fn(env, "gen-done?", builtin_gen_done);
  register_fn(env, "range", builtin_range);
  register_fn(env, "collect", builtin_collect);

  // I/O
  register_fn(env, "print", builtin_print);
  register_fn(env, "eprint", builtin_eprint);

  // Logic
  register_fn(env, "not", builtin_not);
  register_fn(env, "and", builtin_and);
  register_fn(env, "or", builtin_or);
  register_fn(env, "&&", builtin_and);
  register_fn(env, "||", builtin_or);

  return env;
}

namespace {
// An app's frozen builtins: built at the first call for the app, then never written again.
struct frozen_builtins_slot {
  static constexpr const char *app_slot = "cvc.state_exec.frozen_builtins";
  std::once_flag once;
  environment_ptr scope;
};
} // namespace

environment_ptr frozen_builtins(cvc::app &app) {
  // Its natives are free functions safe on any thread: print takes stdout's lock, generator, next
  // and collect reach the bound registry and the step's data scope, math.random the bound stream
  // (td 4.2, B16).
  frozen_builtins_slot &s = app.slot<frozen_builtins_slot>();
  std::call_once(s.once, [&s] {
    environment_ptr env = builtins::make_default_environment();
    env->frozen = true;
    s.scope = std::move(env);
  });
  return s.scope;
}

} // namespace cvc::state_exec
