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
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/printer.h> // the printer's round trip over every document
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

// CVC_ARI_COVERAGE unset for a test's scope, and put back after it. CI's libcvc-release lane
// (ACV-6) runs every test with it set, and a test of coverage being off needs it unset.
struct CoverageEnvOff {
  std::string was;
  CoverageEnvOff() {
    if (const char *v = std::getenv(se::kCoverageEnv))
      was = v;
    set_coverage_env(std::string());
  }
  ~CoverageEnvOff() {
    if (!was.empty())
      set_coverage_env(was);
  }
  CoverageEnvOff(const CoverageEnvOff &) = delete;
  CoverageEnvOff &operator=(const CoverageEnvOff &) = delete;
};

} // namespace

// Off by default: an app has no tables until a host turns coverage on, and a load then records
// nothing and puts no origin on anything.
TEST(AriadneDocCoverage, OffByDefaultAndOwnedByTheApp) {
  SKIP_WITHOUT_YAML();
  const CoverageEnvOff env_off;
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

// An arena: block is only settings: each of its keys is an element, covered once a load read it.
TEST(AriadneDocCoverage, AnArenasKeysAreConfig) {
  SKIP_WITHOUT_YAML();
  TempPath doc("acv4_arena.ari");
  write_text(doc, "meta: { min_libcvc: \"0.0.0\" }\n"
                  "arena:\n"
                  "  kind: bricks@1\n"
                  "  plant: kinematic\n"
                  "  hz: 120\n"
                  "  seats: 4\n"
                  "  start: play\n"
                  "  levels: { seed: 7301 }\n"
                  "  rules: { lives: 3 }\n"
                  "  bots: [1]\n"
                  "  controls: { group: Wall }\n"
                  "  draw: { bind: game }\n");
  cvc::app walker;
  const doc_census c = census_file(walker, doc.string());
  ASSERT_TRUE(c.error.empty()) << c.error;
  cvc::app app;
  coverage_tables &cov = enable_exec_coverage(app);
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_NE(r.root.arena, nullptr);
  std::set<std::string> keys;
  for (const doc_element &e : c.elements)
    if (e.kind == doc_element_kind::config && e.key_path.rfind("arena.", 0) == 0) {
      keys.insert(e.key_path.substr(6));
      EXPECT_EQ(cov.doc.count(e.file, e.line, e.column, e.kind), 1u) << e.key_path;
    }
  EXPECT_EQ(keys, (std::set<std::string>{"kind", "plant", "hz", "seats", "start", "levels", "rules",
                                         "bots", "controls", "draw"}));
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
  // ACV-5 each instance's root carries its own include: site, which stands for the unit's root
  // (realizing the site realizes it); what is inside the unit carries the template's origin.
  ASSERT_NE(a.origin, 0u);
  ASSERT_NE(b.origin, 0u);
  EXPECT_NE(a.origin, b.origin);
  EXPECT_EQ(cov.doc.element(a.origin).kind, doc_element_kind::include);
  EXPECT_EQ(cov.doc.element(a.origin).line, 10u);
  EXPECT_EQ(cov.doc.element(b.origin).line, 12u);
  const std::uint32_t unit_root = cov.doc.instance_of(a.origin);
  ASSERT_NE(unit_root, 0u);
  EXPECT_EQ(cov.doc.instance_of(b.origin), unit_root);
  ASSERT_NE(a.children[0].origin, 0u);
  EXPECT_EQ(a.children[0].origin, b.children[0].origin);

  const doc_element root = cov.doc.element(unit_root);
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
  // Realizing a site realizes the unit's root, once for each site realized.
  cov.doc.realized(a.origin);
  EXPECT_EQ(cov.doc.realized_count(a.origin), 1u);
  EXPECT_EQ(cov.doc.realized_count(b.origin), 0u);
  EXPECT_EQ(cov.doc.realized_count(unit_root), 1u);
  cov.doc.realized(b.origin);
  EXPECT_EQ(cov.doc.realized_count(unit_root), 2u);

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
  for (const TestSpec &t : r.tests)
    out << t.name << '=' << t.program << '\n';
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

// The printer (printer.h, the state-exec-lang workstream's T1-3) writes every DSL text in the
// repository's documents so that it reads back as it was, as s-expressions and as clew: each DSL
// scalar census_file lists, and each document's functions, init: and resident handlers, and
// tests. A scalar that starts with `(` but isn't DSL (a label) is skipped. The converter that
// keeps comments (T1-5, convert_source) turns each text into clew and back; it checks each result
// reads back with the same forms and comments, and the clew converted back is unchanged.
TEST(AriadneDocCoverage, EveryDocumentsDslTextReadsBackWhenPrinted) {
  SKIP_WITHOUT_YAML();
  const std::vector<fs::path> docs = repo_documents();
  ASSERT_GT(docs.size(), 100u);
  const std::string components = (repo_root() / "src" / "cvc" / "ariadne").string();
  cvc::app walker, loader;
  for (cvc::app *a : {&walker, &loader})
    register_cvc_uri_handler(*a, {components});

  std::size_t texts = 0, failures = 0, with_comments = 0;
  const auto check = [&](const std::string &where, const std::string &text) {
    std::vector<se::value_t> forms;
    try {
      forms = se::parse_all(text);
    } catch (const se::parse_error &) {
      return; // not DSL
    }
    ++texts;
    for (se::text_dialect dialect : {se::text_dialect::sexp, se::text_dialect::clew}) {
      const char *name = dialect == se::text_dialect::clew ? "clew" : "sexp";
      se::print_options opts;
      opts.dialect = dialect;
      se::parse_options read;
      read.dialect = dialect;
      std::string written;
      std::vector<se::value_t> back;
      try {
        written = se::print_script(forms, opts);
        back = se::parse_all(written, read);
      } catch (const std::exception &e) {
        if (++failures <= 10)
          ADD_FAILURE() << where << ": " << name << ": " << e.what() << "\n--- text\n"
                        << text << "\n--- written\n"
                        << written;
        continue;
      }
      bool same = back.size() == forms.size();
      for (std::size_t i = 0; same && i < forms.size(); ++i)
        same = se::values_equal(back[i], forms[i]);
      if (!same && ++failures <= 10)
        ADD_FAILURE() << where << ": written as " << name << ", it reads differently\n--- text\n"
                      << text << "\n--- written\n"
                      << written;
    }
    std::string clew;
    try {
      se::print_options to_clew, to_sexp;
      to_clew.dialect = se::text_dialect::clew;
      clew = se::convert_source(text, se::text_dialect::sexp, to_clew);
      const std::string sexp = se::convert_source(clew, se::text_dialect::clew, to_sexp);
      if (se::convert_source(sexp, se::text_dialect::sexp, to_clew) != clew && ++failures <= 10)
        ADD_FAILURE() << where
                      << ": converted to clew and back, it converts differently\n--- text\n"
                      << text << "\n--- clew\n"
                      << clew << "\n--- sexp\n"
                      << sexp;
    } catch (const std::exception &e) {
      if (++failures <= 10)
        ADD_FAILURE() << where << ": converting: " << e.what() << "\n--- text\n"
                      << text << "\n--- clew\n"
                      << clew;
    }
    with_comments += text.find(';') != std::string::npos;
  };
  for (const fs::path &p : docs) {
    const doc_census c = census_file(walker, p.string());
    for (const doc_scalar &s : c.scalars)
      check(s.file + ":" + std::to_string(s.line), s.text);
    const LoadResult r = load_file(loader, p.string());
    if (!r.ok)
      continue;
    const std::string file = p.filename().string();
    for (const FunctionDef &f : r.functions)
      check(file + " function " + f.name, f.source);
    for (const auto &[what, script] :
         {std::pair<const char *, const std::string *>{"init", &r.init_script},
          {"on_tick", &r.on_tick_script},
          {"on_key", &r.on_key_script},
          {"on_pointer", &r.on_pointer_script},
          {"on_signal", &r.on_signal_script}})
      if (!script->empty())
        check(file + " " + what, *script);
    for (const TestSpec &t : r.tests)
      check(file + " test " + t.name, t.program);
  }
  EXPECT_EQ(failures, 0u);
  EXPECT_GT(texts, 1000u);
  std::cout << texts << " DSL texts written both ways and read back, and converted ("
            << with_comments << " with a ';')\n";
}

// -- ACV-5: the runtime layer, its shard and the report ---------------------------------------

namespace {
// The record of `kind` in layer `layer` of `layers` (a shard's, or a test's) at (line, column), or
// null.
const se::coverage_record *record_at(const se::coverage_layers &layers, const std::string &layer,
                                     std::uint32_t line, std::uint32_t column,
                                     const std::string &kind) {
  const auto it = layers.find(layer);
  if (it == layers.end())
    return nullptr;
  for (const se::coverage_record &r : it->second)
    if (r.key.line == line && r.key.column == column && r.key.kind == kind)
      return &r;
  return nullptr;
}
const se::coverage_record *record_at(const se::coverage_file &f, const std::string &layer,
                                     std::uint32_t line, std::uint32_t column,
                                     const std::string &kind) {
  return record_at(f.layers, layer, line, column, kind);
}
std::uint64_t counter_of(const se::coverage_record *r, const std::string &name) {
  if (!r)
    return 0;
  const auto it = r->counts.find(name);
  return it == r->counts.end() ? 0 : it->second;
}
} // namespace

// A shard reads back as it was written; shards add up to their sum whichever comes first; one
// process's shards never overwrite each other.
TEST(AriadneDocCoverage, ShardsRoundTripAndAddUpInEitherOrder) {
  se::coverage_file a;
  a.host = "ari";
  a.pid = 7;
  a.version = "1.2.3";
  a.unmapped = 1;
  a.anonymous = 2;
  a.layers["parse"].push_back({{"x.ari", 3, 5, "widget", false}, {{"parsed", 1}}});
  a.layers["runtime"].push_back({{"x.ari", 3, 5, "widget", false}, {{"realized", 4}}});
  a.layers["runtime"].push_back(
      {{"x.ari", 4, 19, "predicate", false}, {{"true", 2}, {"false", 1}}});
  se::coverage_file b = a;
  b.host = "ari-sandbox";
  b.pid = 8;
  b.layers["runtime"].push_back({{"x.ari", 9, 7, "program", true}, {{"runs", 1}, {"raised", 1}}});
  std::string error;
  se::coverage_file back;
  ASSERT_TRUE(se::from_json(se::to_json(b), back, &error)) << error;
  EXPECT_EQ(se::to_json(back), se::to_json(b));

  se::coverage_sum ab, ba;
  ab.add(a);
  ab.add(b);
  ba.add(b);
  ba.add(a);
  EXPECT_EQ(ab, ba);
  EXPECT_EQ(ab.shards(), 2u);
  EXPECT_EQ(ab.unmapped(), 2u);
  EXPECT_EQ(ab.anonymous(), 4u);
  EXPECT_EQ(ab.count("runtime", {"x.ari", 3, 5, "widget", false}, "realized"), 8u);
  EXPECT_EQ(ab.count("runtime", {"x.ari", 4, 19, "predicate", false}, "false"), 2u);
  EXPECT_EQ(ab.count("runtime", {"x.ari", 9, 7, "program", true}, "raised"), 1u);
  EXPECT_FALSE(ab.has_layer("dsl"));

  TempPath dir("acv5_shards");
  const std::string first = se::write_shard(dir.string(), a, &error);
  ASSERT_FALSE(first.empty()) << error;
  const std::string second = se::write_shard(dir.string(), a, &error);
  ASSERT_FALSE(second.empty()) << error;
  EXPECT_NE(first, second);
  EXPECT_NE(fs::path(first).filename().string().find("ari-7-"), std::string::npos) << first;
  std::vector<std::string> errors;
  EXPECT_EQ(se::read_shards(dir.string(), &errors).size(), 2u) << joined(errors);
}

// ACV-8: a shard's tests read back as they were written, and add up by test; a shard with none
// writes no `tests` member, so it reads as it did before them.
TEST(AriadneDocCoverage, ShardTestsRoundTripAndAddUp) {
  se::coverage_file a;
  a.host = "ari";
  a.layers["runtime"].push_back({{"x.ari", 3, 5, "widget", false}, {{"realized", 4}}});
  EXPECT_EQ(se::to_json(a).find("\"tests\""), std::string::npos) << se::to_json(a);
  a.tests[{"/r/x.ari", "opens"}]["runtime"].push_back(
      {{"x.ari", 3, 5, "widget", false}, {{"realized", 3}}});
  a.tests[{"/r/x.ari", "opens"}]["dsl"].push_back({{"x.ari", 7, 3, "code", true}, {{"hits", 2}}});
  a.tests[{"/r/x.ari", "a \"quoted\" name"}]["runtime"];
  std::string error;
  se::coverage_file back;
  ASSERT_TRUE(se::from_json(se::to_json(a), back, &error)) << error;
  EXPECT_EQ(se::to_json(back), se::to_json(a));
  ASSERT_EQ(back.tests.size(), 2u);
  const se::coverage_layers &opens = back.tests[{"/r/x.ari", "opens"}];
  EXPECT_EQ(counter_of(record_at(opens, "runtime", 3, 5, "widget"), "realized"), 3u);
  const se::coverage_record *dsl = record_at(opens, "dsl", 7, 3, "code");
  ASSERT_NE(dsl, nullptr);
  EXPECT_TRUE(dsl->key.shared);
  EXPECT_EQ(counter_of(dsl, "hits"), 2u);

  se::coverage_file b;
  b.host = "ari";
  b.tests[{"/r/x.ari", "opens"}]["runtime"].push_back(
      {{"x.ari", 3, 5, "widget", false}, {{"realized", 1}}});
  b.tests[{"/r/y.ari", "opens"}]["runtime"].push_back(
      {{"y.ari", 1, 1, "widget", false}, {{"realized", 1}}});
  se::coverage_sum ab, ba;
  ab.add(a);
  ab.add(b);
  ba.add(b);
  ba.add(a);
  EXPECT_EQ(ab, ba);
  ASSERT_EQ(ab.tests().size(), 3u);
  const se::coverage_sum::layer &sum = ab.tests().at({"/r/x.ari", "opens"}).at("runtime");
  EXPECT_EQ(sum.at({"x.ari", 3, 5, "widget", false}).at("realized"), 4u);
  EXPECT_EQ(ab.count("runtime", {"x.ari", 3, 5, "widget", false}, "realized"), 4u)
      << "the totals are the shards' layers, the tests apart";
  const se::coverage_file as = ab.as_file();
  EXPECT_EQ(as.tests.size(), 3u);

  for (const char *bad : {"[]", "[{\"file\": \"x\"}]",
                          "[{\"file\": \"x\", \"name\": \"n\", "
                          "\"layers\": {\"dsl\": [{}]}}]"}) {
    const std::string text =
        "{\"format\": \"ari-coverage/1\", \"layers\": {}, \"tests\": " + std::string(bad) + "}";
    se::coverage_file f;
    EXPECT_EQ(se::from_json(text, f, &error), std::string(bad) == "[]") << text;
  }
}

// CVC_ARI_COVERAGE is read once per app: an app made while it is unset never counts; one made
// while it is set counts, and writes its shard into the directory as it goes.
TEST(AriadneDocCoverage, TheEnvironmentTurnsItOnPerApp) {
  TempPath dir("acv5_env");
  set_coverage_env(std::string());
  cvc::app off;
  EXPECT_EQ(enable_exec_coverage_from_env(off), nullptr);
  EXPECT_EQ(exec_coverage(off), nullptr);
  const std::string abs = set_coverage_env(dir.string());
  EXPECT_TRUE(fs::path(abs).is_absolute()) << abs;
  {
    cvc::app on;
    coverage_tables *t = enable_exec_coverage_from_env(on, "acv5-test");
    ASSERT_NE(t, nullptr);
    EXPECT_EQ(t->shard_dir, abs);
    EXPECT_EQ(enable_exec_coverage_from_env(on), t);
    t->doc.program_started("(nothing)"); // anonymous: no origin was recorded for it
    EXPECT_EQ(enable_exec_coverage_from_env(off), nullptr) << "read once: off stays off";
  }
  set_coverage_env(std::string());
  std::vector<std::string> errors;
  const std::vector<se::coverage_file> shards = se::read_shards(dir.string(), &errors);
  ASSERT_EQ(shards.size(), 1u) << joined(errors);
  EXPECT_EQ(shards[0].host, "acv5-test");
  EXPECT_EQ(shards[0].pid, se::current_pid());
  EXPECT_EQ(shards[0].anonymous, 1u);
}

// What the runtime reports, by where it is written: a widget realized, its predicate's arms, how
// each program ended (by its own text, though its scope's functions run ahead of it), and what has
// no origin. The text with those functions, as a scheduler parses it, is credited form by form.
TEST(AriadneDocCoverage, RuntimeCountsByWhereTheyAreWritten) {
  SKIP_WITHOUT_YAML();
  TempPath dir("acv5_runtime");
  fs::create_directories(dir);
  const fs::path doc = dir / "runtime.ari";
  write_text(doc, "meta: { min_libcvc: \"0.0.0\" }\n"
                  "functions: |\n"
                  "  (defun twice (x) (* 2 x))\n"
                  "init: (state-set \"a\" (twice 1))\n"
                  "root:\n"
                  "  - text: Shown\n"
                  "    visible_when: (= (state-get \"a\") 2)\n"
                  "  - button: Go\n"
                  "    on: (state-set \"go\" 1)\n");
  cvc::app app;
  coverage_tables &cov = enable_exec_coverage(app);
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.root.children.size(), 2u);
  const Widget &text = r.root.children[0];
  ASSERT_NE(text.origin, 0u);
  cov.doc.realized(text.origin);
  cov.doc.realized(text.origin);
  cov.doc.predicate(text.origin, doc_predicate::visible_when, true);
  cov.doc.predicate(text.origin, doc_predicate::visible_when, false);
  cov.doc.predicate(text.origin, doc_predicate::visible_when, true);
  cov.doc.predicate(text.origin, doc_predicate::enabled_when, true); // it has none: anonymous
  cov.doc.program_started("(state-set \"go\" 1)");
  cov.doc.program_parked("(state-set \"go\" 1)");
  cov.doc.program_ended("(state-set \"go\" 1)", program_end::killed);
  // init: runs after its scope's functions (FunctionScope::prelude), and is counted by its own
  // text (run_init's cov_text).
  const std::string init_text = "(state-set \"a\" (twice 1))";
  cov.doc.program_started(init_text);
  cov.doc.program_ended(init_text, program_end::ok);
  cov.doc.program_started("(state-set \"elsewhere\" 1)"); // written nowhere: anonymous
  // The two parsed together, as the init lane does: the function is credited where functions:
  // has it, the script where init: has it (coverage_registry::add_text, by segment).
  se::parse_options po;
  po.coverage = &cov.dsl;
  const std::vector<se::value_t> joined =
      se::parse_all("(defun twice (x) (* 2 x))\n" + init_text, po);
  ASSERT_EQ(joined.size(), 2u);
  const std::size_t program = cov.dsl.programs() - 1;
  EXPECT_TRUE(cov.dsl.program(program).origins.empty());
  EXPECT_EQ(cov.dsl.program(program).segments, 2u);
  const std::vector<se::coverage_key> defun =
      cov.dsl.keys_of(std::get<se::list_ptr>(joined[0].v).get());
  ASSERT_EQ(defun.size(), 1u);
  EXPECT_EQ(std::make_pair(defun[0].line, defun[0].column), std::make_pair(3u, 3u));
  EXPECT_FALSE(defun[0].shared);
  const std::vector<se::coverage_key> script =
      cov.dsl.keys_of(std::get<se::list_ptr>(joined[1].v).get());
  ASSERT_EQ(script.size(), 1u);
  EXPECT_EQ(std::make_pair(script[0].line, script[0].column), std::make_pair(4u, 7u));

  const se::coverage_file f = cov.shard();
  EXPECT_EQ(f.anonymous, 2u);
  EXPECT_EQ(f.layers.count("dsl"), 1u) << "measured, though nothing ran";
  EXPECT_EQ(counter_of(record_at(f, "runtime", 6, 5, "widget"), "realized"), 2u);
  EXPECT_EQ(counter_of(record_at(f, "parse", 6, 5, "widget"), "parsed"), 1u);
  EXPECT_EQ(record_at(f, "runtime", 8, 5, "widget"), nullptr) << "never realized: no record";
  const se::coverage_record *pred = record_at(f, "runtime", 7, 19, "predicate");
  EXPECT_EQ(counter_of(pred, "true"), 2u);
  EXPECT_EQ(counter_of(pred, "false"), 1u);
  const se::coverage_record *on = record_at(f, "runtime", 9, 9, "program");
  EXPECT_EQ(counter_of(on, "runs"), 1u);
  EXPECT_EQ(counter_of(on, "parked"), 1u);
  EXPECT_EQ(counter_of(on, "killed"), 1u);
  EXPECT_EQ(counter_of(on, "ok"), 0u);
  const se::coverage_record *init = record_at(f, "runtime", 4, 7, "program");
  EXPECT_EQ(counter_of(init, "runs"), 1u);
  EXPECT_EQ(counter_of(init, "ok"), 1u);
  // A key of a settings block is an element, read once loaded (ACV-D6).
  EXPECT_EQ(counter_of(record_at(f, "parse", 1, 9, "config"), "parsed"), 1u);
  // The sandbox hand-off: where a program is written, sent and recorded again in another table.
  const std::string where = cov.doc.origins_text("(state-set \"go\" 1)");
  EXPECT_NE(where.find("runtime.ari\t9\t9\t"), std::string::npos) << where;
  coverage_tables child;
  child.doc.add_origins_text("(state-set \"go\" 1)", where);
  child.doc.program_started("(state-set \"go\" 1)");
  EXPECT_EQ(counter_of(record_at(child.shard(), "runtime", 9, 9, "program"), "runs"), 1u);
  EXPECT_EQ(child.doc.anonymous(), 0u);
}

// docs/CLEW.md: a field written in clew runs as the s-expressions it reads into, and coverage keys
// each of their lists where its clew line is written: a function form, the program a run joins
// it to, and a tagged field, also after the sandbox hand-off.
TEST(AriadneDocCoverage, AClewFieldIsKeyedWhereItsLinesAre) {
  SKIP_WITHOUT_YAML();
  TempPath dir("t14b_clew");
  fs::create_directories(dir);
  const fs::path doc = dir / "clew.ari";
  write_text(doc, "meta: { min_libcvc: \"0.0.0\" }\n"          // 1
                  "dsl: clew\n"                                // 2
                  "functions: |\n"                             // 3
                  "  defun twice (x)\n"                        // 4
                  "    * 2 x\n"                                // 5
                  "init: |\n"                                  // 6
                  "  state-set \"a\"\n"                        // 7
                  "    twice 1\n"                              // 8
                  "root:\n"                                    // 9
                  "  - button: Go\n"                           // 10
                  "    on: !clew state-set \"go\" (+ 1 2)\n"); // 11
  cvc::app app;
  coverage_tables &cov = enable_exec_coverage(app);
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  const std::string init_text = "(state-set \"a\" (twice 1))\n";
  ASSERT_EQ(r.init_script, init_text);
  ASSERT_EQ(r.functions.size(), 1u);
  ASSERT_EQ(r.functions[0].source, "(defun twice (x) (* 2 x))");

  const auto at = [](const se::coverage_registry &reg, const se::value_t &list) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
    for (const se::coverage_key &k : reg.keys_of(std::get<se::list_ptr>(list.v).get()))
      out.emplace_back(k.line, k.column);
    return out;
  };
  using lc = std::vector<std::pair<std::uint32_t, std::uint32_t>>;
  // The function and init: parsed together, as the init lane does (FunctionScope::prelude).
  se::parse_options po;
  po.coverage = &cov.dsl;
  const std::vector<se::value_t> joined =
      se::parse_all(r.functions[0].source + "\n" + init_text, po);
  ASSERT_EQ(joined.size(), 2u);
  const se::list_ptr defun = std::get<se::list_ptr>(joined[0].v);
  ASSERT_EQ(defun->size(), 4u);
  EXPECT_EQ(at(cov.dsl, joined[0]), (lc{{4, 3}}));   // defun twice (x)
  EXPECT_EQ(at(cov.dsl, (*defun)[3]), (lc{{5, 5}})); // * 2 x, its block
  const se::list_ptr script = std::get<se::list_ptr>(joined[1].v);
  ASSERT_EQ(script->size(), 3u);
  EXPECT_EQ(at(cov.dsl, joined[1]), (lc{{7, 3}}));    // state-set "a"
  EXPECT_EQ(at(cov.dsl, (*script)[2]), (lc{{8, 5}})); // twice 1, its block

  // The tagged field, as a sandbox's table records it from the hand-off: at its clew text, past
  // the tag.
  const std::string on_text = "(state-set \"go\" (+ 1 2))";
  const std::string where = cov.doc.origins_text(on_text);
  EXPECT_NE(where.find("clew.ari\t11\t15\t"), std::string::npos) << where;
  coverage_tables child;
  child.doc.add_origins_text(on_text, where);
  se::parse_options cpo;
  cpo.coverage = &child.dsl;
  const std::vector<se::value_t> on = se::parse_all(on_text, cpo);
  ASSERT_EQ(on.size(), 1u);
  const se::list_ptr call = std::get<se::list_ptr>(on[0].v);
  ASSERT_EQ(call->size(), 3u);
  EXPECT_EQ(at(child.dsl, on[0]), (lc{{11, 15}}));
  EXPECT_EQ(at(child.dsl, (*call)[2]), (lc{{11, 30}})); // (+ 1 2): where it is in the clew
}

