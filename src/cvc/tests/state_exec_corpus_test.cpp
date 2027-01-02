// Parses every DSL script the repo carries (state_exec_corpus/scripts.txt, a frozen snapshot made
// by gen_state_exec_corpus.py) and compares each parse with state_exec_corpus/expected.txt. The
// grammar work (docs/STATE_EXEC_GRAMMAR.md) replaces the parser; this pins how every existing
// script reads, so a change to that is visible in the same PR as an expected.txt diff.
//
// Regenerate expected.txt after an intended change:  CVC_UPDATE_GOLDENS=1 state_exec_corpus_test
//
// It also reads the corpus as clew (docs/CLEW.md) and checks which scripts read differently, and
// checks that each `clew` block in the docs reads as the `lisp` block it is paired with.
//
// And the printer (printer.h): every corpus script, and each docs `lisp` block, written as
// s-expressions and as clew reads back as it was; and the printer's layout, its escapes and what
// it refuses.

#include "state_exec_grammar_dump.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cvc/state/state_exec/printer.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iostream>
#include <limits>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace dump = cvc::state_exec::grammar_dump;
namespace se = cvc::state_exec;

namespace {

const std::string kMark = "@@@ script ";

fs::path corpus_dir() { return fs::path(__FILE__).parent_path() / "state_exec_corpus"; }

std::string read_file(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  std::string s = ss.str();
  // The files are LF-only (.gitattributes); undo a CRLF checkout anyway.
  for (auto i = s.find("\r\n"); i != std::string::npos; i = s.find("\r\n", i))
    s.erase(i, 1);
  return s;
}

// Split "@@@ script <source>\n<body>\n" entries into (source, body) pairs. A body is everything up
// to the next entry's mark, minus the one '\n' that ends it.
std::vector<std::pair<std::string, std::string>> read_entries(const fs::path &p) {
  const std::string text = read_file(p);
  std::vector<std::pair<std::string, std::string>> out;
  // The mark only counts at the start of a line (the header comment mentions it).
  std::size_t pos = text.compare(0, kMark.size(), kMark) == 0 ? 0 : text.find("\n" + kMark);
  if (pos != std::string::npos && text[pos] == '\n')
    ++pos;
  while (pos != std::string::npos) {
    const std::size_t eol = text.find('\n', pos);
    std::string source = text.substr(pos + kMark.size(), eol - pos - kMark.size());
    std::size_t next = text.find("\n" + kMark, eol);
    std::string body =
        text.substr(eol + 1, (next == std::string::npos ? text.size() : next + 1) - (eol + 1));
    if (!body.empty() && body.back() == '\n')
      body.pop_back();
    out.emplace_back(std::move(source), std::move(body));
    pos = next == std::string::npos ? next : next + 1;
  }
  return out;
}

} // namespace

TEST(StateExecCorpus, EveryScriptParsesAsRecorded) {
  const auto scripts = read_entries(corpus_dir() / "scripts.txt");
  ASSERT_GT(scripts.size(), 100u) << "corpus missing: " << corpus_dir() / "scripts.txt";

  std::vector<std::string> actual;
  std::size_t errors = 0;
  for (const auto &[source, script] : scripts) {
    actual.push_back(dump::dump_all(script));
    errors += actual.back().rfind("!error", 0) == 0;
  }
  std::cout << scripts.size() << " scripts, " << errors << " parse errors\n";

  const fs::path expected_path = corpus_dir() / "expected.txt";
  if (const char *update = std::getenv("CVC_UPDATE_GOLDENS"); update && *update == '1') {
    std::ofstream out(expected_path, std::ios::binary);
    out << "# Expected parses of scripts.txt, in the grammar_dump format of\n"
           "# state_exec_grammar_dump.h. Written by state_exec_corpus_test with\n"
           "# CVC_UPDATE_GOLDENS=1; do not edit by hand.\n";
    for (std::size_t i = 0; i < scripts.size(); ++i)
      out << kMark << scripts[i].first << '\n' << actual[i] << '\n';
    GTEST_SKIP() << "wrote " << expected_path;
  }

  const auto expected = read_entries(expected_path);
  ASSERT_EQ(expected.size(), scripts.size())
      << expected_path << " is stale; regenerate it with CVC_UPDATE_GOLDENS=1";
  int shown = 0;
  for (std::size_t i = 0; i < scripts.size(); ++i) {
    ASSERT_EQ(expected[i].first, scripts[i].first)
        << expected_path << " is stale; regenerate it with CVC_UPDATE_GOLDENS=1";
    if (actual[i] != expected[i].second && ++shown <= 20)
      ADD_FAILURE() << scripts[i].first << "\n--- script\n"
                    << scripts[i].second << "\n--- expected\n"
                    << expected[i].second << "\n--- actual\n"
                    << actual[i];
  }
  EXPECT_EQ(shown, 0) << shown << " scripts parse differently from " << expected_path;
}

namespace {

cvc::state_exec::parse_options clew_options() {
  cvc::state_exec::parse_options opts;
  opts.dialect = cvc::state_exec::text_dialect::clew;
  return opts;
}

// A fenced code block of a Markdown file: its info string ("lisp", "clew", "clew printed") and
// its text.
struct code_block {
  std::string lang;
  std::string text;
  std::size_t line = 0; // the line of its opening fence

