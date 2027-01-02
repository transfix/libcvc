// DSL coverage (coverage.h; transfix/workstreams ariadne-coverage/PLAN.md). ACV-1: where the
// parser says each list starts, the classifier's label for every special form's parts, the
// registry's keep-alive, origins and text lookup, and shard merging; and, over the corpus, that
// the labels agree with what runs (the run-time cross-check, at the end). ACV-2: what the
// stackless evaluator counts as it runs (every form, both arms of every decision, each function
// entered), what it counts as unmapped (lists a program built, macro expansions, a restored
// process's), and the schedulers' shards. state_exec_groups_test's CV-1 checks the counts on any
// threads.

#include "state_exec_grammar_dump.h"

#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/coverage.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/types.h>
#include <deque>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace se = cvc::state_exec;
namespace fs = std::filesystem;

namespace {

// The lists reachable from `forms`, in pre-order (the classifier's order), iteratively.
std::vector<se::list_ptr> lists_of(const std::vector<se::value_t> &forms) {
  std::vector<se::list_ptr> out;
  std::vector<const se::value_t *> todo;
  for (std::size_t i = forms.size(); i-- > 0;)
    todo.push_back(&forms[i]);
  while (!todo.empty()) {
    const se::value_t *v = todo.back();
    todo.pop_back();
    const auto *lp = std::get_if<se::list_ptr>(&v->v);
    if (!lp || !*lp)
      continue;
    out.push_back(*lp);
    for (std::size_t i = (*lp)->size(); i-- > 0;)
      todo.push_back(&(**lp)[i]);
  }
  return out;
}

se::parse_options with(se::coverage_registry &reg) {
  se::parse_options o;
  o.coverage = &reg;
  return o;
}

// "text line:column" for each list of `forms`, in pre-order, as `reg` has them.
std::vector<std::string> spans(const se::coverage_registry &reg,
                               const std::vector<se::value_t> &forms) {
  std::vector<std::string> out;
  for (const se::list_ptr &l : lists_of(forms)) {
    const auto info = reg.find(l.get());
    out.push_back(se::to_string(se::value_t(l)) + " " +
                  (info ? std::to_string(info->line) + ":" + std::to_string(info->column)
                        : std::string("unregistered")));
  }
  return out;
}

std::string label(const se::value_t &list, const se::list_class &c) {
  std::string s = se::to_string(list) + " => " + se::to_string(c.kind);
  if (c.decision != se::decision_kind::none)
    s += std::string(" ") + se::to_string(c.decision) + "/" + std::to_string(c.arms);
  return s;
}

// Each list of `src`'s program and its label, in pre-order.
std::vector<std::string> labels(const std::string &src) {
  se::coverage_registry reg;
  const std::vector<se::value_t> forms = se::parse_all(src, with(reg));
  EXPECT_EQ(reg.programs(), 1u);
  const auto infos = reg.lists(0);
  const auto lists = lists_of(forms);
  EXPECT_EQ(infos.size(), lists.size()) << src;
  std::vector<std::string> out;
  for (std::size_t i = 0; i < lists.size() && i < infos.size(); ++i) {
    const auto found = reg.find(lists[i].get());
    EXPECT_TRUE(found && found->index == i) << src << ": list " << i;
    out.push_back(label(se::value_t(lists[i]), infos[i].cls));
  }
  return out;
}

using strings = std::vector<std::string>;

} // namespace

// -- parse_options --------------------------------------------------------------------------------

TEST(StateExecCoverage, OffByDefaultAndRecordsNothing) {
  const se::parse_options defaults;
  EXPECT_EQ(defaults.coverage, nullptr);
  EXPECT_EQ(defaults.origin, 0u);
  // Without a registry the span lists are never touched: not even allocated.
  se::parser p("(a (b) '(c) \"(d)\")");
  const se::value_t v = p.parse_expr();
  EXPECT_EQ(se::to_string(v), "(a (b) (quote (c)) \"(d)\")");
  EXPECT_TRUE(p.spans().empty());
  EXPECT_EQ(p.spans().capacity(), 0u);
}

TEST(StateExecCoverage, ParseAndParseAllAndScriptReaderRegisterOnce) {
  se::coverage_registry reg;
  se::parse("(a (b))", with(reg));
  EXPECT_EQ(reg.programs(), 1u);
  EXPECT_EQ(reg.program(0).lists, 2u);
  se::parse_all("(a) (b (c)) 5", with(reg));
  EXPECT_EQ(reg.programs(), 2u);
  EXPECT_EQ(reg.program(1).lists, 3u);

  se::script_reader reader("(x (y)) (z)", with(reg));
  while (!reader.step(1)) {
  }
  EXPECT_EQ(reg.programs(), 3u);
  EXPECT_TRUE(reader.step(1)); // done already: not registered again
  EXPECT_EQ(reg.programs(), 3u);
  EXPECT_EQ(reg.program(2).lists, 3u);
  for (const se::list_ptr &l : lists_of(reader.forms()))
    EXPECT_TRUE(reg.find(l.get()));
}

TEST(StateExecCoverage, AParseErrorRegistersNothing) {
  se::coverage_registry reg;
  EXPECT_THROW(se::parse_all("(a (b", with(reg)), se::parse_error);
  EXPECT_THROW((void)se::parse("((a)", with(reg)), se::parse_error);
  se::script_reader reader("(a) (b", with(reg));
  EXPECT_THROW(
      {
        while (!reader.step(2)) {
        }
      },
      se::parse_error);
  EXPECT_EQ(reg.programs(), 0u);
}

// -- spans ----------------------------------------------------------------------------------------

TEST(StateExecCoverage, SpansAcrossLinesCommentsStringsAndQuotes) {
  const std::string src = "(begin\n"
                          "  ; (not a list) in a comment\n"
                          "  (f \"a (string) with ) parens\" 'x)\n"
                          "  '(a (b))\n"
                          "  (g b\"(\" ''y))";
  se::coverage_registry reg;
  const auto forms = se::parse_all(src, with(reg));
  EXPECT_EQ(
      spans(reg, forms),
      (strings{"(begin (f \"a (string) with ) parens\" (quote x)) (quote (a (b))) (g "
               "b\"(\" (quote (quote y)))) 1:1",
               "(f \"a (string) with ) parens\" (quote x)) 3:3", "(quote x) 3:33",
               "(quote (a (b))) 4:3", "(a (b)) 4:4", "(b) 4:7", "(g b\"(\" (quote (quote y))) 5:3",
               "(quote (quote y)) 5:11", "(quote y) 5:12"}));
}

TEST(StateExecCoverage, SpansOfTopLevelFormsAndLongLists) {
  // A list longer than the parser keeps spare vectors for (64) takes its own vector; a CR is
  // whitespace (a column), a LF a line; a string's newlines count as lines.
  std::string longlist = "(";
  for (int i = 0; i < 100; ++i)
    longlist += "x ";
  longlist += "(y))";
  const std::string src = "(a)\r\n  \"two\nlines\" (b)\n" + longlist;
  se::coverage_registry reg;
  const auto forms = se::parse_all(src, with(reg));
  const auto got = spans(reg, forms);
  ASSERT_EQ(got.size(), 4u);
  EXPECT_EQ(got[0], "(a) 1:1");
  EXPECT_EQ(got[1], "(b) 3:8");
  EXPECT_EQ(got[2].substr(got[2].size() - 4), " 4:1");
  EXPECT_EQ(got[3], "(y) 4:202");
}

TEST(StateExecCoverage, SteppedReadingGivesTheSameSpans) {
  const std::string src = "(defun f (n) ; a comment (x\n"
                          "  (if (< n 2) n\n"
                          "      (+ (f (- n 1)) '(a \"b)\" (c)))))\n"
                          "''(q) (f 10) (try (g) (catch (E e) (h e)))";
  se::coverage_registry whole;
  const auto expected = spans(whole, se::parse_all(src, with(whole)));
  for (std::size_t budget : {1u, 2u, 3u, 7u, 1000u}) {
    se::coverage_registry reg;
    se::script_reader reader(src, with(reg));
    while (!reader.step(budget)) {
    }
    EXPECT_EQ(spans(reg, reader.forms()), expected) << "budget " << budget;
    const auto a = whole.lists(0), b = reg.lists(0);
    ASSERT_EQ(a.size(), b.size());
    for (std::size_t i = 0; i < a.size(); ++i)
      EXPECT_EQ(a[i].cls, b[i].cls) << "list " << i << ", budget " << budget;
  }
}

// `@` (STATE_EXEC_GRAMMAR.md, "State references"): the list it makes starts at the `@`, whether
// it is made at once from a token or closes over the datum after it as a quote's does. Read a
// slice at a time, the spans are the same.
TEST(StateExecCoverage, StateReferencesStartAtTheirAt) {
  const std::string src = "(f @ui.page\n"
                          "   @\"a b\" @(g 1) @@p '@q)";
  se::coverage_registry reg;
  const auto forms = se::parse_all(src, with(reg));
  EXPECT_EQ(spans(reg, forms),
            (strings{"(f (ref \"ui.page\") (ref \"a b\") (ref (g 1)) (ref (ref \"p\")) (quote (ref "
                     "\"q\"))) 1:1",
                     "(ref \"ui.page\") 1:4", "(ref \"a b\") 2:4", "(ref (g 1)) 2:11", "(g 1) 2:12",
                     "(ref (ref \"p\")) 2:18", "(ref \"p\") 2:19", "(quote (ref \"q\")) 2:22",
                     "(ref \"q\") 2:23"}));
  for (std::size_t budget : {1u, 2u, 3u}) {
    se::coverage_registry sliced;
    se::script_reader reader(src, with(sliced));
    while (!reader.step(budget)) {
    }
    EXPECT_EQ(spans(sliced, reader.forms()), spans(reg, forms)) << "budget " << budget;
  }
}

