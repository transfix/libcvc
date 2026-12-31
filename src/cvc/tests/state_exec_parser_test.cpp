#include "state_exec_grammar_dump.h"

#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/types.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

using namespace cvc::state_exec;

// -- Basic atoms --

TEST(StateExecParserTest, ParseInteger) {
  auto v = parse("42");
  EXPECT_EQ(std::get<int64_t>(v.v), 42);
}

TEST(StateExecParserTest, ParseNegativeInteger) {
  auto v = parse("-7");
  EXPECT_EQ(std::get<int64_t>(v.v), -7);
}

TEST(StateExecParserTest, ParseFloat) {
  auto v = parse("3.14");
  EXPECT_DOUBLE_EQ(std::get<double>(v.v), 3.14);
}

TEST(StateExecParserTest, ParseNegativeFloat) {
  auto v = parse("-0.5");
  EXPECT_DOUBLE_EQ(std::get<double>(v.v), -0.5);
}

TEST(StateExecParserTest, ParseString) {
  auto v = parse("\"hello world\"");
  EXPECT_EQ(std::get<std::string>(v.v), "hello world");
}

TEST(StateExecParserTest, ParseStringEscapes) {
  auto v = parse("\"line1\\nline2\\ttab\\\\backslash\\\"quote\"");
  EXPECT_EQ(std::get<std::string>(v.v), "line1\nline2\ttab\\backslash\"quote");
}

TEST(StateExecParserTest, ParseSymbol) {
  auto v = parse("foo-bar");
  EXPECT_EQ(std::get<symbol>(v.v).name, "foo-bar");
}

TEST(StateExecParserTest, ParseBoolTrue) {
  auto v = parse("#t");
  EXPECT_EQ(std::get<bool>(v.v), true);
}

TEST(StateExecParserTest, ParseBoolFalse) {
  // #f and false are the bool false, not nil: nil is no value, false is a value.
  for (const char *token : {"#f", "false"}) {
    auto v = parse(token);
    ASSERT_TRUE(std::holds_alternative<bool>(v.v)) << token;
    EXPECT_FALSE(std::get<bool>(v.v)) << token;
    EXPECT_FALSE(v.is_nil()) << token;
  }
}

TEST(StateExecParserTest, ParseNil) {
  auto v = parse("nil");
  EXPECT_TRUE(v.is_nil());
}

TEST(StateExecParserTest, ParseTrue) {
  auto v = parse("true");
  EXPECT_EQ(std::get<bool>(v.v), true);
}

// -- Lists --

TEST(StateExecParserTest, ParseEmptyList) {
  auto v = parse("()");
  auto *list = std::get_if<list_ptr>(&v.v);
  ASSERT_NE(list, nullptr);
  EXPECT_TRUE((*list)->empty());
}

TEST(StateExecParserTest, ParseSimpleList) {
  auto v = parse("(+ 1 2)");
  auto *list = std::get_if<list_ptr>(&v.v);
  ASSERT_NE(list, nullptr);
  ASSERT_EQ((*list)->size(), 3u);
  EXPECT_EQ(std::get<symbol>((**list)[0].v).name, "+");
  EXPECT_EQ(std::get<int64_t>((**list)[1].v), 1);
  EXPECT_EQ(std::get<int64_t>((**list)[2].v), 2);
}

TEST(StateExecParserTest, ParseNestedList) {
  auto v = parse("(if (> x 0) \"pos\" \"neg\")");
  auto *list = std::get_if<list_ptr>(&v.v);
  ASSERT_NE(list, nullptr);
  ASSERT_EQ((*list)->size(), 4u);
  EXPECT_EQ(std::get<symbol>((**list)[0].v).name, "if");

  // Second element is (> x 0)
  auto *cond = std::get_if<list_ptr>(&(**list)[1].v);
  ASSERT_NE(cond, nullptr);
  ASSERT_EQ((*cond)->size(), 3u);
  EXPECT_EQ(std::get<symbol>((**cond)[0].v).name, ">");
}

TEST(StateExecParserTest, ParseDeeplyNested) {
  auto v = parse("(a (b (c (d))))");
  auto *l1 = std::get_if<list_ptr>(&v.v);
  ASSERT_NE(l1, nullptr);
  ASSERT_EQ((*l1)->size(), 2u);
  auto *l2 = std::get_if<list_ptr>(&(**l1)[1].v);
  ASSERT_NE(l2, nullptr);
  ASSERT_EQ((*l2)->size(), 2u);
  auto *l3 = std::get_if<list_ptr>(&(**l2)[1].v);
  ASSERT_NE(l3, nullptr);
  ASSERT_EQ((*l3)->size(), 2u);
  auto *l4 = std::get_if<list_ptr>(&(**l3)[1].v);
  ASSERT_NE(l4, nullptr);
  ASSERT_EQ((*l4)->size(), 1u);
}

// -- Quote --

TEST(StateExecParserTest, ParseQuote) {
  auto v = parse("'x");
  auto *list = std::get_if<list_ptr>(&v.v);
  ASSERT_NE(list, nullptr);
  ASSERT_EQ((*list)->size(), 2u);
  EXPECT_EQ(std::get<symbol>((**list)[0].v).name, "quote");
  EXPECT_EQ(std::get<symbol>((**list)[1].v).name, "x");
}

TEST(StateExecParserTest, ParseQuotedList) {
  auto v = parse("'(1 2 3)");
  auto *outer = std::get_if<list_ptr>(&v.v);
  ASSERT_NE(outer, nullptr);
  ASSERT_EQ((*outer)->size(), 2u);
  EXPECT_EQ(std::get<symbol>((**outer)[0].v).name, "quote");

  auto *inner = std::get_if<list_ptr>(&(**outer)[1].v);
  ASSERT_NE(inner, nullptr);
  ASSERT_EQ((*inner)->size(), 3u);
}

// -- Comments --

TEST(StateExecParserTest, ParseWithComments) {
  auto v = parse("; this is a comment\n42");
  EXPECT_EQ(std::get<int64_t>(v.v), 42);
}

TEST(StateExecParserTest, ParseInlineComment) {
  auto v = parse("(+ 1 ; add one\n2)");
  auto *list = std::get_if<list_ptr>(&v.v);
  ASSERT_NE(list, nullptr);
  ASSERT_EQ((*list)->size(), 3u);
}

// -- parse_all --

TEST(StateExecParserTest, ParseAllMultipleExprs) {
  auto results = parse_all("(defun f (x) x) (f 42)");
  ASSERT_EQ(results.size(), 2u);

  auto *defun = std::get_if<list_ptr>(&results[0].v);
  ASSERT_NE(defun, nullptr);
  EXPECT_EQ(std::get<symbol>((**defun)[0].v).name, "defun");

  auto *call = std::get_if<list_ptr>(&results[1].v);
  ASSERT_NE(call, nullptr);
  EXPECT_EQ(std::get<symbol>((**call)[0].v).name, "f");
}

TEST(StateExecParserTest, ParseAllEmpty) {
  auto results = parse_all("");
  EXPECT_TRUE(results.empty());
}

TEST(StateExecParserTest, ParseAllCommentOnly) {
  auto results = parse_all("; just a comment\n");
  EXPECT_TRUE(results.empty());
}

// -- Errors --

TEST(StateExecParserTest, UnclosedParen) { EXPECT_THROW(parse("(+ 1 2"), parse_error); }

TEST(StateExecParserTest, UnterminatedString) { EXPECT_THROW(parse("\"hello"), parse_error); }

