#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/generator.h>
#include <cvc/state/state_exec/parser.h>              // parse_error
#include <cvc/state/state_exec/stackless_evaluator.h> // parse with eval
#include <cvc/state/state_exec/types.h>
#include <gtest/gtest.h>
#include <limits>
#include <random>

using namespace cvc::state_exec;

class BuiltinsTest : public ::testing::Test {
protected:
  environment_ptr env;
  void SetUp() override { env = builtins::make_default_environment(); }

  // call() wraps the brace-init-list → std::span conversion
  value_t call(const std::string &name, std::vector<value_t> args) {
    auto *val = env->lookup(name);
    EXPECT_NE(val, nullptr) << "built-in '" << name << "' not found";
    auto &fn = std::get<native_fn>(val->v);
    return fn(args);
  }
};

// ─── Arithmetic ────────────────────────────────────────────────────────────

TEST_F(BuiltinsTest, AddIntegers) {
  EXPECT_EQ(std::get<int64_t>(call("+", {int64_t{2}, int64_t{3}, int64_t{5}}).v), 10);
}

TEST_F(BuiltinsTest, AddMixed) {
  EXPECT_DOUBLE_EQ(std::get<double>(call("+", {int64_t{2}, 3.5}).v), 5.5);
}

TEST_F(BuiltinsTest, AddEmpty) { EXPECT_EQ(std::get<int64_t>(call("+", {}).v), 0); }

TEST_F(BuiltinsTest, AddFlattensList) {
  auto lst = make_list({value_t{int64_t{10}}, value_t{int64_t{20}}});
  EXPECT_EQ(std::get<int64_t>(call("+", {int64_t{5}, lst}).v), 35);
}

TEST_F(BuiltinsTest, SubUnary) { EXPECT_EQ(std::get<int64_t>(call("-", {int64_t{7}}).v), -7); }

TEST_F(BuiltinsTest, SubMultiple) {
  EXPECT_EQ(std::get<int64_t>(call("-", {int64_t{10}, int64_t{3}, int64_t{2}}).v), 5);
}

TEST_F(BuiltinsTest, MulIntegers) {
  EXPECT_EQ(std::get<int64_t>(call("*", {int64_t{3}, int64_t{4}}).v), 12);
}

TEST_F(BuiltinsTest, DivProducesDouble) {
  EXPECT_DOUBLE_EQ(std::get<double>(call("/", {int64_t{10}, int64_t{4}}).v), 2.5);
}

TEST_F(BuiltinsTest, DivByZeroThrows) {
  EXPECT_THROW(call("/", {int64_t{1}, int64_t{0}}), std::runtime_error);
}

TEST_F(BuiltinsTest, ModIntegers) {
  EXPECT_EQ(std::get<int64_t>(call("%", {int64_t{10}, int64_t{3}}).v), 1);
}

// ─── Bits ──────────────────────────────────────────────────────────────────

TEST_F(BuiltinsTest, BitAndOrXorFoldFromTheLeft) {
  EXPECT_EQ(std::get<int64_t>(call("bit-and", {int64_t{0b1100}, int64_t{0b1010}}).v), 0b1000);
  EXPECT_EQ(std::get<int64_t>(call("bit-or", {int64_t{0b1100}, int64_t{0b1010}}).v), 0b1110);
  EXPECT_EQ(std::get<int64_t>(call("bit-xor", {int64_t{0b1100}, int64_t{0b1010}}).v), 0b0110);
  EXPECT_EQ(std::get<int64_t>(call("bit-xor", {int64_t{0xFF}, int64_t{0x0F}, int64_t{0x01}}).v),
            0xF1);
  // ints are 64-bit two's complement
  EXPECT_EQ(std::get<int64_t>(call("bit-and", {int64_t{-1}, int64_t{0xFF}}).v), 0xFF);
  EXPECT_EQ(std::get<int64_t>(call("bit-not", {int64_t{0}}).v), -1);
}

TEST_F(BuiltinsTest, BitOpsTakeIntsOnly) {
  try {
    call("bit-xor", {int64_t{1}, 1.5});
    FAIL() << "a float was taken";
  } catch (const dsl_error &e) {
    EXPECT_EQ(e.class_name(), "TypeError");
  }
  EXPECT_THROW(call("bit-and", {int64_t{1}}), std::runtime_error); // two or more
  EXPECT_THROW(call("bit-not", {value_t{std::string("1")}}), std::runtime_error);
}

TEST_F(BuiltinsTest, Shifts) {
  EXPECT_EQ(std::get<int64_t>(call("shift-left", {int64_t{1}, int64_t{4}}).v), 16);
  EXPECT_EQ(std::get<int64_t>(call("shift-right", {int64_t{0xF0}, int64_t{4}}).v), 0x0F);
  // the bits past 64 dropped; the sign kept going down (rounded toward minus infinity)
  EXPECT_EQ(std::get<int64_t>(call("shift-left", {int64_t{3}, int64_t{63}}).v), INT64_MIN);
  EXPECT_EQ(std::get<int64_t>(call("shift-right", {int64_t{-1}, int64_t{63}}).v), -1);
  EXPECT_EQ(std::get<int64_t>(call("shift-right", {int64_t{-5}, int64_t{1}}).v), -3);
  for (int64_t n : {int64_t{-1}, int64_t{64}}) {
    try {
      call("shift-left", {int64_t{1}, n});
      FAIL() << "shift " << n << " was taken";
    } catch (const dsl_error &e) {
      EXPECT_EQ(e.class_name(), "ValueError");
    }
  }
}

// The NMDC $Lock -> $Key step these were added for: XOR with the byte before, then the nibbles
// swapped.
TEST_F(BuiltinsTest, BitsComputeANibbleSwappedXor) {
  const int64_t a = 0x45, b = 0x58; // 'E', 'X'
  const int64_t x = std::get<int64_t>(call("bit-xor", {a, b}).v);
  const int64_t hi = std::get<int64_t>(
      call("bit-and", {std::get<int64_t>(call("shift-left", {x, int64_t{4}}).v), int64_t{0xF0}}).v);
  const int64_t lo = std::get<int64_t>(call("shift-right", {x, int64_t{4}}).v);
  EXPECT_EQ(std::get<int64_t>(call("bit-or", {hi, lo}).v), 0xD1); // 0x1D, its nibbles swapped
}

// C's spellings (Joe, 2026-12-20) are the same functions as the long names.
TEST_F(BuiltinsTest, TheCSpellingsAreTheBitFunctions) {
  const std::pair<const char *, const char *> same[] = {
      {"&", "bit-and"},      {"|", "bit-or"}, {"^", "bit-xor"}, {"<<", "shift-left"},
      {">>", "shift-right"}, {"==", "="},     {"&&", "and"},    {"||", "or"}};
  for (const auto &[c, name] : same)
    EXPECT_EQ(to_string(call(c, {int64_t{12}, int64_t{3}})),
              to_string(call(name, {int64_t{12}, int64_t{3}})))
        << c;
  EXPECT_EQ(std::get<int64_t>(call("~", {int64_t{5}}).v),
            std::get<int64_t>(call("bit-not", {int64_t{5}}).v));
  EXPECT_EQ(std::get<int64_t>(call("<<", {int64_t{1}, int64_t{4}}).v), 16);
  EXPECT_EQ(std::get<int64_t>(call("~", {int64_t{0}}).v), -1);
  EXPECT_TRUE(std::get<bool>(call("==", {int64_t{2}, int64_t{2}}).v));
  EXPECT_FALSE(std::get<bool>(call("==", {int64_t{2}, 2.0}).v)) << "as =: an int is never a float";
}

// (at x i j ...) is x[i][j]: a list by an int index, a dict by a string key.
TEST_F(BuiltinsTest, AtIndexesListsAndDicts) {
  const value_t row = make_list({value_t{int64_t{10}}, value_t{int64_t{20}}});
  EXPECT_EQ(std::get<int64_t>(call("at", {row, int64_t{1}}).v), 20);
  const value_t grid = make_list({row, row});
  EXPECT_EQ(std::get<int64_t>(call("at", {grid, int64_t{1}, int64_t{0}}).v), 10);
  const value_t cfg = call("dict", {std::string("w"), int64_t{640}});
  EXPECT_EQ(std::get<int64_t>(call("at", {cfg, std::string("w")}).v), 640);
  const auto class_of = [&](std::vector<value_t> args) {
    try {
      call("at", std::move(args));
    } catch (const dsl_error &e) {
      return e.class_name();
    }
    return std::string("no error");
  };
  EXPECT_EQ(class_of({row, int64_t{2}}), "IndexError");
  EXPECT_EQ(class_of({row, int64_t{-1}}), "IndexError");
  EXPECT_EQ(class_of({cfg, std::string("h")}), "KeyError");
  EXPECT_EQ(class_of({row, std::string("w")}), "TypeError");
  EXPECT_EQ(class_of({cfg, int64_t{0}}), "TypeError");
  EXPECT_EQ(class_of({int64_t{5}, int64_t{0}}), "TypeError");
  EXPECT_THROW(call("at", {row}), std::runtime_error); // an index or more
}

// (set-at x i ... k v) sets the last index in what the others reach, as set-nth or set-attr.
TEST_F(BuiltinsTest, SetAtSetsTheLastIndex) {
  const value_t row = make_list({value_t{int64_t{1}}, value_t{int64_t{2}}});
  const value_t grid = make_list({row});
  EXPECT_EQ(std::get<int64_t>(call("set-at", {grid, int64_t{0}, int64_t{1}, int64_t{9}}).v), 9);
  EXPECT_EQ(to_string(grid), "((1 9))");
  const value_t cfg = call("dict", {});
  call("set-at", {cfg, std::string("w"), int64_t{640}});
  EXPECT_EQ(std::get<int64_t>(call("at", {cfg, std::string("w")}).v), 640);
  EXPECT_THROW(call("set-at", {row, int64_t{5}, int64_t{0}}), std::runtime_error);
  EXPECT_THROW(call("set-at", {int64_t{5}, int64_t{0}, int64_t{0}}), std::runtime_error);
  EXPECT_THROW(call("set-at", {row, int64_t{0}}), std::runtime_error); // an index and a value
}

// ─── Comparison ────────────────────────────────────────────────────────────

TEST_F(BuiltinsTest, LessThan) {
  EXPECT_TRUE(std::get<bool>(call("<", {int64_t{1}, int64_t{2}}).v));
  EXPECT_FALSE(std::get<bool>(call("<", {int64_t{2}, int64_t{1}}).v));
}

TEST_F(BuiltinsTest, GreaterThan) {
  EXPECT_TRUE(std::get<bool>(call(">", {int64_t{5}, int64_t{3}}).v));
}

