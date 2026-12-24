// ari fmt (fmt.h; docs/CLEW.md, "Converting a file"; state-exec-lang T1-5b): a document's programs
// written again, or converted between s-expressions and clew, in place in its text.

#include "temp_path.h"

#include <algorithm>
#include <cvc/ariadne/fmt.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/ui_theme.h> // read_ui_theme_text: a theme document stays one
#include <cvc/ariadne/uri.h> // register_cvc_uri_handler: cvc://components for the repo's documents
#include <cvc/core/app.h>
#include <cvc/state/state_exec/parser.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace cvc::ariadne;
namespace fs = std::filesystem;
namespace se = cvc::state_exec;

#define SKIP_WITHOUT_YAML()                                                                        \
  do {                                                                                             \
    if (!have_yaml())                                                                              \
      GTEST_SKIP() << "libcvc built without yaml-cpp";                                             \
  } while (0)

namespace {

fs::path repo_root() {
  return fs::path(__FILE__).parent_path().parent_path().parent_path().parent_path();
}

std::string read_file(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  std::ostringstream s;
  s << in.rdbuf();
  return s.str();
}

void write_file(const fs::path &p, const std::string &text) {
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  out << text;
}

fmt_result fmt(const std::string &text, fmt_to to = fmt_to::keep) {
  fmt_options o;
  o.to = to;
  return format_document(text, o, "doc.ari");
}

// The document's result, which must have no error and no text left as written.
std::string formatted(const std::string &text, fmt_to to = fmt_to::keep) {
  const fmt_result r = fmt(text, to);
  EXPECT_EQ(r.error, "");
  EXPECT_TRUE(r.refused.empty()) << (r.refused.empty() ? "" : r.refused.front());
  return r.text;
}

// The forms a program reads as, in `dialect`, printed as s-expressions: equal for the same forms.
std::string forms(const std::string &text, se::text_dialect dialect) {
  se::parse_options o;
  o.dialect = dialect;
  std::ostringstream s;
  for (const se::value_t &v : se::parse_all(text, o))
    s << se::to_string(v) << '\n';
  return s.str();
}

// Where `a` and `b` first differ: the line, and each one's text of it and the next two.
std::string first_difference(const std::string &a, const std::string &b) {
  std::istringstream x(a), y(b);
  std::string la, lb;
  for (std::size_t n = 1;; ++n) {
    const bool ha = static_cast<bool>(std::getline(x, la)),
               hb = static_cast<bool>(std::getline(y, lb));
    if (!ha && !hb)
      return "no difference";
    if (ha != hb || la != lb) {
      std::string out = "line " + std::to_string(n) + ":\n--- expected\n" + (ha ? la : "<end>");
      for (int k = 0; k < 2 && std::getline(x, la); ++k)
        out += "\n" + la;
      out += "\n--- got\n" + (hb ? lb : "<end>");
      for (int k = 0; k < 2 && std::getline(y, lb); ++k)
        out += "\n" + lb;
      return out;
    }
  }
}

std::vector<fs::path> repo_documents() {
  std::vector<fs::path> out;
  for (const char *top : {"src", "examples", "bindings"}) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(repo_root() / top, ec), end; !ec && it != end;
         it.increment(ec))
      if (it->is_regular_file(ec) && it->path().extension() == ".ari")
        out.push_back(it->path());
  }
  std::sort(out.begin(), out.end());
  return out;
}

const char *const kDoc = R"(# A document.
meta: { name: fmt test }   # its name

init: |
  ; set up
  (state-set "a" 1)
  (state-set "b" (list 1 2 3))

on_tick: |-
  (when (> (state-get "a") 0)
    (state-set "a" (+ (state-get "a") 1)))  ; count

root:
  - label: { text: hello, on: (state-set "a" 0) }

tests:
  one: (assert (= 1 1))
  two: |
    (assert (= (state-get "a") 1))
)";

} // namespace