// The clew sugar (S1, STATE_EXEC_GRAMMAR.md "Indexing and groups"): x[i]'s list starts at x, an
// @path's and a ~x's at the prefix, and a call made of a [ ] or { } part's items at its first item.
TEST(StateExecCoverage, TheSugarsListsStartWhereTheirTextDoes) {
  const std::string src = "(f row[0] @t.{i} ~x {g y} m[+ i 1])";
  se::coverage_registry reg;
  const auto forms = se::parse_all(src, with(reg));
  EXPECT_EQ(spans(reg, forms),
            (strings{"(f (at row 0) (ref \"t\" i) (~ x) (g y) (at m (+ i 1))) 1:1",
                     "(at row 0) 1:4", "(ref \"t\" i) 1:11", "(~ x) 1:18", "(g y) 1:22",
                     "(at m (+ i 1)) 1:27", "(+ i 1) 1:29"}));
  for (std::size_t budget : {1u, 2u, 3u}) {
    se::coverage_registry sliced;
    se::script_reader reader(src, with(sliced));
    while (!reader.step(budget)) {
    }
    EXPECT_EQ(spans(sliced, reader.forms()), spans(reg, forms)) << "budget " << budget;
  }
}

// Clew (docs/CLEW.md): a list made from a line starts at the line's first item, the value of a
// `<-` line at its first item after the `<-` (or at the line, when that is all block), and a
// parenthesized list at its `(` as in classic text. Read a slice at a time, the spans are the same.
TEST(StateExecCoverage, ClewListsStartAtTheirLinesFirstItem) {
  const std::string src = "defun f (n)\n"
                          "  total <- + n 1\n"
                          "  if (< n 2)\n"
                          "    n\n"
                          "    f (- n 1)\n"
                          "  rows <-\n"
                          "    a\n"
                          "    b\n"
                          "  let\n"
                          "    \\\n"
                          "      w 640\n"
                          "    w\n";
  se::parse_options opts;
  se::coverage_registry whole;
  opts = with(whole);
  opts.dialect = se::text_dialect::clew;
  const auto forms = se::parse_all(src, opts);
  const auto expected = spans(whole, forms);
  EXPECT_EQ(expected,
            (strings{"(defun f (n) (<- total (+ n 1)) (if (< n 2) n (f (- n 1))) (<- rows (a b)) "
                     "(let ((w 640)) w)) 1:1",
                     "(n) 1:9", "(<- total (+ n 1)) 2:3", "(+ n 1) 2:12",
                     "(if (< n 2) n (f (- n 1))) 3:3", "(< n 2) 3:6", "(f (- n 1)) 5:5",
                     "(- n 1) 5:7", "(<- rows (a b)) 6:3", "(a b) 6:3", "(let ((w 640)) w) 9:3",
                     "((w 640)) 10:5", "(w 640) 11:7"}));
  for (std::size_t budget : {1u, 2u, 1000u}) {
    se::coverage_registry reg;
    se::parse_options sliced = with(reg);
    sliced.dialect = se::text_dialect::clew;
    se::script_reader reader(src, sliced);
    while (!reader.step(budget)) {
    }
    EXPECT_EQ(spans(reg, reader.forms()), expected) << "budget " << budget;
  }
}

// Infix (rule 7, S2): a call an operator makes starts at its first operand, or a unary one at its
// operator, on a clew line and in a part, and the same a slice at a time.
TEST(StateExecCoverage, InfixCallsStartAtTheirFirstOperand) {
  const std::string sexp = "(f row[i + 1] {a * b + c})";
  se::coverage_registry reg;
  const auto forms = se::parse_all(sexp, with(reg));
  EXPECT_EQ(spans(reg, forms),
            (strings{"(f (at row (+ i 1)) (+ (* a b) c)) 1:1", "(at row (+ i 1)) 1:4",
                     "(+ i 1) 1:8", "(+ (* a b) c) 1:16", "(* a b) 1:16"}));

  const std::string clew = "x <- a + b * c\n"
                           "print - y\n"
                           "if n & 1 == 1\n"
                           "  f - n\n"
                           "g a * - b\n";
  se::coverage_registry whole;
  se::parse_options opts = with(whole);
  opts.dialect = se::text_dialect::clew;
  const auto lines = se::parse_all(clew, opts);
  const auto expected = spans(whole, lines);
  EXPECT_EQ(expected, (strings{"(<- x (+ a (* b c))) 1:1", "(+ a (* b c)) 1:6", "(* b c) 1:10",
                               "(- print y) 2:1", "(if (== (& n 1) 1) (- f n)) 3:1",
                               "(== (& n 1) 1) 3:4", "(& n 1) 3:4", "(- f n) 4:3",
                               "(g (* a (- b))) 5:1", "(* a (- b)) 5:3", "(- b) 5:7"}));
  for (std::size_t budget : {1u, 2u, 3u}) {
    se::coverage_registry sliced;
    se::parse_options o = with(sliced);
    o.dialect = se::text_dialect::clew;
    se::script_reader reader(clew, o);
    while (!reader.step(budget)) {
    }
    EXPECT_EQ(spans(sliced, reader.forms()), expected) << "budget " << budget;
  }
}

// The corpus of every DSL script in the repo (state_exec_corpus_test's): with coverage the parse
// is the same; every list has a span that points at its `(` or `'`; spans grow in pre-order;
// reading a slice at a time gives the same spans and labels.
TEST(StateExecCoverage, EveryCorpusScriptParsesTheSameWithSpans) {
  const fs::path path = fs::path(__FILE__).parent_path() / "state_exec_corpus" / "scripts.txt";
  std::ifstream in(path, std::ios::binary);
  ASSERT_TRUE(in) << path;
  std::stringstream ss;
  ss << in.rdbuf();
  std::string text = ss.str();
  for (auto i = text.find("\r\n"); i != std::string::npos; i = text.find("\r\n", i))
    text.erase(i, 1);
  const std::string mark = "@@@ script ";
  std::vector<std::pair<std::string, std::string>> scripts;
  for (std::size_t pos = text.find("\n" + mark); pos != std::string::npos;) {
    const std::size_t start = pos + 1, eol = text.find('\n', start);
    const std::size_t next = text.find("\n" + mark, eol);
    std::string body =
        text.substr(eol + 1, (next == std::string::npos ? text.size() : next + 1) - (eol + 1));
    if (!body.empty() && body.back() == '\n')
      body.pop_back();
    scripts.emplace_back(text.substr(start + mark.size(), eol - start - mark.size()), body);
    pos = next;
  }
  ASSERT_GT(scripts.size(), 100u);

  std::size_t parsed = 0, lists = 0;
  std::map<std::string, std::size_t> kinds;
  for (const auto &[source, script] : scripts) {
    std::vector<se::value_t> plain;
    try {
      plain = se::parse_all(script);
    } catch (const se::parse_error &) {
      se::coverage_registry reg;
      EXPECT_THROW(se::parse_all(script, with(reg)), se::parse_error) << source;
      EXPECT_EQ(reg.programs(), 0u) << source;
      continue;
    }
    ++parsed;
    se::coverage_registry reg;
    const auto forms = se::parse_all(script, with(reg));
    ASSERT_EQ(forms.size(), plain.size()) << source;
    for (std::size_t i = 0; i < forms.size(); ++i)
      EXPECT_EQ(cvc::state_exec::grammar_dump::value(forms[i]),
                cvc::state_exec::grammar_dump::value(plain[i]))
          << source;

    std::vector<std::size_t> line_start{0, 0};
    for (std::size_t i = 0; i < script.size(); ++i)
      if (script[i] == '\n')
        line_start.push_back(i + 1);
    std::pair<std::uint32_t, std::uint32_t> last{0, 0};
    const auto all = lists_of(forms);
    lists += all.size();
    for (const se::list_ptr &l : all) {
      const auto info = reg.find(l.get());
      ASSERT_TRUE(info) << source;
      ASSERT_GT(info->line, 0u) << source;
      ASSERT_LT(info->line, line_start.size()) << source;
      const std::size_t at = line_start[info->line] + info->column - 1;
      ASSERT_LT(at, script.size()) << source;
      const char c = script[at];
      // A list starts at its `(`, a quote at its `'`. The clew sugar's (S1) start where their
      // text does: `@` and `~` at the prefix, `x[i]` at `x`, and a call made of a `[ ]` or `{ }`
      // part's items at its first item.
      const auto head_is = [&](const char *name) {
        const auto *s = l->empty() ? nullptr : std::get_if<se::symbol>(&(*l)[0].v);
        return s && s->name == name;
      };
      const auto first_item_at = [&] {
        return !l->empty() && cvc::state_exec::grammar_dump::value((*l)[0]).front() == c;
      };
      // An infix call (rule 7) starts at its first operand.
      const auto operand_at = [&] {
        return l->size() == 3 && cvc::state_exec::grammar_dump::value((*l)[1]).front() == c;
      };
      EXPECT_TRUE(c == '(' || (c == '\'' && l->size() == 2) || (c == '@' && head_is("ref")) ||
                  (c == '~' && head_is("~")) || head_is("at") || first_item_at() || operand_at())
          << source << " at " << info->line << ":" << info->column;
      const std::pair<std::uint32_t, std::uint32_t> here{info->line, info->column};
      EXPECT_LT(last, here) << source;
      last = here;
      ++kinds[se::to_string(info->cls.kind)];
      if (info->cls.decision != se::decision_kind::none)
        ++kinds[se::to_string(info->cls.decision)];
    }

    se::coverage_registry stepped;
    se::script_reader reader(script, with(stepped));
    while (!reader.step(3)) {
    }
    EXPECT_EQ(spans(stepped, reader.forms()), spans(reg, forms)) << source;
    const auto a = reg.lists(0), b = stepped.lists(0);
    ASSERT_EQ(a.size(), b.size()) << source;
    for (std::size_t i = 0; i < a.size(); ++i)
      EXPECT_EQ(a[i].cls, b[i].cls) << source;
  }
  std::cout << scripts.size() << " scripts, " << parsed << " parsed, " << lists << " lists:";
  for (const auto &[k, n] : kinds)
    std::cout << " " << k << " " << n;
  std::cout << "\n";
  EXPECT_GT(kinds["code"], 0u);
  EXPECT_GT(kinds["syntax"], 0u);
  EXPECT_GT(kinds["data"], 0u);
}