TEST_F(BuiltinsTest, LessEqual) {
  EXPECT_TRUE(std::get<bool>(call("<=", {int64_t{3}, int64_t{3}}).v));
}

// The comparisons go by exact values. As doubles, 2^53 and 2^53 + 1 are one number, and so are
// INT64_MAX and 2^63.0.
TEST_F(BuiltinsTest, TwoIntsCompareExactlyPast2To53) {
  auto is = [&](const char *op, int64_t a, int64_t b) {
    return std::get<bool>(call(op, {a, b}).v);
  };
  const int64_t two53 = 9007199254740992, max = std::numeric_limits<int64_t>::max();
  EXPECT_TRUE(is("<", two53, two53 + 1));
  EXPECT_FALSE(is(">", two53, two53 + 1));
  EXPECT_FALSE(is(">=", two53, two53 + 1));
  EXPECT_TRUE(is("<=", two53, two53 + 1));
  EXPECT_TRUE(is(">", two53 + 1, two53));
  EXPECT_TRUE(is("<", max - 1, max));
  EXPECT_TRUE(is("<=", two53, two53));
  EXPECT_TRUE(is(">=", two53, two53));
  EXPECT_FALSE(is("<", two53, two53));
}

TEST_F(BuiltinsTest, AnIntAndAFloatCompareExactly) {
  auto is = [&](const char *op, value_t a, value_t b) {
    return std::get<bool>(call(op, {std::move(a), std::move(b)}).v);
  };
  const int64_t two53 = 9007199254740992;
  const double two53f = 9007199254740992.0, two63f = 9223372036854775808.0;
  const double inf = std::numeric_limits<double>::infinity();
  const int64_t max = std::numeric_limits<int64_t>::max(),
                min = std::numeric_limits<int64_t>::min();
  // 2^53 + 1 is above 2^53.0, which equals 2^53.
  EXPECT_TRUE(is(">", two53 + 1, two53f));
  EXPECT_FALSE(is("<=", two53 + 1, two53f));
  EXPECT_TRUE(is("<", two53f, two53 + 1));
  EXPECT_FALSE(is(">=", two53f, two53 + 1));
  EXPECT_TRUE(is("<=", two53, two53f));
  EXPECT_TRUE(is(">=", two53, two53f));
  EXPECT_FALSE(is("<", two53, two53f));
  EXPECT_FALSE(is(">", two53f, two53));
  // Every int64 is below 2^63.0; INT64_MIN equals -2^63.0.
  EXPECT_TRUE(is("<", max, two63f));
  EXPECT_TRUE(is(">", two63f, max));
  EXPECT_TRUE(is("<=", min, -two63f));
  EXPECT_TRUE(is(">=", min, -two63f));
  EXPECT_FALSE(is("<", -two63f, min));
  EXPECT_TRUE(is("<", max, inf));
  EXPECT_TRUE(is(">", min, -inf));
  // A fraction decides between an int and a float with the same whole part.
  EXPECT_TRUE(is("<", int64_t{2}, 2.5));
  EXPECT_TRUE(is(">", int64_t{3}, 2.5));
  EXPECT_TRUE(is(">", int64_t{-2}, -2.5));
  EXPECT_TRUE(is("<", int64_t{-3}, -2.5));
  EXPECT_TRUE(is("<", 1.5, 2.5));
}

TEST_F(BuiltinsTest, NaNComparesFalseEveryWay) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  for (const char *op : {"<", ">", "<=", ">="}) {
    EXPECT_FALSE(std::get<bool>(call(op, {int64_t{1}, nan}).v)) << op;
    EXPECT_FALSE(std::get<bool>(call(op, {nan, int64_t{1}}).v)) << op;
    EXPECT_FALSE(std::get<bool>(call(op, {1.0, nan}).v)) << op;
    EXPECT_FALSE(std::get<bool>(call(op, {nan, nan}).v)) << op;
  }
}

TEST_F(BuiltinsTest, ComparingANonNumberIsATypeError) {
  for (const char *op : {"<", ">", "<=", ">="}) {
    for (const auto &[a, b] : {std::pair<value_t, value_t>{std::string("a"), int64_t{1}},
                               std::pair<value_t, value_t>{2.5, std::string("b")}}) {
      try {
        call(op, {a, b});
        ADD_FAILURE() << op << " did not throw";
      } catch (const dsl_error &e) {
        EXPECT_EQ(e.class_name(), "TypeError") << op;
      }
    }
  }
}

TEST_F(BuiltinsTest, Equality) {
  EXPECT_TRUE(std::get<bool>(call("=", {int64_t{42}, int64_t{42}}).v));
  EXPECT_FALSE(std::get<bool>(call("=", {int64_t{1}, int64_t{2}}).v));
}

TEST_F(BuiltinsTest, NotEqual) {
  EXPECT_TRUE(std::get<bool>(call("!=", {int64_t{1}, int64_t{2}}).v));
}

// ─── String ────────────────────────────────────────────────────────────────

TEST_F(BuiltinsTest, StrConcat) {
  EXPECT_EQ(
      std::get<std::string>(
          call("str-concat", {std::string("hello"), std::string(" "), std::string("world")}).v),
      "hello world");
}

TEST_F(BuiltinsTest, Str) { EXPECT_EQ(std::get<std::string>(call("str", {int64_t{42}}).v), "42"); }

TEST_F(BuiltinsTest, StrOfAStringIsTheString) {
  // Until 2026-12 (str "abc") was "\"abc\"", and a quote inside wasn't escaped.
  EXPECT_EQ(std::get<std::string>(call("str", {std::string("abc")}).v), "abc");
  EXPECT_EQ(std::get<std::string>(call("str", {std::string("a\"b")}).v), "a\"b");
  EXPECT_EQ(std::get<std::string>(call("str", {std::string("")}).v), "");
  // A list's strings still print quoted, as print shows them.
  EXPECT_EQ(std::get<std::string>(call("str", {make_list({value_t{std::string("a")}})}).v),
            "(\"a\")");
  EXPECT_EQ(std::get<std::string>(call("str", {value_t{}}).v), "nil");
  EXPECT_EQ(std::get<std::string>(call("str", {true}).v), "#t");
  EXPECT_EQ(std::get<std::string>(call("str", {false}).v), "#f");
}

// (T (str x)) is x for each scalar type T: int, float, bool and string.
TEST_F(BuiltinsTest, StrRoundTripsThroughEachCast) {
  for (const int64_t n : {int64_t{0}, int64_t{42}, int64_t{-7}, std::numeric_limits<int64_t>::max(),
                          std::numeric_limits<int64_t>::min()})
    EXPECT_EQ(std::get<int64_t>(call("int", {call("str", {n})}).v), n) << n;
  for (const double d :
       {0.0, 0.1, 2.0, -2.5e-8, 1e21, 1234567.5, 1.0 / 3, 5e-324,
        std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()})
    EXPECT_EQ(std::get<double>(call("float", {call("str", {d})}).v), d) << d;
  EXPECT_TRUE(std::isnan(std::get<double>(
      call("float", {call("str", {std::numeric_limits<double>::quiet_NaN()})}).v)));
  for (const bool b : {true, false})
    EXPECT_EQ(std::get<bool>(call("bool", {call("str", {b})}).v), b) << b;
  for (const char *t : {"", "abc", "a \"b\"", "#f", "  spaced  "})
    EXPECT_EQ(std::get<std::string>(call("str", {call("str", {std::string(t)})}).v), t) << t;
}

TEST_F(BuiltinsTest, StrFmtPutsItsArgumentsAtTheirMarkers) {
  const auto fmt = [&](std::vector<value_t> args) {
    return std::get<std::string>(call("str-fmt", std::move(args)).v);
  };
  EXPECT_EQ(fmt({std::string("%0 of %1 (%2%%)"), int64_t{3}, int64_t{4}, int64_t{75}}),
            "3 of 4 (75%)");
  // Each argument as str writes it: a string as its text, a float in its shortest form.
  EXPECT_EQ(fmt({std::string("%1, %0"), std::string("Ada"), std::string("Lovelace")}),
            "Lovelace, Ada");
  EXPECT_EQ(fmt({std::string("[%0]"), 0.1 + 0.2}), "[0.30000000000000004]");
  EXPECT_EQ(fmt({std::string("%0|%0"), true}), "#t|#t");
  EXPECT_EQ(fmt({std::string("%0"), make_list({value_t{int64_t{1}}, value_t{std::string("x")}})}),
            "(1 \"x\")");
  // A % with no digit after it stays as written; %% is one %.
  EXPECT_EQ(fmt({std::string("50% done, 100%")}), "50% done, 100%");
  EXPECT_EQ(fmt({std::string("%%0 is %0"), int64_t{9}}), "%0 is 9");
  EXPECT_EQ(fmt({std::string("")}), "");
  EXPECT_EQ(fmt({std::string("no markers"), int64_t{1}}), "no markers");
  // Several digits name one argument.
  std::vector<value_t> eleven{std::string("%10%1")};
  for (int64_t i = 0; i < 11; ++i)
    eleven.emplace_back(i);
  EXPECT_EQ(fmt(eleven), "101");
}

TEST_F(BuiltinsTest, StrFmtRefusesAMarkerWithNoArgumentAndANonStringFormat) {
  const auto why = [&](std::vector<value_t> args) {
    try {
      call("str-fmt", std::move(args));
    } catch (const std::exception &e) {
      return std::string(e.what());
    }
    return std::string("no error");
  };
  EXPECT_NE(why({std::string("%0 and %2"), int64_t{1}, int64_t{2}}).find("%2 names argument 2"),
            std::string::npos);
  EXPECT_NE(why({std::string("%0")}).find("0 were given"), std::string::npos);
  EXPECT_NE(why({int64_t{5}}).find("must be a string"), std::string::npos);
  EXPECT_NE(why({}).find("str-fmt"), std::string::npos);
}

TEST_F(BuiltinsTest, StrWritesAFloatInItsShortestRoundTripForm) {
  // A float prints as the shortest text that reads back as it, not six significant digits:
  // (str 1234567.5) was "1.23457e+06".
  const auto str = [&](value_t v) { return std::get<std::string>(call("str", {v}).v); };
  EXPECT_EQ(str(1234567.5), "1234567.5");
  EXPECT_EQ(str(0.1 + 0.2), "0.30000000000000004");
  EXPECT_EQ(str(0.1), "0.1");
  EXPECT_EQ(str(1e21), "1e+21");
  // A whole float prints as an integer's digits, as before and as state-set stores it.
  EXPECT_EQ(str(2.0), "2");
  EXPECT_EQ(str(-0.0), "-0");
  for (const double d : {1.0 / 3, 6.02214076e23, 5e-324, 123456789.123, -2.5e-8})
    EXPECT_EQ(std::strtod(str(d).c_str(), nullptr), d) << d;
  // A list's floats, and a float str-concat joins.
  EXPECT_EQ(str(make_list({value_t{1234567.5}, value_t{0.1 + 0.2}})),
            "(1234567.5 0.30000000000000004)");
  EXPECT_EQ(std::get<std::string>(call("str-concat", {std::string("SCRIP "), 1234567.5}).v),
            "SCRIP 1234567.5");
}