  // The info string's first word, the block's language.
  std::string language() const { return lang.substr(0, lang.find(' ')); }
  // Whether the info string has `word` after the language.
  bool has(const std::string &word) const {
    std::istringstream in(lang);
    std::string w;
    in >> w;
    while (in >> w)
      if (w == word)
        return true;
    return false;
  }
};

// The fenced (```) code blocks of `md`. A fence may be indented, as in a list item; its block's
// lines lose up to that much indentation.
std::vector<code_block> code_blocks(const std::string &md) {
  std::vector<code_block> out;
  std::istringstream in(md);
  std::string line;
  std::size_t line_no = 0;
  bool open = false;
  std::size_t indent = 0;
  while (std::getline(in, line)) {
    ++line_no;
    const std::size_t lead = line.find_first_not_of(' ');
    const bool fence = lead != std::string::npos && line.compare(lead, 3, "```") == 0;
    if (!open && fence) {
      open = true;
      indent = lead;
      out.push_back({line.substr(lead + 3), "", line_no});
    } else if (open && fence) {
      open = false;
    } else if (open) {
      const std::size_t strip = std::min(indent, lead == std::string::npos ? line.size() : lead);
      out.back().text += line.substr(strip) + "\n";
    }
  }
  return out;
}

} // namespace

// Clew is opt-in because it is almost, not quite, a superset of the classic text (the
// state-exec-lang workstream's SCOPING.md, section 2.4). Read as clew, every script the repo
// carries reads the same except these, each of which has several top-level forms on one line, so
// clew reads them as one list of those forms.
TEST(StateExecCorpus, ClewReadsEveryScriptAsTheClassicTextButTheKnownFew) {
  const auto scripts = read_entries(corpus_dir() / "scripts.txt");
  ASSERT_GT(scripts.size(), 100u);
  const std::vector<std::string> known = {
      "docs/STATE_EXEC_DEVELOPER_GUIDE.md:448",     // (memory-usage)   (memory-limit), and two more
      "src/cvc/tests/state_exec_gaps_test.cpp:145", // (set a 1) (set b 2) (+ a b)
      "src/cvc/tests/state_exec_gaps_test.cpp:286", // (set a 4) (set b 5) (+ a b)
      "src/cvc/tests/state_exec_gaps_test.cpp:629", // (set c 1) (+ c 1)
      "src/cvc/tests/state_exec_parser_test.cpp:152", // (defun f (x) x) (f 42)
  };
  std::vector<std::string> differ;
  for (const auto &[source, script] : scripts) {
    const std::string classic = dump::dump_all(script);
    const std::string clew = dump::dump_all(script, clew_options());
    if (clew != classic) {
      differ.push_back(source);
      if (std::find(known.begin(), known.end(), source) == known.end())
        ADD_FAILURE() << source << " reads differently as clew\n--- script\n"
                      << script << "\n--- classic\n"
                      << classic << "\n--- clew\n"
                      << clew;
    }
  }
  EXPECT_EQ(differ, known);
}

// docs/CLEW.md shows each example twice, a `lisp` block and then the same in a `clew` block: the
// two must read as the same forms, so the guide can't drift from the reader. Any other `clew`
// block must read without error. The printer writes each `lisp` block as clew that reads back as
// it, and a block marked `clew printed` is exactly what it writes, so the guide shows the
// printer's output where it says so.
TEST(StateExecCorpus, EveryClewBlockInTheDocsReadsAsItsLispBlock) {
  const fs::path docs =
      corpus_dir().parent_path().parent_path().parent_path().parent_path() / "docs";
  ASSERT_TRUE(fs::is_directory(docs)) << docs;
  std::size_t pairs = 0, printed = 0;
  for (const auto &entry : fs::recursive_directory_iterator(docs)) {
    if (!entry.is_regular_file() || entry.path().extension() != ".md")
      continue;
    const std::vector<code_block> blocks = code_blocks(read_file(entry.path()));
    for (std::size_t i = 0; i < blocks.size(); ++i) {
      if (blocks[i].language() != "clew")
        continue;
      const std::string where =
          entry.path().filename().string() + ":" + std::to_string(blocks[i].line);
      const std::string clew = dump::dump_all(blocks[i].text, clew_options());
      EXPECT_NE(clew.rfind("!error", 0), 0u) << where << ": " << clew << "\n" << blocks[i].text;
      if (i == 0 || blocks[i - 1].language() != "lisp")
        continue;
      ++pairs;
      const std::string lisp = dump::dump_all(blocks[i - 1].text);
      EXPECT_EQ(clew, lisp)
          << where << ": the clew block reads differently from the lisp block before it\n--- lisp\n"
          << blocks[i - 1].text << "--- clew\n"
          << blocks[i].text;
      se::print_options opts;
      opts.dialect = se::text_dialect::clew;
      const std::string written = se::print_script(se::parse_all(blocks[i - 1].text), opts);
      EXPECT_EQ(dump::dump_all(written, clew_options()), lisp)
          << where << ": the printer's clew for the lisp block reads differently\n"
          << written;
      if (blocks[i].has("printed")) {
        ++printed;
        EXPECT_EQ(written, blocks[i].text)
            << where << ": the block is marked `clew printed`, but the printer writes\n"
            << written;
      }
    }
  }
  EXPECT_GE(pairs, 6u);   // docs/CLEW.md's
  EXPECT_GE(printed, 3u); // its examples of the printer's layout
}