// ACV-8: what the runtime layer counts while a context is in force (a document test) is that
// test's too; what it counts in none is in the totals alone.
TEST(AriadneDocCoverage, RuntimeCountsByTest) {
  SKIP_WITHOUT_YAML();
  TempPath dir("acv8_runtime");
  fs::create_directories(dir);
  const fs::path doc = dir / "runtime.ari";
  write_text(doc, "meta: { min_libcvc: \"0.0.0\" }\n"
                  "root:\n"
                  "  - text: Shown\n"
                  "    visible_when: (= (state-get \"a\") 2)\n"
                  "  - button: Go\n"
                  "    on: (state-set \"go\" 1)\n");
  cvc::app app;
  coverage_tables &cov = enable_exec_coverage(app);
  const LoadResult r = load_file(app, doc.string());
  ASSERT_TRUE(r.ok) << r.error;
  const Widget &text = r.root.children[0];
  ASSERT_NE(text.origin, 0u);
  const std::string go = "(state-set \"go\" 1)";
  cov.doc.realized(text.origin); // in no test
  cov.doc.predicate(text.origin, doc_predicate::visible_when, false);
  const std::uint32_t t = cov.dsl.add_context(doc.generic_string(), "presses");
  cov.dsl.set_context(t);
  cov.doc.realized(text.origin);
  cov.doc.realized(text.origin);
  cov.doc.predicate(text.origin, doc_predicate::visible_when, true);
  cov.doc.program_started(go);
  cov.doc.program_ended(go, program_end::ok);
  cov.doc.program_started("(state-set \"elsewhere\" 1)"); // anonymous, in a test or not
  cov.dsl.set_context(0);
  cov.doc.program_started(go);

  const se::coverage_file f = cov.shard();
  EXPECT_EQ(counter_of(record_at(f, "runtime", 3, 5, "widget"), "realized"), 3u);
  EXPECT_EQ(counter_of(record_at(f, "runtime", 6, 9, "program"), "runs"), 2u);
  ASSERT_EQ(f.tests.size(), 1u);
  EXPECT_EQ(f.tests.begin()->first, (se::coverage_test_key{doc.generic_string(), "presses"}));
  const se::coverage_layers &in = f.tests.begin()->second;
  EXPECT_EQ(in.count("parse"), 0u) << "what the loader read is no test's";
  EXPECT_EQ(counter_of(record_at(in, "runtime", 3, 5, "widget"), "realized"), 2u);
  const se::coverage_record *pred = record_at(in, "runtime", 4, 19, "predicate");
  EXPECT_EQ(counter_of(pred, "true"), 1u);
  EXPECT_EQ(counter_of(pred, "false"), 0u);
  const se::coverage_record *on = record_at(in, "runtime", 6, 9, "program");
  EXPECT_EQ(counter_of(on, "runs"), 1u);
  EXPECT_EQ(counter_of(on, "ok"), 1u);
  EXPECT_EQ(record_at(in, "runtime", 5, 5, "widget"), nullptr) << "never realized";
}