// --to clew: the programs in clew, dsl: clew after meta:, and every other byte as it was.
TEST(AriFmt, ToClewWritesTheProgramsInClewAndNothingElse) {
  SKIP_WITHOUT_YAML();
  const std::string clew = formatted(kDoc, fmt_to::clew);
  EXPECT_EQ(clew, R"(# A document.
meta: { name: fmt test }   # its name
dsl: clew

init: |
  ; set up
  state-set "a" 1
  state-set "b" (list 1 2 3)

on_tick: |-
  when {(state-get "a") > 0} (state-set "a" (+ (state-get "a") 1)) ; count

root:
  - label: { text: hello, on: (state-set "a" 0) }

tests:
  one: assert (= 1 1)
  two: |
    assert (= (state-get "a") 1)
)");
  // Each program reads, in clew, as the same forms; a widget's on: stays classic.
  EXPECT_EQ(forms("state-set \"a\" 1\nstate-set \"b\" (list 1 2 3)\n", se::text_dialect::clew),
            forms("(state-set \"a\" 1) (state-set \"b\" (list 1 2 3))", se::text_dialect::sexp));
  // The loader reads both documents as the same programs.
  cvc::app a, b;
  const LoadResult was = load_string(a, kDoc), now = load_string(b, clew);
  ASSERT_TRUE(was.ok) << was.error;
  ASSERT_TRUE(now.ok) << now.error;
  EXPECT_EQ(forms(now.init_script, se::text_dialect::sexp),
            forms(was.init_script, se::text_dialect::sexp));
  EXPECT_EQ(forms(now.on_tick_script, se::text_dialect::sexp),
            forms(was.on_tick_script, se::text_dialect::sexp));
  ASSERT_EQ(now.tests.size(), was.tests.size());
  for (std::size_t i = 0; i < was.tests.size(); ++i)
    EXPECT_EQ(forms(now.tests[i].program, se::text_dialect::sexp),
              forms(was.tests[i].program, se::text_dialect::sexp));
}

// --to sexp gives back what fmt gives the original: dsl: clew goes, and so does each !clew.
TEST(AriFmt, BackToSexpIsTheOriginalFormatted) {
  SKIP_WITHOUT_YAML();
  const std::string clew = formatted(kDoc, fmt_to::clew);
  const std::string sexp = formatted(clew, fmt_to::sexp);
  EXPECT_EQ(sexp, formatted(kDoc));
  EXPECT_EQ(sexp.find("dsl:"), std::string::npos);
  // And again: nothing changes.
  EXPECT_FALSE(fmt(sexp).changed);
  EXPECT_FALSE(fmt(clew).changed);
  EXPECT_EQ(formatted(formatted(sexp, fmt_to::clew), fmt_to::sexp), sexp);
}

// A !clew text is clew wherever it is: formatted as clew, kept with --to clew, and with --to sexp
// written as s-expressions without its tag.
TEST(AriFmt, AClewTagIsConvertedAndDropped) {
  SKIP_WITHOUT_YAML();
  const std::string doc = "meta: { name: t }\n"
                          "root:\n"
                          "  - button: { text: go, on: !clew   state-set \"a\"   1 }\n";
  EXPECT_EQ(formatted(doc), "meta: { name: t }\n"
                            "root:\n"
                            "  - button: { text: go, on: !clew   state-set \"a\" 1 }\n");
  EXPECT_EQ(formatted(doc, fmt_to::sexp), "meta: { name: t }\n"
                                          "root:\n"
                                          "  - button: { text: go, on: (state-set \"a\" 1) }\n");
  // --to clew adds dsl: clew; the widget's text keeps its tag.
  EXPECT_EQ(formatted(doc, fmt_to::clew),
            "meta: { name: t }\n"
            "dsl: clew\n"
            "root:\n"
            "  - button: { text: go, on: !clew   state-set \"a\" 1 }\n");
}

// dsl: sexp becomes dsl: clew where it is; with no meta:, dsl: clew goes before the first key; a
// dsl: clew line with a comment becomes dsl: sexp.
TEST(AriFmt, TheDslLine) {
  SKIP_WITHOUT_YAML();
  EXPECT_EQ(formatted("meta: { name: t }\ndsl: sexp\ninit: (state-set \"a\" 1)\n", fmt_to::clew),
            "meta: { name: t }\ndsl: clew\ninit: state-set \"a\" 1\n");
  EXPECT_EQ(formatted("# no meta\n\ninit: (state-set \"a\" 1)\n", fmt_to::clew),
            "# no meta\n\ndsl: clew\ninit: state-set \"a\" 1\n");
  EXPECT_EQ(
      formatted("meta:\n  name: t\n  version: 1\n\ninit: (state-set \"a\" 1)\n", fmt_to::clew),
      "meta:\n  name: t\n  version: 1\ndsl: clew\n\ninit: state-set \"a\" 1\n");
  EXPECT_EQ(formatted("dsl: clew   # clew\ninit: state-set \"a\" 1\n", fmt_to::sexp),
            "dsl: sexp   # clew\ninit: (state-set \"a\" 1)\n");
  EXPECT_EQ(formatted("meta: { name: t }\ndsl: clew\ninit: state-set \"a\" 1\n", fmt_to::sexp),
            "meta: { name: t }\ninit: (state-set \"a\" 1)\n");
  // Already there: nothing to do.
  EXPECT_FALSE(fmt("dsl: clew\ninit: state-set \"a\" 1\n", fmt_to::clew).changed);
  EXPECT_FALSE(fmt("init: (state-set \"a\" 1)\n", fmt_to::sexp).changed);
  // A dsl: that is neither.
  const fmt_result bad = fmt("dsl: lisp\ninit: (state-set \"a\" 1)\n");
  EXPECT_NE(bad.error.find("dsl: is sexp or clew, not 'lisp'"), std::string::npos) << bad.error;
}