// ---- The printer (printer.h) ----------------------------------------------------------------

namespace {

se::print_options print_opts(se::text_dialect dialect, std::size_t width = 96) {
  se::print_options opts;
  opts.dialect = dialect;
  opts.width = width;
  return opts;
}

se::parse_options read_opts(se::text_dialect dialect) {
  se::parse_options opts;
  opts.dialect = dialect;
  return opts;
}

const char *name_of(se::text_dialect dialect) {
  return dialect == se::text_dialect::clew ? "clew" : "sexp";
}

constexpr se::text_dialect kDialects[] = {se::text_dialect::sexp, se::text_dialect::clew};

} // namespace

// E2 of the state-exec-lang workstream: every corpus script that reads, written as s-expressions
// and as clew, at the default width, a narrow one and none at all (every list breaks), reads back
// as the forms it was. Strict printing refuses only what the reader can't read back, and no
// corpus script holds such a thing.
TEST(StateExecPrinter, EveryCorpusScriptReadsBackInBothSpellings) {
  const auto scripts = read_entries(corpus_dir() / "scripts.txt");
  ASSERT_GT(scripts.size(), 100u);
  std::size_t printed = 0;
  for (const auto &[source, script] : scripts) {
    const std::string classic = dump::dump_all(script);
    if (classic.rfind("!error", 0) == 0)
      continue; // a script that doesn't read (expected.txt pins it)
    const std::vector<se::value_t> forms = se::parse_all(script);
    ++printed;
    for (se::text_dialect dialect : kDialects)
      for (std::size_t width : {std::size_t{96}, std::size_t{40}, std::size_t{0}}) {
        std::string text;
        try {
          text = se::print_script(forms, print_opts(dialect, width));
        } catch (const std::exception &e) {
          ADD_FAILURE() << source << ": " << name_of(dialect) << " at width " << width << ": "
                        << e.what() << "\n--- script\n"
                        << script;
          continue;
        }
        EXPECT_EQ(dump::dump_all(text, read_opts(dialect)), classic)
            << source << ": written as " << name_of(dialect) << " at width " << width
            << ", it reads differently\n--- script\n"
            << script << "\n--- written\n"
            << text;
      }
  }
  EXPECT_GT(printed, 500u);
}

// A list goes on one line when it fits; else its head and header arguments stay on the line and
// the rest go below. Clew writes a list as a line, without its parentheses, writes (<- t v) infix,
// and breaks a body form whose body holds a call.
TEST(StateExecPrinter, ALineWhenItFitsElseABlock) {
  const auto clew = [](const std::string &src, std::size_t width = 96) {
    return se::print_source(se::parse(src), print_opts(se::text_dialect::clew, width));
  };
  const auto sexp = [](const std::string &src, std::size_t width = 96) {
    return se::print_source(se::parse(src), print_opts(se::text_dialect::sexp, width));
  };
  EXPECT_EQ(clew("(f a (g b))"), "f a (g b)");
  EXPECT_EQ(clew("(<- x (+ x 1))"), "x <- x + 1");
  EXPECT_EQ(clew("(<<- n 0)"), "n <<- 0");
  EXPECT_EQ(clew("(<- x (f))"), "x <- (f)");
  EXPECT_EQ(clew("(<- (nth xs 0) 1)"), "(nth xs 0) <- 1");
  EXPECT_EQ(clew("(<- @a.b (+ @a.b 1))"), "@a.b <- @a.b + 1");
  EXPECT_EQ(clew("(if (> n 10) 10 n)"), "if {n > 10} 10 n");
  EXPECT_EQ(clew("(if (> n 10) (print n))"), "if n > 10\n  print n");
  EXPECT_EQ(clew("(begin (a b) (c d))"), "begin\n  a b\n  c d");
  EXPECT_EQ(clew("(<- f (lambda (x) (+ x 1)))"), "f <- lambda (x)\n  x + 1");
  EXPECT_EQ(clew("(defun f (x) (<- y (g x)) y)"), "defun f (x)\n  y <- g x\n  y");
  EXPECT_EQ(clew("(f aaaa bbbb cccc)", 10), "f aaaa\n  bbbb\n  cccc");
  EXPECT_EQ(clew("(f (g aaaa bbbb) cccc)", 12), "f (g aaaa bbbb)\n  cccc");
  EXPECT_EQ(clew("(f (g aaaa bbbb cccc dddd))", 12), "f\n  g aaaa\n    bbbb\n    cccc\n    dddd");
  EXPECT_EQ(sexp("(f (g aaaa bbbb cccc dddd))", 12),
            "(f\n  (g aaaa\n    bbbb\n    cccc\n    dddd))");
  EXPECT_EQ(sexp("(defun f (x) (<- y (g x)) y)"), "(defun f (x) (<- y (g x)) y)");
  EXPECT_EQ(sexp("(defun f (x) (<- y (g x)) y)", 20), "(defun f (x)\n  (<- y (g x))\n  y)");
  EXPECT_EQ(sexp("'(aaaa bbbb cccc)", 10), "'(aaaa bbbb\n   cccc)");
  EXPECT_EQ(clew("(print (str-concat aaaa bbbb))", 12), "print\n  str-concat aaaa\n    bbbb");
  // A script: each top-level form at column 1.
  EXPECT_EQ(se::print_script(se::parse_all("(<- n 0) (f n) x"), print_opts(se::text_dialect::clew)),
            "n <- 0\nf n\nx\n");
  EXPECT_EQ(se::print_script({}, print_opts(se::text_dialect::clew)), "");
  EXPECT_EQ(se::to_clew(se::parse("(f a)")), "f a");
}