// ─── Type Conversion ───────────────────────────────────────────────────────

TEST_F(BuiltinsTest, IntFromString) {
  EXPECT_EQ(std::get<int64_t>(call("int", {std::string("123")}).v), 123);
}

TEST_F(BuiltinsTest, IntFromNegativeString) {
  EXPECT_EQ(std::get<int64_t>(call("int", {std::string("-42")}).v), -42);
}

TEST_F(BuiltinsTest, IntFromDouble) { EXPECT_EQ(std::get<int64_t>(call("int", {3.7}).v), 3); }

TEST_F(BuiltinsTest, IntFromBool) {
  EXPECT_EQ(std::get<int64_t>(call("int", {true}).v), 1);
  EXPECT_EQ(std::get<int64_t>(call("int", {false}).v), 0);
}

TEST_F(BuiltinsTest, IntFromInt) { EXPECT_EQ(std::get<int64_t>(call("int", {int64_t{99}}).v), 99); }

TEST_F(BuiltinsTest, IntBadStringThrows) {
  EXPECT_THROW(call("int", {std::string("abc")}), std::runtime_error);
}

// (int s) and (float s) read the whole text, but for spaces around it, in the reader's number
// syntax; leading zeros are decimal.
TEST_F(BuiltinsTest, IntAndFloatReadTheReadersNumbers) {
  const auto i = [&](const char *t) { return std::get<int64_t>(call("int", {std::string(t)}).v); };
  const auto f = [&](const char *t) { return std::get<double>(call("float", {std::string(t)}).v); };
  EXPECT_EQ(i("0xFF"), 255);
  EXPECT_EQ(i("-0x10"), -16);
  EXPECT_EQ(i("0o17"), 15);
  EXPECT_EQ(i("0b101"), 5);
  EXPECT_EQ(i("08"), 8); // a date's or a time's part: decimal, as Python's int("08")
  EXPECT_EQ(i("-007"), -7);
  EXPECT_EQ(i("+5"), 5);
  EXPECT_EQ(i(" 42\n"), 42);
  EXPECT_EQ(i("2.5"), 2); // as (int 2.5)
  EXPECT_EQ(i("-2.5"), -2);
  EXPECT_EQ(i("1e3"), 1000);
  EXPECT_EQ(f("0x10"), 16.0);
  EXPECT_EQ(f("1e3"), 1000.0);
  EXPECT_EQ(f("  2.5 "), 2.5);
  EXPECT_EQ(f("017"), 17.0);
  EXPECT_EQ(f("-inf"), -std::numeric_limits<double>::infinity());
  EXPECT_TRUE(std::isnan(f("nan")));
}

TEST_F(BuiltinsTest, IntAndFloatRefuseTextThatIsntAllANumber) {
  // Until 2026-12 they read what they could: (int "12abc") was 12, (int "0xFF") 0.
  for (const char *t : {"12abc", "", "   ", "0xZZ", "1 2", "abc", "0x", "--1", "1.5.2"}) {
    EXPECT_THROW(call("int", {std::string(t)}), std::runtime_error) << t;
    EXPECT_THROW(call("float", {std::string(t)}), std::runtime_error) << t;
  }
  try {
    call("int", {std::string("0xZZ")});
    ADD_FAILURE() << "no error";
  } catch (const std::exception &e) {
    EXPECT_NE(std::string(e.what()).find("\"0xZZ\""), std::string::npos) << e.what();
  }
}

TEST_F(BuiltinsTest, IntRefusesAFloatOutsideItsRange) {
  // The C++ cast is undefined there; it was used as is until 2026-12.
  for (const double d : {std::numeric_limits<double>::quiet_NaN(),
                         std::numeric_limits<double>::infinity(), 1e19, -1e19})
    EXPECT_THROW(call("int", {d}), std::runtime_error) << d;
  EXPECT_THROW(call("int", {std::string("1e30")}), std::runtime_error);
  EXPECT_EQ(std::get<int64_t>(call("int", {-9223372036854775808.0}).v),
            std::numeric_limits<int64_t>::min());
}

TEST_F(BuiltinsTest, FloatFromString) {
  EXPECT_DOUBLE_EQ(std::get<double>(call("float", {std::string("3.14")}).v), 3.14);
}

TEST_F(BuiltinsTest, FloatFromInt) {
  EXPECT_DOUBLE_EQ(std::get<double>(call("float", {int64_t{5}}).v), 5.0);
}

TEST_F(BuiltinsTest, FloatFromBool) {
  EXPECT_DOUBLE_EQ(std::get<double>(call("float", {true}).v), 1.0);
}

TEST_F(BuiltinsTest, FloatFromDouble) {
  EXPECT_DOUBLE_EQ(std::get<double>(call("float", {2.5}).v), 2.5);
}

TEST_F(BuiltinsTest, FloatBadStringThrows) {
  EXPECT_THROW(call("float", {std::string("xyz")}), std::runtime_error);
}

TEST_F(BuiltinsTest, IsInt) {
  EXPECT_TRUE(std::get<bool>(call("is-int", {int64_t{5}}).v));
  EXPECT_FALSE(std::get<bool>(call("is-int", {3.14}).v));
  EXPECT_FALSE(std::get<bool>(call("is-int", {std::string("5")}).v));
}

TEST_F(BuiltinsTest, IsFloat) {
  EXPECT_TRUE(std::get<bool>(call("is-float", {2.5}).v));
  EXPECT_FALSE(std::get<bool>(call("is-float", {int64_t{5}}).v));
}

TEST_F(BuiltinsTest, IsString) {
  EXPECT_TRUE(std::get<bool>(call("is-string", {std::string("hi")}).v));
  EXPECT_FALSE(std::get<bool>(call("is-string", {int64_t{5}}).v));
}

// ─── List ──────────────────────────────────────────────────────────────────

TEST_F(BuiltinsTest, ListCreate) {
  auto r = call("list", {int64_t{1}, int64_t{2}, int64_t{3}});
  auto &lst = *std::get<list_ptr>(r.v);
  EXPECT_EQ(lst.size(), 3u);
  EXPECT_EQ(std::get<int64_t>(lst[0].v), 1);
}

TEST_F(BuiltinsTest, CarCdr) {
  auto lst = make_list({value_t{int64_t{10}}, value_t{int64_t{20}}, value_t{int64_t{30}}});
  EXPECT_EQ(std::get<int64_t>(call("car", {lst}).v), 10);
  auto tail = call("cdr", {lst});
  auto &tail_list = *std::get<list_ptr>(tail.v);
  ASSERT_EQ(tail_list.size(), 2u);
  EXPECT_EQ(std::get<int64_t>(tail_list[0].v), 20);
}

TEST_F(BuiltinsTest, Cons) {
  auto lst = make_list({value_t{int64_t{2}}, value_t{int64_t{3}}});
  auto r = call("cons", {int64_t{1}, lst});
  auto &result = *std::get<list_ptr>(r.v);
  ASSERT_EQ(result.size(), 3u);
  EXPECT_EQ(std::get<int64_t>(result[0].v), 1);
}

TEST_F(BuiltinsTest, Nth) {
  auto lst = make_list({value_t{int64_t{10}}, value_t{int64_t{20}}, value_t{int64_t{30}}});
  EXPECT_EQ(std::get<int64_t>(call("nth", {lst, int64_t{1}}).v), 20);
}

TEST_F(BuiltinsTest, SetNth) {
  auto lst = make_list({value_t{int64_t{10}}, value_t{int64_t{20}}});
  call("set-nth", {lst, int64_t{0}, int64_t{99}});
  EXPECT_EQ(std::get<int64_t>((*std::get<list_ptr>(lst.v))[0].v), 99);
}

TEST_F(BuiltinsTest, Length) {
  auto lst = make_list({value_t{int64_t{1}}, value_t{int64_t{2}}});
  EXPECT_EQ(std::get<int64_t>(call("length", {lst}).v), 2);
}

TEST_F(BuiltinsTest, LengthString) {
  EXPECT_EQ(std::get<int64_t>(call("length", {std::string("hello")}).v), 5);
}

TEST_F(BuiltinsTest, Append) {
  auto lst = make_list({value_t{int64_t{1}}});
  call("append", {lst, int64_t{2}});
  EXPECT_EQ(std::get<list_ptr>(lst.v)->size(), 2u);
}

TEST_F(BuiltinsTest, Slice) {
  auto lst = make_list(
      {value_t{int64_t{10}}, value_t{int64_t{20}}, value_t{int64_t{30}}, value_t{int64_t{40}}});
  auto r = call("slice", {lst, int64_t{1}, int64_t{3}});
  auto &sl = *std::get<list_ptr>(r.v);
  ASSERT_EQ(sl.size(), 2u);
  EXPECT_EQ(std::get<int64_t>(sl[0].v), 20);
  EXPECT_EQ(std::get<int64_t>(sl[1].v), 30);
}

TEST_F(BuiltinsTest, DelNth) {
  auto lst = make_list({value_t{int64_t{10}}, value_t{int64_t{20}}, value_t{int64_t{30}}});
  auto removed = call("del-nth", {lst, int64_t{1}});
  EXPECT_EQ(std::get<int64_t>(removed.v), 20);
  EXPECT_EQ(std::get<list_ptr>(lst.v)->size(), 2u);
}

// ─── Dict ──────────────────────────────────────────────────────────────────

TEST_F(BuiltinsTest, DictCreate) {
  auto r = call("dict", {std::string("a"), int64_t{1}, std::string("b"), int64_t{2}});
  auto &d = *std::get<dict_ptr>(r.v);
  EXPECT_EQ(d.size(), 2u);
}

TEST_F(BuiltinsTest, GetSetAttr) {
  auto obj = call("dict", {std::string("x"), int64_t{10}});
  EXPECT_EQ(std::get<int64_t>(call("get-attr", {obj, std::string("x")}).v), 10);
  call("set-attr", {obj, std::string("x"), int64_t{99}});
  EXPECT_EQ(std::get<int64_t>(call("get-attr", {obj, std::string("x")}).v), 99);
}

TEST_F(BuiltinsTest, DelAttr) {
  auto obj = call("dict", {std::string("a"), int64_t{1}, std::string("b"), int64_t{2}});
  auto removed = call("del-attr", {obj, std::string("a")});
  EXPECT_EQ(std::get<int64_t>(removed.v), 1);
  EXPECT_EQ(std::get<dict_ptr>(obj.v)->size(), 1u);
}