TEST(StateExecParserTest, ParseErrorLocation) {
  try {
    parse("(+ 1\n  (bad");
    FAIL() << "Expected parse_error";
  } catch (const parse_error &e) {
    // Should report line 2 for the unclosed inner paren
    EXPECT_EQ(e.line(), 2u);
  }
}

// -- Edge cases --

TEST(StateExecParserTest, WhitespaceHandling) {
  auto v = parse("  \n\t  42  \n  ");
  EXPECT_EQ(std::get<int64_t>(v.v), 42);
}

TEST(StateExecParserTest, OperatorSymbols) {
  auto syms = {"<=", ">=", "!=", "str-concat", "get-attr", "set-attr", "del-attr", "del-nth"};
  for (auto s : syms) {
    auto v = parse(s);
    EXPECT_EQ(std::get<symbol>(v.v).name, s) << "Failed for: " << s;
  }
}

TEST(StateExecParserTest, LargeInteger) {
  auto v = parse("9223372036854775807"); // INT64_MAX
  EXPECT_EQ(std::get<int64_t>(v.v), INT64_MAX);
}

TEST(StateExecParserTest, ScientificNotation) {
  auto v = parse("1.5e3");
  EXPECT_DOUBLE_EQ(std::get<double>(v.v), 1500.0);
}

TEST(StateExecParserTest, FullProgram) {
  auto exprs = parse_all(R"(
        ; Fibonacci function
        (defun fib (n)
          (if (<= n 1)
              n
              (+ (fib (- n 1))
                 (fib (- n 2)))))

        ; Test it
        (fib 10)
    )");
  ASSERT_EQ(exprs.size(), 2u);

  // defun form
  auto *defun = std::get_if<list_ptr>(&exprs[0].v);
  ASSERT_NE(defun, nullptr);
  EXPECT_EQ(std::get<symbol>((**defun)[0].v).name, "defun");
  EXPECT_EQ(std::get<symbol>((**defun)[1].v).name, "fib");

  // call form
  auto *call = std::get_if<list_ptr>(&exprs[1].v);
  ASSERT_NE(call, nullptr);
  EXPECT_EQ(std::get<symbol>((**call)[0].v).name, "fib");
  EXPECT_EQ(std::get<int64_t>((**call)[1].v), 10);
}

// -- Nesting limit (parse_options::max_depth; state-tree key parser.max_depth) --

static std::string nested(std::size_t depth) {
  return std::string(depth, '(') + std::string(depth, ')');
}

TEST(StateExecParserTest, NestingLimitDefaultsTo100000) {
  EXPECT_EQ(parse_options{}.max_depth, 100000u);
  EXPECT_NO_THROW(parse(nested(100000)));
  EXPECT_THROW(parse(nested(100001)), parse_error);
}

TEST(StateExecParserTest, NestingLimitIsConfigurable) {
  parse_options opts;
  opts.max_depth = 3;
  EXPECT_NO_THROW(parse("(((1)))", opts));
  EXPECT_THROW(parse("((((1))))", opts), parse_error);
  EXPECT_NO_THROW(parse("'''x", opts)); // each quote is one level: (quote (quote (quote x)))
  EXPECT_THROW(parse("''''x", opts), parse_error);
  EXPECT_THROW(parse_all("(a) ((((b))))", opts), parse_error);

  opts.max_depth = 1000;
  EXPECT_NO_THROW(parse(nested(1000), opts));
}

TEST(StateExecParserTest, NestingLimitStopsRunawayInputBeforeTheStackDoes) {
  // Runaway input: the limit stops a million open parens at the 100001st.
  try {
    parse(std::string(1000000, '('));
    FAIL() << "expected a parse_error";
  } catch (const parse_error &e) {
    EXPECT_NE(std::string(e.what()).find("nesting deeper than 100000"), std::string::npos)
        << e.what();
    EXPECT_EQ(e.col(), 100001u);
  }
}

TEST(StateExecParserTest, NestingErrorPointsAtTheParenThatGoesTooDeep) {
  parse_options opts;
  opts.max_depth = 2;
  try {
    parse("(a\n  ((b)))", opts);
    FAIL() << "expected a parse_error";
  } catch (const parse_error &e) {
    EXPECT_EQ(e.line(), 2u);
    EXPECT_EQ(e.col(), 4u);
  }
}

TEST(StateExecParserTest, NestingDepthResetsBetweenTopLevelForms) {
  parse_options opts;
  opts.max_depth = 2;
  EXPECT_EQ(parse_all("((a)) ((b)) ((c))", opts).size(), 3u);
}

// -- Stackless, resumable reading --

TEST(StateExecParserTest, ParserIsStacklessAtAnyDepth) {
  // A million open parens with the limit out of the way: a recursive parser would overflow the
  // native stack long before reaching the end. This one reads them all and reports the unclosed
  // list. (The input never closes, so no deeply nested value is built and later destroyed.)
  parse_options opts;
  opts.max_depth = 2'000'000;
  try {
    parse(std::string(1'000'000, '('), opts);
    FAIL() << "expected a parse_error";
  } catch (const parse_error &e) {
    EXPECT_STREQ(e.what(), "unclosed parenthesis");
  }
}

TEST(StateExecParserTest, ReadResumesAcrossTokenBudgets) {
  const std::string src = "(a (b c)) 'd \"e\" (f '(g))";
  std::vector<std::string> whole;
  for (const value_t &v : parse_all(src))
    whole.push_back(to_string(v));

  parser p(src);
  std::vector<std::string> sliced;
  int pauses = 0;
  for (;;) {
    std::size_t budget = 1; // one token per call
    value_t v;
    const auto status = p.read(v, budget);
    if (status == parser::read_status::end)
      break;
    if (status == parser::read_status::more) {
      ++pauses;
      continue;
    }
    sliced.push_back(to_string(v));
  }
  EXPECT_EQ(sliced, whole);
  EXPECT_GT(pauses, 5); // the lists really were read across several calls
}

TEST(StateExecParserTest, ScriptReaderReadsAWholeScriptInSlices) {
  const std::string src = "(define x 1) ; a comment\n(+ x '(2 3)) \"s\"";
  std::vector<std::string> whole;
  for (const value_t &v : parse_all(src))
    whole.push_back(to_string(v));

  script_reader reader(src, parse_options{});
  int slices = 1;
  while (!reader.step(2)) // two tokens per slice
    ++slices;
  std::vector<std::string> sliced;
  for (const value_t &v : reader.forms())
    sliced.push_back(to_string(v));
  EXPECT_EQ(sliced, whole);
  EXPECT_GT(slices, 5);
  EXPECT_EQ(reader.source(), src); // owns its copy
}

TEST(StateExecParserTest, ScriptReaderReportsSyntaxErrorsWhenItReachesThem) {
  script_reader reader("(a) (b", parse_options{});
  EXPECT_FALSE(reader.step(2)); // '(' 'a'
  EXPECT_THROW(
      {
        while (!reader.step(2)) {
        }
      },
      parse_error);
}

TEST(StateExecParserTest, ReadCountsTokensAgainstTheBudget) {
  parser p("(a b) c");
  std::size_t budget = 3; // '(' 'a' 'b'
  value_t v;
  EXPECT_EQ(p.read(v, budget), parser::read_status::more);
  EXPECT_EQ(budget, 0u);
  budget = 10;
  EXPECT_EQ(p.read(v, budget), parser::read_status::datum); // ')' closes the list
  EXPECT_EQ(to_string(v), "(a b)");
  EXPECT_EQ(budget, 9u);
  EXPECT_EQ(p.read(v, budget), parser::read_status::datum);
  EXPECT_EQ(to_string(v), "c");
  EXPECT_EQ(p.read(v, budget), parser::read_status::end);
}

