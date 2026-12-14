// ACV-4, the parse layer of Ariadne document coverage (cvc/ariadne/doc_coverage.h; transfix/
// workstreams ariadne-coverage PLAN 2.1, 3.3): what the loader records with coverage on, the
// origins it puts on widgets and scene nodes, the DSL scalars it registers, the static walk
// (census_file), the parse layer's lcov, and the code-base list.
//
// The fixture is ari_coverage/fixture.ari with the library it imports and the fragment it loads;
// its golden is ari_coverage/fixture.golden. CVC_UPDATE_GOLDEN=1 writes the golden afresh.

#include "temp_path.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cvc/ariadne/doc_coverage.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/uri.h> // register_cvc_uri_handler: cvc://components for the repo's documents
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

using namespace cvc::ariadne;
namespace fs = std::filesystem;
namespace se = cvc::state_exec;
using cvc_test::TempPath;

#define SKIP_WITHOUT_YAML()                                                                        \
  do {                                                                                             \
    if (!have_yaml())                                                                              \
      GTEST_SKIP() << "libcvc built without yaml-cpp";                                             \
  } while (0)

namespace {

fs::path tests_dir() { return fs::path(__FILE__).parent_path(); }
fs::path fixture_dir() { return tests_dir() / "ari_coverage"; }
fs::path repo_root() { return tests_dir().parent_path().parent_path().parent_path(); }

std::string read_text(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  std::ostringstream s;
  s << in.rdbuf();
  std::string t = s.str();
  t.erase(std::remove(t.begin(), t.end(), '\r'), t.end());
  return t;
}

void write_text(const fs::path &p, const std::string &text) {
  std::ofstream out(p, std::ios::binary);
  out << text;
}

std::string joined(const std::vector<std::string> &v) {
  std::string s;
  for (const std::string &x : v)
    s += "\n  " + x;
  return s;
}

const doc_element *find_element(const doc_census &c, std::uint32_t line, doc_element_kind kind) {
  for (const doc_element &e : c.elements)
    if (e.line == line && e.kind == kind)
      return &e;
  return nullptr;
}

// The line `text` first starts on in `file` (1-based), 0 when it is not there.
std::uint32_t line_of(const fs::path &file, const std::string &text) {
  std::istringstream in(read_text(file));
  std::uint32_t n = 0;
  for (std::string line; std::getline(in, line);) {
    ++n;
    if (line.find(text) != std::string::npos)
      return n;
  }
  return 0;
}

} // namespace

// Off by default: an app has no tables until a host turns coverage on, and a load then records
// nothing and puts no origin on anything.
TEST(AriadneDocCoverage, OffByDefaultAndOwnedByTheApp) {
  SKIP_WITHOUT_YAML();
  cvc::app app;
  EXPECT_EQ(exec_coverage(app), nullptr);
  const LoadResult r = load_file(app, (fixture_dir() / "fixture.ari").string());
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(exec_coverage(app), nullptr);
  std::vector<const Widget *> todo{&r.root};
  while (!todo.empty()) {
    const Widget *w = todo.back();
    todo.pop_back();
    EXPECT_EQ(w->origin, 0u) << w->label;
    for (const Widget &c : w->children)
      todo.push_back(&c);
  }
  for (const SceneNode &n : r.scene.nodes)
    EXPECT_EQ(n.origin, 0u) << n.id;

  coverage_tables &on = enable_exec_coverage(app);
  EXPECT_EQ(exec_coverage(app), &on);
  EXPECT_EQ(&enable_exec_coverage(app), &on); // the same tables at every call
  EXPECT_EQ(on.doc.dsl(), &on.dsl);
  cvc::app other;
  EXPECT_EQ(exec_coverage(other), nullptr); // each app its own
}