// The report: a file no run loaded is in at 0 %; the lines a DSL form starts on are not measured
// until a shard has the DSL layer (a shard of ACV-5's had none); realized elements and predicate
// arms come from the runtime layer.
TEST(AriadneDocCoverage, ReportOverACodeBase) {
  SKIP_WITHOUT_YAML();
  TempPath dir("acv5_report");
  fs::create_directories(dir);
  write_text(dir / "loaded.ari", "meta: { min_libcvc: \"0.0.0\" }\n"
                                 "root:\n"
                                 "  - text: Shown\n"
                                 "    visible_when: (= (state-get \"a\") 2)\n"
                                 "  - button: Go\n"
                                 "    on: (state-set \"go\" 1)\n");
  write_text(dir / "never.ari", "meta: { min_libcvc: \"0.0.0\" }\nroot:\n  - text: Never\n");
  code_base cb;
  ASSERT_TRUE(parse_code_base("gate docs *.ari\n", cb));
  se::coverage_sum sum;
  {
    cvc::app app;
    coverage_tables &cov = enable_exec_coverage(app);
    const LoadResult r = load_file(app, (dir / "loaded.ari").string());
    ASSERT_TRUE(r.ok) << r.error;
    cov.doc.realized(r.root.children[0].origin);
    cov.doc.predicate(r.root.children[0].origin, doc_predicate::visible_when, false);
    cov.doc.program_started("(state-set \"go\" 1)");
    cov.doc.program_ended("(state-set \"go\" 1)", program_end::raised);
    // A shard with no DSL layer, as ACV-5's were (every shard has it now, empty or not).
    se::coverage_file f = cov.shard();
    EXPECT_EQ(f.layers.erase("dsl"), 1u);
    sum.add(f);
  }
  cvc::app app;
  report_options o;
  o.root = dir.string();
  o.test_name = "t";
  coverage_report_result rep = coverage_report(app, cb, sum, o);
  ASSERT_EQ(rep.files.size(), 2u) << rep.summary;
  const file_figures &loaded = rep.files[0], &never = rep.files[1];
  EXPECT_EQ(loaded.file, "loaded.ari");
  EXPECT_EQ(never.file, "never.ari");
  EXPECT_TRUE(loaded.gated);
  EXPECT_EQ(loaded.realizable, 2u);
  EXPECT_EQ(loaded.realized, 1u);
  EXPECT_EQ(loaded.branches, 2u);
  EXPECT_EQ(loaded.branches_hit, 1u);
  EXPECT_EQ(loaded.programs, 1u);
  EXPECT_EQ(loaded.programs_run, 1u);
  EXPECT_EQ(loaded.raised, 1u);
  EXPECT_EQ(loaded.dsl_lines, 2u); // the predicate's and the handler's
  EXPECT_FALSE(loaded.dsl_measured);
  // Lines 1, 2 (blocks: read), 3 (realized), 5 (not realized); 4 and 6 are DSL: not measured.
  EXPECT_EQ(loaded.lines, 4u);
  EXPECT_EQ(loaded.lines_hit, 3u);
  EXPECT_EQ(never.parsed, 0u);
  EXPECT_EQ(never.lines_hit, 0u);
  EXPECT_GT(never.lines, 0u);
  EXPECT_NE(rep.lcov.find("SF:loaded.ari\n"), std::string::npos) << rep.lcov;
  EXPECT_NE(rep.lcov.find("DA:3,1\n"), std::string::npos) << rep.lcov;
  EXPECT_NE(rep.lcov.find("DA:5,0\n"), std::string::npos) << rep.lcov;
  EXPECT_EQ(rep.lcov.find("\nDA:4,"), std::string::npos) << "a DSL line, not measured";
  EXPECT_NE(rep.lcov.find("BRDA:4,0,0,0\nBRDA:4,0,1,1\n"), std::string::npos) << rep.lcov;
  EXPECT_NE(rep.lcov.find("FN:6,root[1].on\nFNDA:1,root[1].on\n"), std::string::npos) << rep.lcov;
  EXPECT_NE(rep.summary.find("Gated document %: 42.9 %"), std::string::npos) << rep.summary;

  // With the DSL layer measured, its lines are measured too: the handler's form ran.
  se::coverage_file dsl;
  dsl.layers["dsl"].push_back(
      {{(dir / "loaded.ari").generic_string(), 6, 9, "code", false}, {{"hits", 1}}});
  sum.add(dsl);
  rep = coverage_report(app, cb, sum, o);
  ASSERT_EQ(rep.files.size(), 2u);
  EXPECT_TRUE(rep.files[0].dsl_measured);
  EXPECT_EQ(rep.files[0].lines, 6u);
  EXPECT_EQ(rep.files[0].lines_hit, 4u);
  EXPECT_NE(rep.lcov.find("DA:6,1\n"), std::string::npos) << rep.lcov;
  EXPECT_NE(rep.lcov.find("DA:4,0\n"), std::string::npos) << "the predicate's: measured, not run";
  EXPECT_NE(rep.summary.find("DSL lines: measured."), std::string::npos) << rep.summary;
}