// A theme document (only meta:, theme: and x- keys) holds no programs, and a dsl: line would make
// it no theme document (docs/roadmap/ARIADNE_THEMES.md 3.1): --to clew leaves it as it is.
TEST(AriFmt, AThemeDocumentGetsNoDslLine) {
  SKIP_WITHOUT_YAML();
  const std::string theme = "meta:\n  name: Slate\n  version: 1\n\ntheme:\n  id: slate\n"
                            "  variants:\n    dark:\n      colors:\n        accent: \"#3b82f6\"\n"
                            "x-note: kept\n";
  const fmt_result r = fmt(theme, fmt_to::clew);
  EXPECT_EQ(r.error, "");
  EXPECT_FALSE(r.changed) << r.text;
  EXPECT_FALSE(fmt(theme, fmt_to::sexp).changed);
  cvc::app app;
  const cvc::ariadne::UiThemeRead read = read_ui_theme_text(app, r.text, "slate");
  EXPECT_EQ(read.error.find("no theme"), std::string::npos) << read.error;
  for (const std::string &w : read.warnings)
    EXPECT_EQ(w.find("no theme"), std::string::npos) << w;
  // A document with theme: and anything else is no theme document, so it gets its dsl: line.
  EXPECT_EQ(formatted("theme:\n  id: t\ninit: (state-set \"a\" 1)\n", fmt_to::clew),
            "dsl: clew\ntheme:\n  id: t\ninit: state-set \"a\" 1\n");
}

// A one-line text stays one line, quoted as it was, or single-quoted when YAML would read it
// plain as something else; one that no longer fits a line becomes a literal block.
TEST(AriFmt, OneLineTexts) {
  SKIP_WITHOUT_YAML();
  EXPECT_EQ(formatted("init: '(print \"a\")'\n", fmt_to::clew), "dsl: clew\ninit: 'print \"a\"'\n");
  EXPECT_EQ(formatted("init: \"(print \\\"a\\\")\"\n", fmt_to::clew),
            "dsl: clew\ninit: \"print \\\"a\\\"\"\n");
  // A plain text YAML would read as something else is single-quoted: "- x" is a list's item.
  // Infix needs no quotes: "5 - 3" is plain.
  EXPECT_EQ(formatted("init: (- x)\n", fmt_to::clew), "dsl: clew\ninit: '- x'\n");
  EXPECT_EQ(formatted("dsl: clew\ninit: '- x'\n", fmt_to::sexp), "init: '(- x)'\n");
  EXPECT_EQ(formatted("init: (- 5 3)\n", fmt_to::clew), "dsl: clew\ninit: 5 - 3\n");
  const std::string long_one =
      "tests:\n"
      "  it: (begin (state-set \"a\" 1) (state-set \"b\" 2) (assert (= (state-get \"a\") 1)))  "
      "# a test\n";
  const std::string clew = formatted(long_one, fmt_to::clew);
  EXPECT_EQ(clew, "dsl: clew\n"
                  "tests:\n"
                  "  it: |  # a test\n"
                  "    begin\n"
                  "      state-set \"a\" 1\n"
                  "      state-set \"b\" 2\n"
                  "      assert (= (state-get \"a\") 1)\n");
  cvc::app app;
  const LoadResult loaded = load_string(app, clew);
  ASSERT_TRUE(loaded.ok) << loaded.error;
  ASSERT_EQ(loaded.tests.size(), 1u);
  EXPECT_EQ(
      forms(loaded.tests[0].program, se::text_dialect::sexp),
      forms("(begin (state-set \"a\" 1) (state-set \"b\" 2) (assert (= (state-get \"a\") 1)))",
            se::text_dialect::sexp));
}