// The fixture: every element kind, a unit used once and one never used, a library with one entry
// used. Its parsed figures and lcov are pinned by fixture.golden.
TEST(AriadneDocCoverage, FixtureParsedFiguresAndLcov) {
  SKIP_WITHOUT_YAML();
  const fs::path dir = fixture_dir();
  cvc::app app;
  coverage_tables &cov = enable_exec_coverage(app);
  const LoadResult r = load_file(app, (dir / "fixture.ari").string());
  ASSERT_TRUE(r.ok) << r.error;

  cvc::app walker;
  std::vector<doc_census> files;
  for (const char *f : {"fixture.ari", "fixture_frag.ari", "fixture_lib.ari"}) {
    files.push_back(census_file(walker, (dir / f).string()));
    ASSERT_TRUE(files.back().error.empty()) << f << ": " << files.back().error;
    EXPECT_TRUE(files.back().unplaced.empty()) << f << ":" << joined(files.back().unplaced);
  }
  const doc_census &main = files[0];
  const doc_census &lib = files[2];

  // Every kind is in the fixture.
  std::set<doc_element_kind> kinds;
  for (const doc_census &c : files)
    for (const doc_element &e : c.elements)
      kinds.insert(e.kind);
  EXPECT_EQ(kinds.size(), kDocElementKinds);

  const auto parsed = [&cov](const doc_element &e) {
    return cov.doc.count(e.file, e.line, e.column, e.kind);
  };
  // What the loader read, and what it did not.
  const fs::path fixture = dir / "fixture.ari", library = dir / "fixture_lib.ari";
  const doc_element *used =
      find_element(main, line_of(fixture, "args: { key: card.value }"), doc_element_kind::widget);
  const doc_element *unused =
      find_element(main, line_of(fixture, "unused_card:") + 1, doc_element_kind::widget);
  ASSERT_NE(used, nullptr);
  ASSERT_NE(unused, nullptr);
  EXPECT_EQ(used->key_path, "units.used_card");
  EXPECT_EQ(unused->key_path, "units.unused_card");
  EXPECT_EQ(parsed(*used), 1u);
  EXPECT_EQ(parsed(*unused), 0u);
  const doc_element *lib_used =
      find_element(lib, line_of(library, "lib_used:") + 1, doc_element_kind::widget);
  const doc_element *lib_unused =
      find_element(lib, line_of(library, "lib_unused:") + 1, doc_element_kind::widget);
  ASSERT_NE(lib_used, nullptr);
  ASSERT_NE(lib_unused, nullptr);
  EXPECT_EQ(parsed(*lib_used), 1u);
  EXPECT_EQ(parsed(*lib_unused), 0u);
  const doc_element *import =
      find_element(main, line_of(fixture, "- fixture_lib.ari"), doc_element_kind::import);
  ASSERT_NE(import, nullptr);
  EXPECT_EQ(parsed(*import), 1u);

  // The figures and the lcov, paths relative to the fixture's directory.
  lcov_options opts;
  opts.map = {{main.file.substr(0, main.file.rfind('/') + 1), ""}};
  std::ostringstream got;
  got << "# parsed: lines hit/found, elements hit/found\n";
  for (const doc_census &c : files) {
    const parse_summary s = summarize(c, parsed);
    got << mapped_path(c.file, opts) << ' ' << s.lines_hit << '/' << s.lines_found << ' '
        << s.elements_hit << '/' << s.elements_found << '\n';
  }
  got << "# elements: line:column kind key_path parsed\n";
  for (const doc_census &c : files)
    for (const doc_element &e : c.elements)
      got << mapped_path(c.file, opts) << ' ' << e.line << ':' << e.column << ' '
          << to_string(e.kind) << ' ' << e.key_path << ' ' << parsed(e) << '\n';
  // The DSL scalars: where each is written, where its text starts (style), and how often the
  // load read it. A unit's scalars are read once per instance; the unused unit's never.
  std::map<std::tuple<std::string, std::uint32_t, std::uint32_t>, std::uint64_t> reads;
  for (const doc_scalar &s : cov.doc.scalars())
    reads[{s.file, s.line, s.column}] = s.parsed;
  static const char *const styles[] = {"none",  "literal",       "folded",
                                       "plain", "single_quoted", "double_quoted"};
  got << "# scalars: line:column text_line:text_column style key_path parsed\n";
  for (const doc_census &c : files)
    for (const doc_scalar &s : c.scalars) {
      const auto it = reads.find({s.file, s.line, s.column});
      got << mapped_path(c.file, opts) << ' ' << s.line << ':' << s.column << ' ' << s.origin.line
          << ':' << s.origin.column << ' ' << styles[static_cast<int>(s.origin.style)] << ' '
          << s.key_path << ' ' << (it == reads.end() ? 0 : it->second) << '\n';
    }
  got << "# lcov\n" << write_parse_lcov(files, parsed, opts);

  const fs::path golden = dir / "fixture.golden";
  if (const char *update = std::getenv("CVC_UPDATE_GOLDEN"); update && *update == '1') {
    write_text(golden, got.str());
    GTEST_SKIP() << "wrote " << golden.string();
  }
  EXPECT_EQ(got.str(), read_text(golden)) << "CVC_UPDATE_GOLDEN=1 rewrites " << golden.string();
}