// ACV-8: with tests in the shards, a file has a record of what ran outside every test (every line,
// branch and function, at 0 what nothing else ran), then one per test that ran any of it, with only
// what it ran, under the test's lcov name. The figures are the totals'.
TEST(AriadneDocCoverage, ReportGivesEachTestItsOwnRecord) {
  SKIP_WITHOUT_YAML();
  TempPath dir("acv8_report");
  fs::create_directories(dir);
  write_text(dir / "loaded.ari", "meta: { min_libcvc: \"0.0.0\" }\n"
                                 "root:\n"
                                 "  - text: Shown\n"
                                 "    visible_when: (= (state-get \"a\") 2)\n"
                                 "  - button: Go\n"
                                 "    on: (state-set \"go\" 1)\n");
  code_base cb;
  ASSERT_TRUE(parse_code_base("gate docs *.ari\n", cb));
  se::coverage_sum sum;
  {
    cvc::app app;
    coverage_tables &cov = enable_exec_coverage(app);
    const LoadResult r = load_file(app, (dir / "loaded.ari").string());
    ASSERT_TRUE(r.ok) << r.error;
    const std::uint32_t text = r.root.children[0].origin;
    cov.doc.realized(text); // outside any test
    cov.doc.predicate(text, doc_predicate::visible_when, false);
    cov.dsl.set_context(cov.dsl.add_context((dir / "loaded.ari").generic_string(), "go presses"));
    cov.doc.realized(text);
    cov.doc.predicate(text, doc_predicate::visible_when, true);
    cov.doc.program_started("(state-set \"go\" 1)");
    cov.doc.program_ended("(state-set \"go\" 1)", program_end::ok);
    cov.dsl.set_context(0);
    sum.add(cov.shard());
  }
  cvc::app app;
  report_options o;
  o.root = dir.string();
  o.test_name = "t";
  const coverage_report_result rep = coverage_report(app, cb, sum, o);
  EXPECT_EQ(rep.tests, 1u);
  ASSERT_EQ(rep.files.size(), 1u) << rep.summary;
  EXPECT_EQ(rep.files[0].realized, 1u);
  EXPECT_EQ(rep.files[0].branches_hit, 2u);
  EXPECT_EQ(rep.files[0].programs_run, 1u);
  EXPECT_EQ(rep.files[0].lines_hit, 3u); // lines 1, 2 read; 3 realized; no DSL ran
  EXPECT_EQ(rep.lcov, "TN:t\n"
                      "SF:loaded.ari\n"
                      "FN:6,root[1].on\n"
                      "FNDA:0,root[1].on\n"
                      "FNF:1\n"
                      "FNH:0\n"
                      "BRDA:4,0,0,0\n"
                      "BRDA:4,0,1,1\n"
                      "BRF:2\n"
                      "BRH:1\n"
                      "DA:1,1\n"
                      "DA:2,1\n"
                      "DA:3,1\n"
                      "DA:4,0\n"
                      "DA:5,0\n"
                      "DA:6,0\n"
                      "LF:6\n"
                      "LH:3\n"
                      "end_of_record\n"
                      "TN:loaded_ari__go_presses\n"
                      "SF:loaded.ari\n"
                      "FN:6,root[1].on\n"
                      "FNDA:1,root[1].on\n"
                      "FNF:1\n"
                      "FNH:1\n"
                      "BRDA:4,0,0,1\n"
                      "BRDA:4,0,1,0\n"
                      "BRF:2\n"
                      "BRH:1\n"
                      "DA:3,1\n"
                      "LF:1\n"
                      "LH:1\n"
                      "end_of_record\n");
  EXPECT_NE(rep.summary.find("Tests: 1, each its own lcov test (TN:)."), std::string::npos)
      << rep.summary;
}

