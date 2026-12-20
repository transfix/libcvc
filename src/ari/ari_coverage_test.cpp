// Document coverage end to end (ACV-5, docs/ARIADNE.md §13, "Document coverage"): `ari test
// --coverage DIR` and CVC_ARI_COVERAGE write one ari-coverage/1 shard per run, with the runtime
// layer: what was drawn, each UI predicate's arms, how each program ended; and the DSL layer
// (ACV-2): each form, arm and function that ran, where it is written; nothing is written
// without them; a mounted document counts as itself; shards add up in any order; and `ari coverage
// report` turns them into lcov and a summary, pinned by ari_coverage/runtime.golden
// (CVC_UPDATE_GOLDEN=1 rewrites it). ACV-8: what each of the document's tests ran is that test's
// too, and the report gives it an lcov record of its own (TN:). The fixture is
// src/cvc/tests/ari_coverage/runtime.ari. The ari binary is run as a launcher would.

#include "ari_run.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/doc_coverage.h>
#include <cvc/state/state_exec/coverage_file.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <sys/wait.h> // WIFEXITED
#endif

namespace fs = std::filesystem;
namespace se = cvc::state_exec;
using ari_test::ari;
using ari_test::AriRun;
using ari_test::quoted;
using ari_test::TempDir;

namespace {

const fs::path kFixtures = ARI_COVERAGE_FIXTURES;

bool have_terminal_ari() {
  const AriRun r = ari("info");
  return r.status == 0 && r.output.find("terminal backend (FTXUI)      yes") != std::string::npos &&
         r.output.find(".ari loader (yaml-cpp)        yes") != std::string::npos;
}

#define REQUIRE_ARI()                                                                              \
  do {                                                                                             \
    if (!have_terminal_ari())                                                                      \
      GTEST_SKIP() << "ari lacks FTXUI or yaml-cpp";                                               \
  } while (0)

// A file's text with any '\r' dropped: a Windows checkout gives the golden CRLF line endings.
std::string read_text(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  std::string t((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  t.erase(std::remove(t.begin(), t.end(), '\r'), t.end());
  return t;
}

// Where `needle` starts in the fixture: its 1-based line and column.
std::pair<std::uint32_t, std::uint32_t> at(const std::string &needle) {
  const std::string text = read_text(kFixtures / "runtime.ari");
  const std::size_t pos = text.find(needle);
  if (pos == std::string::npos)
    return {0, 0};
  const std::size_t bol = text.rfind('\n', pos);
  std::uint32_t line = 1;
  for (std::size_t i = 0; i < pos; ++i)
    line += text[i] == '\n' ? 1 : 0;
  const std::size_t column = bol == std::string::npos ? pos + 1 : pos - bol;
  return {line, static_cast<std::uint32_t>(column)};
}

se::coverage_sum read_sum(const fs::path &dir) {
  se::coverage_sum sum;
  for (const se::coverage_file &f : se::read_shards(dir.string()))
    sum.add(f);
  return sum;
}

// The shards in `dir`: <host>-<pid>-<seq>.json (the fixture's own data file is a .json too).
std::size_t shard_files(const fs::path &dir) {
  std::size_t n = 0;
  std::error_code ec;
  for (const fs::directory_entry &e : fs::directory_iterator(dir, ec)) {
    const std::string stem = e.path().stem().string();
    const std::size_t seq = stem.rfind('-');
    const std::size_t pid = seq == std::string::npos ? seq : stem.rfind('-', seq - 1);
    n += e.path().extension() == ".json" && pid != std::string::npos && pid > 0 &&
                 stem.find_first_not_of("0123456789", pid + 1) == seq && seq + 1 < stem.size() &&
                 stem.find_first_not_of("0123456789", seq + 1) == std::string::npos
             ? 1
             : 0;
  }
  return n;
}

// A counter of the `layer` record of `kind` at the fixture's `needle` (0 when there is none).
std::uint64_t layer_count(const se::coverage_sum &sum, const std::string &layer,
                          const std::string &needle, const std::string &kind,
                          const std::string &counter) {
  const auto [line, column] = at(needle);
  for (const auto &[k, c] : sum.get(layer)) {
    const std::string f = k.file;
    if (k.line != line || k.column != column || k.kind != kind || f.size() < 11 ||
        f.compare(f.size() - 11, 11, "runtime.ari") != 0)
      continue;
    const auto it = c.find(counter);
    return it == c.end() ? 0 : it->second;
  }
  return 0;
}

std::uint64_t runtime_count(const se::coverage_sum &sum, const std::string &needle,
                            const std::string &kind, const std::string &counter) {
  return layer_count(sum, "runtime", needle, kind, counter);
}

std::uint64_t dsl_count(const se::coverage_sum &sum, const std::string &needle,
                        const std::string &kind, const std::string &counter) {
  return layer_count(sum, "dsl", needle, kind, counter);
}

// `ari test --coverage dir/shards` on the fixture, with `flags` before it: its tests: run, and the
// one that raises fails the document.
AriRun run_fixture(const fs::path &shards, const std::string &flags = {}) {
  return ari("test --coverage " + quoted(shards) + " " + flags + " " +
             quoted(kFixtures / "runtime.ari"));
}

// lcov with each count read as hit (1) or not (0): what a run makes of the fixture, whatever the
// frame count.
std::string hits(const std::string &lcov) {
  std::istringstream in(lcov);
  std::ostringstream out;
  std::string l;
  while (std::getline(in, l)) {
    const auto clamp = [](const std::string &n) {
      return n == "-" || n == "0" ? n : std::string("1");
    };
    if (l.rfind("DA:", 0) == 0 || l.rfind("BRDA:", 0) == 0) {
      const std::size_t comma = l.rfind(',');
      l = l.substr(0, comma + 1) + clamp(l.substr(comma + 1));
    } else if (l.rfind("FNDA:", 0) == 0) {
      const std::size_t comma = l.find(',');
      l = "FNDA:" + clamp(l.substr(5, comma - 5)) + l.substr(comma);
    }
    out << l << '\n';
  }
  return out.str();
}

// ACV-8: lcov with each file's records under every test name added up into one, under the first's
// test name, as lcov adds them: the totals. The first record of a file (what ran outside every
// test) names everything in its order; a test's only what the test ran.
std::string merged(const std::string &lcov) {
  struct file {
    std::string tn;
    std::vector<std::pair<std::string, std::string>> fns; // FN: line, name
    std::map<std::string, std::uint64_t> calls;           // FNDA by name
    std::vector<std::string> arms;                        // BRDA "line,block,arm", in order
    std::map<std::string, std::string> taken;             // ... its count, or "-"
    std::map<std::uint32_t, std::uint64_t> lines;         // DA
  };
  std::vector<std::string> order;
  std::map<std::string, file> files;
  std::istringstream in(lcov);
  std::string tn;
  file *f = nullptr;
  for (std::string l; std::getline(in, l);) {
    const std::size_t colon = l.find(':');
    const std::string tag = l.substr(0, colon),
                      v = colon == std::string::npos ? "" : l.substr(colon + 1);
    const std::size_t comma = v.rfind(',');
    if (tag == "TN") {
      tn = v;
    } else if (tag == "SF") {
      const auto [it, fresh] = files.try_emplace(v);
      if (fresh) {
        order.push_back(v);
        it->second.tn = tn;
      }
      f = &it->second;
    } else if (f && tag == "FN") {
      const std::string name = v.substr(v.find(',') + 1);
      if (!f->calls.count(name))
        f->fns.emplace_back(v.substr(0, v.find(',')), name);
      f->calls[name] += 0;
    } else if (f && tag == "FNDA") {
      f->calls[v.substr(v.find(',') + 1)] += std::stoull(v.substr(0, v.find(',')));
    } else if (f && tag == "BRDA") {
      const std::string key = v.substr(0, comma), n = v.substr(comma + 1);
      const auto [it, fresh] = f->taken.try_emplace(key, n);
      if (fresh)
        f->arms.push_back(key);
      else if (n != "-")
        it->second =
            it->second == "-" ? n : std::to_string(std::stoull(it->second) + std::stoull(n));
    } else if (f && tag == "DA") {
      f->lines[static_cast<std::uint32_t>(std::stoul(v.substr(0, comma)))] +=
          std::stoull(v.substr(comma + 1));
    }
  }
  std::ostringstream out;
  for (const std::string &name : order) {
    const file &x = files[name];
    out << "TN:" << x.tn << "\nSF:" << name << '\n';
    std::size_t fnh = 0, brh = 0, lh = 0;
    for (const auto &[line, fn] : x.fns)
      out << "FN:" << line << ',' << fn << '\n';
    for (const auto &[line, fn] : x.fns) {
      out << "FNDA:" << x.calls.at(fn) << ',' << fn << '\n';
      fnh += x.calls.at(fn) > 0 ? 1 : 0;
    }
    out << "FNF:" << x.fns.size() << "\nFNH:" << fnh << '\n';
    for (const std::string &arm : x.arms) {
      const std::string &n = x.taken.at(arm);
      out << "BRDA:" << arm << ',' << n << '\n';
      brh += n != "-" && n != "0" ? 1 : 0;
    }
    out << "BRF:" << x.arms.size() << "\nBRH:" << brh << '\n';
    for (const auto &[line, n] : x.lines) {
      out << "DA:" << line << ',' << n << '\n';
      lh += n > 0 ? 1 : 0;
    }
    out << "LF:" << x.lines.size() << "\nLH:" << lh << "\nend_of_record\n";
  }
  return out.str();
}

// ACV-8: lcov's records by test name, each file's in one string.
std::map<std::string, std::string> records_by_test(const std::string &lcov) {
  std::map<std::string, std::string> out;
  std::istringstream in(lcov);
  std::string tn;
  for (std::string l; std::getline(in, l);) {
    if (l.rfind("TN:", 0) == 0)
      tn = l.substr(3);
    else
      out[tn] += l + '\n';
  }
  return out;
}

} // namespace

// One shard, with what the run realized and how its programs ended.
TEST(AriCoverage, TestWritesOneShardWithTheRuntimeLayer) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path shards = dir.path / "shards";
  const AriRun r = run_fixture(shards);
  EXPECT_EQ(r.status, 1) << r.output; // its raises: test fails, as the fixture means it to
  EXPECT_NE(r.output.find("deliberately"), std::string::npos) << r.output;
  ASSERT_EQ(shard_files(shards), 1u) << r.output;
  const se::coverage_sum sum = read_sum(shards);
  ASSERT_EQ(sum.shards(), 1u);
  ASSERT_TRUE(sum.has_layer("dsl"));
  ASSERT_TRUE(sum.has_layer("parse"));
  // Drawn: the window, the text always shown, the one its test shows, the button; never the one
  // behind a predicate no test makes true.
  EXPECT_GT(runtime_count(sum, "window: Main", "widget", "realized"), 0u);
  EXPECT_GT(runtime_count(sum, "text: Always", "widget", "realized"), 0u);
  EXPECT_GT(runtime_count(sum, "text: Shown later", "widget", "realized"), 0u);
  EXPECT_EQ(runtime_count(sum, "text: Never shown", "widget", "realized"), 0u);
  EXPECT_GT(runtime_count(sum, "button: Never pressed", "widget", "realized"), 0u);
  // Its data: entry loaded.
  EXPECT_EQ(runtime_count(sum, "table: {", "data", "realized"), 1u);
  // One predicate seen both ways, one only falsy.
  const char *const shown = "(= (state-get \"shown\") \"yes\")";
  const char *const never = "(= (state-get \"never\") \"yes\")";
  EXPECT_GT(runtime_count(sum, shown, "predicate", "true"), 0u);
  EXPECT_GT(runtime_count(sum, shown, "predicate", "false"), 0u);
  EXPECT_EQ(runtime_count(sum, never, "predicate", "true"), 0u);
  EXPECT_GT(runtime_count(sum, never, "predicate", "false"), 0u);
  // init: ended ok; the test that waits ended ok and parked; the one that raises raised; the
  // button's on: never ran.
  EXPECT_EQ(runtime_count(sum, "(state-set \"shown\" \"no\")", "program", "ok"), 1u);
  const char *const shows = "(begin (state-set";
  EXPECT_EQ(runtime_count(sum, shows, "program", "runs"), 1u);
  EXPECT_EQ(runtime_count(sum, shows, "program", "ok"), 1u);
  EXPECT_EQ(runtime_count(sum, shows, "program", "parked"), 1u);
  const char *const raises = "(assert (= 1 2)";
  EXPECT_EQ(runtime_count(sum, raises, "program", "runs"), 1u);
  EXPECT_EQ(runtime_count(sum, raises, "program", "raised"), 1u);
  EXPECT_EQ(runtime_count(sum, "(state-set \"pressed\"", "program", "runs"), 0u);

  // The DSL layer (ACV-2): what ran, where it is written. The predicate ran in the read lane;
  // init:, the tests and the functions in the exec lanes, the functions ahead of each program.
  EXPECT_GT(dsl_count(sum, shown, "code", "hits"), 0u);
  EXPECT_EQ(dsl_count(sum, "(state-set \"shown\" \"no\")", "code", "hits"), 1u);
  EXPECT_EQ(dsl_count(sum, "(state-set \"sign\"", "code", "hits"), 1u);
  EXPECT_EQ(dsl_count(sum, "(defun sign", "function", "calls"), 1u);
  EXPECT_EQ(dsl_count(sum, "(if (> x 0)", "code", "hits"), 1u);
  EXPECT_EQ(dsl_count(sum, "(if (> x 0)", "branch", "0"), 1u);
  EXPECT_EQ(dsl_count(sum, "(if (> x 0)", "branch", "1"), 0u) << "the arm never taken";
  EXPECT_GT(dsl_count(sum, "(defun never-called", "code", "hits"), 0u) << "defined each time";
  EXPECT_EQ(dsl_count(sum, "(defun never-called", "function", "calls"), 0u);
  EXPECT_EQ(dsl_count(sum, "(state-set \"unused\"", "code", "hits"), 0u);
  EXPECT_EQ(dsl_count(sum, "(state-set \"pressed\"", "code", "hits"), 0u);
}

// No flag and no variable: nothing is written, and the run is what it always was.
TEST(AriCoverage, NothingIsWrittenWithoutTheFlagOrTheVariable) {
  REQUIRE_ARI();
  cvc::ariadne::set_coverage_env(std::string()); // whatever ran this test may have it set
  TempDir dir;
  const AriRun r = ari("test " + quoted(kFixtures / "runtime.ari"));
  EXPECT_EQ(r.status, 1) << r.output;
  EXPECT_EQ(shard_files(dir.path), 0u);
  EXPECT_EQ(shard_files(kFixtures), 0u) << "a shard beside the document";
}

// CVC_ARI_COVERAGE=DIR is the flag's twin: a released host measured with no flag of its own.
TEST(AriCoverage, TheVariableTurnsItOn) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path shards = dir.path / "by-variable";
  cvc::ariadne::set_coverage_env(shards.string());
  const AriRun r = ari("test " + quoted(kFixtures / "runtime.ari"));
  cvc::ariadne::set_coverage_env(std::string());
  EXPECT_EQ(r.status, 1) << r.output;
  EXPECT_EQ(shard_files(shards), 1u) << r.output;
}

