// DSL coverage of .sx scripts end to end (ACV-3; transfix/workstreams ariadne-coverage/PLAN.md,
// docs/STATE_EXEC.md "Coverage"): `cvc exec --coverage DIR` and CVC_ARI_COVERAGE write one
// ari-coverage/1 shard per run with the `dsl` layer, keyed by where each form is written; nothing
// is written without them; shards add up in either order; and `cvc coverage report` turns them
// into lcov and a summary over a code base, a script no run ran in at 0 %, pinned by
// sx_coverage/report.golden (CVC_UPDATE_GOLDEN=1 rewrites it). Where lcov and genhtml are installed
// (Linux CI), they read the lcov. The cvc binary is run as a user would.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/doc_coverage.h> // set_coverage_env
#include <cvc/state/state_exec/coverage_file.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#define CVC_POPEN(cmd, mode) _popen(cmd, mode)
#define CVC_PCLOSE(fp) _pclose(fp)
#else
#include <sys/wait.h>
#define CVC_POPEN(cmd, mode) popen(cmd, mode)
#define CVC_PCLOSE(fp) pclose(fp)
#endif

namespace fs = std::filesystem;
namespace se = cvc::state_exec;

namespace {

const fs::path kFixtures = SX_COVERAGE_FIXTURES;

struct RunResult {
  int status = -1;
  std::string output; // stdout and stderr
};

// `line` run by the shell, its output and exit status.
RunResult shell(const std::string &line) {
  RunResult r;
#if defined(_WIN32)
  // cmd /c strips one outer pair of quotes; wrap the whole line so the binary's own stay.
  const std::string cmd = "\"" + line + " 2>&1\"";
#else
  const std::string cmd = line + " 2>&1";
#endif
  FILE *fp = CVC_POPEN(cmd.c_str(), "r");
  if (!fp) {
    r.output = "popen failed";
    return r;
  }
  std::array<char, 4096> buf{};
  while (std::fgets(buf.data(), static_cast<int>(buf.size()), fp))
    r.output += buf.data();
  const int status = CVC_PCLOSE(fp);
#if defined(_WIN32)
  r.status = status;
#else
  r.status = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
  return r;
}

std::string quoted(const fs::path &p) { return "\"" + p.string() + "\""; }

// `cvc <args>`, with the binary CMake names in CVC_BINARY.
RunResult run_cvc(const std::string &args) {
  const char *bin = std::getenv("CVC_BINARY");
  if (!bin || !*bin)
    return {-1, "CVC_BINARY is not set"};
  return shell(quoted(bin) + " " + args);
}

// A fresh directory, removed on scope-out.
struct TempDir {
  fs::path path;
  TempDir() {
    std::random_device rd;
    path = fs::temp_directory_path() /
           ("cvc-coverage-test-" + std::to_string(rd()) + "-" + std::to_string(rd()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  fs::path write(const std::string &name, const std::string &text) const {
    std::ofstream(path / name, std::ios::binary) << text;
    return path / name;
  }
};

// A file's text with any '\r' dropped: a Windows checkout gives the golden CRLF line endings.
std::string read_text(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  std::string t((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  t.erase(std::remove(t.begin(), t.end(), '\r'), t.end());
  return t;
}

// The shards in `dir`.
std::vector<se::coverage_file> shards_in(const fs::path &dir) {
  return se::read_shards(dir.string());
}

se::coverage_sum sum_of(const std::vector<se::coverage_file> &files) {
  se::coverage_sum sum;
  for (const se::coverage_file &f : files)
    sum.add(f);
  return sum;
}

// Where `needle` starts in fixture `name`: its 1-based line and column.
std::pair<std::uint32_t, std::uint32_t> at(const std::string &name, const std::string &needle) {
  const std::string text = read_text(kFixtures / name);
  const std::size_t pos = text.find(needle);
  if (pos == std::string::npos)
    return {0, 0};
  std::uint32_t line = 1;
  for (std::size_t i = 0; i < pos; ++i)
    line += text[i] == '\n' ? 1 : 0;
  const std::size_t bol = text.rfind('\n', pos);
  return {line, static_cast<std::uint32_t>(bol == std::string::npos ? pos + 1 : pos - bol)};
}

// A counter of the `dsl` record of `kind` at fixture `name`'s `needle` (0 when there is none).
std::uint64_t dsl_count(const se::coverage_sum &sum, const std::string &name,
                        const std::string &needle, const std::string &kind,
                        const std::string &counter) {
  const auto [line, column] = at(name, needle);
  for (const auto &[k, c] : sum.get("dsl")) {
    const std::string f = k.file;
    if (k.line != line || k.column != column || k.kind != kind || f.size() < name.size() ||
        f.compare(f.size() - name.size(), name.size(), name) != 0)
      continue;
    const auto it = c.find(counter);
    return it == c.end() ? 0 : it->second;
  }
  return 0;
}

RunResult exec_fixture(const fs::path &shards, const std::string &name) {
  return run_cvc("exec --coverage " + quoted(shards) + " -f " + quoted(kFixtures / name));
}

// lcov with each count read as hit (1) or not (0).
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

} // namespace

// One shard, with the `dsl` layer: each form, arm and function that ran, where it is written.
TEST(CvcCoverage, ExecWritesOneShardWithTheDslLayer) {
  TempDir dir;
  const fs::path shards = dir.path / "shards";
  const RunResult r = exec_fixture(shards, "branches.sx");
  ASSERT_EQ(r.status, 0) << r.output;
  EXPECT_NE(r.output.find("positive"), std::string::npos) << r.output;
  const std::vector<se::coverage_file> files = shards_in(shards);
  ASSERT_EQ(files.size(), 1u) << r.output;
  EXPECT_EQ(files[0].host, "cvc");
  EXPECT_NE(files[0].pid, 0);
  EXPECT_EQ(files[0].unmapped, 0u);
  EXPECT_EQ(files[0].anonymous, 0u);
  const se::coverage_sum sum = sum_of(files);
  ASSERT_TRUE(sum.has_layer("dsl"));
  EXPECT_EQ(dsl_count(sum, "branches.sx", "(defun sign", "code", "hits"), 1u);
  EXPECT_EQ(dsl_count(sum, "branches.sx", "(defun sign", "function", "calls"), 2u);
  EXPECT_EQ(dsl_count(sum, "branches.sx", "(if (> x 0)", "branch", "0"), 2u);
  EXPECT_EQ(dsl_count(sum, "branches.sx", "(if (> x 0)", "branch", "1"), 0u) << "never taken";
  EXPECT_EQ(dsl_count(sum, "branches.sx", "(defun unused", "function", "calls"), 0u);
  EXPECT_EQ(dsl_count(sum, "branches.sx", "(set never 1)", "code", "hits"), 0u);
}

// A clew script (docs/CLEW.md) is keyed where its lines are written: a list made from a line at
// the line's first item.
TEST(CvcCoverage, AClewScriptIsKeyedWhereItsLinesAre) {
  TempDir dir;
  const fs::path script = dir.path / "sign.clew";
  {
    std::ofstream f(script, std::ios::binary);
    f << "defun sign (x)\n"
         "  if (> x 0)\n"
         "    \"positive\"\n"
         "    \"not positive\"\n"
         "print (sign 1)\n"
         "print (sign 2)\n";
  }
  const fs::path shards = dir.path / "shards";
  const RunResult r = run_cvc("exec --coverage " + quoted(shards) + " -f " + quoted(script));
  ASSERT_EQ(r.status, 0) << r.output;
  EXPECT_NE(r.output.find("positive"), std::string::npos) << r.output;
  const std::vector<se::coverage_file> files = shards_in(shards);
  ASSERT_EQ(files.size(), 1u) << r.output;
  EXPECT_EQ(files[0].unmapped, 0u);
  EXPECT_EQ(files[0].anonymous, 0u);
  const se::coverage_sum sum = sum_of(files);
  ASSERT_TRUE(sum.has_layer("dsl"));
  const auto count = [&](std::uint32_t line, std::uint32_t column, const std::string &kind,
                         const std::string &counter) -> std::uint64_t {
    for (const auto &[k, c] : sum.get("dsl")) {
      const std::string f = k.file;
      if (k.line != line || k.column != column || k.kind != kind || f.size() < 9 ||
          f.compare(f.size() - 9, 9, "sign.clew") != 0)
        continue;
      const auto it = c.find(counter);
      return it == c.end() ? 0 : it->second;
    }
    return 0;
  };
  EXPECT_EQ(count(1, 1, "code", "hits"), 1u);      // defun sign (x)
  EXPECT_EQ(count(1, 1, "function", "calls"), 2u); // ... called twice
  EXPECT_EQ(count(2, 3, "branch", "0"), 2u);       //   if (> x 0)
  EXPECT_EQ(count(2, 3, "branch", "1"), 0u) << "never taken";
  EXPECT_EQ(count(5, 1, "code", "hits"), 1u); // print (sign 1)

  // The report reads a .clew script in a code base as clew: one no run ran is in at 0 %.
  dir.write("never.clew", "defun unused (x)\n  * x 2\n");
  const fs::path cb = dir.write("code_base.txt", "gate scripts *.clew\n");
  const fs::path lcov = dir.path / "out.info", md = dir.path / "out.md";
  const RunResult report = run_cvc("coverage report --code-base " + quoted(cb) + " --root " +
                                   quoted(dir.path) + " --shards " + quoted(shards) + " --lcov " +
                                   quoted(lcov) + " --summary " + quoted(md));
  ASSERT_EQ(report.status, 0) << report.output;
  const std::string summary = read_text(md);
  EXPECT_NE(summary.find("| never.clew | scripts | n/a | n/a | 0.0 % |"), std::string::npos)
      << summary;
  const std::size_t row = summary.find("| sign.clew | scripts |");
  ASSERT_NE(row, std::string::npos) << summary;
  // All 4 of its lines ran, 1 of the if's 2 arms, and its one function.
  const std::string sign_row = summary.substr(row, summary.find('\n', row) - row);
  EXPECT_NE(sign_row.find("| 100.0 % | 4 | 1/2 | 1/1 |"), std::string::npos) << sign_row;
  EXPECT_EQ(summary.find("not read"), std::string::npos) << summary;
}

// No flag and no variable: nothing is written. An expression (-e) is written nowhere: anonymous.
TEST(CvcCoverage, NothingIsWrittenWithoutTheFlagOrTheVariable) {
  TempDir dir;
  cvc::ariadne::set_coverage_env(std::string());
  const RunResult r = run_cvc("exec -f " + quoted(kFixtures / "branches.sx"));
  ASSERT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(shards_in(kFixtures).empty()) << "a shard beside the script";

  const fs::path shards = dir.path / "shards";
  const RunResult e = run_cvc("exec --coverage " + quoted(shards) + " -e \"(+ 1 2)\"");
  ASSERT_EQ(e.status, 0) << e.output;
  const std::vector<se::coverage_file> files = shards_in(shards);
  ASSERT_EQ(files.size(), 1u) << e.output;
  EXPECT_GT(files[0].anonymous, 0u);
  EXPECT_TRUE(files[0].layers.at("dsl").empty());
}

TEST(CvcCoverage, TheVariableTurnsItOn) {
  TempDir dir;
  const fs::path shards = dir.path / "shards";
  cvc::ariadne::set_coverage_env(shards.string());
  const RunResult r = run_cvc("exec -f " + quoted(kFixtures / "branches.sx"));
  cvc::ariadne::set_coverage_env(std::string());
  ASSERT_EQ(r.status, 0) << r.output;
  EXPECT_EQ(shards_in(shards).size(), 1u) << r.output;
}

// Two runs' shards add up to their sum, in either order.
TEST(CvcCoverage, TwoShardsAddUpInEitherOrder) {
  TempDir dir;
  const fs::path shards = dir.path / "shards";
  ASSERT_EQ(exec_fixture(shards, "branches.sx").status, 0);
  ASSERT_EQ(exec_fixture(shards, "branches.sx").status, 0);
  const std::vector<se::coverage_file> files = shards_in(shards);
  ASSERT_EQ(files.size(), 2u);
  se::coverage_sum ab, ba;
  ab.add(files[0]);
  ab.add(files[1]);
  ba.add(files[1]);
  ba.add(files[0]);
  EXPECT_EQ(ab, ba);
  EXPECT_EQ(dsl_count(ab, "branches.sx", "(defun sign", "function", "calls"), 4u);
  EXPECT_EQ(dsl_count(ab, "branches.sx", "(if (> x 0)", "branch", "0"), 4u);
}

// The report: lcov and the summary's lines, against the golden. never.sx, which no run ran, is
// in at 0 %.
TEST(CvcCoverage, TheReportMatchesItsGolden) {
  TempDir dir;
  const fs::path shards = dir.path / "shards";
  ASSERT_EQ(exec_fixture(shards, "branches.sx").status, 0);
  const fs::path cb = dir.write("code_base.txt", "gate scripts *.sx\n");
  const fs::path lcov = dir.path / "out.info", md = dir.path / "out.md";
  const RunResult r = run_cvc("coverage report --code-base " + quoted(cb) + " --root " +
                              quoted(kFixtures) + " --shards " + quoted(shards) + " --lcov " +
                              quoted(lcov) + " --summary " + quoted(md) + " --test-name sx");
  ASSERT_EQ(r.status, 0) << r.output;
  const std::string summary = read_text(md);
  EXPECT_NE(summary.find("DSL lines: measured."), std::string::npos) << summary;
  std::string rows;
  std::istringstream lines(summary);
  for (std::string l; std::getline(lines, l);)
    if (l.rfind("| branches.sx |", 0) == 0 || l.rfind("| never.sx |", 0) == 0)
      rows += l + "\n";
  const std::string got = "# lcov, each count read as hit or not\n" + hits(read_text(lcov)) +
                          "# the summary's lines\n" + rows;
  const fs::path golden = kFixtures / "report.golden";
  if (const char *update = std::getenv("CVC_UPDATE_GOLDEN"); update && *update == '1') {
    std::ofstream(golden, std::ios::binary) << got;
    GTEST_SKIP() << "wrote " << golden.string();
  }
  EXPECT_EQ(got, read_text(golden)) << "CVC_UPDATE_GOLDEN=1 rewrites " << golden.string();
  EXPECT_NE(rows.find("| never.sx | scripts | n/a | n/a | 0.0 % |"), std::string::npos) << rows;
}

// lcov's own tools read the report, where they are installed: CI's coverage lanes (cvcpkg's lcov,
// in LCOV_PREFIX) or on PATH. Skipped elsewhere.
TEST(CvcCoverage, LcovAndGenhtmlAcceptTheReport) {
#if defined(_WIN32)
  GTEST_SKIP() << "lcov and genhtml are checked on Linux";
#else
  std::string bin;
  if (const char *prefix = std::getenv("LCOV_PREFIX"); prefix && *prefix)
    bin = (fs::path(prefix) / "bin").string() + "/";
  // fs::path: a std::string argument would find std::quoted by argument-dependent lookup.
  const std::string lcov_tool = quoted(fs::path(bin + "lcov")),
                    genhtml = quoted(fs::path(bin + "genhtml"));
  if (shell(lcov_tool + " --version").status != 0 || shell(genhtml + " --version").status != 0)
    GTEST_SKIP() << "lcov or genhtml is not installed";
  TempDir dir;
  const fs::path shards = dir.path / "shards";
  ASSERT_EQ(exec_fixture(shards, "branches.sx").status, 0);
  const fs::path cb = dir.write("code_base.txt", "gate scripts *.sx\n");
  const fs::path lcov = dir.path / "out.info";
  ASSERT_EQ(run_cvc("coverage report --code-base " + quoted(cb) + " --root " + quoted(kFixtures) +
                    " --shards " + quoted(shards) + " --lcov " + quoted(lcov))
                .status,
            0);
  const RunResult summary =
      shell(lcov_tool + " --summary " + quoted(lcov) + " --rc branch_coverage=1");
  EXPECT_EQ(summary.status, 0) << summary.output;
  EXPECT_NE(summary.output.find("lines"), std::string::npos) << summary.output;
  // genhtml reads the sources by the lcov's SF: paths, relative to the root.
  const RunResult html =
      shell("cd " + quoted(kFixtures) + " && " + genhtml + " --quiet --branch-coverage -o " +
            quoted(dir.path / "html") + " " + quoted(lcov));
  EXPECT_EQ(html.status, 0) << html.output;
  EXPECT_TRUE(fs::exists(dir.path / "html" / "index.html")) << html.output;
#endif
}