// A program may open with `;` comment lines: it is still a program, listed where its text starts
// and credited with its own runs. 4.0.19's census left such a program out, so its runs counted for
// no program (found by the ACV-9 document tests in GRL-SNAM, grl-snam-dbg and cyprty).
TEST(AriadneDocCoverage, AProgramThatOpensWithACommentIsAProgram) {
  SKIP_WITHOUT_YAML();
  TempPath dir("acv9_comment_first");
  fs::create_directories(dir);
  write_text(dir / "doc.ari", "meta: { min_libcvc: \"0.0.0\" }\n"
                              "init: |\n"
                              "  ; seed it\n"
                              "  (state-set \"a\" 1)\n"
                              "tests:\n"
                              "  plain: |\n"
                              "    (state-set \"t\" 1)\n"
                              "  comment_first: |\n"
                              "    ; the same form, after a comment\n"
                              "    (state-set \"t\" 1)\n");
  {
    cvc::app walker;
    const doc_census c = census_file(walker, (dir / "doc.ari").string());
    ASSERT_TRUE(c.error.empty()) << c.error;
    EXPECT_TRUE(c.unplaced.empty()) << joined(c.unplaced);
    std::map<std::string, std::pair<std::uint32_t, std::uint32_t>> at; // key path -> text start
    for (const doc_scalar &s : c.scalars)
      at[s.key_path] = {s.origin.line, s.origin.column};
    EXPECT_EQ(at.count("tests.plain"), 1u);
    EXPECT_EQ(at["init"], std::make_pair(3u, 3u));
    EXPECT_EQ(at["tests.comment_first"], std::make_pair(9u, 5u));
  }
  code_base cb;
  ASSERT_TRUE(parse_code_base("gate docs *.ari\n", cb));
  se::coverage_sum sum;
  {
    cvc::app app;
    coverage_tables &cov = enable_exec_coverage(app);
    const LoadResult r = load_file(app, (dir / "doc.ari").string());
    ASSERT_TRUE(r.ok) << r.error;
    ASSERT_EQ(r.tests.size(), 2u);
    // Each program counted by its own text, as the runtime does (run_init's cov_text, run_program).
    for (const std::string *text : {&r.init_script, &r.tests[1].program, &r.tests[1].program}) {
      cov.doc.program_started(*text);
      cov.doc.program_ended(*text, program_end::ok);
    }
    EXPECT_EQ(cov.doc.anonymous(), 0u) << "every program is written somewhere";
    sum.add(cov.shard());
  }
  cvc::app app;
  report_options o;
  o.root = dir.string();
  o.test_name = "t";
  const coverage_report_result rep = coverage_report(app, cb, sum, o);
  ASSERT_EQ(rep.files.size(), 1u) << rep.summary;
  EXPECT_EQ(rep.files[0].programs, 3u);
  EXPECT_EQ(rep.files[0].programs_run, 2u);
  EXPECT_NE(rep.lcov.find("FN:3,init\n"), std::string::npos) << rep.lcov;
  EXPECT_NE(rep.lcov.find("FNDA:1,init\n"), std::string::npos) << rep.lcov;
  EXPECT_NE(rep.lcov.find("FNDA:0,tests.plain\n"), std::string::npos) << rep.lcov;
  EXPECT_NE(rep.lcov.find("FN:9,tests.comment_first\n"), std::string::npos) << rep.lcov;
  EXPECT_NE(rep.lcov.find("FNDA:2,tests.comment_first\n"), std::string::npos) << rep.lcov;
}