// -- Tokens and strings read in runs --

TEST(StateExecParserTest, TokensReadAsBefore) {
  // A token is a number only if all of it is one (strtod's forms included); everything else is
  // a symbol of the whole token. Since S1, 0x10 is the int 16, not strtod's float.
  struct expect {
    const char *token;
    char kind; // i int, f float, s symbol, t true, F false, n nil
  };
  for (const expect &e : std::vector<expect>{
           {"42", 'i'},       {"-7", 'i'},      {"+3", 'f'},    {"3.5", 'f'},   {".5", 'f'},
           {"-.5", 'f'},      {"1e3", 'f'},     {"1E-2", 'f'},  {"inf", 'f'},   {"-inf", 'f'},
           {"Infinity", 'f'}, {"nan", 'f'},     {"NaN", 'f'},   {"0x10", 'i'},  {"0x1p3", 'f'},
           {"-", 's'},        {"+", 's'},       {"...", 's'},   {"1abc", 's'},  {"x1", 's'},
           {"in", 's'},       {"nil?", 's'},    {"n", 's'},     {"i", 's'},     {"#t", 't'},
           {"true", 't'},     {"#f", 'F'},      {"false", 'F'}, {"nil", 'n'},   {"e5", 's'},
           {"a.b", 's'},      {"math.pi", 's'}, {"<=", 's'},    {"&rest", 's'}, {"café", 's'}}) {
    const value_t v = parse(e.token);
    switch (e.kind) {
    case 'i':
      EXPECT_TRUE(std::holds_alternative<int64_t>(v.v)) << e.token;
      break;
    case 'f':
      EXPECT_TRUE(std::holds_alternative<double>(v.v)) << e.token;
      break;
    case 's':
      ASSERT_TRUE(std::holds_alternative<symbol>(v.v)) << e.token;
      EXPECT_EQ(std::get<symbol>(v.v).name, e.token);
      break;
    case 't':
      EXPECT_TRUE(std::get<bool>(v.v)) << e.token;
      break;
    case 'F':
      ASSERT_TRUE(std::holds_alternative<bool>(v.v)) << e.token;
      EXPECT_FALSE(std::get<bool>(v.v)) << e.token;
      break;
    case 'n':
      EXPECT_TRUE(v.is_nil()) << e.token;
      break;
    }
  }
  const auto forms = parse_all("(f x1 -2 3.5)(g)");
  ASSERT_EQ(forms.size(), 2u);
  EXPECT_EQ(to_string(forms[0]), "(f x1 -2 3.5)");
}

TEST(StateExecParserTest, LinesAndColumnsCountedAcrossTokensAndStrings) {
  // An error after a long token and a string spanning lines points where it did.
  try {
    parse("(a_long_symbol_name \"one\ntwo\nthree\" 12345 \"x\\ny\" b\n  \"unterminated");
    FAIL() << "expected a parse_error";
  } catch (const parse_error &e) {
    EXPECT_EQ(e.line(), 4u);
    EXPECT_EQ(e.col(), 16u);
  }
  try {
    parse("(f \"ab\ncd\" b\"x\ny\" sym\n   ");
    FAIL() << "expected a parse_error";
  } catch (const parse_error &e) {
    EXPECT_EQ(e.line(), 4u);
    EXPECT_EQ(e.col(), 4u);
  }
  const value_t s = parse("\"plain run \\t then\nmore\"");
  EXPECT_EQ(std::get<std::string>(s.v), "plain run \t then\nmore");
  const value_t b = parse("b\"raw\\x41 run\"");
  EXPECT_EQ(std::get<bytes_value>(b.v).data, "rawA run");
}

TEST(StateExecParserTest, ListsHoldExactlyTheirElements) {
  // Each list is made at its exact size (its elements are collected in a reused vector first),
  // so a parsed program holds no spare capacity.
  const value_t v = parse("(a (b c) (d e f g h i j k l m n) () (q (r (s t u v w x))) z)");
  std::vector<const value_t *> todo{&v};
  int lists = 0;
  while (!todo.empty()) {
    const value_t *x = todo.back();
    todo.pop_back();
    if (const auto *lp = std::get_if<list_ptr>(&x->v)) {
      ++lists;
      EXPECT_EQ((*lp)->capacity(), (*lp)->size()) << to_string(*x);
      for (const value_t &e : **lp)
        todo.push_back(&e);
    }
  }
  EXPECT_EQ(lists, 7);
  EXPECT_EQ(to_string(v), "(a (b c) (d e f g h i j k l m n) () (q (r (s t u v w x))) z)");
}

TEST(StateExecParserTest, LongAndShortListsBetweenEachOther) {
  // Short lists are made at their exact size from kept vectors; a long one takes the vector it
  // was collected in. Either way each list has its own elements.
  std::string src = "((a b) (";
  for (int i = 0; i < 500; ++i)
    src += std::to_string(i) + " (c " + std::to_string(i) + ") ";
  src += ") (d e f))";
  const value_t v = parse(src);
  const auto &top = *std::get<list_ptr>(v.v);
  ASSERT_EQ(top.size(), 3u);
  EXPECT_EQ(to_string(top[0]), "(a b)");
  EXPECT_EQ(to_string(top[2]), "(d e f)");
  const auto &mid = *std::get<list_ptr>(top[1].v);
  ASSERT_EQ(mid.size(), 1000u);
  for (int i = 0; i < 500; ++i) {
    EXPECT_EQ(std::get<int64_t>(mid[2 * i].v), i);
    EXPECT_EQ(to_string(mid[2 * i + 1]), "(c " + std::to_string(i) + ")");
  }
  for (const value_t &e : top)
    EXPECT_EQ(std::get<list_ptr>(e.v).use_count(), 1);
}

// -- Clew (docs/CLEW.md; "Clew" in docs/STATE_EXEC_GRAMMAR.md) --

namespace {

namespace dump = cvc::state_exec::grammar_dump;

parse_options clew_options() {
  parse_options opts;
  opts.dialect = text_dialect::clew;
  return opts;
}

// parse_all() of clew text, dumped: one top-level form per line, or "!error line:col".
std::string clew(const std::string &src) { return dump::dump_all(src, clew_options()); }

// The message of the parse_error that reading `src` as clew throws, with its position.
std::string clew_error(const std::string &src) {
  try {
    parse_all(src, clew_options());
  } catch (const parse_error &e) {
    return std::to_string(e.line()) + ":" + std::to_string(e.col()) + " " + e.what();
  }
  return "no error";
}

} // namespace

TEST(ClewReader, ALineWithOneItemAndNoBlockIsTheItem) {
  EXPECT_EQ(clew("x"), "x");
  EXPECT_EQ(clew("(f)"), "(f)");
  EXPECT_EQ(clew("42"), "42");
  EXPECT_EQ(clew("\"s\""), "\"s\"");
  EXPECT_EQ(clew("'x"), "(quote x)");
  EXPECT_EQ(clew(""), "");
  EXPECT_EQ(clew("; only a comment\n\n"), "");
}