// ─── Type predicates ───────────────────────────────────────────────────────

TEST_F(BuiltinsTest, IsNull) {
  EXPECT_TRUE(std::get<bool>(call("is-null", {nil_value()}).v));
  EXPECT_FALSE(std::get<bool>(call("is-null", {int64_t{1}}).v));
}

TEST_F(BuiltinsTest, IsList) {
  auto lst = make_list({value_t{int64_t{1}}});
  EXPECT_TRUE(std::get<bool>(call("is-list", {lst}).v));
  EXPECT_FALSE(std::get<bool>(call("is-list", {int64_t{1}}).v));
}

TEST_F(BuiltinsTest, TypeOf) {
  EXPECT_EQ(std::get<std::string>(call("type-of", {int64_t{1}}).v), "int");
  EXPECT_EQ(std::get<std::string>(call("type-of", {nil_value()}).v), "nil");
}

// ─── Logic ─────────────────────────────────────────────────────────────────

TEST_F(BuiltinsTest, Not) {
  EXPECT_TRUE(std::get<bool>(call("not", {nil_value()}).v));
  EXPECT_FALSE(std::get<bool>(call("not", {true_value()}).v));
}

TEST_F(BuiltinsTest, And) {
  EXPECT_EQ(std::get<int64_t>(call("and", {true_value(), int64_t{42}}).v), 42);
  EXPECT_FALSE(std::get<bool>(call("and", {true_value(), false_value()}).v));
}

TEST_F(BuiltinsTest, Or) {
  EXPECT_EQ(std::get<int64_t>(call("or", {false_value(), int64_t{42}}).v), 42);
}

// ─── Higher-order ──────────────────────────────────────────────────────────

TEST_F(BuiltinsTest, Apply) {
  auto *add_val = env->lookup("+");
  auto add_fn = std::get<native_fn>(add_val->v);
  auto args_list = make_list({value_t{int64_t{1}}, value_t{int64_t{2}}, value_t{int64_t{3}}});
  auto r = call("apply", {value_t{native_fn{add_fn}}, args_list});
  EXPECT_EQ(std::get<int64_t>(r.v), 6);
}

// ─── Environment ───────────────────────────────────────────────────────────

TEST_F(BuiltinsTest, DefaultEnvironmentHasAllBuiltins) {
  std::vector<std::string> expected = {
      "+",       "-",          "*",           "/",       "%",          "<",         ">",
      "<=",      ">=",         "=",           "!=",      "str-concat", "str",       "list",
      "str-fmt", "car",        "cdr",         "cons",    "nth",        "set-nth",   "length",
      "append",  "slice",      "del-nth",     "dict",    "get-attr",   "set-attr",  "del-attr",
      "send",    "apply",      "is-null",     "is-list", "type-of",    "print",     "not",
      "and",     "or",         "generator",   "next",    "generator?", "gen-done?", "range",
      "collect", "json-parse", "json-encode", "parse",   "unparse",    "eprint",
  };
  for (auto &name : expected) {
    EXPECT_NE(env->lookup(name), nullptr) << "missing: " << name;
  }
}

// ─── Generator builtins ────────────────────────────────────────────────────

TEST_F(BuiltinsTest, RangeCreatesGenerator) {
  auto r = call("range", {int64_t{5}});
  EXPECT_TRUE(std::holds_alternative<generator_ptr>(r.v));
}

TEST_F(BuiltinsTest, RangeCollect) {
  auto gen = call("range", {int64_t{4}});
  auto result = call("collect", {gen});
  auto *lst = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(lst, nullptr);
  ASSERT_EQ((*lst)->size(), 4u);
  EXPECT_EQ(std::get<int64_t>((**lst)[0].v), 0);
  EXPECT_EQ(std::get<int64_t>((**lst)[1].v), 1);
  EXPECT_EQ(std::get<int64_t>((**lst)[2].v), 2);
  EXPECT_EQ(std::get<int64_t>((**lst)[3].v), 3);
}

TEST_F(BuiltinsTest, RangeStartEnd) {
  auto gen = call("range", {int64_t{2}, int64_t{6}});
  auto result = call("collect", {gen});
  auto *lst = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(lst, nullptr);
  ASSERT_EQ((*lst)->size(), 4u);
  EXPECT_EQ(std::get<int64_t>((**lst)[0].v), 2);
  EXPECT_EQ(std::get<int64_t>((**lst)[3].v), 5);
}

TEST_F(BuiltinsTest, RangeWithStep) {
  auto gen = call("range", {int64_t{0}, int64_t{10}, int64_t{3}});
  auto result = call("collect", {gen});
  auto *lst = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(lst, nullptr);
  ASSERT_EQ((*lst)->size(), 4u); // 0 3 6 9
  EXPECT_EQ(std::get<int64_t>((**lst)[0].v), 0);
  EXPECT_EQ(std::get<int64_t>((**lst)[3].v), 9);
}

TEST_F(BuiltinsTest, RangeNegativeStep) {
  auto gen = call("range", {int64_t{5}, int64_t{0}, int64_t{-1}});
  auto result = call("collect", {gen});
  auto *lst = std::get_if<list_ptr>(&result.v);
  ASSERT_NE(lst, nullptr);
  ASSERT_EQ((*lst)->size(), 5u); // 5 4 3 2 1
  EXPECT_EQ(std::get<int64_t>((**lst)[0].v), 5);
  EXPECT_EQ(std::get<int64_t>((**lst)[4].v), 1);
}

TEST_F(BuiltinsTest, RangeZeroStepThrows) {
  EXPECT_THROW(call("range", {int64_t{0}, int64_t{5}, int64_t{0}}), std::runtime_error);
}

TEST_F(BuiltinsTest, NextOnExhaustedGeneratorReturnsNil) {
  auto gen = call("range", {int64_t{1}});
  auto v1 = call("next", {gen});
  EXPECT_EQ(std::get<int64_t>(v1.v), 0);
  auto v2 = call("next", {gen});
  EXPECT_TRUE(v2.is_nil());
  // Calling next again after exhaustion still returns nil
  auto v3 = call("next", {gen});
  EXPECT_TRUE(v3.is_nil());
}

TEST_F(BuiltinsTest, GeneratorPredicate) {
  auto gen = call("range", {int64_t{5}});
  auto r = call("generator?", {gen});
  EXPECT_TRUE(std::get<bool>(r.v));
  // Non-generator
  auto r2 = call("generator?", {int64_t{42}});
  EXPECT_FALSE(std::get<bool>(r2.v));
}

TEST_F(BuiltinsTest, GenDonePredicate) {
  auto gen = call("range", {int64_t{1}});
  EXPECT_FALSE(std::get<bool>(call("gen-done?", {gen}).v));
  call("next", {gen}); // yields 0
  call("next", {gen}); // exhausts
  EXPECT_TRUE(std::get<bool>(call("gen-done?", {gen}).v));
}

TEST_F(BuiltinsTest, TypeOfGenerator) {
  auto gen = call("range", {int64_t{3}});
  auto r = call("type-of", {gen});
  EXPECT_EQ(std::get<std::string>(r.v), "generator");
}

// ─── URL encoding ──────────────────────────────────────────────────────────

TEST_F(BuiltinsTest, UrlEncodeUnreservedPassesThrough) {
  EXPECT_EQ(std::get<std::string>(call("url-encode", {std::string("aZ0-_.~")}).v), "aZ0-_.~");
}

TEST_F(BuiltinsTest, UrlEncodeEscapesReservedAndSpace) {
  // space -> %20 (not '+'), and reserved delimiters are percent-escaped with uppercase hex
  EXPECT_EQ(std::get<std::string>(call("url-encode", {std::string("a b&c=d/e?f")}).v),
            "a%20b%26c%3Dd%2Fe%3Ff");
}

TEST_F(BuiltinsTest, UrlEncodeStringifiesNonString) {
  EXPECT_EQ(std::get<std::string>(call("url-encode", {int64_t{42}}).v), "42");
}

TEST_F(BuiltinsTest, UrlDecodeReversesPercentAndPlus) {
  EXPECT_EQ(std::get<std::string>(call("url-decode", {std::string("a%20b%26c")}).v), "a b&c");
  EXPECT_EQ(std::get<std::string>(call("url-decode", {std::string("a+b")}).v), "a b"); // form '+'
}

TEST_F(BuiltinsTest, UrlDecodeKeepsMalformedEscapeLiterally) {
  // a lone '%' or a truncated escape is preserved verbatim, never dropped
  EXPECT_EQ(std::get<std::string>(call("url-decode", {std::string("100%")}).v), "100%");
  EXPECT_EQ(std::get<std::string>(call("url-decode", {std::string("%zz")}).v), "%zz");
}

TEST_F(BuiltinsTest, UrlEncodeDecodeRoundTripsBytes) {
  // every byte value survives an encode -> decode round trip
  std::string all;
  for (int c = 1; c < 256; ++c)
    all.push_back(static_cast<char>(c));
  const value_t enc = call("url-encode", {all});
  const value_t dec = call("url-decode", {std::get<std::string>(enc.v)});
  EXPECT_EQ(std::get<std::string>(dec.v), all);
}

// ─── JSON ──────────────────────────────────────────────────────────────────

class JsonBuiltinsTest : public BuiltinsTest {
protected:
  value_t parse(const std::string &text) { return call("json-parse", {text}); }
  std::string text_of(const std::string &json) { return std::get<std::string>(parse(json).v); }
  std::string encode(const value_t &v) { return std::get<std::string>(call("json-encode", {v}).v); }
  std::string encode(const value_t &v, const value_t &indent) {
    return std::get<std::string>(call("json-encode", {v, indent}).v);
  }
  // The dsl_error `fn` throws: its class and message, with `line`/`col` fields as "L:C".
  template <class F> std::string error_of(F fn) {
    try {
      fn();
    } catch (const dsl_error &e) {
      std::string where;
      for (const auto &[k, v] : e.fields())
        if (k == "line")
          where = std::to_string(std::get<int64_t>(v.v)) + where;
        else if (k == "col")
          where += ":" + std::to_string(std::get<int64_t>(v.v));
      return e.class_name() + (where.empty() ? "" : " " + where) + " " + e.what();
    }
    return "no error";
  }
  std::string parse_error(const std::string &text) {
    return error_of([&] { parse(text); });
  }
};

value_t member(const value_t &dict, const std::string &key) {
  const auto &d = *std::get<dict_ptr>(dict.v);
  for (const auto &[k, v] : d)
    if (k == key)
      return v;
  ADD_FAILURE() << "no key " << key;
  return nil_value();
}