// Shapes a clew line can't stand for keep their parentheses: (), (x), 'x, @x, and a list whose
// second item is <- or <<- (as a line it would be an assignment). (ref name) is a line, since
// @name would read the node "name". Each reads back.
TEST(StateExecPrinter, TheShapesThatKeepTheirParentheses) {
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"()", "()"},
      {"(f)", "(f)"},
      {"'x", "'x"},
      {"'(a b)", "'(a b)"},
      {"(x <- y)", "(x <- y)"},
      {"(x <<- y)", "(x <<- y)"},
      {"(<- x (y <- z))", "x <- (y <- z)"},
      {"(<- x (<- y z))", "x <- (<- y z)"},
      {"(<- a b c)", "<- a b c"},
      {"(ref name)", "@{name}"},
      {"(ref \"a.b\")", "@a.b"},
      {"(ref \"a b\")", "@\"a b\""},
      {"(ref \"@p\")", "@\"@p\""},
      {"(ref (f x))", "@(f x)"},
      {"(ref (ref \"p\"))", "@@p"},
      {"(ref 'x)", "@'x"},
      {"(ref ())", "@{()}"},
      {"(f (x <- y))", "f (x <- y)"},
      {"((f x) y)", "(f x) y"},
      // The clew sugar (Joe, 2026-12-20), in both spellings.
      {"(at row 0)", "row[0]"},
      {"(at raster x y)", "raster[x, y]"},
      {"(at (at m i) j)", "m[i][j]"},
      {"(at row (+ i 1))", "row[i + 1]"},
      {"(at (f a) 0)", "(f a)[0]"},
      {"(at (quote x) 0)", "'x[0]"},
      {"(quote (at x 0))", "'(at x 0)"},
      {"(at (ref \"t.l\") 0)", "@t.l[0]"},
      {"(at (~ x) 0)", "(~ x)[0]"},
      {"(~ (at x 0))", "~x[0]"},
      {"(~ x)", "~x"},
      {"(~ (f a))", "~(f a)"},
      {"(quote (~ x))", "'~x"},
      {"(ref (~ x))", "@(~ x)"},
      {"(at x)", "at x"},
      {"(ref \"t.row\" i)", "@t.row.{i}"},
      {"(ref \"t\" (+ i 1) \"v\")", "@t.{i + 1}.v"},
      {"(ref p)", "@{p}"},
      {"(ref a b)", "@{a}.{b}"},
      {"(ref \"a\" \"b\")", "@a.{\"b\"}"},
      {"(ref \"a.\" i)", "@{\"a.\"}.{i}"},
      {"(ref \"t\" (ref \"cur\" k))", "@t.{@cur.{k}}"},
      {"(<- (at row 0) 1)", "row[0] <- 1"},
      {"(<- (ref \"t.row\" i) (at row 0))", "@t.row.{i} <- row[0]"},
      // ++x and x++ (Joe, 2026-12-25): joined to the place where that reads back as the step,
      // else in parentheses.
      {"(post++ x)", "x++"},
      {"(++ x)", "++x"},
      {"(post-- x)", "x--"},
      {"(-- x)", "--x"},
      {"(post++ (at row i))", "row[i]++"},
      {"(++ (at row i))", "++row[i]"},
      {"(post-- (at r x y))", "r[x, y]--"},
      {"(post++ (ref \"a.b\"))", "@a.b++"},
      {"(++ (ref \"a.b\"))", "++@a.b"},
      {"(post++ (ref \"t\" i))", "@t.{i}++"},
      {"(post-- (ref \"t\" i \"n\"))", "@t.{i}.n--"},
      {"(post++ (ref \"c++\"))", "@\"c++\"++"},
      {"(post++ (nth xs 0))", "(nth xs 0)++"},
      {"(++ (get-attr d \"w\"))", "++(get-attr d \"w\")"},
      {"(<- y (* (post++ x) 2))", "y <- x++ * 2"},
      {"(print (post++ i) (++ j))", "print i++ ++j"},
      {"(at (post++ x) 0)", "x++[0]"},
      {"(at (++ x) 0)", "(++ x)[0]"},
      {"(post++ (at (quote x) 0))", "'x[0]++"},
      {"(++ (at (quote x) 0))", "(++ 'x[0])"},
      {"(quote (post++ x))", "'(post++ x)"},
      {"(ref (++ x))", "@(++ x)"},
      {"(~ (post++ x))", "~x++"},
      {"(post++ post)", "(post++ post)"},
      {"(post++ (~ x))", "(post++ ~x)"},
      // Infix (S2): a binary operator's call on two values, where rule 7 reads it back, grouped in
      // { } where precedence or the line needs it; prefix where an operand would steer the line.
      {"(+ a b)", "a + b"},
      {"(+ a (* b c))", "a + b * c"},
      {"(* (+ a b) c)", "{a + b} * c"},
      {"(- (- a b) c)", "a - b - c"},
      {"(- a (- b c))", "a - {b - c}"},
      {"(== (& n 1) 1)", "n & 1 == 1"},
      {"(& n (== 1 1))", "n & {1 == 1}"},
      {"(== (< a b) c)", "{a < b} == c"},
      {"(&& (< 0 i) (<= i n))", "0 < i && i <= n"},
      {"(print (+ x 1))", "print x + 1"},
      {"(f (+ a b) c)", "f {a + b} c"},
      {"(if (< a b) x y)", "if {a < b} x y"},
      {"(f (g (+ a b)))", "f (g (+ a b))"},
      {"(<- x (+ a b))", "x <- a + b"},
      {"(<- x (f (+ a b)))", "x <- f a + b"},
      {"(at row (* (+ i 1) w))", "row[{i + 1} * w]"},
      {"(+ a b c)", "+ a b c"},
      {"(- x)", "- x"},
      {"(* (- x) 2)", "(- x) * 2"},
      {"(* (~ x) 2)", "~x * 2"},
      {"(reduce + 0 xs)", "(reduce + 0 xs)"},
      {"(f ~)", "(f ~)"},
      {"(f = x)", "(f = x)"},
      {"(+ a -)", "(+ a -)"},
      {"(+ = b)", "(+ = b)"},
      {"(f (+ <- b))", "f (+ <- b)"},
      // `..` (Joe, 2026-12-25): the reader makes one call of a chain, so a `..` operand on either
      // side of one is grouped.
      {"(.. a b)", "a .. b"},
      {"(.. a b c)", "a .. b .. c"},
      {"(.. (.. a b) c)", "{a .. b} .. c"},
      {"(.. a (.. b c))", "a .. {b .. c}"},
      {"(== (.. a b) c)", "a .. b == c"},
      {"(.. (+ x 1) s)", "x + 1 .. s"},
      {"(.. (== a b) c)", "{a == b} .. c"},
      {"(.. a (| b c))", "a .. b | c"},
      {"(<- title (.. name \" (\" kind \")\"))", "title <- name .. \" (\" .. kind .. \")\""},
      {"(print (.. a b))", "print a .. b"},
      {"(.. a)", ".. a"},
  };
  for (const auto &[src, want] : cases) {
    const se::value_t v = se::parse(src);
    EXPECT_EQ(se::to_clew(v), want) << src;
    for (se::text_dialect dialect : kDialects) {
      const std::string text = se::print_source(v, print_opts(dialect));
      EXPECT_EQ(dump::dump_all(text, read_opts(dialect)), dump::dump_all(src))
          << src << " written as " << name_of(dialect) << ": " << text;
    }
  }
}