TEST(ClewReader, ALineWithSeveralItemsIsAList) {
  EXPECT_EQ(clew("print \"a\" 1"), "(print \"a\" 1)");
  EXPECT_EQ(clew("+ (* 2 3) 4"), "(+ (* 2 3) 4)");
  EXPECT_EQ(clew("f a\ng b"), "(f a)\n(g b)");
}

TEST(ClewReader, ABlockIsOneElementPerLine) {
  EXPECT_EQ(clew("defun f (x)\n  print x\n  x\n"), "(defun f (x) (print x) x)");
  // One item with a block is a list too.
  EXPECT_EQ(clew("begin\n  a\n  b"), "(begin a b)");
  EXPECT_EQ(clew("a\n  b\n    c\n  d\ne"), "(a (b c) d)\ne");
  EXPECT_EQ(clew("if (> n 10)\n  10\n  n"), "(if (> n 10) 10 n)");
}

TEST(ClewReader, AParenthesizedDatumOverSeveralLinesContinuesItsLine) {
  // Rule 2: what follows the `)` on its line belongs to the line the datum started.
  EXPECT_EQ(clew("foo (bar\n  baz) qux\n  child"), "(foo (bar baz) qux child)");
  // Inside parentheses, newlines and indentation mean nothing (rule 1).
  EXPECT_EQ(clew("(defun f (x)\n        x)\n(f 1)"), "(defun f (x) x)\n(f 1)");
  // A string over two lines continues its line too.
  EXPECT_EQ(clew("print \"a\nb\" c\n  d"), "(print \"a\\nb\" c d)");
}

TEST(ClewReader, BlankAndCommentLinesDontCount) {
  EXPECT_EQ(clew("a\n\n  ; a comment at any column\n; and here\n  b\n\n  c ; trailing\n"),
            "(a b c)");
}

TEST(ClewReader, TopLevelLinesMayStartAtAnyColumn) {
  EXPECT_EQ(clew("  a\n  b"), "a\nb");
  // A line left of every open block starts a new top-level form.
  EXPECT_EQ(clew("    a\n      b\n  c\n    d"), "(a b)\n(c d)");
}

TEST(ClewReader, AssignmentIsInfix) {
  EXPECT_EQ(clew("n <- + n 1"), "(<- n (+ n 1))");
  EXPECT_EQ(clew("n <- (+ n 1)"), "(<- n (+ n 1))");
  EXPECT_EQ(clew("n <- 5"), "(<- n 5)");
  EXPECT_EQ(clew("n <<- + n 1"), "(<<- n (+ n 1))");
  EXPECT_EQ(clew("(ref \"t\" \"row\" i) <- 0"), "(<- (ref \"t\" \"row\" i) 0)");
  EXPECT_EQ(clew("@ui.page <- 2"), "(<- (ref \"ui.page\") 2)");
  // A string reads as a place too; running it is the TypeError (AssignFormsTest).
  EXPECT_EQ(clew("\"ui.page\" <- 2"), "(<- \"ui.page\" 2)");
  // The rest of the line and its block read as a line of their own.
  EXPECT_EQ(clew("rows <- if c\n  a\n  b"), "(<- rows (if c a b))");
  EXPECT_EQ(clew("x <-\n  f y"), "(<- x (f y))");
  EXPECT_EQ(clew("x <-\n  a\n  b"), "(<- x (a b))");
  EXPECT_EQ(clew("label <- if (> n 1)\n  \"many\"\n  \"one\""),
            "(<- label (if (> n 1) \"many\" \"one\"))");
  // Only as a line's second item, and never inside parentheses.
  EXPECT_EQ(clew("(x <- y)"), "(x <- y)");
  EXPECT_EQ(clew("<- x 5"), "(<- x 5)");
  EXPECT_EQ(clew("a b <- c"), "(a b <- c)");
  EXPECT_EQ(clew("defun bump ()\n  calls <<- + calls 1"),
            "(defun bump () (<<- calls (+ calls 1)))");
}

TEST(ClewReader, ABackslashGroupsItsBlock) {
  EXPECT_EQ(clew("let\n  \\\n    w 640\n    h 480\n  * w h"), "(let ((w 640) (h 480)) (* w h))");
  EXPECT_EQ(clew("\\\n  a\n  b c"), "(a (b c))");
  EXPECT_EQ(clew("\\"), "()");
  // Inside parentheses `\` is the classic symbol.
  EXPECT_EQ(clew("(a \\ b)"), dump::dump_all("(a \\ b)"));
}

TEST(ClewReader, IndentationErrorsSayWhere) {
  EXPECT_EQ(clew_error("a\n\tb"), "2:1 tab in indentation");
  EXPECT_EQ(clew_error("a\n  \tb"), "2:3 tab in indentation");
  EXPECT_EQ(clew_error("a\n    b\n  c"), "3:3 dedent to column 3 matches no open block");
  EXPECT_EQ(clew_error("a\n  b\n    c\n   d"), "4:4 dedent to column 4 matches no open block");
  // A tab between items, or inside parentheses, is ordinary whitespace.
  EXPECT_EQ(clew("a\tb\n  (c\n\td)"), "(a b (c d))");
}

TEST(ClewReader, OtherErrorsSayWhere) {
  EXPECT_EQ(clew_error("a )"), "1:3 unexpected ')' outside parentheses");
  EXPECT_EQ(clew_error("(a))"), "1:4 unexpected ')' outside parentheses");
  EXPECT_EQ(clew_error("a \\"), "1:3 `\\` (a group) must be alone on its line");
  EXPECT_EQ(clew_error("x <-"), "1:3 <- with no value");
  EXPECT_EQ(clew_error("x <<-"), "1:3 <<- with no value");
  // The classic errors, from the items, as the classic parser reports them.
  EXPECT_EQ(clew("a (b"), dump::dump_all("a (b"));
  EXPECT_EQ(clew("a\n  \"open"), dump::dump_all("a\n  \"open"));
  EXPECT_NE(clew("a (b").rfind("!error", 0), std::string::npos);
}

TEST(ClewReader, ParseReadsTheFirstForm) {
  EXPECT_EQ(dump::dump_one("a\n  b\nc", clew_options()), "(a b)");
  EXPECT_EQ(dump::dump_one("", clew_options()), "nil");
  // It stops where the second form starts, as the classic parse() stops after its datum.
  EXPECT_EQ(dump::dump_one("a\nb )", clew_options()), "a");
}

TEST(ClewReader, ItemsReadAsInClassicText) {
  const std::string items = "1 -2 3.5 #t nil \"a\\tb\" b\"\\xff\" sym 'q '(1 2)";
  EXPECT_EQ(clew(items), dump::dump_all("(" + items + ")"));
}

TEST(ClewReader, ReadsInSlicesAsItDoesWhole) {
  const std::string src = "defun f (x)\n"
                          "  total <- 0\n"
                          "  for r x\n"
                          "    total <- + total (get-attr r \"n\")\n"
                          "  let\n"
                          "    \\\n"
                          "      a 1\n"
                          "  total\n"
                          "f (list (dict \"n\" 1))\n";
  std::vector<std::string> whole;
  for (const value_t &v : parse_all(src, clew_options()))
    whole.push_back(dump::value(v));
  ASSERT_EQ(whole.size(), 2u);

  for (std::size_t slice : {1u, 2u, 3u, 7u}) {
    script_reader reader(src, clew_options());
    int slices = 1;
    while (!reader.step(slice))
      ++slices;
    std::vector<std::string> sliced;
    for (const value_t &v : reader.forms())
      sliced.push_back(dump::value(v));
    EXPECT_EQ(sliced, whole) << slice << " tokens a slice";
    if (slice == 1)
      EXPECT_GT(slices, 20);
  }
}