// A component instantiated twice is one element, parsed twice: both instances' widgets carry the
// template's origin, and the DSL text of each instance (its args in) is credited to the
// template's scalar.
TEST(AriadneDocCoverage, TwoInstancesOneOrigin) {
  SKIP_WITHOUT_YAML();
  TempPath doc("acv4_twice.ari");
  write_text(doc, "meta: { min_libcvc: \"0.0.0\" }\n"
                  "units:\n"
                  "  pair:\n"
                  "    args: { name: x }\n"
                  "    type: group\n"
                  "    children:\n"
                  "      - button: \"{name}\"\n"
                  "        on: (state-set \"{name}\" 1)\n"
                  "root:\n"
                  "  - include: pair\n"
                  "    args: { name: a }\n"
                  "  - include: pair\n"
                  "    args: { name: b }\n");
  cvc::app app;
  coverage_tables &cov = enable_exec_coverage(app);
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.root.children.size(), 2u);
  const Widget &a = r.root.children[0], &b = r.root.children[1];
  ASSERT_EQ(a.children.size(), 1u);
  ASSERT_EQ(b.children.size(), 1u);
  EXPECT_EQ(a.children[0].label, "a");
  EXPECT_EQ(b.children[0].label, "b");
  ASSERT_NE(a.origin, 0u);
  EXPECT_EQ(a.origin, b.origin);
  ASSERT_NE(a.children[0].origin, 0u);
  EXPECT_EQ(a.children[0].origin, b.children[0].origin);

  const doc_element root = cov.doc.element(a.origin);
  EXPECT_EQ(root.kind, doc_element_kind::widget);
  EXPECT_EQ(root.line, 4u); // the unit's map starts at its first key, args:
  EXPECT_EQ(root.parsed, 2u);
  const doc_element button = cov.doc.element(a.children[0].origin);
  EXPECT_EQ(button.line, 7u);
  EXPECT_EQ(button.column, 9u);
  EXPECT_EQ(button.parsed, 2u);
  // The include sites are elements of their own, one each.
  EXPECT_EQ(cov.doc.count(root.file, 10, 5, doc_element_kind::include), 1u);
  EXPECT_EQ(cov.doc.count(root.file, 12, 5, doc_element_kind::include), 1u);

  const std::vector<se::coverage_registry::origin_id> oa =
      cov.dsl.origins_of_text("(state-set \"a\" 1)");
  const std::vector<se::coverage_registry::origin_id> ob =
      cov.dsl.origins_of_text("(state-set \"b\" 1)");
  ASSERT_EQ(oa.size(), 1u);
  EXPECT_EQ(oa, ob);
  const se::source_origin o = cov.dsl.origin(oa[0]);
  EXPECT_EQ(o.line, 8u);
  EXPECT_EQ(o.column, 13u);
  EXPECT_EQ(o.style, se::source_style::plain);
}

// DSL scalars are registered where their text starts, by style; the same text in two places has
// both origins (ACV-D3).
TEST(AriadneDocCoverage, DslScalarOriginsAndSharedText) {
  SKIP_WITHOUT_YAML();
  TempPath doc("acv4_scalars.ari");
  write_text(doc, "meta: { min_libcvc: \"0.0.0\" }\n"
                  "init: (state-set \"s\" 1)\n"
                  "on_tick: |-\n"
                  "    (state-set \"s\" 1)\n"
                  "root:\n"
                  "  - button: A\n"
                  "    on: \"(state-set \\\"q\\\" 1)\"\n"
                  "  - button: B\n"
                  "    on: '(state-set \"r\" 1)'\n");
  cvc::app app;
  coverage_tables &cov = enable_exec_coverage(app);
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;

  const auto origins = [&](const std::string &text) {
    std::vector<se::source_origin> out;
    for (se::coverage_registry::origin_id id : cov.dsl.origins_of_text(text))
      out.push_back(cov.dsl.origin(id));
    return out;
  };
  const std::vector<se::source_origin> s = origins("(state-set \"s\" 1)");
  ASSERT_EQ(s.size(), 2u); // shared: init: and on_tick:
  EXPECT_EQ(s[0].line, 2u);
  EXPECT_EQ(s[0].column, 7u);
  EXPECT_EQ(s[0].style, se::source_style::plain);
  EXPECT_EQ(s[1].line, 4u); // a literal block's text starts on the next line
  EXPECT_EQ(s[1].column, 5u);
  EXPECT_EQ(s[1].style, se::source_style::literal);
  const std::vector<se::source_origin> q = origins("(state-set \"q\" 1)");
  ASSERT_EQ(q.size(), 1u);
  EXPECT_EQ(q[0].line, 7u);
  EXPECT_EQ(q[0].column, 10u); // after the quote
  EXPECT_EQ(q[0].style, se::source_style::double_quoted);
  const std::vector<se::source_origin> rr = origins("(state-set \"r\" 1)");
  ASSERT_EQ(rr.size(), 1u);
  EXPECT_EQ(rr[0].column, 10u);
  EXPECT_EQ(rr[0].style, se::source_style::single_quoted);
  // The scalars are listed too, each read once.
  const std::vector<doc_scalar> listed = cov.doc.scalars();
  EXPECT_EQ(listed.size(), 4u);
  for (const doc_scalar &x : listed)
    EXPECT_EQ(x.parsed, 1u) << x.line;
}