// Two runs, two shards, adding up to their sum whichever is read first.
TEST(AriCoverage, TwoShardsAddUpInEitherOrder) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path shards = dir.path / "shards";
  run_fixture(shards);
  run_fixture(shards);
  const std::vector<se::coverage_file> files = se::read_shards(shards.string());
  ASSERT_EQ(files.size(), 2u);
  EXPECT_NE(files[0].pid, 0);
  se::coverage_sum ab, ba;
  ab.add(files[0]);
  ab.add(files[1]);
  ba.add(files[1]);
  ba.add(files[0]);
  EXPECT_EQ(ab, ba);
  EXPECT_EQ(runtime_count(ab, "(assert (= 1 2)", "program", "raised"), 2u);
  EXPECT_EQ(runtime_count(ab, "table: {", "data", "realized"), 2u);
}

// Mounted as a shell's application (ari test --mounted), the document counts as itself: its
// widgets, predicates and programs at its own lines.
TEST(AriCoverage, AMountedDocumentCountsAsItself) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path shards = dir.path / "shards";
  const AriRun r = run_fixture(shards, "--mounted");
  EXPECT_EQ(r.status, 1) << r.output;
  ASSERT_EQ(shard_files(shards), 1u) << r.output;
  const se::coverage_sum sum = read_sum(shards);
  EXPECT_GT(runtime_count(sum, "text: Shown later", "widget", "realized"), 0u);
  EXPECT_EQ(runtime_count(sum, "text: Never shown", "widget", "realized"), 0u);
  const char *const shown = "(= (state-get \"shown\") \"yes\")";
  EXPECT_GT(runtime_count(sum, shown, "predicate", "true"), 0u);
  EXPECT_GT(runtime_count(sum, shown, "predicate", "false"), 0u);
  EXPECT_EQ(runtime_count(sum, "(assert (= 1 2)", "program", "raised"), 1u);
}