TEST(ClewReader, ScriptReaderReportsClewErrorsWhenItReachesThem) {
  script_reader reader("a\n  b\n c", clew_options());
  EXPECT_FALSE(reader.step(1));
  EXPECT_THROW(
      {
        while (!reader.step(1)) {
        }
      },
      parse_error);
}

TEST(ClewReader, LinesNestAtMostMaxDepthDeep) {
  parse_options opts = clew_options();
  opts.max_depth = 3;
  EXPECT_NO_THROW(parse_all("a\n b\n  c", opts));
  try {
    parse_all("a\n b\n  c\n   d", opts);
    FAIL() << "no error";
  } catch (const parse_error &e) {
    EXPECT_EQ(e.line(), 4u);
    EXPECT_EQ(e.col(), 4u);
    EXPECT_NE(std::string(e.what()).find("parser.max_depth"), std::string::npos);
  }
  // Deep blocks are read without native recursion.
  std::string deep;
  for (int i = 0; i < 3000; ++i)
    deep += std::string(static_cast<std::size_t>(i), ' ') + "a\n";
  const std::vector<value_t> forms = parse_all(deep, clew_options());
  ASSERT_EQ(forms.size(), 1u);
}

TEST(ClewReader, ClassicTextWithOneFormALineReadsTheSame) {
  const std::string src = "(set counter 0)\n"
                          "(defun bump ()\n"
                          "  (set counter (+ counter 1)))\n"
                          "\n"
                          "  ; comment\n"
                          "(bump)\n"
                          "'(1 2)\n";
  EXPECT_EQ(clew(src), dump::dump_all(src));
  // Several forms on one line are one form in clew: a list of them.
  EXPECT_EQ(clew("(set a 1) (set b 2) (+ a b)"), "((set a 1) (set b 2) (+ a b))");
}

// -- State references: `@path` ("State references" in docs/STATE_EXEC_GRAMMAR.md) --

namespace {

// parse_all() of classic text, dumped: one top-level form per line, or "!error line:col".
std::string sexp(const std::string &src) { return dump::dump_all(src); }

// The message of the parse_error that reading `src` throws, with its position.
std::string sexp_error(const std::string &src, const parse_options &opts = {}) {
  try {
    parse_all(src, opts);
  } catch (const parse_error &e) {
    return std::to_string(e.line()) + ":" + std::to_string(e.col()) + " " + e.what();
  }
  return "no error";
}

const std::string kNoPath = "@ needs a path after it: @name, @a.{i}, @\"a path\" or @(expr)";

} // namespace

TEST(StateRef, ATokenAfterAtIsItsTextAsAPath) {
  // The token's text, verbatim and never classified: a number, nil or #t is a path like any other.
  EXPECT_EQ(sexp("@ui.page"), "(ref \"ui.page\")");
  EXPECT_EQ(sexp("@42 @nil @#t @-1.5 @caf\xC3\xA9"),
            "(ref \"42\")\n(ref \"nil\")\n(ref \"#t\")\n(ref \"-1.5\")\n(ref \"caf\xC3\xA9\")");
  EXPECT_EQ(sexp("(f @a.b @c)"), "(f (ref \"a.b\") (ref \"c\"))");
  const value_t v = parse("@ui.page");
  const auto &l = *std::get<list_ptr>(v.v);
  ASSERT_EQ(l.size(), 2u);
  EXPECT_EQ(std::get<symbol>(l[0].v).name, "ref");
  EXPECT_EQ(std::get<std::string>(l[1].v), "ui.page");
}

TEST(StateRef, AStringAListAQuoteOrAnotherAtIsTheDatumAfterIt) {
  EXPECT_EQ(sexp("@\"a path\""), "(ref \"a path\")");
  EXPECT_EQ(sexp("@(f x)"), "(ref (f x))");
  EXPECT_EQ(sexp("@(ref t \"x\")"), "(ref (ref t \"x\"))");
  EXPECT_EQ(sexp("@'x"), "(ref (quote x))");
  EXPECT_EQ(sexp("@@p"), "(ref (ref \"p\"))");
  EXPECT_EQ(sexp("@@\"a b\""), "(ref (ref \"a b\"))");
  EXPECT_EQ(sexp("'@x ''@x"), "(quote (ref \"x\"))\n(quote (quote (ref \"x\")))");
}

TEST(StateRef, InsideATokenAtIsASymbolCharacter) {
  EXPECT_EQ(sexp("a@b x@ (f a@)"), "a@b\nx@\n(f a@)");
  EXPECT_EQ(sexp("@a@b"), "(ref \"a@b\")");
}

TEST(StateRef, ThePathTokenEndsWhereAnyTokenEnds) {
  EXPECT_EQ(sexp("@a\"b\""), "(ref \"a\")\n\"b\"");
  EXPECT_EQ(sexp("@a(b)"), "(ref \"a\")\n(b)");
  EXPECT_EQ(sexp("@a'b"), "(ref \"a\")\n(quote b)");
  EXPECT_EQ(sexp("(f @a)"), "(f (ref \"a\"))");
  EXPECT_EQ(sexp("@a;c\n1"), "(ref \"a\")\n1");
  // b"..." is a byte string only at a datum's start; after `@`, `b` is the path's token.
  EXPECT_EQ(sexp("@b\"x\""), "(ref \"b\")\n\"x\"");
}

TEST(StateRef, AnAtWithNoPathIsAnErrorAtTheAt) {
  EXPECT_EQ(sexp_error("@"), "1:1 " + kNoPath);
  EXPECT_EQ(sexp_error("@ x"), "1:1 " + kNoPath); // unlike a quote, never across atmosphere
  EXPECT_EQ(sexp_error("@\nx"), "1:1 " + kNoPath);
  EXPECT_EQ(sexp_error("@;c\nx"), "1:1 " + kNoPath);
  EXPECT_EQ(sexp_error("(f @)"), "1:4 " + kNoPath);
  EXPECT_EQ(sexp_error("a\n  @"), "2:3 " + kNoPath);
  EXPECT_EQ(sexp_error("'@"), "1:2 " + kNoPath);
  EXPECT_EQ(sexp_error("@@ x"), "1:2 " + kNoPath);
  EXPECT_EQ(sexp_error("@,x"), "1:1 " + kNoPath);
  EXPECT_THROW(parse("@"), parse_error);
}

TEST(StateRef, EachAtIsOneLevelOfNesting) {
  parse_options opts;
  opts.max_depth = 1;
  EXPECT_EQ(dump::dump_all("@x @\"x\"", opts), "(ref \"x\")\n(ref \"x\")");
  const std::string too_deep = "nesting deeper than 1 levels (state_exec setting parser.max_depth)";
  EXPECT_EQ(sexp_error("@(f)", opts), "1:2 " + too_deep);
  EXPECT_EQ(sexp_error("(@x)", opts), "1:2 " + too_deep);
  EXPECT_EQ(sexp_error("'@x", opts), "1:2 " + too_deep);
  EXPECT_EQ(sexp_error("@@x", opts), "1:2 " + too_deep);
}