// Each atom is written so it reads back as itself: a string with escapes, a float as a float.
// @name parameters (ARIADNE_SPEC.md 11.2) read as (ref "name") in both dialects, and the printer
// writes them back as @name in each.
TEST(StateExecPrinter, AnAtParameterReadsBackInBothDialects) {
  const std::string classic = "(defun relay (@in @out f) (msg-send out (f (msg-recv in))))";
  const se::value_t form = se::parse(classic);
  EXPECT_EQ(se::print_source(form), classic);
  const std::string clew = se::to_clew(form);
  EXPECT_NE(clew.find("defun relay (@in @out f)"), std::string::npos) << clew;
  EXPECT_EQ(se::clew_to_sexp(clew), classic + "\n");
  EXPECT_EQ(se::clew_to_sexp("defun relay (@in @out f)\n  msg-send out (f (msg-recv in))\n"),
            classic + "\n");
}

TEST(StateExecPrinter, EachAtomReadsBackAsItself) {
  const std::vector<std::pair<se::value_t, std::string>> atoms = {
      {se::value_t(), "nil"},
      {se::value_t(true), "#t"},
      {se::value_t(int64_t{-42}), "-42"},
      {se::value_t(std::numeric_limits<int64_t>::min()), "-9223372036854775808"},
      {se::value_t(2.0), "2.0"},
      {se::value_t(-0.0), "-0.0"},
      {se::value_t(0.1 + 0.2), "0.30000000000000004"},
      {se::value_t(1e21), "1e+21"},
      {se::value_t(std::numeric_limits<double>::infinity()), "inf"},
      {se::value_t(std::string("q\"b\\s\nn\tt\rr")), "\"q\\\"b\\\\s\\nn\\tt\\rr\""},
      {se::value_t(std::string("a\0b", 3)), "\"a\\0b\""},
      {se::value_t(std::string("\x01\x1f\x7f")), "\"\\x01\\x1f\\x7f\""},
      {se::value_t(std::string("caf\xC3\xA9")), "\"caf\xC3\xA9\""},
      {se::value_t(se::bytes_value{std::string("\0\xff\"\\a", 5)}), "b\"\\x00\\xff\\\"\\\\a\""},
      {se::value_t(se::symbol{"a-b?"}), "a-b?"},
      {se::value_t(se::symbol{"a@b"}), "a@b"},
      {se::value_t(se::symbol{"<<"}), "<<"},
      {se::value_t(se::symbol{"||"}), "||"},
      {se::value_t(se::symbol{"~"}), "~"},
      {se::value_t(se::symbol{"a~b"}), "a~b"},
      {se::value_t(se::symbol{"caf\xC3\xA9"}), "caf\xC3\xA9"},
  };
  for (const auto &[atom, want] : atoms) {
    for (se::text_dialect dialect : kDialects) {
      const std::string text = se::print_source(atom, print_opts(dialect));
      EXPECT_EQ(text, want);
      const se::value_t back = se::parse(text, read_opts(dialect));
      EXPECT_EQ(back.v.index(), atom.v.index()) << text << " read back as another type";
      EXPECT_TRUE(se::values_equal(back, atom)) << text;
    }
  }
  const std::string nan = se::print_source(se::value_t(std::nan("")));
  EXPECT_TRUE(std::isnan(std::get<double>(se::parse(nan).v))) << nan;
  // #f reads back as the bool false.
  EXPECT_EQ(se::print_source(se::value_t(false)), "#f");
  EXPECT_TRUE(se::values_equal(se::parse("#f"), se::value_t(false)));
}