// -- the classifier -------------------------------------------------------------------------------

struct classify_case {
  const char *src;
  strings expected;
};

// One case or more for every special form (stackless_evaluator::all_special_forms()) and
// with-lock, as step_init and the forms' steps read them.
const std::vector<classify_case> &classify_cases() {
  static const std::vector<classify_case> cases = {
      {"(if (c) (t) (e))",
       {"(if (c) (t) (e)) => code if/2", "(c) => code", "(t) => code", "(e) => code"}},
      {"(if (c) (t))", {"(if (c) (t)) => code if/2", "(c) => code", "(t) => code"}},
      {"(begin (a) (b))", {"(begin (a) (b)) => code", "(a) => code", "(b) => code"}},
      {"(and (a) (b) (c))",
       {"(and (a) (b) (c)) => code and/3", "(a) => code", "(b) => code", "(c) => code"}},
      {"(or (a))", {"(or (a)) => code or/1", "(a) => code"}},
      // C's names for and and or (Joe, 2026-12-20).
      {"(&& (a) (b))", {"(&& (a) (b)) => code and/2", "(a) => code", "(b) => code"}},
      {"(|| (a))", {"(|| (a)) => code or/1", "(a) => code"}},
      {"(and)", {"(and) => code"}},
      {"(while (c) (b1) (b2))",
       {"(while (c) (b1) (b2)) => code while/2", "(c) => code", "(b1) => code", "(b2) => code"}},
      {"(for x (coll) (b))", {"(for x (coll) (b)) => code for/2", "(coll) => code", "(b) => code"}},
      {"(for (x) (coll) (b))",
       {"(for (x) (coll) (b)) => code for/2", "(x) => syntax", "(coll) => code", "(b) => code"}},
      {"(set x (v))", {"(set x (v)) => code", "(v) => code"}},
      {"(set (x) (v))", {"(set (x) (v)) => code", "(x) => syntax", "(v) => code"}},
      {"(<- x (v))", {"(<- x (v)) => code", "(v) => code"}},
      {"(<- @a.b (v))",
       {"(<- (ref \"a.b\") (v)) => code", "(ref \"a.b\") => syntax", "(v) => code"}},
      // A place form is not called: its operands are evaluated, then the value.
      {"(<- (ref \"a\" (i)) (v))",
       {"(<- (ref \"a\" (i)) (v)) => code", "(ref \"a\" (i)) => syntax", "(i) => code",
        "(v) => code"}},
      {"(<- (nth (xs) (i)) (v))",
       {"(<- (nth (xs) (i)) (v)) => code", "(nth (xs) (i)) => syntax", "(xs) => code",
        "(i) => code", "(v) => code"}},
      {"(<- (get-attr (d) (k)) (v))",
       {"(<- (get-attr (d) (k)) (v)) => code", "(get-attr (d) (k)) => syntax", "(d) => code",
        "(k) => code", "(v) => code"}},
      // x[i][j] is the one place x[i, j]: its x[i] isn't called either.
      {"(<- (at (at (x) (i)) (j)) (v))",
       {"(<- (at (at (x) (i)) (j)) (v)) => code", "(at (at (x) (i)) (j)) => syntax",
        "(at (x) (i)) => syntax", "(x) => code", "(i) => code", "(j) => code", "(v) => code"}},
      {"(++ (at (nth (x) (i)) (j)))",
       {"(++ (at (nth (x) (i)) (j))) => code", "(at (nth (x) (i)) (j)) => syntax",
        "(nth (x) (i)) => code", "(x) => code", "(i) => code", "(j) => code"}},
      // Any other list is refused before anything is evaluated.
      {"(<- (f (a)) (v))",
       {"(<- (f (a)) (v)) => code", "(f (a)) => syntax", "(a) => syntax", "(v) => code"}},
      {"(<<- x (v))", {"(<<- x (v)) => code", "(v) => code"}},
      // ++x and x++ (Joe, 2026-12-25): the place as <-'s is, nothing else.
      {"(++ x)", {"(++ x) => code"}},
      {"(post-- (nth (xs) (i)))",
       {"(post-- (nth (xs) (i))) => code", "(nth (xs) (i)) => syntax", "(xs) => code",
        "(i) => code"}},
      {"(-- @a.b)", {"(-- (ref \"a.b\")) => code", "(ref \"a.b\") => syntax"}},
      {"(post++ (f (a)))", {"(post++ (f (a))) => code", "(f (a)) => syntax", "(a) => syntax"}},
      {"(ref \"a\" (i))", {"(ref \"a\" (i)) => code", "(i) => code"}},
      {"(quote (a (b)))", {"(quote (a (b))) => code", "(a (b)) => data", "(b) => data"}},
      {"'(a '(b))",
       {"(quote (a (quote (b)))) => code", "(a (quote (b))) => data", "(quote (b)) => data",
        "(b) => data"}},
      {"(lambda (x &rest y) (b1) (b2))",
       {"(lambda (x &rest y) (b1) (b2)) => code", "(x &rest y) => syntax", "(b1) => code",
        "(b2) => code"}},
      {"(return (v))", {"(return (v)) => code", "(v) => code"}},
      {"(yield (v))", {"(yield (v)) => code", "(v) => code"}},
      {"(break (v))", {"(break (v)) => code", "(v) => code"}},
      {"(break)", {"(break) => code"}},
      {"(eval (quote (f)))", {"(eval (quote (f))) => code", "(quote (f)) => code", "(f) => data"}},
      {"(raise (e))", {"(raise (e)) => code", "(e) => code"}},
      {"(let ((x (v1)) (y (v2))) (b))",
       {"(let ((x (v1)) (y (v2))) (b)) => code", "((x (v1)) (y (v2))) => syntax",
        "(x (v1)) => syntax", "(v1) => code", "(y (v2)) => syntax", "(v2) => code", "(b) => code"}},
      {"(let () (b))", {"(let () (b)) => code", "() => syntax", "(b) => code"}},
      {"(defun f (a) (b1) (b2))",
       {"(defun f (a) (b1) (b2)) => code", "(a) => syntax", "(b1) => code", "(b2) => code"}},
      {"(defmacro m (a) (if a (x) (y)))",
       {"(defmacro m (a) (if a (x) (y))) => code", "(a) => syntax",
        "(if a (x) (y)) => macro_template", "(x) => data", "(y) => data"}},
      {"(root (z))", {"(root (z)) => code", "(z) => syntax"}},
      {"(super (self) (m) (a))",
       {"(super (self) (m) (a)) => code", "(self) => code", "(m) => syntax", "(a) => code"}},
      {"(defclass Foo Bar (init (self) (b1)) (other (self x) (b2) (b3)) 5 () ((x)))",
       {"(defclass Foo Bar (init (self) (b1)) (other (self x) (b2) (b3)) 5 () ((x))) => code",
        "(init (self) (b1)) => syntax", "(self) => syntax", "(b1) => code",
        "(other (self x) (b2) (b3)) => syntax", "(self x) => syntax", "(b2) => code",
        "(b3) => code", "() => syntax", "((x)) => syntax", "(x) => syntax"}},
      {"(defclass Foo (Bar) (m (self) (b)))",
       {"(defclass Foo (Bar) (m (self) (b))) => code", "(Bar) => syntax",
        "(m (self) (b)) => syntax", "(self) => syntax", "(b) => code"}},
      {"(defclass Foo (m (self) (b)))",
       {"(defclass Foo (m (self) (b))) => code", "(m (self) (b)) => syntax", "(self) => syntax",
        "(b) => code"}},
      {"(try (b1) (b2) (catch (ValueError e) (h1) (h2)) (catch () (h3)) (finally (c1)))",
       {"(try (b1) (b2) (catch (ValueError e) (h1) (h2)) (catch () (h3)) (finally (c1))) => "
        "code try/3",
        "(b1) => code", "(b2) => code", "(catch (ValueError e) (h1) (h2)) => syntax",
        "(ValueError e) => syntax", "(h1) => code", "(h2) => code", "(catch () (h3)) => syntax",
        "() => syntax", "(h3) => code", "(finally (c1)) => syntax", "(c1) => code"}},
      {"(try (b) (finally (c)))",
       {"(try (b) (finally (c))) => code try/1", "(b) => code", "(finally (c)) => syntax",
        "(c) => code"}},
      {"(with-lock (key) :shared :timeout (t) :if-available :else (e) :as h (b1) (b2))",
       {"(with-lock (key) :shared :timeout (t) :if-available :else (e) :as h (b1) (b2)) => code "
        "with-lock/3",
        "(key) => code", "(t) => code", "(e) => code", "(b1) => code", "(b2) => code"}},
      {"(with-lock k :as (h) (b))",
       {"(with-lock k :as (h) (b)) => code with-lock/3", "(h) => syntax", "(b) => code"}},
      {"(with-lock k :bogus (x) (b))",
       {"(with-lock k :bogus (x) (b)) => code with-lock/3", "(x) => code", "(b) => code"}},
      // Calls (a user macro's too): their arguments are code.
      {"(f (a) '(b) 'c)",
       {"(f (a) (quote (b)) (quote c)) => code", "(a) => code", "(quote (b)) => code",
        "(b) => data", "(quote c) => code"}},
      {"(defmacro m (x) x) (m (a))",
       {"(defmacro m (x) x) => code", "(x) => syntax", "(m (a)) => code", "(a) => code"}},
      // A list for a head is an error before anything in it is evaluated.
      {"((f) (a))", {"((f) (a)) => code", "(f) => syntax", "(a) => syntax"}},
      {"()", {"() => code"}},
      {"(f () (g))", {"(f () (g)) => code", "() => code", "(g) => code"}},
  };
  return cases;
}