TEST(StateRef, ReadsInSlicesAsItDoesWhole) {
  const std::string src = "(f @a @\"b c\" @(g @d) '@e @@f)\n@x @'y";
  std::vector<std::string> whole;
  for (const value_t &v : parse_all(src))
    whole.push_back(dump::value(v));
  ASSERT_EQ(whole.size(), 3u);
  for (std::size_t slice : {1u, 2u, 3u, 7u}) {
    script_reader reader(src, parse_options{});
    while (!reader.step(slice)) {
    }
    std::vector<std::string> sliced;
    for (const value_t &v : reader.forms())
      sliced.push_back(dump::value(v));
    EXPECT_EQ(sliced, whole) << slice << " tokens a slice";
  }
}

TEST(StateRef, ClewItemsReadItAsClassicTextDoes) {
  EXPECT_EQ(clew("x <- @ui.page\n"
                 "if @flag\n"
                 "  print @\"a b\"\n"
                 "@t.row.3 <- 0\n"),
            "(<- x (ref \"ui.page\"))\n(if (ref \"flag\") (print (ref \"a b\")))\n"
            "(<- (ref \"t.row.3\") 0)");
  EXPECT_EQ(clew_error("x <- @\n"), "1:6 " + kNoPath);
}

// The clew sugar (Joe, 2026-12-20; STATE_EXEC_GRAMMAR.md, "Indexing and groups"). It is in the
// classic parser, so both dialects have it, inside parentheses too; state_exec_grammar_test has
// the token-level cases.
TEST(Sugar, AnIndexIsAtOfTheDatumBeforeIt) {
  EXPECT_EQ(sexp("row[0] cfg[\"w\"] raster[x, y] m[i][j]"),
            "(at row 0)\n(at cfg \"w\")\n(at raster x y)\n(at (at m i) j)");
  EXPECT_EQ(sexp("row[+ i 1] row[(+ i 1)] row[f] row[(f)]"),
            "(at row (+ i 1))\n(at row (+ i 1))\n(at row f)\n(at row (f))");
  EXPECT_EQ(sexp("(f a)[0] \"ab\"[1] 'x[0] @t.l[0] ~x[0] '~x[0]"),
            "(at (f a) 0)\n(at \"ab\" 1)\n(at (quote x) 0)\n(at (ref \"t.l\") 0)\n(~ (at x 0))\n"
            "(quote (~ (at x 0)))");
  EXPECT_EQ(sexp("r[\n  i,\n  j ; the column\n]"), "(at r i j)");
  EXPECT_EQ(sexp("(<- raster[x, y] 0xFF)"), "(<- (at raster x y) 255)");
}

TEST(Sugar, ABraceIsAGroupAndAPathSegment) {
  EXPECT_EQ(sexp("{f x} {x} (g {+ a b} c)"), "(f x)\nx\n(g (+ a b) c)");
  EXPECT_EQ(sexp("{\n  f\n  x\n}"), "(f x)");
  EXPECT_EQ(sexp("@t.row.{i} @{p} @a.b.{i}.c.d"),
            "(ref \"t.row\" i)\n(ref p)\n(ref \"a.b\" i \"c.d\")");
  EXPECT_EQ(sexp("@t.{@cur.{k}}.v"), "(ref \"t\" (ref \"cur\" k) \"v\")");
  EXPECT_EQ(sexp("@t.{\n  + i 1\n}.v[0]"), "(at (ref \"t\" (+ i 1) \"v\") 0)");
  EXPECT_EQ(sexp("@{a}.{b}"), "(ref a b)");
}

TEST(Sugar, ErrorsSayWhere) {
  EXPECT_EQ(sexp_error("row [0]"),
            "1:5 `[` indexes what is right before it, with no space between: row[0]");
  EXPECT_EQ(sexp_error("a[]"), "1:3 [ ] needs a value here");
  EXPECT_EQ(sexp_error("a[1,]"), "1:5 [ ] needs a value here");
  EXPECT_EQ(sexp_error("a[,1]"), "1:3 an index in [ ] needs a value here");
  EXPECT_EQ(sexp_error("a,b"), "1:2 `,` separates the indices in [ ]: raster[x, y]");
  EXPECT_EQ(sexp_error("a]"), "1:2 `]` with no `[` open");
  EXPECT_EQ(sexp_error("(a])"), "1:3 `]` inside parentheses: close the ( first");
  EXPECT_EQ(sexp_error("(a[1)"), "1:5 `)` inside [ ]: close the [ first");
  EXPECT_EQ(sexp_error("{a)"), "1:3 `)` inside { }: close the { first");
  EXPECT_EQ(sexp_error("{}"), "1:2 { } needs a value here");
  EXPECT_EQ(sexp_error("a}"), "1:2 `}` with no `{` open");
  EXPECT_EQ(sexp_error("a[1").substr(4), "unclosed [");
  EXPECT_EQ(sexp_error("{a").substr(4), "unclosed {");
  EXPECT_EQ(sexp_error("@a{i}"), "1:3 `{` in a path comes after a `.`: @a.{i}");
  EXPECT_EQ(sexp_error("a.{i}"), "1:3 `{` after `.` is a path's segment only in an @path: @a.{i}");
  EXPECT_NE(sexp_error("@a.{i}x"), "no error");
  EXPECT_NE(sexp_error("@a.{i}."), "no error");
  EXPECT_NE(sexp_error("@a..{i}"), "no error");
  EXPECT_NE(sexp_error("@.{i}"), "no error");
  EXPECT_NE(sexp_error("@a.{i}.b..{j}"), "no error");
}

TEST(Sugar, NumbersInHexOctalAndBinary) {
  EXPECT_EQ(sexp("0xFF 0x1f 0o17 0b1010 -0x10 +0b1 0"), "255\n31\n15\n10\n-16\n1\n0");
  EXPECT_EQ(sexp("0xFFFFFFFFFFFFFFFF 0x8000000000000000 -0x8000000000000000"),
            "-1\n-9223372036854775808\n-9223372036854775808");
  EXPECT_EQ(
      sexp_error("017"),
      "1:1 an integer can't start with 0: write 0o17 for octal, or drop the zeros for decimal");
  EXPECT_EQ(
      sexp_error("(f -007)"),
      "1:4 an integer can't start with 0: write 0o7 for octal, or drop the zeros for decimal");
  EXPECT_EQ(sexp_error("0x"), "1:1 a hex number needs digits after 0x");
  EXPECT_EQ(sexp_error("0b"), "1:1 a binary number needs digits after 0b");
  EXPECT_EQ(sexp_error("0xG1"), "1:1 `G` isn't a hex digit, in 0xG1");
  EXPECT_EQ(sexp_error("0o18"), "1:1 `8` isn't an octal digit, in 0o18");
  EXPECT_EQ(sexp_error("0x10000000000000000"),
            "1:1 the hex number 0x10000000000000000 doesn't fit in 64 bits");
  EXPECT_EQ(sexp_error("-0x8000000000000001"),
            "1:1 -0x8000000000000001 is below the smallest int, -2^63");
  // A float may start with 0, and a token that isn't all digits is a symbol, as before.
  EXPECT_EQ(sexp("0.5 00.5 0e3 0abc"), "0.5\n0.5\n0.0\n|0abc|");
}

TEST(Sugar, CsOperatorsAreSymbols) {
  EXPECT_EQ(
      sexp("(<< x 4) (| a b) (^ a b) (& a b) (== a b) (&& a b) (|| a b) ~ a|b"),
      "(<< x 4)\n(|\\|| a b)\n(^ a b)\n(& a b)\n(== a b)\n(&& a b)\n(|\\|\\|| a b)\n~\n|a\\|b|");
  EXPECT_EQ(sexp("~x ~(f) ~~y a~b"), "(~ x)\n(~ (f))\n(~ (~ y))\na~b");
}

