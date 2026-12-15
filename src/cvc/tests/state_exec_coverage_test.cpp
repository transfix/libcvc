// DSL coverage, ACV-1 (coverage.h; transfix/workstreams ariadne-coverage/PLAN.md): where the
// parser says each list starts, the classifier's label for every special form's parts, the
// registry's keep-alive, origins and text lookup, and shard merging. Nothing here runs a program:
// the evaluator's hooks are ACV-2.

#include "state_exec_grammar_dump.h"

#include <cstdint>
#include <cvc/state/state_exec/coverage.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/types.h>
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
      EXPECT_TRUE(c == '(' || (c == '\'' && l->size() == 2))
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
      {"(and)", {"(and) => code"}},
      {"(while (c) (b1) (b2))",
       {"(while (c) (b1) (b2)) => code while/2", "(c) => code", "(b1) => code", "(b2) => code"}},
      {"(for x (coll) (b))", {"(for x (coll) (b)) => code for/2", "(coll) => code", "(b) => code"}},
      {"(for (x) (coll) (b))",
       {"(for (x) (coll) (b)) => code for/2", "(x) => syntax", "(coll) => code", "(b) => code"}},
      {"(set x (v))", {"(set x (v)) => code", "(v) => code"}},
      {"(set (x) (v))", {"(set (x) (v)) => code", "(x) => syntax", "(v) => code"}},
      {"(<- x (v))", {"(<- x (v)) => code", "(v) => code"}},
      {"(<- \"a.b\" (v))", {"(<- \"a.b\" (v)) => code", "(v) => code"}},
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
      // Any other list is refused before anything is evaluated.
      {"(<- (f (a)) (v))",
       {"(<- (f (a)) (v)) => code", "(f (a)) => syntax", "(a) => syntax", "(v) => code"}},
      {"(<<- x (v))", {"(<<- x (v)) => code", "(v) => code"}},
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