TEST(StateExecCoverage, ClassifiesEverySpecialFormsParts) {
  for (const classify_case &c : classify_cases())
    EXPECT_EQ(labels(c.src), c.expected) << c.src;
}

TEST(StateExecCoverage, EverySpecialFormHasAClassifierCase) {
  std::set<std::string> heads;
  for (const classify_case &c : classify_cases())
    for (const se::value_t &form : se::parse_all(c.src))
      if (const auto *l = std::get_if<se::list_ptr>(&form.v); l && *l && !(*l)->empty())
        if (const auto *s = std::get_if<se::symbol>(&(**l)[0].v))
          heads.insert(s->name);
  for (const std::string &name : se::stackless_evaluator::all_special_forms())
    EXPECT_TRUE(heads.count(name)) << name << " has no case in classify_cases()";
  EXPECT_TRUE(heads.count("with-lock"));
}

TEST(StateExecCoverage, FunctionsAreFoundWithTheirFirstBodyForms) {
  se::coverage_registry reg;
  const auto forms = se::parse_all("(defun f (a) (g a) (h))\n"
                                   "(defun k (a) a)\n"
                                   "(lambda (y) (z y))\n"
                                   "(defclass C (init (self) self) (run (self) (go self)))",
                                   with(reg));
  const auto lists = lists_of(forms);
  const auto index_of = [&](const std::string &text) {
    for (std::size_t i = 0; i < lists.size(); ++i)
      if (se::to_string(se::value_t(lists[i])) == text)
        return static_cast<std::uint32_t>(i);
    ADD_FAILURE() << "no list " << text;
    return se::coverage_registry::npos;
  };
  const auto fns = reg.functions(0);
  ASSERT_EQ(fns.size(), 5u);
  EXPECT_EQ(fns[0].name, "f");
  EXPECT_EQ(fns[0].form, index_of("(defun f (a) (g a) (h))"));
  EXPECT_EQ(fns[0].body, index_of("(g a)"));
  EXPECT_EQ(fns[1].name, "k");
  EXPECT_EQ(fns[1].form, index_of("(defun k (a) a)"));
  EXPECT_EQ(fns[1].body, se::coverage_registry::npos);
  EXPECT_EQ(fns[2].name, "lambda");
  EXPECT_EQ(fns[2].body, index_of("(z y)"));
  EXPECT_EQ(fns[3].name, "C.init");
  EXPECT_EQ(fns[3].form, index_of("(init (self) self)"));
  EXPECT_EQ(fns[3].body, se::coverage_registry::npos);
  EXPECT_EQ(fns[4].name, "C.run");
  EXPECT_EQ(fns[4].body, index_of("(go self)"));
  EXPECT_EQ(reg.program(0).functions, 5u);
}

TEST(StateExecCoverage, ClassifiesDeepNestingWithoutRecursing) {
  // As deep as the parser's own bound: the classifier walks it on a constant native stack.
  const std::size_t depth = 100000 - 2;
  std::string src(depth, '(');
  src += "x";
  src.append(depth, ')');
  se::coverage_registry reg;
  const auto forms = se::parse_all(src, with(reg));
  const auto all = reg.lists(0);
  ASSERT_EQ(all.size(), depth);
  EXPECT_EQ(all.back().parent, depth - 2);
  EXPECT_EQ(all.back().column, depth);
  EXPECT_EQ(all[1].cls.kind, se::list_kind::syntax); // in a list-headed form
}

// -- the registry ---------------------------------------------------------------------------------

TEST(StateExecCoverage, KeepsEveryRegisteredListAliveUntilReset) {
  se::coverage_registry reg;
  std::set<const void *> registered;
  std::weak_ptr<std::vector<se::value_t>> inner;
  {
    const auto forms = se::parse_all("(begin (a (b)) '(c d) (e))", with(reg));
    for (const se::list_ptr &l : lists_of(forms))
      registered.insert(l.get());
    inner = lists_of(forms).back(); // (e)
    // A program changing its own code drops a list from the tree; the registry still holds it.
    (*lists_of(forms)[0])[1] = se::nil_value();
  }
  ASSERT_EQ(registered.size(), 6u);
  EXPECT_FALSE(inner.expired());
  // Lists made after the program was dropped never reuse a registered address.
  for (int i = 0; i < 2000; ++i)
    for (const se::list_ptr &l : lists_of(se::parse_all("(x (y) (z (w)) (v u t) (s))")))
      ASSERT_EQ(registered.count(l.get()), 0u) << "an address was reused, round " << i;
  for (const void *p : registered)
    EXPECT_TRUE(reg.find(p));
  reg.reset();
  EXPECT_TRUE(inner.expired());
  EXPECT_EQ(reg.programs(), 0u);
  for (const void *p : registered)
    EXPECT_FALSE(reg.find(p));
}

TEST(StateExecCoverage, AListRegisteredTwiceKeepsItsFirstRegistration) {
  se::coverage_registry reg;
  const auto forms = se::parse_all("(a (b))", with(reg));
  std::vector<se::list_span> none;
  EXPECT_EQ(reg.register_program(forms, "(a (b))", none), 1u);
  EXPECT_EQ(reg.program(1).lists, 2u);
  const auto info = reg.find(lists_of(forms)[1].get());
  ASSERT_TRUE(info);
  EXPECT_EQ(info->program, 0u);
  EXPECT_EQ(info->line, 1u);
  EXPECT_EQ(info->column, 4u);
  EXPECT_EQ(reg.lists(1)[1].line, 0u); // registered with no spans
}

TEST(StateExecCoverage, OriginsAreInterned) {
  se::coverage_registry reg;
  const se::source_origin a{"comp.ari", 10, 7, se::source_style::literal, "units.x.on"};
  se::source_origin b = a;
  b.line = 20;
  const auto ia = reg.add_origin(a);
  EXPECT_EQ(ia, 1u);
  EXPECT_EQ(reg.add_origin(a), ia);
  const auto ib = reg.add_origin(b);
  EXPECT_EQ(ib, 2u);
  EXPECT_EQ(reg.origin(ia), a);
  EXPECT_EQ(reg.origin(ib), b);
  EXPECT_EQ(reg.origin(0), se::source_origin{});
  EXPECT_EQ(reg.origin(99), se::source_origin{});
}

TEST(StateExecCoverage, OriginsByTextIncludingASharedText) {
  se::coverage_registry reg;
  const auto ia = reg.add_origin({"comp.ari", 10, 7, se::source_style::literal, "units.a.on"});
  const auto ib = reg.add_origin({"comp.ari", 20, 7, se::source_style::literal, "units.b.on"});
  const std::string text = "(if (busy)\n  (go))";

  // One origin recorded for the text: the program's lists key into that file.
  reg.add_text(text, ia);
  reg.add_text(text, ia); // again: nothing changes
  reg.add_text(text, 0);  // none: ignored
  EXPECT_EQ(reg.origins_of_text(text), (std::vector<se::coverage_registry::origin_id>{ia}));
  const auto one = se::parse_all(text, with(reg));
  EXPECT_EQ(reg.program(0).origins, (std::vector<se::coverage_registry::origin_id>{ia}));
  EXPECT_FALSE(reg.program(0).shared);
  const auto l1 = lists_of(one);
  EXPECT_EQ(reg.keys_of(l1[0].get()),
            (std::vector<se::coverage_key>{{"comp.ari", 10, 7, se::list_kind::code, false}}));
  EXPECT_EQ(reg.keys_of(l1[1].get()), // (busy): text 1:5
            (std::vector<se::coverage_key>{{"comp.ari", 10, 11, se::list_kind::code, false}}));
  EXPECT_EQ(reg.keys_of(l1[2].get()), // (go): text 2:3, a literal block's next line
            (std::vector<se::coverage_key>{{"comp.ari", 11, 9, se::list_kind::code, false}}));

  // The same text written in a second place: credited to both, and shared (ACV-D3).
  reg.add_text(text, ib);
  const auto two = se::parse_all(text, with(reg));
  EXPECT_EQ(reg.program(1).origins, (std::vector<se::coverage_registry::origin_id>{ia, ib}));
  EXPECT_TRUE(reg.program(1).shared);
  EXPECT_EQ(reg.keys_of(lists_of(two)[2].get()),
            (std::vector<se::coverage_key>{{"comp.ari", 11, 9, se::list_kind::code, true},
                                           {"comp.ari", 21, 9, se::list_kind::code, true}}));
  // The first program's keys were fixed when it registered.
  EXPECT_FALSE(reg.keys_of(l1[2].get())[0].shared);

  // An origin passed with the parse is exact: no lookup, not shared.
  se::parse_options exact = with(reg);
  exact.origin = ib;
  const auto three = se::parse_all(text, exact);
  EXPECT_EQ(reg.program(2).origins, (std::vector<se::coverage_registry::origin_id>{ib}));
  EXPECT_FALSE(reg.program(2).shared);
  EXPECT_EQ(reg.keys_of(lists_of(three)[0].get()),
            (std::vector<se::coverage_key>{{"comp.ari", 20, 7, se::list_kind::code, false}}));

  // A text nobody recorded is <anonymous>: no keys.
  const auto anon = se::parse_all("(other)", with(reg));
  EXPECT_TRUE(reg.program(3).origins.empty());
  EXPECT_TRUE(reg.keys_of(lists_of(anon)[0].get()).empty());
  EXPECT_TRUE(reg.find(lists_of(anon)[0].get()));
}