// Strict, the printer refuses what wouldn't read back as itself. Not strict, it writes it as
// to_string shows it.
TEST(StateExecPrinter, StrictRefusesWhatCannotReadBack) {
  for (const char *name : {"",   "a b", "12",  "1.5", "inf", "nil", "true", "#f",  "(x",  "'q",
                           "@p", ";c",  "x)y", "0x1", "017", "~x",  "a[0]", "{x}", "a,b", "a}"}) {
    const se::value_t sym(se::symbol{name});
    EXPECT_THROW(se::print_source(sym), std::invalid_argument) << name;
    se::print_options loose;
    loose.strict = false;
    EXPECT_EQ(se::print_source(sym, loose), name);
  }
  const se::value_t dict(std::make_shared<std::vector<std::pair<std::string, se::value_t>>>());
  EXPECT_THROW(se::print_source(se::make_list({se::value_t(1), dict})), std::invalid_argument);

  // A list that contains itself.
  auto cycle = std::make_shared<std::vector<se::value_t>>();
  cycle->push_back(se::value_t(se::symbol{"f"}));
  cycle->push_back(se::value_t(cycle));
  const se::value_t looped(cycle);
  for (se::text_dialect dialect : kDialects) {
    EXPECT_THROW(se::print_source(looped, print_opts(dialect)), std::invalid_argument);
    se::print_options loose = print_opts(dialect, 4);
    loose.strict = false;
    EXPECT_NE(se::print_source(looped, loose).find("\xE2\x80\xA6"), std::string::npos);
  }
  cycle->clear(); // break the cycle, so the list is freed
}

// Depth alone overflows nothing: 50,000 nested lists or quotes are written as they read. Past 64
// levels of blocks, the rest of a form goes on one line, and still reads back.
TEST(StateExecPrinter, DeepNestingIsWrittenWhole) {
  const std::size_t n = 50000;
  const std::string lists = std::string(n, '(') + "x" + std::string(n, ')');
  const std::string quotes = std::string(n, '\'') + "x";
  for (const std::string &src : {lists, quotes}) {
    const se::value_t v = se::parse(src);
    for (se::text_dialect dialect : kDialects)
      EXPECT_EQ(se::print_source(v, print_opts(dialect)), src) << name_of(dialect);
  }
  // (f (f (f ... x))), 200 deep, at width 10: blocks to the cap, then one line each.
  std::string deep = "x";
  for (int i = 0; i < 200; ++i)
    deep = "(f " + deep + ")";
  const se::value_t v = se::parse(deep);
  for (se::text_dialect dialect : kDialects) {
    const std::string text = se::print_source(v, print_opts(dialect, 10));
    EXPECT_GT(std::count(text.begin(), text.end(), '\n'), 60) << name_of(dialect);
    EXPECT_EQ(se::print_source(
                  se::parse(text, read_opts(dialect)),
                  print_opts(se::text_dialect::sexp, std::numeric_limits<std::size_t>::max())),
              deep)
        << name_of(dialect);
  }
}

// max_bytes stops the text: a list shared down 40 levels would be 2^40 leaves written out.
TEST(StateExecPrinter, MaxBytesStopsTheText) {
  se::value_t v = se::value_t(se::symbol{"x"});
  for (int i = 0; i < 40; ++i)
    v = se::make_list({v, v});
  for (se::text_dialect dialect : kDialects) {
    se::print_options opts = print_opts(dialect);
    opts.max_bytes = 1 << 20;
    EXPECT_THROW(se::print_source(v, opts), std::length_error) << name_of(dialect);
    opts.max_bytes = 10;
    EXPECT_EQ(se::print_source(se::parse("(a b)"), opts),
              dialect == se::text_dialect::clew ? "a b" : "(a b)");
    EXPECT_THROW(se::print_source(se::parse("(a b c d e f g)"), opts), std::length_error);
  }
}

// -- The converter that keeps comments (T1-5, printer.h convert_source) --------------------------

namespace {

std::string convert(const std::string &text, se::text_dialect from, se::text_dialect to,
                    std::size_t width = 96) {
  return se::convert_source(text, from, print_opts(to, width));
}

std::string to_clew_text(const std::string &sexp) {
  return convert(sexp, se::text_dialect::sexp, se::text_dialect::clew);
}

std::string to_sexp_text(const std::string &clew) {
  return convert(clew, se::text_dialect::clew, se::text_dialect::sexp);
}

} // namespace