TEST_F(JsonBuiltinsTest, ParsesEveryKindOfValue) {
  const value_t v = parse(R"( {"s": "x", "i": -7, "f": 1.5, "t": true, "F": false, "n": null,
                 "a": [1, [2], {}], "o": {"k": []}} )");
  const auto &d = *std::get<dict_ptr>(v.v);
  std::vector<std::string> keys;
  for (const auto &[k, e] : d)
    keys.push_back(k);
  EXPECT_EQ(keys, (std::vector<std::string>{"s", "i", "f", "t", "F", "n", "a", "o"})); // in order
  EXPECT_EQ(std::get<std::string>(member(v, "s").v), "x");
  EXPECT_EQ(std::get<int64_t>(member(v, "i").v), -7);
  EXPECT_DOUBLE_EQ(std::get<double>(member(v, "f").v), 1.5);
  EXPECT_TRUE(std::get<bool>(member(v, "t").v));
  EXPECT_FALSE(std::get<bool>(member(v, "F").v)); // the bool false, not nil
  EXPECT_TRUE(member(v, "n").is_nil());
  EXPECT_TRUE(values_equal(
      member(v, "a"),
      make_list({value_t{int64_t{1}}, make_list({value_t{int64_t{2}}}), make_dict()})));
  EXPECT_TRUE(values_equal(member(v, "o"), make_dict({{"k", make_list()}})));
  EXPECT_EQ(std::get<std::string>(parse("\"top\"").v), "top"); // any value can be the document
  EXPECT_EQ(std::get<int64_t>(parse(" 42 ").v), 42);
  EXPECT_TRUE(parse("null").is_nil());
}

TEST_F(JsonBuiltinsTest, NumbersWithoutFractionOrExponentAreInts) {
  EXPECT_EQ(std::get<int64_t>(parse("0").v), 0);
  EXPECT_EQ(std::get<int64_t>(parse("-0").v), 0);
  EXPECT_DOUBLE_EQ(std::get<double>(parse("1.0").v), 1.0);
  EXPECT_DOUBLE_EQ(std::get<double>(parse("1e2").v), 100.0);
  EXPECT_DOUBLE_EQ(std::get<double>(parse("-12.5E-1").v), -1.25);
  EXPECT_DOUBLE_EQ(std::get<double>(parse("2e+3").v), 2000.0);
}

TEST_F(JsonBuiltinsTest, IntegersPast64BitsAreFloats) {
  EXPECT_EQ(std::get<int64_t>(parse("9223372036854775807").v), std::numeric_limits<int64_t>::max());
  EXPECT_EQ(std::get<int64_t>(parse("-9223372036854775808").v),
            std::numeric_limits<int64_t>::min());
  EXPECT_DOUBLE_EQ(std::get<double>(parse("9223372036854775808").v), 9223372036854775808.0);
  EXPECT_DOUBLE_EQ(std::get<double>(parse("-9223372036854775809").v), -9223372036854775808.0);
  EXPECT_DOUBLE_EQ(std::get<double>(parse("123456789012345678901234567890").v),
                   1.2345678901234568e29);
  EXPECT_NE(
      parse_error("1e999").find("ValueError 1:1 json-parse: line 1, column 1: number out of range"),
      std::string::npos)
      << parse_error("1e999");
  EXPECT_DOUBLE_EQ(std::get<double>(parse("1e-999").v), 0.0); // underflow is 0
}

TEST_F(JsonBuiltinsTest, ARepeatedKeyKeepsItsPlaceAndTakesTheLastValue) {
  const value_t v = parse(R"({"a": 1, "b": 2, "a": 3})");
  EXPECT_TRUE(values_equal(v, make_dict({{"a", value_t{int64_t{3}}}, {"b", value_t{int64_t{2}}}})));
  // Past 16 keys the lookup is indexed; same rule.
  std::string text = "{";
  for (int i = 0; i < 40; ++i)
    text += "\"k" + std::to_string(i) + "\": " + std::to_string(i) + ", ";
  text += "\"k3\": \"again\", \"k39\": null}";
  const value_t big = parse(text);
  const auto &d = *std::get<dict_ptr>(big.v);
  ASSERT_EQ(d.size(), 40u);
  EXPECT_EQ(d[3].first, "k3");
  EXPECT_EQ(std::get<std::string>(d[3].second.v), "again");
  EXPECT_TRUE(d[39].second.is_nil());
  EXPECT_EQ(std::get<int64_t>(d[38].second.v), 38);
}

// The JSON texts are named constants: MSVC's preprocessor misreads a raw string with \" in it
// inside a macro's arguments (C2017).
TEST_F(JsonBuiltinsTest, StringEscapesAndUnicode) {
  const std::string simple = R"("\"\\\/\b\f\n\r\t")";
  const std::string unicode = R"("\u0041\u00e9\u20AC\ud83d\ude00")";
  const std::string nul = R"("\u0000")";
  const std::string key = R"({"\u00e9t\u00e9": 1})";
  EXPECT_EQ(text_of(simple), "\"\\/\b\f\n\r\t");
  EXPECT_EQ(text_of(unicode), "A\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
  // Raw UTF-8 passes through as it is.
  EXPECT_EQ(text_of("\"\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80\""),
            "\xC3\xA9\xE2\x82\xAC\xF0\x9F\x98\x80");
  EXPECT_EQ(text_of(nul), std::string(1, '\0'));
  // Keys are strings like any other.
  const value_t keyed = parse(key);
  EXPECT_TRUE(values_equal(keyed, make_dict({{"\xC3\xA9t\xC3\xA9", value_t{int64_t{1}}}})));
}

TEST_F(JsonBuiltinsTest, InvalidUtf8AndLoneSurrogatesBecomeTheReplacementCharacter) {
  const std::string fffd = "\xEF\xBF\xBD";
  EXPECT_EQ(std::get<std::string>(parse("\"a\xFF"
                                        "b\"")
                                      .v),
            "a" + fffd + "b");
  EXPECT_EQ(std::get<std::string>(parse("\"\xE2\x82\"").v), fffd + fffd); // truncated: a byte each
  const std::string high = R"("\ud83d")", high_then_x = R"("\ud83dx")", low = R"("\ude00")",
                    high_then_a = R"("\ud83d\u0041")", high_then_pair = R"("\ud83d\ud83d\ude00")";
  EXPECT_EQ(text_of(high), fffd); // a truncated emoji
  EXPECT_EQ(text_of(high_then_x), fffd + "x");
  EXPECT_EQ(text_of(low), fffd);
  EXPECT_EQ(text_of(high_then_a), fffd + "A");
  EXPECT_EQ(text_of(high_then_pair), fffd + "\xF0\x9F\x98\x80");
}

TEST_F(JsonBuiltinsTest, MalformedTextIsAValueErrorWithItsLineAndColumn) {
  EXPECT_EQ(parse_error("{\n  \"a\": tru\n}"),
            "ValueError 2:8 json-parse: line 2, column 8: expected a value");
  // Columns count code points.
  EXPECT_EQ(parse_error("[\"\xC3\xA9\xC3\xA9\", x]"),
            "ValueError 1:8 json-parse: line 1, column 8: expected a value");
  const std::pair<const char *, const char *> cases[] = {
      {"", "1:1 json-parse: line 1, column 1: expected a value"},
      {"   ", "expected a value"},
      {"[", "expected a value"},
      {"[1,]", "1:4 json-parse: line 1, column 4: expected a value"},
      {"[1 2]", "expected ',' or ']'"},
      {"{\"a\" 1}", "expected ':'"},
      {"{\"a\": 1,}", "expected a string key"},
      {"{1: 2}", "expected a string key or '}'"},
      {"{\"a\": 1", "expected ',' or '}'"},
      {"01", "unexpected text after the value"},
      {"[1]x", "unexpected text after the value"},
      {"1.", "invalid number"},
      {"-", "invalid number"},
      {"1e", "invalid number"},
      {".5", "expected a value"},
      {"+1", "expected a value"},
      {"NaN", "expected a value"},
      {"nul", "expected a value"},
      {"\"abc", "1:1 json-parse: line 1, column 1: unterminated string"},
      {"\"a\nb\"", "control character in a string"},
      {"\"\\x\"", "1:2 json-parse: line 1, column 2: invalid escape"},
      {"\"\\u12\"", "invalid \\u escape"},
      {"[\"\\", "unterminated string"},
  };
  for (const auto &[text, want] : cases) {
    const std::string got = parse_error(text);
    EXPECT_EQ(got.rfind("ValueError ", 0), 0u) << "'" << text << "': " << got;
    EXPECT_NE(got.find(want), std::string::npos) << "'" << text << "': " << got;
  }
}

TEST_F(JsonBuiltinsTest, NestingIsCapped) {
  const auto nested = [](std::size_t n) { return std::string(n, '[') + std::string(n, ']'); };
  value_t v = parse(nested(kJsonMaxDepth));
  for (std::size_t i = 1; i < kJsonMaxDepth; ++i)
    v = std::get<list_ptr>(v.v)->at(0);
  EXPECT_TRUE(std::get<list_ptr>(v.v)->empty());
  EXPECT_NE(parse_error(nested(kJsonMaxDepth + 1)).find("nested deeper than 512 levels"),
            std::string::npos);
  // A deep document is refused without recursion, however deep it claims to be.
  EXPECT_NE(parse_error(std::string(1000000, '[')).find("nested deeper than 512 levels"),
            std::string::npos);
  std::string objects;
  for (std::size_t i = 0; i <= kJsonMaxDepth; ++i)
    objects += "{\"a\":";
  EXPECT_NE(parse_error(objects).find("nested deeper"), std::string::npos);
}

TEST_F(JsonBuiltinsTest, ParseTakesBytesAndNothingElse) {
  EXPECT_TRUE(
      values_equal(call("json-parse", {make_bytes("[1]")}), make_list({value_t{int64_t{1}}})));
  EXPECT_EQ(error_of([&] { call("json-parse", {value_t{int64_t{1}}}); }).rfind("TypeError", 0), 0u);
  EXPECT_EQ(error_of([&] { call("json-parse", {}); }).rfind("TypeError", 0), 0u);
}

TEST_F(JsonBuiltinsTest, EncodesCompactlyInDictOrder) {
  const value_t v = make_dict({{"s", value_t{std::string("x\"y")}},
                               {"i", value_t{int64_t{-7}}},
                               {"f", value_t{1.5}},
                               {"whole", value_t{2.0}},
                               {"t", value_t{true}},
                               {"F", value_t{false}},
                               {"n", nil_value()},
                               {"a", make_list({value_t{int64_t{1}}, make_list(), make_dict()})},
                               {"b", make_dict({{"k", value_t{std::string("v")}}})}});
  const std::string want = R"({"s":"x\"y","i":-7,"f":1.5,"whole":2.0,"t":true,"F":false,"n":null,)"
                           R"("a":[1,[],{}],"b":{"k":"v"}})";
  EXPECT_EQ(encode(v), want);
  EXPECT_EQ(encode(nil_value()), "null");
  EXPECT_EQ(encode(value_t{std::string("")}), "\"\"");
}