TEST(StateExecCoverage, TemplatedTextsMapToTheTemplatesOrigin) {
  // A loader records each instance's substituted text under the template's origin: two
  // instances are two texts with one origin, so neither is shared.
  se::coverage_registry reg;
  const auto unit = reg.add_origin(
      {"components/job.ari", 4, 9, se::source_style::plain, "units.job.visible_when"});
  const std::string a = "(= (state-get \"jobA.busy\") \"1\")";
  const std::string b = "(= (state-get \"jobB.busy\") \"1\")";
  reg.add_text(a, unit);
  reg.add_text(b, unit);
  const auto fa = se::parse_all(a, with(reg));
  const auto fb = se::parse_all(b, with(reg));
  for (std::size_t p : {0u, 1u}) {
    EXPECT_EQ(reg.program(p).origins, (std::vector<se::coverage_registry::origin_id>{unit}));
    EXPECT_FALSE(reg.program(p).shared);
  }
  const std::vector<se::coverage_key> head{
      {"components/job.ari", 4, 9, se::list_kind::code, false}};
  EXPECT_EQ(reg.keys_of(lists_of(fa)[0].get()), head);
  EXPECT_EQ(reg.keys_of(lists_of(fb)[0].get()), head);
  // (state-get ...) at text column 4.
  EXPECT_EQ(reg.keys_of(lists_of(fb)[1].get())[0].column, 12u);
}

TEST(StateExecCoverage, MapsTextPositionsIntoTheFile) {
  using st = se::source_style;
  // A script file: the text is the file.
  EXPECT_EQ(se::map_to_file({"s.sx", 1, 1, st::none, ""}, 3, 5), (se::file_position{3, 5}));
  // A text starting mid-line: its first line is offset, later lines are not.
  EXPECT_EQ(se::map_to_file({"f", 5, 3, st::none, ""}, 1, 4), (se::file_position{5, 6}));
  EXPECT_EQ(se::map_to_file({"f", 5, 3, st::none, ""}, 2, 4), (se::file_position{6, 4}));
  // A block: every line carries the block's indentation.
  EXPECT_EQ(se::map_to_file({"f", 10, 7, st::literal, ""}, 2, 3), (se::file_position{11, 9}));
  EXPECT_EQ(se::map_to_file({"f", 10, 7, st::folded, ""}, 1, 1), (se::file_position{10, 7}));
  // A flow scalar: exact on its first line.
  EXPECT_EQ(se::map_to_file({"f", 4, 12, st::plain, ""}, 1, 5), (se::file_position{4, 16}));
  EXPECT_EQ(se::map_to_file({"f", 4, 12, st::double_quoted, ""}, 1, 1), (se::file_position{4, 12}));
  // No span: no position.
  EXPECT_EQ(se::map_to_file({"f", 4, 12, st::plain, ""}, 0, 0), (se::file_position{}));
}

// -- shards ---------------------------------------------------------------------------------------

TEST(StateExecCoverage, ShardsMergeIntoTheRegistry) {
  se::coverage_registry reg;
  const auto forms =
      se::parse_all("(if (c) (a) (b)) (defun f (x) (g x)) (lambda (y) y)", with(reg));
  const auto lists = lists_of(forms);
  const void *if_form = lists[0].get(), *c = lists[1].get();
  const void *f_body = lists[6].get(), *lam = lists[7].get();
  ASSERT_EQ(se::to_string(se::value_t(lists[6])), "(g x)");
  ASSERT_EQ(se::to_string(se::value_t(lists[7])), "(lambda (y) y)");
  const std::vector<se::value_t> elsewhere; // never registered

  se::coverage_shard shard;
  EXPECT_TRUE(shard.empty());
  shard.form(if_form);
  shard.form(if_form);
  shard.form(c);
  shard.arm(if_form, 0);
  shard.arm(if_form, 1);
  shard.arm(if_form, 1);
  shard.arm(if_form, 2);  // if has two arms: unmapped
  shard.arm(c, 0);        // not a decision: unmapped
  shard.form(&elsewhere); // never registered: unmapped
  shard.function(f_body);
  shard.function_form(lam);
  shard.function(lam); // (lambda ...) is no function's first body form: unmapped
  EXPECT_FALSE(shard.empty());
  reg.merge(shard);
  EXPECT_TRUE(shard.empty());

  EXPECT_EQ(reg.form_hits(if_form), 2u);
  EXPECT_EQ(reg.form_hits(c), 1u);
  EXPECT_EQ(reg.form_hits(lists[2].get()), 0u);
  EXPECT_EQ(reg.arm_hits(if_form, 0), 1u);
  EXPECT_EQ(reg.arm_hits(if_form, 1), 2u);
  EXPECT_EQ(reg.arm_hits(if_form, 2), 0u);
  EXPECT_EQ(reg.function_hits(0, 0), 1u); // f
  EXPECT_EQ(reg.function_hits(0, 1), 1u); // the lambda
  EXPECT_EQ(reg.unmapped(), 4u);
  EXPECT_EQ(reg.anonymous_hits(), 3u); // the program has no origin

  // A second merge adds.
  shard.form(if_form);
  shard.arm(if_form, 0);
  reg.merge(shard);
  EXPECT_EQ(reg.form_hits(if_form), 3u);
  EXPECT_EQ(reg.arm_hits(if_form, 0), 2u);

  reg.reset();
  EXPECT_EQ(reg.unmapped(), 0u);
  EXPECT_EQ(reg.anonymous_hits(), 0u);
  EXPECT_EQ(reg.form_hits(if_form), 0u);
}

TEST(StateExecCoverage, ShardTablesGrow) {
  // Distinct addresses, more than the table starts with, each counted apart.
  std::vector<std::vector<se::value_t>> lists(5000);
  se::coverage_shard shard;
  for (int round = 0; round < 3; ++round)
    for (std::size_t i = 0; i < lists.size(); i += 1 + round)
      shard.form(&lists[i]);
  std::size_t keys = 0;
  std::uint64_t total = 0;
  shard.forms().for_each([&](const void *, std::uint64_t n) {
    ++keys;
    total += n;
  });
  EXPECT_EQ(keys, lists.size());
  EXPECT_EQ(total, 5000u + 2500u + 1667u);
  EXPECT_EQ(shard.forms().get(&lists[0]), 3u);
  EXPECT_EQ(shard.forms().get(&lists[1]), 1u);
  EXPECT_EQ(shard.forms().get(&lists[2]), 2u);
  EXPECT_EQ(shard.forms().get(&lists[6]), 3u);
  EXPECT_EQ(shard.forms().get(nullptr), 0u);
  shard.clear();
  EXPECT_TRUE(shard.empty());
  EXPECT_EQ(shard.forms().get(&lists[0]), 0u);
}

// -- The evaluator's hooks (ACV-2) ----------------------------------------------------------------

namespace {

// Run `src` on a fresh evaluator whose context counts into a shard, the program parsed into
// `reg`, and merge the shard. Returns the program's value.
se::value_t run_covered(se::coverage_registry &reg, const std::string &src,
                        se::environment_ptr env = nullptr) {
  se::stackless_evaluator ev(env ? std::move(env) : se::builtins::make_default_environment());
  se::coverage_shard shard;
  ev.context().coverage = &shard;
  se::evaluator_state st = ev.create_state(src, nullptr, with(reg));
  const se::value_t v = ev.run(st);
  reg.merge(shard);
  return v;
}

// What `reg` counted for program `p` (its text `src`): each list in pre-order as "text hits",
// with " [arm/arm...]" for a decision; each function as "fn name hits"; then the registry's
// unmapped and evaluator hits.
strings counted(const se::coverage_registry &reg, std::size_t p, const std::string &src) {
  const auto lists = lists_of(se::parse_all(src));
  const auto c = reg.counts(p);
  EXPECT_EQ(c.forms.size(), lists.size()) << src;
  strings out;
  for (std::size_t i = 0; i < lists.size() && i < c.forms.size(); ++i) {
    std::string s = se::to_string(se::value_t(lists[i])) + " " + std::to_string(c.forms[i]);
    if (!c.arms[i].empty()) {
      s += " [";
      for (std::size_t a = 0; a < c.arms[i].size(); ++a)
        s += (a ? "/" : "") + std::to_string(c.arms[i][a]);
      s += "]";
    }
    out.push_back(s);
  }
  const auto fns = reg.functions(p);
  for (std::size_t f = 0; f < fns.size(); ++f)
    out.push_back("fn " + fns[f].name + " " + std::to_string(c.functions[f]));
  out.push_back("unmapped " + std::to_string(reg.unmapped()));
  out.push_back("evaluator " + std::to_string(reg.evaluator_hits()));
  return out;
}

// The lines of `all` that contain `part`.
strings having(const strings &all, const std::string &part) {
  strings out;
  for (const std::string &s : all)
    if (s.find(part) != std::string::npos)
      out.push_back(s);
  return out;
}

} // namespace