// ACV-8: a scripted case (a list of input steps) has no program text of its own. Each run: step
// is a program, listed by its key path; a wait: expression is a predicate, never a program.
TEST(AriadneDocCoverage, ReportListsAScriptsRunStepsNotItsWaits) {
  SKIP_WITHOUT_YAML();
  TempPath dir("acv8_script_report");
  fs::create_directories(dir);
  write_text(dir / "scripted.ari", "meta: { min_libcvc: \"0.0.0\" }\n"
                                   "root:\n"
                                   "  - text: Hi\n"
                                   "tests:\n"
                                   "  plain: (state-set \"x\" 1)\n"
                                   "  by_keys:\n"
                                   "    - key: F5\n"
                                   "    - wait: (= 1 1)\n"
                                   "    - wait: {until: (= 2 2), timeout: 1}\n"
                                   "    - run: (state-set \"y\" 2)\n");
  code_base cb;
  ASSERT_TRUE(parse_code_base("gate docs *.ari\n", cb));
  se::coverage_sum sum;
  {
    cvc::app app;
    coverage_tables &cov = enable_exec_coverage(app);
    const LoadResult r = load_file(app, (dir / "scripted.ari").string());
    ASSERT_TRUE(r.ok) << r.error;
    cov.doc.program_started("(state-set \"y\" 2)");
    cov.doc.program_ended("(state-set \"y\" 2)", program_end::ok);
    sum.add(cov.shard());
  }
  cvc::app app;
  report_options o;
  o.root = dir.string();
  o.test_name = "t";
  const coverage_report_result rep = coverage_report(app, cb, sum, o);
  ASSERT_EQ(rep.files.size(), 1u) << rep.summary;
  EXPECT_EQ(rep.files[0].programs, 2u) << rep.lcov;
  EXPECT_EQ(rep.files[0].programs_run, 1u) << rep.lcov;
  EXPECT_NE(rep.lcov.find("FN:5,tests.plain\n"), std::string::npos) << rep.lcov;
  EXPECT_NE(rep.lcov.find("FNDA:0,tests.plain\n"), std::string::npos) << rep.lcov;
  EXPECT_NE(rep.lcov.find("FN:10,tests.by_keys[3].run\n"), std::string::npos) << rep.lcov;
  EXPECT_NE(rep.lcov.find("FNDA:1,tests.by_keys[3].run\n"), std::string::npos) << rep.lcov;
  EXPECT_EQ(rep.lcov.find(".wait"), std::string::npos) << rep.lcov;
}