// Each comment goes back where it was: on a line of its own before the same form, element or
// block line (a list's last, after its last element), or at the end of the line of the one it
// followed. A run of blank lines is kept as one. Converting back gives the text again.
TEST(StateExecConverter, KeepsCommentsAndBlankLinesBothWays) {
  const std::string sexp = "; A counter.\n"
                           "(set n 0) ; start\n"
                           "\n"
                           "\n"
                           ";; bump it\n"
                           "(defun bump (by)\n"
                           "  ; add, then report\n"
                           "  (<- n (+ n by)) ; the sum\n"
                           "  (print n)\n"
                           "  ; done\n"
                           ")\n"
                           "\n"
                           "(bump 1)\n";
  const std::string clew = "; A counter.\n"
                           "set n 0 ; start\n"
                           "\n"
                           ";; bump it\n"
                           "defun bump (by)\n"
                           "  ; add, then report\n"
                           "  n <- n + by ; the sum\n"
                           "  print n\n"
                           "  ; done\n"
                           "\n"
                           "bump 1\n";
  EXPECT_EQ(to_clew_text(sexp), clew);
  std::string back = sexp;
  back.erase(back.find("\n\n;;"), 1); // the two blank lines are one
  EXPECT_EQ(to_sexp_text(clew), back);
  EXPECT_EQ(to_clew_text(back), clew);
}

// A blank line before a comment at the end of a script or a list stays; one with no comment after
// it goes.
TEST(StateExecConverter, KeepsABlankLineBeforeAnEndComment) {
  EXPECT_EQ(to_clew_text("(set a 1) ; one\n\n; last\n\n"), "set a 1 ; one\n\n; last\n");
  EXPECT_EQ(to_sexp_text("set a 1 ; one\n\n; last\n\n"), "(set a 1) ; one\n\n; last\n");
  EXPECT_EQ(to_clew_text("(begin\n  (f x)\n\n  ; end\n)"), "begin\n  f x\n\n  ; end\n");
  EXPECT_EQ(to_sexp_text("begin\n  f x\n\n  ; end\n"), "(begin\n  (f x)\n\n  ; end\n)\n");
  EXPECT_EQ(to_clew_text("(set a 1)\n\n\n"), "set a 1\n");
  EXPECT_EQ(to_clew_text("(begin\n  (f x)\n\n)"), "begin\n  f x\n");
}

// Comments beside atoms, in a quoted list, in an assignment's value, before a list's head (it
// goes before the list), and after a list's last element.
TEST(StateExecConverter, KeepsCommentsInEveryPlace) {
  EXPECT_EQ(to_clew_text("(begin\n  ; first\n  x\n  ; second\n  y)"),
            "begin\n  ; first\n  x\n  ; second\n  y\n");
  EXPECT_EQ(to_sexp_text("begin\n  ; first\n  x\n  ; second\n  y\n"),
            "(begin\n  ; first\n  x\n  ; second\n  y)\n");
  EXPECT_EQ(to_clew_text("(f\n  ; the head's comment\n  g)"), "f\n  ; the head's comment\n  g\n");
  EXPECT_EQ(to_clew_text("(\n ; before f\n f x)"), "; before f\nf x\n");
  EXPECT_EQ(to_sexp_text("x <- if a\n  ; why\n  b\n  c\n"),
            "(<- x\n  (if a\n    ; why\n    b\n    c))\n");
  EXPECT_EQ(to_clew_text("(f a ; after a\n)"), "f a ; after a\n");
  // In clew a comment after a line's last item follows the line's value.
  EXPECT_EQ(to_sexp_text("f a ; after a\n"), "(f a) ; after a\n");
  for (const std::string sexp :
       {"'(a ; one\n b)", "(f '(a\n  ; one\n  b) c)", "(g @(h ; one\n x))",
        "(defun f (x) ; f\n  (if x ; x?\n    (g x) ; yes\n    nil)) ; no", "()", "(\n ; empty\n)",
        "(f ; after f\n)", "(set x 1)\n; the end"}) {
    std::string clew;
    ASSERT_NO_THROW(clew = to_clew_text(sexp)) << sexp;
    std::string again;
    ASSERT_NO_THROW(again = to_sexp_text(clew)) << sexp << "\n--- clew\n" << clew;
    EXPECT_EQ(to_clew_text(again), clew) << sexp << "\n--- clew\n" << clew;
  }
}

// Each literal is written as it was, either way: a number in any base or with any digits, #t and
// true, #f, false and nil, and a string's or byte string's escapes, as an argument, an operand, an
// index or a path's segment. clew_to_sexp, which an .ari document's clew runs as, keeps them too.
TEST(StateExecConverter, KeepsEachLiteralAsWritten) {
  const std::string sexp = "(set mask 0xFF)\n"
                           "(set mode 0o17)\n"
                           "(set bits 0b1010)\n"
                           "(set price 1.50)\n"
                           "(set big 1e3)\n"
                           "(set million 1000000.0)\n"
                           "(f #t true #f false nil)\n"
                           "(print \"\\x41\\tb\" b\"\\x00\")\n"
                           "(<- x (+ row[0x1] 0x10))\n"
                           "(<- @t.{0x2}.v -0x3)\n";
  const std::string clew = "set mask 0xFF\n"
                           "set mode 0o17\n"
                           "set bits 0b1010\n"
                           "set price 1.50\n"
                           "set big 1e3\n"
                           "set million 1000000.0\n"
                           "f #t true #f false nil\n"
                           "print \"\\x41\\tb\" b\"\\x00\"\n"
                           "x <- row[0x1] + 0x10\n"
                           "@t.{0x2}.v <- -0x3\n";
  EXPECT_EQ(to_clew_text(sexp), clew);
  EXPECT_EQ(to_sexp_text(clew), sexp);
  EXPECT_EQ(se::clew_to_sexp(clew), sexp);
  // A string written over two lines stays so.
  EXPECT_EQ(to_clew_text("(print \"a\nb\" 1)"), "print \"a\nb\" 1\n");
  EXPECT_EQ(to_sexp_text("print \"a\nb\" 1\n"), "(print \"a\nb\" 1)\n");
  // A path's text is the path's: (ref "a.b") is written @a.b.
  EXPECT_EQ(to_clew_text("(f (ref \"a.b\"))"), "f @a.b\n");
}