TEST_F(JsonBuiltinsTest, EncodesIndented) {
  const value_t v = make_dict({{"a", make_list({value_t{int64_t{1}}, make_dict()})},
                               {"b", make_dict({{"c", nil_value()}})},
                               {"d", make_list()}});
  EXPECT_EQ(encode(v, value_t{true}), "{\n"
                                      "  \"a\": [\n"
                                      "    1,\n"
                                      "    {}\n"
                                      "  ],\n"
                                      "  \"b\": {\n"
                                      "    \"c\": null\n"
                                      "  },\n"
                                      "  \"d\": []\n"
                                      "}");
  EXPECT_EQ(encode(make_list({value_t{int64_t{1}}}), value_t{int64_t{4}}), "[\n    1\n]");
  EXPECT_EQ(encode(v, value_t{int64_t{0}}), encode(v));
  EXPECT_EQ(encode(v, nil_value()), encode(v));
  EXPECT_EQ(encode(value_t{int64_t{5}}, value_t{true}), "5");
}

TEST_F(JsonBuiltinsTest, EncodesStringsWithTheEscapesJsonNeeds) {
  const std::string escaped = R"("q\" b\\ s/ \b\f\n\r\t\u0001\u001f)"
                              "\x7f\"";
  EXPECT_EQ(encode(value_t{std::string("q\" b\\ s/ \b\f\n\r\t\x01\x1f\x7f")}), escaped);
  EXPECT_EQ(encode(value_t{std::string("\xC3\xA9\xF0\x9F\x98\x80")}),
            "\"\xC3\xA9\xF0\x9F\x98\x80\"");
  const std::string nul = R"("\u0000")";
  EXPECT_EQ(encode(value_t{std::string(1, '\0')}), nul);
}

TEST_F(JsonBuiltinsTest, FloatsEncodeInTheirShortestRoundTripForm) {
  EXPECT_EQ(encode(value_t{0.1}), "0.1");
  EXPECT_EQ(encode(value_t{1.0}), "1.0");
  EXPECT_EQ(encode(value_t{-0.0}), "-0.0");
  EXPECT_EQ(encode(value_t{100.0}), "100.0");
  for (double d : {0.1, 1.0 / 3.0, 1e300, -1e-300, 5e-324, 1e21, 1e-7, 123456789.125,
                   std::numeric_limits<double>::max()}) {
    const value_t back = parse(encode(value_t{d}));
    ASSERT_TRUE(std::holds_alternative<double>(back.v)) << encode(value_t{d});
    EXPECT_EQ(std::get<double>(back.v), d) << encode(value_t{d});
  }
}

TEST_F(JsonBuiltinsTest, WhatJsonCantHoldIsAnError) {
  const auto encode_error = [&](const value_t &v) { return error_of([&] { encode(v); }); };
  EXPECT_EQ(encode_error(value_t{symbol{"x"}}).rfind("TypeError", 0), 0u);
  EXPECT_EQ(encode_error(*env->lookup("+")).rfind("TypeError", 0), 0u);
  EXPECT_EQ(encode_error(make_list({make_bytes("\x01")})).rfind("TypeError", 0), 0u)
      << encode_error(make_list({make_bytes("\x01")}));
  EXPECT_EQ(encode_error(value_t{std::nan("")}).rfind("ValueError", 0), 0u);
  EXPECT_EQ(encode_error(value_t{std::numeric_limits<double>::infinity()}).rfind("ValueError", 0),
            0u);
  EXPECT_NE(encode_error(value_t{std::string("\xFF")}).find("isn't UTF-8"), std::string::npos);
  EXPECT_NE(encode_error(make_dict({{"\xFF", nil_value()}})).find("isn't UTF-8"),
            std::string::npos);
  // A list that holds itself is an error; one list held twice is not.
  value_t self = make_list({value_t{int64_t{1}}});
  std::get<list_ptr>(self.v)->push_back(self);
  EXPECT_NE(encode_error(self).find("a list that contains itself"), std::string::npos);
  std::get<list_ptr>(self.v)->pop_back(); // break the cycle
  const value_t shared = make_list({value_t{int64_t{1}}});
  EXPECT_EQ(encode(make_list({shared, shared})), "[[1],[1]]");
  // As deep as json-parse reads, and no deeper.
  value_t deep = make_list();
  for (std::size_t i = 1; i < kJsonMaxDepth; ++i)
    deep = make_list({deep});
  EXPECT_EQ(encode(deep), std::string(kJsonMaxDepth, '[') + std::string(kJsonMaxDepth, ']'));
  EXPECT_NE(encode_error(make_list({deep})).find("nested deeper than 512"), std::string::npos);
  // The indent.
  const value_t one = value_t{int64_t{1}};
  EXPECT_EQ(error_of([&] { encode(one, value_t{int64_t{-1}}); }).rfind("ValueError", 0), 0u);
  EXPECT_EQ(error_of([&] { encode(one, value_t{int64_t{11}}); }).rfind("ValueError", 0), 0u);
  EXPECT_EQ(error_of([&] { encode(one, value_t{std::string("2")}); }).rfind("TypeError", 0), 0u);
  EXPECT_EQ(error_of([&] { call("json-encode", {}); }).rfind("TypeError", 0), 0u);
}

TEST_F(JsonBuiltinsTest, RoundTrips) {
  const value_t v = make_dict(
      {{"name", value_t{std::string("caf\xC3\xA9 \xF0\x9F\x98\x80 \"q\"\n")}},
       {"ints", make_list({value_t{std::numeric_limits<int64_t>::min()}, value_t{int64_t{0}},
                           value_t{std::numeric_limits<int64_t>::max()}})},
       {"floats", make_list({value_t{0.5}, value_t{-2.0}, value_t{6.02e23}})},
       {"flags", make_list({value_t{true}, value_t{false}, nil_value()})},
       {"nested", make_dict({{"a", make_list({make_dict({{"b", make_list()}})})}})},
       {"", value_t{std::string("empty key")}}});
  for (const value_t &indent : {nil_value(), value_t{true}, value_t{int64_t{3}}}) {
    const value_t back = parse(encode(v, indent));
    EXPECT_TRUE(values_equal(back, v)) << to_string(back);
    // -2.0 stays a float (values_equal would take the int -2 as equal).
    EXPECT_TRUE(
        std::holds_alternative<double>(std::get<list_ptr>(member(back, "floats").v)->at(1).v));
  }
  // Compact text comes back as it was.
  const std::string text = R"({"b":[1,2.5,"\u0001",{"c":null}],"a":true,"e":"\u00e9"})";
  EXPECT_EQ(encode(parse(text)),
            "{\"b\":[1,2.5,\"\\u0001\",{\"c\":null}],\"a\":true,\"e\":\"\xC3\xA9\"}");
  EXPECT_EQ(encode(parse(encode(parse(text)))), encode(parse(text)));
}

TEST_F(JsonBuiltinsTest, MangledTextParsesOrIsAValueErrorAndWhatParsesRoundTrips) {
  // Documents get JSON from outside: no input may crash the parser or escape as anything but a
  // ValueError, and whatever it reads, json-encode writes back as the same value.
  const std::string seed = R"({"a": [1, -2.5e3, "x\u00e9\ud83d\ude00\n", true, false, null],)"
                           R"( "b": {"c": {}, "d": [[], [0]]}, "\"k\"": 12345678901234567890})";
  const std::string alphabet = "{}[]\",:\\/ \n\tu0123456789abcdefABCDEF.eE+-truefalsn\x80\xC3\xFF";
  std::mt19937 rng(20261029);
  int parsed = 0;
  for (int round = 0; round < 3000; ++round) {
    std::string text = seed;
    const int edits = 1 + static_cast<int>(rng() % 4);
    for (int e = 0; e < edits; ++e) {
      const std::size_t at = rng() % (text.size() + 1);
      const char c = alphabet[rng() % alphabet.size()];
      switch (rng() % 3) {
      case 0:
        text.insert(text.begin() + static_cast<std::ptrdiff_t>(at), c);
        break;
      case 1:
        if (at < text.size())
          text.erase(at, 1);
        break;
      default:
        if (at < text.size())
          text[at] = c;
      }
    }
    try {
      const value_t v = parse(text);
      ++parsed;
      EXPECT_TRUE(values_equal(parse(encode(v)), v)) << text;
    } catch (const dsl_error &e) {
      EXPECT_EQ(e.class_name(), "ValueError") << text << ": " << e.what();
    }
  }
  EXPECT_GT(parsed, 100); // the mangling leaves some valid documents too
}

// ── sha256, sha256-hex, random-token ──────────────────────────────────────────────────────────

namespace {
// The DSL class an expression's native call raises, or "" when it returns.
template <class F> std::string raised_class(F f) {
  try {
    f();
  } catch (const dsl_error &e) { // what a builtin throws; the evaluator makes it an exception
    return e.class_name();
  }
  return "";
}
} // namespace