// Comments in the programs stay where they were, both ways; YAML comments and blank lines stay
// as they are; so do CRLF line breaks.
TEST(AriFmt, CommentsAndLineBreaksStay) {
  SKIP_WITHOUT_YAML();
  const std::string doc = "meta: { name: t }\r\n"
                          "# the program\r\n"
                          "init: |\r\n"
                          "  ; first\r\n"
                          "  (state-set \"a\" 1) ; one\r\n"
                          "\r\n"
                          "  ; last\r\n"
                          "\r\n"
                          "# after\r\n";
  const std::string clew = formatted(doc, fmt_to::clew);
  EXPECT_EQ(clew, "meta: { name: t }\r\n"
                  "dsl: clew\r\n"
                  "# the program\r\n"
                  "init: |\r\n"
                  "  ; first\r\n"
                  "  state-set \"a\" 1 ; one\r\n"
                  "\r\n"
                  "  ; last\r\n"
                  "\r\n"
                  "# after\r\n");
  EXPECT_EQ(formatted(clew, fmt_to::sexp), formatted(doc));
}

// A text fmt cannot place is left as written and named: the others are still formatted, but a
// conversion leaves the whole document as it is.
TEST(AriFmt, ATextItCannotPlaceIsLeftAsWritten) {
  SKIP_WITHOUT_YAML();
  const std::string doc = "init: >\n"
                          "  (state-set \"a\"   1)\n"
                          "on_tick: \"(state-set\n"
                          "  \\\"b\\\" 2)\"\n"
                          "on_key: (state-set   \"c\" 3)\n";
  const fmt_result keep = fmt(doc);
  EXPECT_EQ(keep.error, "");
  ASSERT_EQ(keep.refused.size(), 2u);
  EXPECT_NE(keep.refused[0].find("doc.ari:1:7: a folded block"), std::string::npos)
      << keep.refused[0];
  EXPECT_NE(keep.refused[1].find("doc.ari:3:10: a quoted text over several lines"),
            std::string::npos)
      << keep.refused[1];
  EXPECT_EQ(keep.text, "init: >\n"
                       "  (state-set \"a\"   1)\n"
                       "on_tick: \"(state-set\n"
                       "  \\\"b\\\" 2)\"\n"
                       "on_key: (state-set \"c\" 3)\n");
  const fmt_result convert = fmt(doc, fmt_to::clew);
  EXPECT_NE(convert.error.find("not converted: 2 texts could not be"), std::string::npos)
      << convert.error;
  EXPECT_EQ(convert.text, doc);
  EXPECT_FALSE(convert.changed);
  // A program that does not read is left as written too.
  const fmt_result broken = fmt("init: (state-set \"a\"\n");
  ASSERT_EQ(broken.refused.size(), 1u);
  EXPECT_NE(broken.refused[0].find("does not read as sexp"), std::string::npos)
      << broken.refused[0];
  // And YAML that does not parse is an error.
  EXPECT_NE(fmt("init: [\n").error.find("its YAML does not parse"), std::string::npos);
}

// fmt_command: --check names what would change and writes nothing; without it the file is
// written in place; a bad command line exits 2.
TEST(AriFmt, TheCommand) {
  SKIP_WITHOUT_YAML();
  const cvc_test::TempPath dir("ari-fmt");
  fs::create_directories(dir);
  const fs::path doc = dir / "doc.ari";
  write_file(doc, kDoc);
  EXPECT_EQ(fmt_command({"--check", "--to", "clew", doc.string()}, "ari"), 1);
  EXPECT_EQ(read_file(doc), kDoc);
  EXPECT_EQ(fmt_command({"--to=clew", doc.string()}, "ari"), 0);
  EXPECT_EQ(read_file(doc), formatted(kDoc, fmt_to::clew));
  EXPECT_EQ(fmt_command({"--check", doc.string()}, "ari"), 0);
  EXPECT_EQ(fmt_command({"--to", "sexp", "--width", "80", doc.string()}, "ari"), 0);
  EXPECT_EQ(read_file(doc).find("dsl:"), std::string::npos);
  EXPECT_FALSE(fs::exists(dir / "doc.ari.fmt-tmp"));
  EXPECT_EQ(fmt_command({"--to", "lisp", doc.string()}, "ari"), 2);
  EXPECT_EQ(fmt_command({"--width", "wide", doc.string()}, "ari"), 2);
  EXPECT_EQ(fmt_command({"--nope", doc.string()}, "ari"), 2);
  EXPECT_EQ(fmt_command({}, "ari"), 2);
  EXPECT_EQ(fmt_command({"--stdout", doc.string(), doc.string()}, "ari"), 2);
  EXPECT_EQ(fmt_command({(dir / "missing.ari").string()}, "ari"), 1);
}