TEST(StateExecCoverage, NothingIsCountedWithoutAShard) {
  se::coverage_registry reg;
  se::stackless_evaluator ev(se::builtins::make_default_environment());
  EXPECT_EQ(ev.context().coverage, nullptr);
  const std::string src = "(if (< 1 2) (+ 1 1) 0)";
  se::evaluator_state st = ev.create_state(src, nullptr, with(reg));
  EXPECT_EQ(std::get<std::int64_t>(ev.run(st).v), 2);
  EXPECT_EQ(counted(reg, 0, src), (strings{"(if (< 1 2) (+ 1 1) 0) 0 [0/0]", "(< 1 2) 0",
                                           "(+ 1 1) 0", "unmapped 0", "evaluator 0"}));
}

// Every list that runs is counted once a run; syntax (a parameter list, let's bindings) and
// quoted data never run. A program of several forms runs as the evaluator's own (begin ...).
TEST(StateExecCoverage, EveryFormThatRunsIsCounted) {
  se::coverage_registry reg;
  const std::string src = "(defun sq (x) (* x x)) (set n (sq 3)) (let ((y 2)) (+ n y))"
                          " (sq n) '(data (more))";
  EXPECT_EQ(se::to_string(run_covered(reg, src)), "(data (more))");
  EXPECT_EQ(counted(reg, 0, src),
            (strings{"(defun sq (x) (* x x)) 1", "(x) 0", "(* x x) 2", "(set n (sq 3)) 1",
                     "(sq 3) 1", "(let ((y 2)) (+ n y)) 1", "((y 2)) 0", "(y 2) 0", "(+ n y) 1",
                     "(sq n) 1", "(quote (data (more))) 1", "(data (more)) 0", "(more) 0",
                     "fn sq 2", "unmapped 0", "evaluator 1"}));
}

// Each kind of DSL function is counted when entered: under its first body form, or, for a body
// that starts with an atom, under the list that defined it. A generator's function is entered
// when the generator is made of it.
TEST(StateExecCoverage, EveryKindOfFunctionIsCounted) {
  se::coverage_registry reg;
  const std::string src = "(defun k (x) x 1) (set f (lambda (y) y))"
                          " (defclass P () (init (self) self) (get (self) (+ 2 3)))"
                          " (set o (P)) (set r (+ (k 0) (f 1) (send o \"get\") (k 2)))"
                          " (set g (generator (lambda () (yield 1) (yield 2)))) (for v g v) r";
  EXPECT_EQ(std::get<std::int64_t>(run_covered(reg, src).v), 1 + 1 + 5 + 1);
  EXPECT_EQ(having(counted(reg, 0, src), "fn "),
            (strings{"fn k 2", "fn lambda 1", "fn P.init 1", "fn P.get 1", "fn lambda 1"}));
  EXPECT_EQ(reg.unmapped(), 0u);
}

// Both arms of every kind of decision but with-lock's (WithLockCountsItsThreeArms): if (with and
// without an else), and and or (the operand that decided, or the last), while (the condition true,
// false), for (an iteration, an empty collection: a list, a range, a DSL generator) and try (the
// body ended normally, catch clause i ran).
TEST(StateExecCoverage, BothArmsOfEveryDecisionAreCounted) {
  se::coverage_registry reg;
  const std::string src = R"((if t 1 2) (if nil 1 2) (if nil 1)
(and t nil t) (and t t) (or nil 5) (or 7 nil)
(set i 0) (while (< i 2) (set i (+ i 1)))
(for x (list 1 2) x) (for x (list) x) (for x (range 3) x) (for x (range 0) x)
(set g (generator (lambda () (yield 1)))) (for x g x)
(set h (generator (lambda () nil))) (for x h x)
(try (+ 1 1) (catch (ValueError e) 0))
(try (raise (ValueError "v")) (catch (TypeError e) 1) (catch (ValueError e) 2)))";
  EXPECT_EQ(std::get<std::int64_t>(run_covered(reg, src).v), 2);
  EXPECT_EQ(
      having(counted(reg, 0, src), "["),
      (strings{
          "(if t 1 2) 1 [1/0]",
          "(if nil 1 2) 1 [0/1]",
          "(if nil 1) 1 [0/1]",
          "(and t nil t) 1 [0/1/0]",
          "(and t t) 1 [0/1]",
          "(or nil 5) 1 [0/1]",
          "(or 7 nil) 1 [1/0]",
          "(while (< i 2) (set i (+ i 1))) 1 [2/1]",
          "(for x (list 1 2) x) 1 [2/0]",
          "(for x (list) x) 1 [0/1]",
          "(for x (range 3) x) 1 [3/0]",
          "(for x (range 0) x) 1 [0/1]",
          "(for x g x) 1 [1/0]",
          "(for x h x) 1 [0/1]",
          "(try (+ 1 1) (catch (ValueError e) 0)) 1 [1/0]",
          "(try (raise (ValueError \"v\")) (catch (TypeError e) 1) (catch (ValueError e) 2)) 1 "
          "[0/0/1]",
      }));
  EXPECT_EQ(reg.unmapped(), 0u);
  // The program's (begin ...), and the for loop's (%generator-next %generator) each time it
  // advances a DSL generator: g twice, h once.
  EXPECT_EQ(reg.evaluator_hits(), 4u);
}

// T1-1's forms count as forms like any other: (<- place value), (<<- name value) and
// (ref seg ...), and @path, which reads as (ref "path") with its span at the @. A place form
// under <- ((nth ...), (get-attr ...), (ref ...)) is syntax, never run as itself; its operands
// are code, counted when they run. None of the three runs a list of the evaluator's own: they
// evaluate their operands in place, so nothing is unmapped.
TEST(StateExecCoverage, TheAssignmentFormsAreCounted) {
  cvc::app app;
  se::intrinsics_context ctx;
  ctx.root = &cvc::state::instance(app);
  ctx.proc = se::make_process();
  se::environment_ptr env = se::builtins::make_default_environment();
  se::register_intrinsics(env, &ctx);
  se::coverage_registry reg;
  const std::string src = R"((set L (list 1 2 3)) (set d (dict)) (set n 0)
(defun bump () (<<- n (+ n 1)))
(<- (nth L (- 2 1)) (* 2 5)) (<- (get-attr d "k") (+ 3 4)) (<- m (+ 1 1))
(<- @cov.a (+ 2 3)) (<- (ref "cov" (+ 0 1)) 7) (bump) (bump)
(list (nth L 1) (get-attr d "k") m (ref "cov.a") @cov.1 n))";
  EXPECT_EQ(se::to_string(run_covered(reg, src, env)), "(10 7 2 5 7 2)");
  const strings runs = counted(reg, 0, src);
  EXPECT_EQ(runs,
            (strings{"(set L (list 1 2 3)) 1",
                     "(list 1 2 3) 1",
                     "(set d (dict)) 1",
                     "(dict) 1",
                     "(set n 0) 1",
                     "(defun bump () (<<- n (+ n 1))) 1",
                     "() 0",
                     "(<<- n (+ n 1)) 2",
                     "(+ n 1) 2",
                     "(<- (nth L (- 2 1)) (* 2 5)) 1",
                     "(nth L (- 2 1)) 0",
                     "(- 2 1) 1",
                     "(* 2 5) 1",
                     "(<- (get-attr d \"k\") (+ 3 4)) 1",
                     "(get-attr d \"k\") 0",
                     "(+ 3 4) 1",
                     "(<- m (+ 1 1)) 1",
                     "(+ 1 1) 1",
                     "(<- (ref \"cov.a\") (+ 2 3)) 1",
                     "(ref \"cov.a\") 0",
                     "(+ 2 3) 1",
                     "(<- (ref \"cov\" (+ 0 1)) 7) 1",
                     "(ref \"cov\" (+ 0 1)) 0",
                     "(+ 0 1) 1",
                     "(bump) 1",
                     "(bump) 1",
                     "(list (nth L 1) (get-attr d \"k\") m (ref \"cov.a\") (ref \"cov.1\") n) 1",
                     "(nth L 1) 1",
                     "(get-attr d \"k\") 1",
                     "(ref \"cov.a\") 1",
                     "(ref \"cov.1\") 1",
                     "fn bump 2",
                     "unmapped 0",
                     "evaluator 1"}));
  // The classifier and the evaluator agree: here every list labelled code runs, and no other.
  const strings kinds = labels(src);
  ASSERT_LE(kinds.size(), runs.size());
  for (std::size_t i = 0; i < kinds.size(); ++i)
    EXPECT_EQ(kinds[i].find(" => code") != std::string::npos,
              runs[i].substr(runs[i].rfind(' ') + 1) != "0")
        << kinds[i] << " / " << runs[i];
}

// What a program builds as it runs is no program's: a list eval runs, a macro's expansion. The
// macro's template counts as a form each time it expands, each form of it when it has several.
TEST(StateExecCoverage, BuiltListsAndMacroExpansionsAreUnmapped) {
  se::coverage_registry reg;
  const std::string src = "(eval (list '+ 1 2)) (defmacro inc2 (v) (set v (+ v 2)))"
                          " (defmacro two (v) (set v 1) (set v (+ v 1)))"
                          " (set a 1) (inc2 a) (two b) (+ a b)";
  EXPECT_EQ(std::get<std::int64_t>(run_covered(reg, src).v), 5);
  EXPECT_EQ(counted(reg, 0, src),
            (strings{"(eval (list (quote +) 1 2)) 1", "(list (quote +) 1 2) 1", "(quote +) 1",
                     "(defmacro inc2 (v) (set v (+ v 2))) 1", "(v) 0", "(set v (+ v 2)) 1",
                     "(+ v 2) 0", "(defmacro two (v) (set v 1) (set v (+ v 1))) 1", "(v) 0",
                     "(set v 1) 1", "(set v (+ v 1)) 1", "(+ v 1) 0", "(set a 1) 1", "(inc2 a) 1",
                     "(two b) 1", "(+ a b) 1",
                     // (+ 1 2); (set a (+ a 2)) and (+ a 2); (set b 1),
                     // (set b (+ b 1)) and (+ b 1)
                     "unmapped 6",
                     // the program's (begin ...), two's expansion
                     "evaluator 2"}));
}