// The code-base list libcvc measures (tools/ari_coverage/code_base.txt, ACV-D4), and the glob
// rules any repository's list is read with.
TEST(AriadneDocCoverage, CodeBase) {
  EXPECT_TRUE(glob_match("src/**/*.ari", "src/a.ari"));
  EXPECT_TRUE(glob_match("src/**/*.ari", "src/x/y/a.ari"));
  EXPECT_FALSE(glob_match("src/**/*.ari", "src/x/y/a.ari.bak"));
  EXPECT_TRUE(glob_match("**/tests/**", "src/ari/tests/a.ari"));
  EXPECT_FALSE(glob_match("**/tests/**", "src/ari/testsuite/a.ari"));
  EXPECT_TRUE(glob_match("a?c/*", "abc/d"));
  EXPECT_FALSE(glob_match("a/*", "a/b/c"));

  code_base cb;
  std::string error;
  EXPECT_FALSE(parse_code_base("gate x\n", cb, &error));
  EXPECT_NE(error.find("line 1"), std::string::npos);
  EXPECT_FALSE(parse_code_base("gate a x/**\nreport a y/**\n", cb, &error));

  const fs::path root = repo_root();
  ASSERT_TRUE(
      parse_code_base(read_text(root / "tools" / "ari_coverage" / "code_base.txt"), cb, &error))
      << error;
  ASSERT_EQ(cb.areas.size(), 2u);
  EXPECT_EQ(cb.areas[0].name, "components");
  EXPECT_TRUE(cb.areas[0].gated);
  EXPECT_EQ(cb.areas[1].name, "examples");
  EXPECT_FALSE(cb.areas[1].gated);
  EXPECT_EQ(code_base_area(cb, "src/cvc/ariadne/components/card.ari"), 0);
  EXPECT_EQ(code_base_area(cb, "src/cvc/ariadne/components/mesh/contour_tiler.ari"), 0);
  EXPECT_EQ(code_base_area(cb, "examples/ariadne/documents/x.ari"), 1);
  EXPECT_EQ(code_base_area(cb, "src/ari/tests/context_menu.ari"), -1);
  EXPECT_EQ(code_base_area(cb, "src/cvc/tests/ari_coverage/fixture.ari"), -1);

  const std::vector<std::vector<std::string>> files = code_base_files(cb, root.string());
  ASSERT_EQ(files.size(), 2u);
  EXPECT_FALSE(files[0].empty());
  EXPECT_FALSE(files[1].empty());
  for (const std::string &f : files[0])
    EXPECT_EQ(code_base_area(cb, f), 0) << f;
  std::cout << "code base: " << files[0].size() << " component files, " << files[1].size()
            << " example files\n";
}