// The report: lcov (DA, BRDA, FN/FNDA) and the summary's line for the fixture, against the golden.
TEST(AriCoverage, TheReportMatchesItsGolden) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path shards = dir.path / "shards";
  run_fixture(shards);
  const fs::path cb = dir.write("code_base.txt", "gate fixture runtime.ari\n");
  const fs::path lcov = dir.path / "out.info", md = dir.path / "out.md";
  const AriRun r = ari("coverage report --code-base " + quoted(cb) + " --root " +
                       quoted(kFixtures) + " --shards " + quoted(shards) + " --lcov " +
                       quoted(lcov) + " --summary " + quoted(md) + " --test-name runtime");
  ASSERT_EQ(r.status, 0) << r.output;
  EXPECT_NE(r.output.find("gated document %"), std::string::npos) << r.output;
  const std::string summary = read_text(md);
  EXPECT_NE(summary.find("DSL lines: measured."), std::string::npos) << summary;
  std::string row;
  std::istringstream lines(summary);
  for (std::string l; std::getline(lines, l);)
    if (l.rfind("| runtime.ari |", 0) == 0)
      row = l;
  // Its records added up as lcov adds them: a record per test (ACV-8) changes no total.
  const std::string got = "# lcov, each count read as hit or not\n" +
                          hits(merged(read_text(lcov))) + "# the summary's line\n" + row + "\n";
  const fs::path golden = kFixtures / "runtime.golden";
  if (const char *update = std::getenv("CVC_UPDATE_GOLDEN"); update && *update == '1') {
    std::ofstream(golden, std::ios::binary) << got;
    GTEST_SKIP() << "wrote " << golden.string();
  }
  EXPECT_EQ(got, read_text(golden)) << "CVC_UPDATE_GOLDEN=1 rewrites " << golden.string();
}