// FIPS 180-4 / NIST known answers.
TEST_F(BuiltinsTest, Sha256HexKnownAnswers) {
  EXPECT_EQ(std::get<std::string>(call("sha256-hex", {std::string("")}).v),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  EXPECT_EQ(std::get<std::string>(call("sha256-hex", {std::string("abc")}).v),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  EXPECT_EQ(std::get<std::string>(
                call("sha256-hex",
                     {std::string("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")})
                    .v),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  // A string hashes its UTF-8 bytes, the same as those bytes as a bytes value.
  EXPECT_EQ(std::get<std::string>(call("sha256-hex", {std::string("caf\xc3\xa9")}).v),
            std::get<std::string>(call("sha256-hex", {make_bytes("caf\xc3\xa9")}).v));
}

TEST_F(BuiltinsTest, Sha256ReturnsTheRawDigest) {
  const value_t d = call("sha256", {std::string("abc")});
  const auto *b = std::get_if<bytes_value>(&d.v);
  ASSERT_NE(b, nullptr);
  ASSERT_EQ(b->data.size(), 32u);
  EXPECT_EQ(static_cast<unsigned char>(b->data[0]), 0xba);
  EXPECT_EQ(static_cast<unsigned char>(b->data[31]), 0xad);
  EXPECT_EQ(raised_class([&] { call("sha256", {int64_t{1}}); }), "TypeError");
  EXPECT_EQ(raised_class([&] { call("sha256-hex", {}); }), "TypeError");
}

TEST_F(BuiltinsTest, RandomTokenLengthAndAlphabet) {
  for (int64_t n : {1, 2, 3, 31, 32, 33, 256}) {
    SCOPED_TRACE(n);
    const std::string b64 = std::get<std::string>(call("random-token", {n}).v);
    EXPECT_EQ(b64.size(), static_cast<std::size_t>((4 * n + 2) / 3)); // unpadded base64url
    EXPECT_EQ(b64.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                                    "0123456789-_"),
              std::string::npos)
        << b64;
    const std::string hex = std::get<std::string>(call("random-token", {n, std::string("hex")}).v);
    EXPECT_EQ(hex.size(), static_cast<std::size_t>(2 * n));
    EXPECT_EQ(hex.find_first_not_of("0123456789abcdef"), std::string::npos) << hex;
  }
  // 32 random bytes twice over are never the same (a 2^-256 chance).
  EXPECT_NE(std::get<std::string>(call("random-token", {int64_t{32}}).v),
            std::get<std::string>(call("random-token", {int64_t{32}}).v));
}

TEST_F(BuiltinsTest, RandomTokenRejectsBadArguments) {
  EXPECT_EQ(raised_class([&] { call("random-token", {int64_t{0}}); }), "ValueError");
  EXPECT_EQ(raised_class([&] { call("random-token", {int64_t{257}}); }), "ValueError");
  EXPECT_EQ(raised_class([&] { call("random-token", {1.5}); }), "TypeError");
  EXPECT_EQ(raised_class([&] { call("random-token", {}); }), "TypeError");
  EXPECT_EQ(raised_class([&] { call("random-token", {int64_t{8}, std::string("b32")}); }),
            "ValueError");
}

// ─── `..`: joins strings, lists, byte strings or dicts of one kind, and converts nothing ──

TEST(JoinBuiltin, JoinsOneKindAndConvertsNothing) {
  stackless_evaluator ev(builtins::make_default_environment());
  const auto run = [&](const std::string &program) { return ev.evaluate_script(program); };
  const auto text = [&](const std::string &program) { return to_string(run(program)); };
  EXPECT_EQ(std::get<std::string>(run("(.. \"ab\" \"cd\" \"e\")").v), "abcde");
  EXPECT_EQ(std::get<std::string>(run("(.. \"x\")").v), "x");
  EXPECT_EQ(std::get<std::string>(run("(.. \"\" \"\")").v), "");
  // A new list; neither operand changes.
  EXPECT_EQ(text("(begin (set a (list 1 2)) (set b (.. a (list 3) a)) (list a b))"),
            "((1 2) (1 2 3 1 2))");
  EXPECT_EQ(text("(.. b\"ab\" b\"c\")"), "b\"abc\"");
  // Infix in a { } group, in either dialect.
  EXPECT_EQ(std::get<std::string>(run("(begin (set n \"x\") {n .. \"y\" .. n})").v), "xyx");
  const auto why = [&](const std::string &program) {
    try {
      run(program);
    } catch (const std::exception &e) {
      return std::string(e.what());
    }
    return std::string("no error");
  };
  EXPECT_NE(why("(.. \"n=\" 5)").find("not string and int"), std::string::npos)
      << why("(.. \"n=\" 5)");
  EXPECT_NE(why("(.. \"n=\" 5)").find("str-fmt"), std::string::npos);
  EXPECT_NE(why("(.. 1 2)").find("not int"), std::string::npos) << why("(.. 1 2)");
  EXPECT_NE(why("(.. \"a\" (list))").find("not string and list"), std::string::npos);
  EXPECT_NE(why("(.. (list) b\"\")").find("not list and bytes"), std::string::npos)
      << why("(.. (list) b\"\")");
  EXPECT_NE(why("(..)").find(".."), std::string::npos);
  EXPECT_NE(why("(.. (dict) (list))").find("not dict and list"), std::string::npos)
      << why("(.. (dict) (list))");
}

// Dicts merge (Joe, 2026-12-25): a later value wins, a key keeps its first place, and neither
// operand changes.
TEST(JoinBuiltin, MergesDicts) {
  stackless_evaluator ev(builtins::make_default_environment());
  const auto json = [&](const std::string &program) {
    return std::get<std::string>(ev.evaluate_script("(json-encode " + program + ")").v);
  };
  EXPECT_EQ(json("(.. (dict \"w\" 640 \"h\" 480) (dict \"h\" 600 \"d\" 3))"),
            R"({"w":640,"h":600,"d":3})");
  EXPECT_EQ(json("(.. (dict \"a\" 1) (dict \"b\" 2) (dict \"a\" 3))"), R"({"a":3,"b":2})");
  EXPECT_EQ(json("(.. (dict \"a\" 1))"), R"({"a":1})");
  EXPECT_EQ(json("(.. (dict) (dict))"), "{}");
  EXPECT_EQ(json("(begin (set base (dict \"w\" 1)) (set over (dict \"w\" 2)) "
                 "(set m {base .. over}) (list base over m))"),
            R"([{"w":1},{"w":2},{"w":2}])");
  // A dict holding a key twice holds the first (get-attr reads it), so only a later dict
  // replaces it.
  EXPECT_EQ(json("(.. (dict \"k\" 1 \"k\" 2))"), R"({"k":1})");
  EXPECT_EQ(json("(.. (dict \"k\" 1 \"k\" 2) (dict \"k\" 3 \"k\" 4))"), R"({"k":3})");
  // A value that is a list is the same list, as a list join's elements are.
  EXPECT_EQ(json("(begin (set l (list 1)) (set m (.. (dict \"l\" l) (dict))) "
                 "(append (get-attr m \"l\") 2) l)"),
            "[1,2]");
}

// ─── booleans: #f is the bool false, nil no value; (bool x) converts as C does ──

TEST(BoolBuiltin, FalseIsNotNilAndBoolConvertsAsC) {
  stackless_evaluator ev(builtins::make_default_environment());
  const auto run = [&](const std::string &program) { return ev.evaluate_script(program); };
  const auto is = [&](const std::string &program, bool want) {
    const value_t v = run(program);
    ASSERT_TRUE(std::holds_alternative<bool>(v.v)) << program << " is " << to_string(v);
    EXPECT_EQ(std::get<bool>(v.v), want) << program;
  };
  // false and #f are the bool false; nil is not false, though a condition takes both as false.
  is("#f", false);
  is("false", false);
  is("(= #f false)", true);
  is("(= #f nil)", false);
  is("(is-null #f)", false);
  is("(is-null nil)", true);
  EXPECT_EQ(std::get<int64_t>(run("(if #f 1 2)").v), 2);
  EXPECT_EQ(std::get<int64_t>(run("(if nil 1 2)").v), 2);
  is("(not #f)", true);
  is("(not nil)", true);
  // (bool x): false for nil, false, 0, 0.0, "", b"", an empty list and an empty dict, and for
  // the texts "#f" and "false", the reader's two spellings of false ((str #f) is "#f").
  for (const char *x : {"nil", "#f", "false", "0", "0.0", "-0.0", "\"\"", "b\"\"", "(list)",
                        "(dict)", "\"#f\"", "\"false\""})
    is(std::string("(bool ") + x + ")", false);
  for (const char *x : {"#t", "1", "-1", "0.5", "nan", "\"0\"", "\"no\"", "\"False\"", "\"#t\"",
                        "\"true\"", "b\"\\x00\"", "(list nil)", "(dict \"k\" nil)", "'x", "bool"})
    is(std::string("(bool ") + x + ")", true);
  EXPECT_THROW(run("(bool)"), std::exception);
  EXPECT_THROW(run("(bool 1 2)"), std::exception);
  // JSON keeps them apart too: #f is false, nil null.
  EXPECT_EQ(std::get<std::string>(run("(json-encode (list #f nil #t))").v), "[false,null,true]");
}

// ─── incr-at and fetch-incr-at: ++x[i] and x[i]++ ──

TEST(IncrAtBuiltin, AddsAtTheElementAndGivesTheNewOrOldNumber) {
  stackless_evaluator ev(builtins::make_default_environment());
  const auto text = [&](const std::string &program) {
    return to_string(ev.evaluate_script(program));
  };
  EXPECT_EQ(text("(begin (set xs (list 1 2)) (list (incr-at xs 0 1) (fetch-incr-at xs 1 -1) xs))"),
            "(2 2 (2 1))");
  EXPECT_EQ(text("(begin (set d (dict \"w\" 1.5)) (list (incr-at d \"w\" 1) (get-attr d \"w\")))"),
            "(2.5 2.5)");
  EXPECT_THROW(ev.evaluate_script("(incr-at (list \"a\") 0 1)"), std::exception);
  EXPECT_THROW(ev.evaluate_script("(incr-at (list 1) 1)"), std::exception);
}

// ─── parse: DSL text as code (SDK-9, the exec console's "evaluate this string") ──

TEST(ParseBuiltin, TextIsCodeThatEvalRuns) {
  stackless_evaluator ev(builtins::make_default_environment());
  const auto run = [&](const std::string &program) { return ev.evaluate_script(program); };
  EXPECT_EQ(std::get<int64_t>(run("(eval (parse \"(+ 1 2)\"))").v), 3);
  // One form as it is: a list, or an atom.
  EXPECT_EQ(to_string(run("(parse \"(+ 1 2)\")")), "(+ 1 2)");
  EXPECT_EQ(std::get<int64_t>(run("(parse \"42\")").v), 42);
  // Several in a begin, as a program's top level; none is (begin), whose value is nil.
  EXPECT_EQ(to_string(run("(parse \"1 2\")")), "(begin 1 2)");
  EXPECT_TRUE(run("(eval (parse \"  ; only a comment\"))").is_nil());
  // A function the text defines is there for the rest of it, and a comment ends at its line.
  EXPECT_EQ(std::get<int64_t>(
                run("(eval (parse \"(defun twice (x) (* 2 x)) ; doubles\n(twice 21)\"))").v),
            42);
  // Parsing runs nothing.
  EXPECT_EQ(to_string(run("(begin (set n 0) (parse \"(set n 1)\") n)")), "0");
}

TEST(ParseBuiltin, ASyntaxErrorIsAParseErrorWithWhereItIs) {
  stackless_evaluator ev(builtins::make_default_environment());
  const value_t got = ev.evaluate_script(
      "(try (parse \"(+ 1\n  (* 2\") (catch (e) (list (get-attr (get-attr e \"__class__\") "
      "\"__name__\") (get-attr e \"line\") (get-attr e \"col\"))))");
  const auto &l = *std::get<list_ptr>(got.v);
  ASSERT_EQ(l.size(), 3u) << to_string(got);
  EXPECT_EQ(std::get<std::string>(l[0].v), "ParseError");
  EXPECT_GE(std::get<int64_t>(l[1].v), 1);
  EXPECT_GE(std::get<int64_t>(l[2].v), 1);
  // Called as a native, the error is the C++ parse_error; anything but a string is a TypeError.
  environment_ptr env = builtins::make_default_environment();
  const native_fn fn = std::get<native_fn>(env->lookup("parse")->v);
  std::vector<value_t> bad{value_t(std::string("(list 1 2"))};
  EXPECT_THROW(fn(bad), parse_error);
  std::vector<value_t> num{value_t(int64_t{1})};
  try {
    fn(num);
    ADD_FAILURE() << "parsed a number";
  } catch (const dsl_error &e) {
    EXPECT_EQ(e.class_name(), "TypeError");
  }
}

// (parse text "clew") reads clew (docs/CLEW.md): the same forms as their s-expressions.
TEST(ParseBuiltin, ClewIsReadWhenAsked) {
  stackless_evaluator ev(builtins::make_default_environment());
  const auto run = [&](const std::string &program) { return ev.evaluate_script(program); };
  EXPECT_EQ(to_string(run("(parse \"f x (g y)\" \"clew\")")), "(f x (g y))");
  EXPECT_EQ(to_string(run("(parse \"n <- + n 1\" \"clew\")")), "(<- n (+ n 1))");
  EXPECT_EQ(to_string(run("(parse \"(f x)\" \"sexp\")")), "(f x)");
  // Read as s-expressions, the same text is three data.
  EXPECT_EQ(to_string(run("(parse \"f x (g y)\")")), "(begin f x (g y))");
  EXPECT_EQ(
      std::get<int64_t>(run("(eval (parse \"defun twice (x)\n  * 2 x\ntwice 21\" \"clew\"))").v),
      42);
  // What unparse writes as clew, parse reads back as clew.
  EXPECT_EQ(to_string(run("(parse (unparse '(defun f (x) (<- y (+ x 1)) y) \"clew\") \"clew\")")),
            "(defun f (x) (<- y (+ x 1)) y)");
  // A clew error is a ParseError with where it is.
  const value_t got = run("(try (parse \"f\n  g\n h\" \"clew\") (catch (e) (list (get-attr "
                          "(get-attr e \"__class__\") \"__name__\") (get-attr e \"line\"))))");
  ASSERT_TRUE(std::holds_alternative<list_ptr>(got.v)) << to_string(got);
  const auto &l = *std::get<list_ptr>(got.v);
  ASSERT_EQ(l.size(), 2u) << to_string(got);
  EXPECT_EQ(std::get<std::string>(l[0].v), "ParseError");
  EXPECT_EQ(std::get<int64_t>(l[1].v), 3);
  // A dialect that isn't one is a ValueError; one that isn't a string, or a third argument, a
  // TypeError.
  const auto class_of = [&](const std::string &call) {
    return std::get<std::string>(
        run("(try " + call + " (catch (e) (get-attr (get-attr e \"__class__\") \"__name__\")))").v);
  };
  EXPECT_EQ(class_of("(parse \"x\" \"lisp\")"), "ValueError");
  EXPECT_EQ(class_of("(parse \"x\" 'clew)"), "TypeError");
  EXPECT_EQ(class_of("(parse \"x\" \"clew\" 1)"), "TypeError");
}

// (unparse code [dialect [width]]) writes code as text that parse reads back as it (printer.h):
// s-expressions, or clew.
TEST(UnparseBuiltin, CodeIsTextThatParseReadsBack) {
  stackless_evaluator ev(builtins::make_default_environment());
  EXPECT_EQ(std::get<std::string>(ev.evaluate_script("(unparse '(+ 1 (* 2 3)))").v),
            "(+ 1 (* 2 3))");
  // A string's escapes, a float that stays a float, 'x and @path.
  EXPECT_EQ(std::get<std::string>(
                ev.evaluate_script("(unparse (list 'f \"a\\n\\\"b\" 2.0 ''x '@ui.page))").v),
            "(f \"a\\n\\\"b\" 2.0 'x @ui.page)");
  EXPECT_EQ(std::get<int64_t>(ev.evaluate_script("(eval (parse (unparse '(+ 40 2))))").v), 42);
  // Clew, and a width that breaks the form.
  EXPECT_EQ(std::get<std::string>(
                ev.evaluate_script("(unparse '(defun f (x) (<- y (+ x 1)) y) \"clew\")").v),
            "defun f (x)\n  y <- x + 1\n  y");
  EXPECT_EQ(std::get<std::string>(ev.evaluate_script("(unparse '(f aaa bbb ccc) \"sexp\" 8)").v),
            "(f aaa\n  bbb\n  ccc)");
}

TEST(UnparseBuiltin, WhatHasNoTextIsAValueError) {
  stackless_evaluator ev(builtins::make_default_environment());
  const auto error_class = [&ev](const std::string &call) {
    const value_t got = ev.evaluate_script(
        "(try " + call + " (catch (e) (get-attr (get-attr e \"__class__\") \"__name__\")))");
    return std::get<std::string>(got.v);
  };
  EXPECT_EQ(error_class("(unparse (lambda (x) x))"), "ValueError");          // a closure
  EXPECT_EQ(error_class("(unparse (list 1 (dict \"a\" 1)))"), "ValueError"); // a dict
  EXPECT_EQ(error_class("(unparse '(f) \"lisp\")"), "ValueError");           // no such dialect
  EXPECT_EQ(error_class("(unparse '(f) \"clew\" -1)"), "ValueError");        // a negative width
  EXPECT_EQ(error_class("(unparse '(f) 'clew)"), "TypeError"); // a dialect not a string
  EXPECT_EQ(error_class("(unparse '(f) \"clew\" \"80\")"), "TypeError");
  EXPECT_EQ(error_class("(unparse)"), "TypeError");
  // A list that contains itself.
  EXPECT_EQ(error_class("(begin (set l (list 1 2)) (set-nth l 0 l) (unparse l))"), "ValueError");
}

// ─── print: control characters (the ariadne-stdio design, S3; F1) ─────────

// Text, tabs and newlines pass as they are, in any script, and so does a carriage return just
// before a newline.
TEST(PrintEscape, KeepsTextTabsAndNewlines) {
  EXPECT_EQ(escape_controls("plain"), "plain");
  EXPECT_EQ(escape_controls("a\tb\nc"), "a\tb\nc");
  EXPECT_EQ(escape_controls("dos\r\nline"), "dos\r\nline");
  EXPECT_EQ(escape_controls("h\xc3\xa9llo \xe4\xb8\xad \xf0\x9f\x98\x80"), // é, a CJK one, an emoji
            "h\xc3\xa9llo \xe4\xb8\xad \xf0\x9f\x98\x80");
  EXPECT_EQ(escape_controls("\xef\xbf\xbd"), "\xef\xbf\xbd"); // U+FFFD itself is text
  EXPECT_EQ(escape_controls(""), "");
}

// What drives a terminal is written as \xNN: ESC and BEL (an OSC 2 title, an OSC 52 clipboard
// write), a bare carriage return, NUL, DEL, a C1 control in its UTF-8 form, and the bytes that
// are not UTF-8 (a lone 0x9b is an 8-bit CSI to some terminals).
TEST(PrintEscape, WritesControlsAsHex) {
  EXPECT_EQ(escape_controls("\x1b]2;pwned\x07"), "\\x1b]2;pwned\\x07");
  EXPECT_EQ(escape_controls("\x1b]52;c;aGk=\x1b\\"), "\\x1b]52;c;aGk=\\x1b\\");
  EXPECT_EQ(escape_controls("\x1b[2J\x1b[H"), "\\x1b[2J\\x1b[H");
  EXPECT_EQ(escape_controls("over\rwrite"), "over\\x0dwrite");
  EXPECT_EQ(escape_controls("end\r"), "end\\x0d");
  EXPECT_EQ(escape_controls(std::string("a\0b", 3)), "a\\x00b");
  EXPECT_EQ(escape_controls("\x7f"), "\\x7f");
  EXPECT_EQ(escape_controls(std::string("\xc2\x9b") + "31m"), "\\xc2\\x9b31m"); // U+009B, CSI
  EXPECT_EQ(escape_controls("\xc2\x85"), "\\xc2\\x85");                         // U+0085, NEL
  EXPECT_EQ(escape_controls("\xc2\xa0"), "\xc2\xa0");                           // U+00A0 is text
  EXPECT_EQ(escape_controls(std::string("\x9b") + "2J"), "\\x9b2J");
  EXPECT_EQ(escape_controls("\xff\xfe"), "\\xff\\xfe");
  EXPECT_EQ(escape_controls("\xe2\x82"), "\\xe2\\x82");          // cut short
  EXPECT_EQ(escape_controls("\xc0\xaf"), "\\xc0\\xaf");          // overlong '/'
  EXPECT_EQ(escape_controls("\xed\xa0\x80"), "\\xed\\xa0\\x80"); // a surrogate
}

// make_print makes the line builtin_print writes, for a scalar and for a compound argument (the
// data job), and hands it to its sink: nothing goes to stdout.
TEST(PrintEscape, MakePrintHandsTheBuiltinsLineToItsSink) {
  const char *const programs[] = {"(print \"a\" 1 2.5 nil)", "(print \"x\" (list 1 \"y\"))",
                                  "(print (dict \"k\" (list 1 2)))", "(print)"};
  for (const char *program : programs) {
    stackless_evaluator plain(builtins::make_default_environment());
    testing::internal::CaptureStdout();
    plain.evaluate_script(program);
    std::string want = testing::internal::GetCapturedStdout();
    ASSERT_FALSE(want.empty()) << program;
    want.pop_back(); // the newline
    if (!want.empty() && want.back() == '\r')
      want.pop_back();

    std::vector<std::string> lines;
    environment_ptr env = builtins::make_default_environment();
    builtins::register_fn(env, "print",
                          make_print([&lines](std::string line) { lines.push_back(line); }));
    stackless_evaluator ev(env);
    testing::internal::CaptureStdout();
    ev.evaluate_script(program);
    EXPECT_EQ(testing::internal::GetCapturedStdout(), "") << program;
    ASSERT_EQ(lines.size(), 1u) << program;
    EXPECT_EQ(lines[0], want) << program;
  }
}

// To a pipe or a file a line goes as it is (gtest's capture is a file): the user built that
// pipeline, and its consumer decides.
TEST(PrintEscape, StdoutThatIsNotATerminalTakesTheBytes) {
  testing::internal::CaptureStdout();
  print_to_stdout("\x1b[31mred\x1b[0m");
  print_to_stdout("\x1b]2;t\x07", /*raw=*/true);
  std::string out = testing::internal::GetCapturedStdout();
  out.erase(std::remove(out.begin(), out.end(), '\r'), out.end());
  EXPECT_EQ(out, "\x1b[31mred\x1b[0m\n\x1b]2;t\x07\n");
}