// An .ari template's placeholder, a `{name}` that stands alone, is filled in in the text before
// the text runs, so the converters write it back as it was, not as the name the group `{name}`
// reads as: `(shell-open {i})` stays `{i}`, as an argument, a line of its own and a call's head.
// Read without parse_options::placeholders, it is still the group. A group that holds more than
// a name, or a name with something after it, is no placeholder.
TEST(StateExecConverter, KeepsATemplatesPlaceholder) {
  const std::string sexp = "(shell-open {i})\n"
                           "(begin (table-turn \"{table}\" -1) {on})\n"
                           "(set r (* {grab} 2))\n"
                           "({f} x)\n";
  const std::string clew = "shell-open {i}\n"
                           "begin\n"
                           "  table-turn \"{table}\" -1\n"
                           "  {on}\n"
                           "set r {{grab} * 2}\n"
                           "{f} x\n";
  EXPECT_EQ(to_clew_text(sexp), clew);
  EXPECT_EQ(to_sexp_text(clew), sexp);
  EXPECT_EQ(se::clew_to_sexp(clew), sexp);
  EXPECT_EQ(se::clew_to_sexp("processes-kill \"{rows}\" {i}\n"),
            "(processes-kill \"{rows}\" {i})\n");
  // Run, it is the group: the name's value.
  EXPECT_EQ(se::to_string(se::parse("(f {i})")), "(f i)");
  se::parse_options keep;
  keep.placeholders = true;
  EXPECT_EQ(se::to_string(se::parse("(f {i} {a + b} {g x})", keep)), "(f {i} (+ a b) (g x))");
  EXPECT_EQ(se::to_string(se::parse("(f {i}[0])", keep)), "(f (at {i} 0))");
  // A path's segment is the path's own: @t.{i} is (ref "t" i), as before.
  EXPECT_EQ(to_clew_text("(<- @t.{i}.v 1)"), "@t.{i}.v <- 1\n");
}

// The converter checks what it writes: the forms and the comments must read back. A comment the
// layout can't hold (deeper than its 64 block levels, where it writes lists on one line) fails
// that check rather than being dropped.
TEST(StateExecConverter, RefusesToDropAComment) {
  std::string deep;
  for (int i = 0; i < 80; ++i)
    deep += "(f ";
  deep += "x ; deep\n";
  deep += std::string(80, ')');
  for (se::text_dialect to : kDialects)
    EXPECT_THROW(convert(deep, se::text_dialect::sexp, to), std::runtime_error) << name_of(to);
  EXPECT_THROW(to_clew_text("(f"), se::parse_error);
  // The printer writes [ ] and { } on one line, so a comment inside them has nowhere to go.
  for (const char *src : {"(f a[0 ; c\n])", "(f {g ; c\n x})"})
    for (se::text_dialect to : kDialects)
      EXPECT_THROW(convert(src, se::text_dialect::sexp, to), se::parse_error) << src;
}

// Every corpus script that reads converts to clew and back, at the default width and a narrow
// one, keeping its comments (convert_source checks each), and the clew it gives is converted
// back to that same clew.
TEST(StateExecConverter, EveryCorpusScriptConvertsBothWays) {
  const auto scripts = read_entries(corpus_dir() / "scripts.txt");
  std::size_t converted = 0, with_comments = 0;
  for (const auto &[source, script] : scripts) {
    if (dump::dump_all(script).rfind("!error", 0) == 0)
      continue;
    with_comments += script.find(';') != std::string::npos;
    for (std::size_t width : {std::size_t{96}, std::size_t{40}}) {
      try {
        const std::string clew =
            convert(script, se::text_dialect::sexp, se::text_dialect::clew, width);
        const std::string sexp =
            convert(clew, se::text_dialect::clew, se::text_dialect::sexp, width);
        EXPECT_EQ(convert(sexp, se::text_dialect::sexp, se::text_dialect::clew, width), clew)
            << source << " at width " << width << "\n--- script\n"
            << script << "\n--- clew\n"
            << clew << "\n--- sexp\n"
            << sexp;
      } catch (const std::exception &e) {
        ADD_FAILURE() << source << " at width " << width << ": " << e.what() << "\n--- script\n"
                      << script;
      }
    }
    ++converted;
  }
  EXPECT_GT(converted, 500u);
  std::cout << converted << " scripts converted, " << with_comments << " with a ';'\n";
}