// Every .ari in the repository: converted to clew, it loads as the same programs, and so does the
// clew converted back. One conversion each way settles the text: converted back and to clew again,
// it is the same clew, and formatting any of them again changes nothing. Converted back, a
// document need not be the original formatted: a one-line program clew writes over several lines
// stays a literal block, and a comment after a form clew writes over several lines comes back at
// the end of its last line, inside it (CLEW.md, "Converting a file").
//
// In kRoundTripParts parts, each its own test taking every kRoundTripParts-th document of the
// sorted list, so each fits ctest's 300 s on a debug build: whole, it took 76 s on Linux release
// CI and ran past 300 s on debug, where its 361 documents (seven formats and three loads each) run
// about ten times slower.
constexpr int kRoundTripParts = 8;

class AriFmtRoundTrip : public ::testing::TestWithParam<int> {};

TEST_P(AriFmtRoundTrip, EveryRepositoryDocumentConvertsBothWays) {
  SKIP_WITHOUT_YAML();
  const std::vector<fs::path> all = repo_documents();
  ASSERT_GT(all.size(), 100u);
  std::vector<fs::path> docs;
  for (std::size_t i = static_cast<std::size_t>(GetParam()); i < all.size(); i += kRoundTripParts)
    docs.push_back(all[i]);
  const std::string components = (repo_root() / "src" / "cvc" / "ariadne").string();
  std::size_t converted = 0, as_formatted = 0, loaded = 0, failures = 0;
  const auto fail = [&](const fs::path &p, const std::string &what) {
    if (++failures <= 10)
      ADD_FAILURE() << p.string() << ": " << what;
  };
  const auto programs = [](const LoadResult &r) {
    std::string s;
    for (const std::string *t : {&r.init_script, &r.on_tick_script, &r.on_key_script,
                                 &r.on_pointer_script, &r.on_signal_script})
      s += forms(*t, se::text_dialect::sexp) + "--\n";
    for (const TestSpec &t : r.tests)
      s += t.name + ": " + forms(t.program, se::text_dialect::sexp);
    for (const FunctionDef &f : r.functions)
      s += f.name + "= " + forms(f.source, se::text_dialect::sexp);
    return s;
  };
  for (const fs::path &p : docs) {
    const std::string text = read_file(p);
    const fmt_result kept = fmt(text), clew = fmt(text, fmt_to::clew);
    if (!kept.error.empty() || !kept.refused.empty() || !clew.error.empty()) {
      fail(p, kept.error + clew.error + (kept.refused.empty() ? "" : kept.refused.front()));
      continue;
    }
    const fmt_result back = fmt(clew.text, fmt_to::sexp);
    const fmt_result again = fmt(back.text, fmt_to::clew);
    if (!back.error.empty() || !again.error.empty() || again.text != clew.text) {
      fail(p, "converted back and to clew again, it is not the same clew " + back.error +
                  again.error + "\n" + first_difference(clew.text, again.text));
      continue;
    }
    if (fmt(kept.text).changed || fmt(clew.text).changed || fmt(back.text).changed) {
      fail(p, "formatted again, it changes");
      continue;
    }
    ++converted;
    as_formatted += back.text == kept.text;
    // The loader reads the same programs from each, where it can read the original alone (a
    // document that imports by a relative path needs its directory).
    cvc::app a, b, c;
    for (cvc::app *x : {&a, &b, &c})
      register_cvc_uri_handler(*x, {components});
    const LoadResult was = load_string(a, text);
    if (!was.ok)
      continue;
    const LoadResult now = load_string(b, clew.text), then = load_string(c, back.text);
    if (!now.ok || !then.ok) {
      fail(p, "converted, it does not load: " + now.error + then.error);
      continue;
    }
    ++loaded;
    if (programs(now) != programs(was))
      fail(p, "converted to clew, it loads as other programs");
    if (programs(then) != programs(was))
      fail(p, "converted to clew and back, it loads as other programs");
    if (now.warnings.size() != was.warnings.size())
      fail(p, "converted to clew, it loads with " + std::to_string(now.warnings.size()) +
                  " warnings, not " + std::to_string(was.warnings.size()));
  }
  EXPECT_EQ(failures, 0u);
  EXPECT_GT(loaded, 100u / kRoundTripParts);
  std::cout << "part " << GetParam() << ": " << converted << " of " << docs.size()
            << " documents converted both ways (" << as_formatted
            << " back as the original formatted), " << loaded << " loaded as the same programs\n";
}

INSTANTIATE_TEST_SUITE_P(Parts, AriFmtRoundTrip, ::testing::Range(0, kRoundTripParts));