// A scheduler bound to a registry registers what it parses and counts into a shard of its own,
// merged when its owner asks and when it goes: the sync scheduler and the async one.
TEST(StateExecCoverage, SchedulersCountIntoTheirShards) {
  se::coverage_registry reg;
  const std::string src = "(begin (set s 0) (for x (range 4) (set s (+ s x))) s)";
  const strings expected{"(begin (set s 0) (for x (range 4) (set s (+ s x))) s) 1",
                         "(set s 0) 1",
                         "(for x (range 4) (set s (+ s x))) 1 [4/0]",
                         "(range 4) 1",
                         "(set s (+ s x)) 4",
                         "(+ s x) 4",
                         "unmapped 0",
                         "evaluator 0"};
  {
    se::scheduler sched;
    EXPECT_EQ(sched.coverage(), nullptr);
    sched.set_coverage(&reg);
    EXPECT_EQ(sched.coverage(), &reg);
    const int pid = sched.execute(src);
    sched.run();
    EXPECT_EQ(std::get<std::int64_t>(sched.get_result(pid)->v), 6);
    ASSERT_EQ(reg.programs(), 1u);
    EXPECT_EQ(reg.counts(0).forms[0], 0u); // not merged yet
    sched.merge_coverage();
    EXPECT_EQ(counted(reg, 0, src), expected);
    const int again = sched.execute(src);
    sched.run();
    EXPECT_EQ(std::get<std::int64_t>(sched.get_result(again)->v), 6);
  }
  ASSERT_EQ(reg.programs(), 2u);
  EXPECT_EQ(counted(reg, 1, src), expected); // merged as it went
  {
    se::async_scheduler sched;
    sched.set_coverage(&reg);
    EXPECT_EQ(sched.coverage(), &reg);
    const int pid = sched.execute(src);
    for (int i = 0; i < 100000 && !se::is_finished(sched.get_process_info(pid)->status); ++i)
      sched.sync_step();
    EXPECT_EQ(std::get<std::int64_t>(sched.get_result(pid)->v), 6);
  }
  ASSERT_EQ(reg.programs(), 3u);
  EXPECT_EQ(counted(reg, 2, src), expected);
  // Unbound, it counts nothing more.
  {
    se::scheduler sched;
    sched.set_coverage(&reg);
    sched.set_coverage(nullptr);
    sched.execute(src);
    sched.run();
  }
  EXPECT_EQ(reg.programs(), 3u);
  EXPECT_EQ(counted(reg, 2, src), expected);
}

namespace {

// Programs with the intrinsics (msg-recv), one context each, on one scheduler.
struct lock_world {
  cvc::app app;
  cvc::state &tree;
  std::deque<se::intrinsics_context> contexts;
  lock_world() : tree(cvc::state::instance(app)) {}
  int submit(se::scheduler &sched, const std::string &script) {
    se::intrinsics_context &ctx = contexts.emplace_back();
    ctx.sched = &sched;
    ctx.root = &tree;
    ctx.proc = se::make_process();
    se::environment_ptr env = se::builtins::make_default_environment();
    se::register_intrinsics(env, &ctx);
    se::execute_options opts;
    opts.env = env;
    return sched.execute(script, opts);
  }
};

std::string waiting_on(const se::scheduler &sched, int pid) {
  const auto i = sched.get_process_info(pid);
  return i && i->waiting_on ? *i->waiting_on : std::string();
}

} // namespace

// with-lock's arms: acquired (at once, or after a wait), refused (busy, :if-available), timed out
// (at once with :timeout 0, or after a wait).
TEST(StateExecCoverage, WithLockCountsItsThreeArms) {
  se::coverage_registry reg;
  lock_world w;
  const strings srcs{R"((with-lock "k" (msg-recv "go")))",
                     R"((with-lock "k" :if-available :else 2 1))",
                     R"((try (with-lock "k" :timeout 0 1) (catch (TimeoutError e) 3)))",
                     R"((try (with-lock "k" :timeout 0.05 1) (catch (TimeoutError e) 4)))",
                     R"((with-lock "k" 5))"};
  {
    se::scheduler sched;
    sched.set_coverage(&reg);
    std::vector<int> pids{w.submit(sched, srcs[0])};
    for (int i = 0; i < 1000 && waiting_on(sched, pids[0]) != "msg go"; ++i)
      sched.step();
    ASSERT_EQ(waiting_on(sched, pids[0]), "msg go");
    for (std::size_t i = 1; i + 1 < srcs.size(); ++i)
      pids.push_back(w.submit(sched, srcs[i]));
    sched.run(std::uint64_t(1) << 40, 20.0); // until only the holder waits
    pids.push_back(w.submit(sched, srcs.back()));
    for (int i = 0; i < 1000 && waiting_on(sched, pids.back()) != "lock /k"; ++i)
      sched.step();
    ASSERT_EQ(waiting_on(sched, pids.back()), "lock /k");
    sched.deliver_to_receivers("go", se::value_t(std::string("go")));
    sched.run(std::uint64_t(1) << 40, 20.0);
    for (std::size_t i = 1; i < pids.size(); ++i) {
      ASSERT_TRUE(se::is_finished(sched.get_process_info(pids[i])->status)) << srcs[i];
      EXPECT_EQ(std::get<std::int64_t>(sched.get_result(pids[i])->v), std::int64_t(i + 1))
          << srcs[i];
    }
  }
  ASSERT_EQ(reg.programs(), srcs.size());
  EXPECT_EQ(having(counted(reg, 0, srcs[0]), "["),
            (strings{"(with-lock \"k\" (msg-recv \"go\")) 1 [1/0/0]"}));
  EXPECT_EQ(having(counted(reg, 1, srcs[1]), "["),
            (strings{"(with-lock \"k\" :if-available :else 2 1) 1 [0/1/0]"}));
  EXPECT_EQ(having(counted(reg, 2, srcs[2]), "["),
            (strings{"(try (with-lock \"k\" :timeout 0 1) (catch (TimeoutError e) 3)) 1 [0/1]",
                     "(with-lock \"k\" :timeout 0 1) 1 [0/0/1]"}));
  EXPECT_EQ(having(counted(reg, 3, srcs[3]), "["),
            (strings{"(try (with-lock \"k\" :timeout 0.05 1) (catch (TimeoutError e) 4)) 1 [0/1]",
                     "(with-lock \"k\" :timeout 0.05 1) 1 [0/0/1]"}));
  EXPECT_EQ(having(counted(reg, 4, srcs[4]), "["), (strings{"(with-lock \"k\" 5) 1 [1/0/0]"}));
  EXPECT_EQ(reg.unmapped(), 0u);
}

// ACV-7's gap, pinned: a snapshot is decoded into lists of its own, so what a restored process
// runs is no registered program's: unmapped, and its program's counts stop at the snapshot.
TEST(StateExecCoverage, ARestoredProcessCountsUnmapped) {
  cvc::app app;
  cvc::state &node = cvc::state::instance(app)("snap");
  se::coverage_registry reg;
  const std::string src = "(begin (set i 0) (while (< i 50) (set i (+ i 1))) i)";
  {
    se::scheduler a;
    a.set_coverage(&reg);
    const int pid = a.execute(src);
    for (int k = 0; k < 40; ++k)
      a.step();
    ASSERT_FALSE(se::is_finished(a.get_process_info(pid)->status));
    ASSERT_TRUE(a.snapshot(pid, node));
  }
  ASSERT_EQ(reg.programs(), 1u);
  const auto before = reg.counts(0);
  EXPECT_GT(before.arms[2][0], 0u); // the loop ran before the snapshot
  EXPECT_EQ(reg.unmapped(), 0u);
  {
    se::scheduler b;
    b.set_coverage(&reg);
    const int pid = b.restore(node, se::builtins::make_default_environment());
    b.run();
    const auto result = b.get_result(pid);
    ASSERT_TRUE(result);
    EXPECT_EQ(se::to_string(*result), "50");
  }
  const auto after = reg.counts(0);
  EXPECT_EQ(after.forms, before.forms);
  EXPECT_EQ(after.arms, before.arms);
  // The rest of the loop: at least its conditions and its last test, all unmapped.
  EXPECT_GT(reg.unmapped(), 50u - before.arms[2][0]);
  EXPECT_EQ(reg.programs(), 1u);
}