// ACV-8: each of the document's tests has an lcov record of its own (TN: <document>__<test>), with
// what ran while it ran: the function a test calls, the arm it took, the test's own program; and
// the record of what ran outside every test has the rest, at 0 what only a test ran.
TEST(AriCoverage, EachTestHasItsOwnRecord) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path shards = dir.path / "shards";
  run_fixture(shards);
  const se::coverage_sum sum = read_sum(shards);
  std::set<std::string> names;
  for (const auto &[key, layers] : sum.tests()) {
    names.insert(key.name);
    EXPECT_EQ(fs::path(key.file).filename().string(), "runtime.ari") << key.file;
  }
  EXPECT_EQ(names, (std::set<std::string>{"raises", "shows", "signs"}));

  const fs::path cb = dir.write("code_base.txt", "gate fixture runtime.ari\n");
  const fs::path lcov = dir.path / "out.info", md = dir.path / "out.md";
  const AriRun r = ari("coverage report --code-base " + quoted(cb) + " --root " +
                       quoted(kFixtures) + " --shards " + quoted(shards) + " --lcov " +
                       quoted(lcov) + " --summary " + quoted(md) + " --test-name runtime");
  ASSERT_EQ(r.status, 0) << r.output;
  EXPECT_NE(read_text(md).find("Tests: 3, each its own lcov test (TN:)."), std::string::npos)
      << read_text(md);
  const std::map<std::string, std::string> by = records_by_test(read_text(lcov));
  ASSERT_EQ(by.size(), 4u) << read_text(lcov);
  const std::string &rest = by.at("runtime"), &signs = by.at("runtime_ari__signs"),
                    &shows = by.at("runtime_ari__shows"), &raises = by.at("runtime_ari__raises");
  const auto has = [](const std::string &record, const std::string &line) {
    return record.find(line + '\n') != std::string::npos;
  };
  // What ran outside every test: init:, the definitions; each test's program ran in it alone.
  EXPECT_TRUE(has(rest, "FNDA:1,init")) << rest;
  EXPECT_TRUE(has(rest, "FNDA:0,tests.signs")) << rest;
  EXPECT_TRUE(has(rest, "FNDA:0,sign")) << rest;
  EXPECT_TRUE(has(rest, "FNDA:0,never-called")) << rest;
  EXPECT_TRUE(has(rest, "DA:11,0")) << "never-called's body: in no record but this one";
  // signs: its program, the function it calls and the arm that function took.
  EXPECT_TRUE(has(signs, "FNDA:1,tests.signs")) << signs;
  EXPECT_TRUE(has(signs, "FNDA:1,sign")) << signs;
  EXPECT_TRUE(has(signs, "BRDA:9,2,0,1")) << signs;
  EXPECT_TRUE(has(signs, "BRDA:9,2,1,0")) << signs;
  EXPECT_TRUE(has(signs, "DA:28,1")) << signs;
  EXPECT_TRUE(has(signs, "DA:9,1")) << signs;
  EXPECT_FALSE(has(signs, "FN:24,root[0].children[3].on")) << "it ran no handler";
  // The other two: their own programs, and not sign.
  EXPECT_TRUE(has(shows, "FNDA:1,tests.shows")) << shows;
  EXPECT_TRUE(has(raises, "FNDA:1,tests.raises")) << raises;
  for (const std::string *t : {&signs, &shows, &raises}) {
    EXPECT_EQ(t->find("never-called"), std::string::npos) << *t;
    EXPECT_EQ(t->find("DA:11,"), std::string::npos) << *t;
    // Only what the test ran: no line or function at 0.
    std::istringstream lines(*t);
    for (std::string l; std::getline(lines, l);) {
      if (l.rfind("DA:", 0) == 0)
        EXPECT_NE(l.substr(l.rfind(',')), ",0") << l;
      EXPECT_NE(l.rfind("FNDA:0,", 0), 0u) << l;
    }
  }
  EXPECT_EQ(shows.find(",sign\n"), std::string::npos) << shows;
  EXPECT_EQ(raises.find(",sign\n"), std::string::npos) << raises;
}