TEST(Sugar, ClewLinesHaveIt) {
  EXPECT_EQ(clew("row[0] <- 1\n"
                 "cfg[\"w\"] <- 640\n"
                 "raster[x, y] <- 0xFF\n"
                 "@t.row.{i} <- row[0]\n"
                 "mask <- ~(<< 1 0o4)\n"),
            "(<- (at row 0) 1)\n(<- (at cfg \"w\") 640)\n(<- (at raster x y) 255)\n"
            "(<- (ref \"t.row\" i) (at row 0))\n(<- mask (~ (<< 1 4)))");
  // A bracket or brace over several lines is one item, as parentheses are.
  EXPECT_EQ(clew("@t.{\n  + i 1\n} <- 0\nnext"), "(<- (ref \"t\" (+ i 1)) 0)\nnext");
  EXPECT_EQ(clew("print raster[\n  x,\n  y\n] done"), "(print (at raster x y) done)");
  EXPECT_EQ(clew("if {f x}\n  y"), "(if (f x) y)");
}

// The rows of CLEW_GRAMMAR.md's error table that come from the sugar.
TEST(Sugar, ClewErrorsSayWhere) {
  EXPECT_EQ(clew_error("print row [0]"),
            "1:11 `[` indexes what is right before it, with no space between: row[0]");
  EXPECT_EQ(clew_error("f a,b"), "1:4 `,` separates the indices in [ ]: raster[x, y]");
  EXPECT_EQ(
      clew_error("x <- 017"),
      "1:6 an integer can't start with 0: write 0o17 for octal, or drop the zeros for decimal");
  EXPECT_EQ(clew_error("a\n  ]"), "2:3 `]` with no `[` open");
  EXPECT_NE(clew_error("@.{i} <- 1"), "no error");
}

TEST(Sugar, ReadsInSlicesAsItDoesWhole) {
  const std::string src = "(f a[0] m[i, j] {g x} @t.{i}.v ~b 0xFF)\n@a.{@b.{c}}[1]";
  std::vector<std::string> whole;
  for (const value_t &v : parse_all(src))
    whole.push_back(dump::value(v));
  ASSERT_EQ(whole.size(), 2u);
  for (std::size_t slice : {1u, 2u, 3u, 7u}) {
    script_reader reader(src, parse_options{});
    while (!reader.step(slice)) {
    }
    std::vector<std::string> sliced;
    for (const value_t &v : reader.forms())
      sliced.push_back(dump::value(v));
    EXPECT_EQ(sliced, whole) << slice << " tokens a slice";
  }
}

TEST(Sugar, EachBracketIsOneLevelOfNesting) {
  parse_options opts;
  opts.max_depth = 1;
  EXPECT_EQ(dump::dump_all("a[0] {x}", opts), "(at a 0)\nx");
  EXPECT_NE(sexp_error("a[(f)]", opts), "no error");
  EXPECT_NE(sexp_error("{(f)}", opts), "no error");
}

// Infix (rule 7; Joe, 2026-12-20; STATE_EXEC_GRAMMAR.md, "Infix"): the operators among a clew
// line's items, or a [ ] or { } part's in either dialect, read as calls with Rust's precedence.
// Inside parentheses every call stays prefix.
TEST(Infix, PrecedenceIsRustsAndEveryOperatorIsLeftAssociative) {
  EXPECT_EQ(clew("a + b * c\na * b + c\na - b - c\na / b / c\na % b != 0\n"),
            "(+ a (* b c))\n(+ (* a b) c)\n(- (- a b) c)\n(/ (/ a b) c)\n(!= (% a b) 0)");
  // &, ^ and | bind tighter than the comparisons, unlike C.
  EXPECT_EQ(clew("n & 1 == 1\na | b ^ c & d\n1 << n | m\na > b >> 1\n"),
            "(== (& n 1) 1)\n(|\\|| a (^ b (& c d)))\n(|\\|| (<< 1 n) m)\n(> a (>> b 1))");
  EXPECT_EQ(clew("x < y && y <= z || w\na >= b || c != d && e == f\n"),
            "(|\\|\\|| (&& (< x y) (<= y z)) w)\n(|\\|\\|| (>= a b) (&& (!= c d) (== e f)))");
}

TEST(Infix, MinusAndTildeBeforeAValueAreUnary) {
  EXPECT_EQ(clew("a * - b\na & ~ k\na & ~k\n- - x\n"),
            "(* a (- b))\n(& a (~ k))\n(& a (~ k))\n(- (- x))");
  // Right after a head `-` is binary, by the second item; a line that starts with an operator is
  // a prefix call, as before.
  EXPECT_EQ(clew("print - x\nprint (- x)\nprint {- x}\n- x * 2\n+ n 1\nx -1\n"),
            "(- print x)\n(print (- x))\n(print (- x))\n(- (* x 2))\n(+ n 1)\n(x -1)");
}

TEST(Infix, AnOperatorAfterTheHeadMakesItsOnlyArgument) {
  EXPECT_EQ(clew("print x + 1\n"
                 "if n & 1 == 1\n"
                 "  print \"odd\"\n"
                 "while i < n\n"
                 "  i <- i + 1\n"
                 "return x * 2\n"),
            "(print (+ x 1))\n(if (== (& n 1) 1) (print \"odd\"))\n(while (< i n) (<- i (+ i 1)))\n"
            "(return (* x 2))");
  EXPECT_EQ(clew("x <- a + b\ny <- f a + b\nz <<- z * 2\nw <- + w 1\nv <- if a < b\n  1\n  2\n"),
            "(<- x (+ a b))\n(<- y (f (+ a b)))\n(<<- z (* z 2))\n(<- w (+ w 1))\n"
            "(<- v (if (< a b) 1 2))");
  EXPECT_EQ(clew("print {a + 1} {b + 1}\n{a + b} * c\nx <- {a +\n  b}\nprint ~ x\n"),
            "(print (+ a 1) (+ b 1))\n(* (+ a b) c)\n(<- x (+ a b))\n(print (~ x))");
  // A comment after an infix line follows its value.
  EXPECT_EQ(clew("x <- a + b ; sum\nif a < b ; test\n  f\n"), "(<- x (+ a b))\n(if (< a b) f)");
}

TEST(Infix, ParenthesesStayPrefix) {
  EXPECT_EQ(clew("(+ a b)\n(reduce + 0 xs)\nf (a + b)\n= a b\n"),
            "(+ a b)\n(reduce + 0 xs)\n(f (a + b))\n(= a b)");
  EXPECT_EQ(sexp("(a + b) (f - x)"), "(a + b)\n(f - x)");
}

TEST(Infix, BracketsAndBracesHaveItInBothDialects) {
  EXPECT_EQ(sexp("row[i + 1] {a + b} (f {a < b} c) @t.{i * 2}.v raster[x + 1, y * w]"),
            "(at row (+ i 1))\n(+ a b)\n(f (< a b) c)\n(ref \"t\" (* i 2) \"v\")\n"
            "(at raster (+ x 1) (* y w))");
  EXPECT_EQ(sexp("{f x + 1} {- x} {+ a b} row[- i]"),
            "(f (+ x 1))\n(- x)\n(+ a b)\n(at row (- i))");
  EXPECT_EQ(clew("row[i + 1] <- row[i] - 1\n"), "(<- (at row (+ i 1)) (- (at row i) 1))");
}