// The loader records weakly canonical paths, so a root named another way (through a link, or by
// a Windows short name such as a CI runner's C:/Users/RUNNER~1) still holds the files it loaded.
TEST(AriadneDocCoverage, ReportRootNamedThroughALink) {
  SKIP_WITHOUT_YAML();
  TempPath dir("acv5_report_link");
  fs::create_directories(dir / "real");
  write_text(dir / "real" / "doc.ari", "root:\n  - text: Shown\n");
  code_base cb;
  ASSERT_TRUE(parse_code_base("report docs *.ari\n", cb));
  std::error_code ec;
  fs::create_directory_symlink(dir / "real", dir / "link", ec);
  if (ec)
    GTEST_SKIP() << "no directory links here: " << ec.message();
  se::coverage_sum sum;
  {
    cvc::app app;
    coverage_tables &cov = enable_exec_coverage(app);
    const LoadResult r = load_file(app, (dir / "link" / "doc.ari").string());
    ASSERT_TRUE(r.ok) << r.error;
    cov.doc.realized(r.root.children[0].origin);
    sum.add(cov.shard());
  }
  cvc::app app;
  report_options o;
  o.root = (dir / "link").string();
  const coverage_report_result rep = coverage_report(app, cb, sum, o);
  ASSERT_EQ(rep.files.size(), 1u) << rep.summary;
  EXPECT_EQ(rep.files[0].file, "doc.ari");
  EXPECT_EQ(rep.files[0].realized, 1u) << rep.summary;
  for (const std::string &w : rep.warnings)
    EXPECT_EQ(w.find("outside"), std::string::npos) << w;
}