// ACV-8: lcov reads the per-test records and adds them up to the report's own figures (the
// golden's 19 of 22 lines, 4 of 6 branches), and genhtml lists each line's tests. Where lcov and
// genhtml are installed (CI's coverage lane names them by LCOV_PREFIX); not on Windows.
TEST(AriCoverage, LcovAddsTheTestsRecordsUp) {
#if defined(_WIN32)
  GTEST_SKIP() << "lcov and genhtml are checked on Linux";
#else
  REQUIRE_ARI();
  const auto shell = [](const std::string &cmd) {
    AriRun r;
    FILE *fp = popen((cmd + " 2>&1").c_str(), "r");
    if (!fp)
      return r;
    char buf[4096];
    while (std::fgets(buf, sizeof buf, fp))
      r.output += buf;
    const int status = pclose(fp);
    r.status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return r;
  };
  std::string bin;
  if (const char *prefix = std::getenv("LCOV_PREFIX"); prefix && *prefix)
    bin = (fs::path(prefix) / "bin").string() + "/";
  const std::string lcov_tool = "\"" + bin + "lcov\"", genhtml = "\"" + bin + "genhtml\"";
  if (shell(lcov_tool + " --version").status != 0 || shell(genhtml + " --version").status != 0)
    GTEST_SKIP() << "lcov or genhtml is not installed";
  TempDir dir;
  const fs::path shards = dir.path / "shards";
  run_fixture(shards);
  const fs::path cb = dir.write("code_base.txt", "gate fixture runtime.ari\n");
  const fs::path lcov = dir.path / "out.info";
  const AriRun r =
      ari("coverage report --code-base " + quoted(cb) + " --root " + quoted(kFixtures) +
          " --shards " + quoted(shards) + " --lcov " + quoted(lcov) + " --test-name runtime");
  ASSERT_EQ(r.status, 0) << r.output;
  ASSERT_EQ(records_by_test(read_text(lcov)).size(), 4u) << read_text(lcov);
  const AriRun summary =
      shell(lcov_tool + " --summary " + quoted(lcov) + " --rc branch_coverage=1");
  EXPECT_EQ(summary.status, 0) << summary.output;
  EXPECT_NE(summary.output.find("(19 of 22 lines)"), std::string::npos) << summary.output;
  EXPECT_NE(summary.output.find("(4 of 6 branches)"), std::string::npos) << summary.output;
  // genhtml reads the sources by the lcov's SF: paths, relative to the root.
  const AriRun html = shell("cd " + quoted(kFixtures) + " && " + genhtml +
                            " --quiet --branch-coverage --show-details -o " +
                            quoted(dir.path / "html") + " " + quoted(lcov));
  EXPECT_EQ(html.status, 0) << html.output;
  EXPECT_TRUE(fs::exists(dir.path / "html" / "index.html")) << html.output;
#endif
}

TEST(AriCoverage, ReportUsage) {
  EXPECT_EQ(ari("coverage").status, 2);
  EXPECT_EQ(ari("coverage report --lcov x.info").status, 2);
  EXPECT_EQ(ari("coverage --help").status, 0);
  TempDir dir;
  const fs::path cb = dir.write("code_base.txt", "gate\n");
  EXPECT_EQ(ari("coverage report --code-base " + quoted(cb) + " --shards " + quoted(dir.path) +
                " --lcov " + quoted(dir.path / "x.info"))
                .status,
            1)
      << "a malformed code base";
}