// `..` joins (Joe, 2026-12-25): below every number operator, above the comparisons, and a chain
// is one call. A group or a parenthesized call stays a call of its own.
// The dump writes the symbol `..` as |..| (bars around any name that starts with a dot and then a
// dot, as |...|); the reader reads `..` itself as that symbol.
TEST(Infix, AJoinChainIsOneCall) {
  EXPECT_EQ(clew("title <- name .. \" (\" .. kind .. \")\"\n"),
            "(<- title (|..| name \" (\" kind \")\"))");
  EXPECT_EQ(clew("a .. b == c\nx + 1 .. s\na .. b | c\nprint a .. b\n"),
            "(== (|..| a b) c)\n(|..| (+ x 1) s)\n(|..| a (|\\|| b c))\n(print (|..| a b))");
  EXPECT_EQ(clew("{a .. b} .. c\na .. (.. b c)\na .. b .. c .. d\n.. a b\n"),
            "(|..| (|..| a b) c)\n(|..| a (|..| b c))\n(|..| a b c d)\n(|..| a b)");
  EXPECT_EQ(sexp("{a .. b .. c} row[i .. j] (.. a b)"),
            "(|..| a b c)\n(at row (|..| i j))\n(|..| a b)");
  EXPECT_EQ(clew_error("x <- a .."), "1:8 `..` needs a value after it");
  // A long chain is one call, so it nests no deeper.
  parse_options opts = clew_options();
  opts.max_depth = 2;
  EXPECT_EQ(dump::dump_all("a .. b .. c .. d .. e", opts), "(|..| a b c d e)");
}

// The rows of CLEW_GRAMMAR.md's error table that come from infix.
TEST(Infix, ErrorsSayWhere) {
  EXPECT_EQ(clew_error("x <- a +"), "1:8 `+` needs a value after it");
  EXPECT_EQ(clew_error("a + * b"), "1:5 `*` needs a value before it");
  const auto starts = [](const std::string &text, const std::string &with) {
    return text.starts_with(with) ? with : text;
  };
  const std::string two = "two values with no operator between them";
  EXPECT_EQ(starts(clew_error("f a b + c"), "1:5 " + two), "1:5 " + two);
  EXPECT_EQ(starts(clew_error("reduce + 0 xs"), "1:12 " + two), "1:12 " + two);
  EXPECT_EQ(clew_error("a < b < c"), "1:7 comparisons don't chain: write a < b && b < c");
  EXPECT_EQ(clew_error("a + b ~ c"), "1:7 `~` goes before the value it inverts: a & ~b");
  const std::string eq = "1:3 `=` doesn't assign or compare here";
  EXPECT_EQ(starts(clew_error("x = 1"), eq), eq);
  const std::string block = "1:1 a line that is an infix expression has no block";
  EXPECT_EQ(starts(clew_error("a + b\n  c"), block), block);
  EXPECT_EQ(clew_error("row[i +]"), "1:8 `+` needs a value after it");
  EXPECT_EQ(sexp_error("row[i +]"), "1:8 `+` needs a value after it");
  EXPECT_EQ(sexp_error("{a == b == c}"), "1:13 comparisons don't chain: write a < b && b < c");
}

TEST(Infix, AChainNestsNoDeeperThanMaxDepth) {
  parse_options opts = clew_options();
  opts.max_depth = 3;
  EXPECT_EQ(dump::dump_all("a + b + c + d", opts), "(+ (+ (+ a b) c) d)");
  EXPECT_NE(sexp_error("a + b + c + d + e", opts)
                .find("an infix expression nested deeper than 3 "
                      "levels"),
            std::string::npos);
}

TEST(Infix, ReadsInSlicesAsItDoesWhole) {
  const std::string src = "x <- a + b * c\nif n & 1 == 1\n  print row[i + 1] {f - g}\n"
                          "y <- - a * b\n{a + b} * c\n";
  std::vector<std::string> whole;
  for (const value_t &v : parse_all(src, clew_options()))
    whole.push_back(dump::value(v));
  ASSERT_EQ(whole.size(), 4u);
  for (std::size_t slice : {1u, 2u, 3u, 7u}) {
    script_reader reader(src, clew_options());
    while (!reader.step(slice)) {
    }
    std::vector<std::string> sliced;
    for (const value_t &v : reader.forms())
      sliced.push_back(dump::value(v));
    EXPECT_EQ(sliced, whole) << slice << " tokens a slice";
  }
}

// ++x, --x, x++ and x-- (Joe, 2026-12-25): a ++ or -- joined before a name, an @path or a `(`, or
// after a name, a path's text, `]`, `)` or `"`, in either dialect and inside parentheses. Postfix
// binds tighter than prefix and ~, and an index tighter than both, as in C. Apart, ++ is a symbol.
TEST(Steps, ReadJoinedToTheirPlace) {
  EXPECT_EQ(sexp("x++ ++x x-- --x"), "(post++ x)\n(++ x)\n(post-- x)\n(-- x)");
  EXPECT_EQ(sexp("row[i]++ ++row[i] (nth xs 0)++ ++(nth xs 0) *n*++ r[x, y]--"),
            "(post++ (at row i))\n(++ (at row i))\n(post++ (nth xs 0))\n(++ (nth xs 0))\n"
            "(post++ *n*)\n(post-- (at r x y))");
  EXPECT_EQ(sexp("@a.b++ ++@a.b @t.{i}++ @t.{i}.n-- @\"c++\"++ @3++"),
            "(post++ (ref \"a.b\"))\n(++ (ref \"a.b\"))\n(post++ (ref \"t\" i))\n"
            "(post-- (ref \"t\" i \"n\"))\n(post++ (ref \"c++\"))\n(post++ (ref \"3\"))");
  EXPECT_EQ(sexp("(print x++ ++y) xs[i++] ~x++ ~++x 'x++ x++[0]"),
            "(print (post++ x) (++ y))\n(at xs (post++ i))\n(~ (post++ x))\n(~ (++ x))\n"
            "(post++ (quote x))\n(at (post++ x) 0)");
  EXPECT_EQ(clew("y <- x++ * 2\nprint i++ + i++\nn--\n++@hits\n"),
            "(<- y (* (post++ x) 2))\n(print (+ (post++ i) (post++ i)))\n(post-- n)\n"
            "(++ (ref \"hits\"))");
  // Apart, or with nothing a name starts with, ++ is a token as before; post++ is the form's name.
  EXPECT_EQ(sexp("(++ x) (post-- x) ++ post++ c+ a++b +++ --5 x+++ x-++ a.++"),
            "(++ x)\n(post-- x)\n++\npost++\nc+\na++b\n+++\n--5\nx+++\nx-++\na.++");
  // (post++ x) is a level, as @x is: alone it fits max_depth 1, inside a call or around @a not.
  parse_options opts;
  opts.max_depth = 1;
  EXPECT_EQ(dump::dump_all("x++ --y", opts), "(post++ x)\n(-- y)");
  EXPECT_NE(sexp_error("(f x++)", opts), "no error");
  EXPECT_NE(sexp_error("++@a", opts), "no error");
}

TEST(StateRef, ASymbolWhoseNameStartsWithAtDumpsInBars) {
  // Only made at run time now: its bare name would read as a state reference.
  EXPECT_EQ(dump::value(value_t(symbol{"@x"})), "|@x|");
  EXPECT_EQ(dump::value(value_t(symbol{"a@b"})), "a@b");
}