// -- ACV-1's run-time cross-check (PLAN.md, ACV-1's tests) ----------------------------------------
//
// Every corpus script runs headless, with coverage on: on a scheduler and a state tree of its own,
// with the default environment and the intrinsics (the tree, processes, messages, locks), for a
// bounded number of the scheduler's steps. None of that reaches outside the test process. Many
// scripts call what only their host defines (Ariadne's widgets, a test's own natives) and stop
// there, unbound; they still count for the first check.
//
// Taken literally, "every list the classifier calls code is entered" fails on every arm not
// taken. So the check is in two parts, which together hold the classifier to what ran:
//
// 1. No list labelled syntax is ever entered as a form, in any script. A data list that runs is
//    eval's or a spawned expression's, recorded where it runs, as the plan has it: counted only.
// 2. In a clean run (every process the script started terminated normally, within the budget),
//    every list labelled code is entered, unless the evaluator had a reason to pass it by:
//    - the form it sits in did not run (that form is judged at its own level);
//    - that form is a decision, and the list is in an arm not taken;
//    - it is a function's body, and the function was never called;
//    - it is an argument of a call to a macro the script defines (the expansion decides);
//    - the script can leave a sequence early (return, break or raise in it, or a catch clause
//      that ran), which may cut a body short, or it yields (a generator's body runs only as far
//      as it is consumed).
//    A code list passed by for none of these reasons is one the evaluator never runs: syntax
//    labelled code.
//
// Both directions are known to be caught: labelling let's binding values syntax makes 101 syntax
// lists run, and labelling defun's parameter list code leaves 21 code lists unexplained.

namespace {

// The corpus (state_exec_corpus/scripts.txt) as (source, script) pairs.
std::vector<std::pair<std::string, std::string>> corpus_scripts() {
  const fs::path path = fs::path(__FILE__).parent_path() / "state_exec_corpus" / "scripts.txt";
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  std::string text = ss.str();
  for (auto i = text.find("\r\n"); i != std::string::npos; i = text.find("\r\n", i))
    text.erase(i, 1);
  const std::string mark = "@@@ script ";
  std::vector<std::pair<std::string, std::string>> out;
  for (std::size_t pos = text.find("\n" + mark); pos != std::string::npos;) {
    const std::size_t start = pos + 1, eol = text.find('\n', start);
    const std::size_t next = text.find("\n" + mark, eol);
    std::string body =
        text.substr(eol + 1, (next == std::string::npos ? text.size() : next + 1) - (eol + 1));
    if (!body.empty() && body.back() == '\n')
      body.pop_back();
    out.emplace_back(text.substr(start + mark.size(), eol - start - mark.size()), body);
    pos = next;
  }
  return out;
}

// How a headless run of a corpus script ended.
enum class run_end {
  parse_error, // nothing ran
  clean,       // every process it started terminated normally
  failed,      // a process ended by an uncaught exception, or was killed
  unfinished,  // a process still ran or waited when the budget ran out
};

const char *to_string(run_end e) {
  switch (e) {
  case run_end::parse_error:
    return "parse error";
  case run_end::clean:
    return "clean";
  case run_end::failed:
    return "failed";
  case run_end::unfinished:
    break;
  }
  return "unfinished";
}

// The scheduler steps a corpus script gets: idle steps count at 100 ns each, so a sleep or a
// wait longer than about 0.1 s leaves the run unfinished instead of waited out.
constexpr std::uint64_t kCorpusSteps = 1'000'000;

// Run `script` headless, counting into `reg` (which must outlive the run), and merge.
run_end run_headless(se::coverage_registry &reg, const std::string &script) {
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  se::intrinsics_context ctx; // outlives the scheduler, which holds processes that use it
  se::scheduler sched;
  sched.set_coverage(&reg);
  ctx.sched = &sched;
  ctx.root = &tree;
  ctx.proc = se::make_process();
  se::environment_ptr env = se::builtins::make_default_environment();
  se::register_intrinsics(env, &ctx);
  se::execute_options opts;
  opts.env = env;
  try {
    sched.execute(script, opts);
  } catch (const std::exception &) {
    return run_end::parse_error;
  }
  sched.run(kCorpusSteps, 10.0);
  sched.merge_coverage();
  const se::scheduler_stats s = sched.get_stats();
  if (s.failed > 0 || s.killed > 0)
    return run_end::failed;
  return s.terminated == s.total_processes ? run_end::clean : run_end::unfinished;
}

// "source line:column text" for a list, its text cut to a line.
std::string where(const std::string &source, const se::coverage_registry::list_info &info,
                  const se::list_ptr &list) {
  std::string text = se::to_string(se::value_t(list));
  if (text.size() > 100)
    text = text.substr(0, 97) + "...";
  return source + " " + std::to_string(info.line) + ":" + std::to_string(info.column) + " " + text;
}

} // namespace

TEST(StateExecCoverage, EveryCorpusCodeListRunsUnlessTheEvaluatorPassedItBy) {
  const auto scripts = corpus_scripts();
  ASSERT_GT(scripts.size(), 100u);
  constexpr std::uint32_t npos = se::coverage_registry::npos;

  std::map<std::string, std::size_t> ends;    // scripts, by how their run ended
  std::map<std::string, std::size_t> verdict; // code lists of clean runs, by verdict
  // syntax_checked: syntax lists whose nearest enclosing code form ran (the ones that could have).
  std::size_t lists_run = 0, syntax_lists = 0, syntax_checked = 0, data_run = 0;
  strings syntax_run, unexplained;
  for (const auto &[source, script] : scripts) {
    se::coverage_registry reg;
    const run_end end = run_headless(reg, script);
    ++ends[to_string(end)];
    if (reg.programs() == 0)
      continue;

    // 1. No syntax list runs, in any program the script registered.
    for (std::size_t p = 0; p < reg.programs(); ++p) {
      const auto info = reg.lists(p);
      const auto c = reg.counts(p);
      for (std::size_t i = 0; i < info.size(); ++i) {
        lists_run += c.forms[i] > 0;
        if (info[i].cls.kind == se::list_kind::syntax) {
          ++syntax_lists;
          std::uint32_t a = info[i].parent;
          while (a != npos && info[a].cls.kind != se::list_kind::code)
            a = info[a].parent;
          syntax_checked += a != npos && c.forms[a] > 0;
          if (c.forms[i] > 0)
            syntax_run.push_back(
                source + " program " + std::to_string(p) + " " + std::to_string(info[i].line) +
                ":" + std::to_string(info[i].column) + " ran " + std::to_string(c.forms[i]) + "x");
        } else if (info[i].cls.kind == se::list_kind::data && c.forms[i] > 0) {
          ++data_run;
        }
      }
    }
    if (end != run_end::clean)
      continue;

    // 2. The script's own program: every code list ran, or the evaluator had a reason not to.
    const auto info = reg.lists(0);
    const auto c = reg.counts(0);
    const auto forms = se::parse_all(script);
    const auto lists = lists_of(forms); // the same pre-order: lists[i] has info[i]'s shape
    ASSERT_EQ(lists.size(), info.size()) << source;
    std::map<std::uint32_t, std::size_t> function_of; // a defining list's index -> its function
    const auto fns = reg.functions(0);
    for (std::size_t f = 0; f < fns.size(); ++f)
      function_of[fns[f].form] = f;
    std::set<std::string> macros;
    bool early_exit = false;
    for (std::size_t i = 0; i < lists.size(); ++i) {
      const auto &e = *lists[i];
      const auto *head = !e.empty() ? std::get_if<se::symbol>(&e[0].v) : nullptr;
      if (head && head->name == "defmacro" && e.size() > 1)
        if (const auto *name = std::get_if<se::symbol>(&e[1].v))
          macros.insert(name->name);
      for (const se::value_t &v : e)
        if (const auto *s = std::get_if<se::symbol>(&v.v))
          early_exit |=
              s->name == "return" || s->name == "break" || s->name == "yield" || s->name == "raise";
      if (info[i].cls.decision == se::decision_kind::try_)
        for (std::size_t a = 1; a < c.arms[i].size(); ++a)
          early_exit |= c.arms[i][a] > 0;
    }
    for (std::size_t i = 0; i < lists.size(); ++i) {
      if (info[i].cls.kind != se::list_kind::code)
        continue;
      if (c.forms[i] > 0) {
        ++verdict["ran"];
        continue;
      }
      // The nearest list above it that is code, or that defines a function.
      std::uint32_t a = info[i].parent;
      while (a != npos && !function_of.count(a) && info[a].cls.kind != se::list_kind::code)
        a = info[a].parent;
      std::string why;
      if (a == npos) {
        why = "";
      } else if (const auto f = function_of.find(a); f != function_of.end()) {
        why = c.functions[f->second] == 0 ? "function never called" : "";
      } else if (c.forms[a] == 0) {
        why = "enclosing form did not run";
      } else if (info[a].cls.decision != se::decision_kind::none) {
        why = "arm not taken";
      } else if (const auto *head =
                     !lists[a]->empty() ? std::get_if<se::symbol>(&(*lists[a])[0].v) : nullptr;
                 head && macros.count(head->name)) {
        why = "argument of a macro";
      }
      if (why.empty() && early_exit)
        why = "after an early exit";
      if (why.empty())
        unexplained.push_back(where(source, info[i], lists[i]));
      ++verdict[why.empty() ? "unexplained" : why];
    }
  }

  std::cout << scripts.size() << " scripts:";
  for (const auto &[k, n] : ends)
    std::cout << " " << n << " " << k << ";";
  std::cout << "\n"
            << lists_run << " lists ran; " << syntax_lists << " syntax lists (" << syntax_checked
            << " in a form that ran), " << syntax_run.size() << " of them run; " << data_run
            << " data lists ran (eval)\n"
            << "code lists of clean runs:";
  for (const auto &[k, n] : verdict)
    std::cout << " " << n << " " << k << ";";
  std::cout << "\n";

  EXPECT_GT(ends["clean"], 100u) << "too few scripts ran clean for the check to mean much";
  EXPECT_GT(verdict["ran"], 1000u);
  EXPECT_TRUE(syntax_run.empty()) << "lists labelled syntax that ran:\n"
                                  << ::testing::PrintToString(syntax_run);
  EXPECT_TRUE(unexplained.empty()) << "code lists of clean runs that did not run, for no reason "
                                      "the evaluator has:\n"
                                   << ::testing::PrintToString(unexplained);
}