namespace {

// What a load made, apart from the origins coverage adds: to compare a load with coverage on to
// one with it off.
void fingerprint(const Widget &w, std::ostringstream &out) {
  std::vector<const Widget *> todo{&w};
  while (!todo.empty()) {
    const Widget *x = todo.back();
    todo.pop_back();
    out << static_cast<int>(x->kind) << '|' << x->id << '|' << x->label << '|' << x->bind << '|'
        << x->on << '|' << x->visible_when << '|' << x->children.size() << '|'
        << x->context_items.size() << '\n';
    for (auto it = x->context_items.rbegin(); it != x->context_items.rend(); ++it)
      todo.push_back(&*it);
    for (auto it = x->children.rbegin(); it != x->children.rend(); ++it)
      todo.push_back(&*it);
  }
}
void fingerprint(const SceneNode &n, std::ostringstream &out) {
  out << n.id << '|' << n.type << '|' << n.source_file << '|' << n.children.size() << '\n';
  for (const SceneNode &c : n.children)
    fingerprint(c, out);
}
std::string fingerprint(const LoadResult &r) {
  std::ostringstream out;
  out << r.ok << '|' << r.error << '\n';
  for (const std::string &w : r.warnings)
    out << "W " << w << '\n';
  fingerprint(r.root, out);
  for (const SceneNode &n : r.scene.nodes)
    fingerprint(n, out);
  for (const Scene &s : r.scenes)
    for (const SceneNode &n : s.nodes)
      fingerprint(n, out);
  out << r.init_script << '\n' << r.on_tick_script << '\n';
  for (const auto &t : r.tests)
    out << t.first << '=' << t.second << '\n';
  for (const FunctionDef &f : r.functions)
    out << f.name << '=' << f.source << '\n';
  for (const DataSpec &d : r.data)
    out << d.name << '=' << d.uri << '\n';
  return out.str();
}

std::vector<fs::path> repo_documents() {
  std::vector<fs::path> out;
  const fs::path root = repo_root();
  for (const char *top : {"src", "examples", "bindings"}) {
    std::error_code ec;
    for (fs::recursive_directory_iterator it(root / top, ec), end; !ec && it != end;
         it.increment(ec))
      if (it->is_regular_file(ec) && it->path().extension() == ".ari")
        out.push_back(it->path());
  }
  std::sort(out.begin(), out.end());
  return out;
}

using element_key = std::tuple<std::uint32_t, std::uint32_t, doc_element_kind>;

} // namespace

// The static walk and the loader agree on what an element is, over every .ari in the repository
// (PLAN 7, "the static walker and the loader must agree"): every element a load records in a file
// is one census_file lists for that file, and each is at a YAML node of the file. And coverage
// changes nothing a load makes: each document loads the same with it on as with it off.
TEST(AriadneDocCoverage, WalkerAndLoaderAgreeOnEveryDocument) {
  SKIP_WITHOUT_YAML();
  const std::vector<fs::path> docs = repo_documents();
  ASSERT_GT(docs.size(), 100u);
  const std::string components = (repo_root() / "src" / "cvc" / "ariadne").string();
  cvc::app walker, on_app, off_app;
  for (cvc::app *a : {&walker, &on_app, &off_app})
    register_cvc_uri_handler(*a, {components});
  coverage_tables &cov = enable_exec_coverage(on_app);

  std::map<std::string, std::set<element_key>> census;
  std::size_t census_errors = 0, elements = 0, loaded_ok = 0;
  const auto t0 = std::chrono::steady_clock::now();
  for (const fs::path &p : docs) {
    const doc_census c = census_file(walker, p.string());
    if (!c.error.empty()) {
      ++census_errors;
      continue;
    }
    EXPECT_TRUE(c.unplaced.empty()) << c.file << ":" << joined(c.unplaced);
    std::set<element_key> &keys = census[c.file];
    for (const doc_element &e : c.elements)
      keys.insert({e.line, e.column, e.kind});
    elements += c.elements.size();

    const LoadResult on = load_file(on_app, p.string());
    const LoadResult off = load_file(off_app, p.string());
    EXPECT_EQ(fingerprint(on), fingerprint(off)) << p.string();
    loaded_ok += on.ok ? 1 : 0;
  }
  const auto t1 = std::chrono::steady_clock::now();

  std::size_t recorded = 0, outside = 0;
  std::vector<std::string> strays;
  for (const doc_element &e : cov.doc.elements()) {
    const auto it = census.find(e.file);
    if (it == census.end()) {
      ++outside; // a file that is not one of the repository's documents (none expected)
      strays.push_back("no census: " + e.file);
      continue;
    }
    ++recorded;
    if (!it->second.count({e.line, e.column, e.kind}))
      strays.push_back(e.file + " " + std::to_string(e.line) + ":" + std::to_string(e.column) +
                       " " + to_string(e.kind));
  }
  EXPECT_TRUE(strays.empty()) << strays.size() << " recorded elements no census lists:"
                              << joined(std::vector<std::string>(
                                     strays.begin(),
                                     strays.begin() + std::min<std::size_t>(strays.size(), 25)));
  std::cout << docs.size() << " documents (" << census_errors << " unreadable, " << loaded_ok
            << " loaded), " << elements << " elements listed, " << recorded
            << " recorded by loads (" << outside << " outside), in "
            << std::chrono::duration<double>(t1 - t0).count() << " s\n";
}
