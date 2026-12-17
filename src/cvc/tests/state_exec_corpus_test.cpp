// Parses every DSL script the repo carries (state_exec_corpus/scripts.txt, a frozen snapshot made
// by gen_state_exec_corpus.py) and compares each parse with state_exec_corpus/expected.txt. The
// grammar work (docs/STATE_EXEC_GRAMMAR.md) replaces the parser; this pins how every existing
// script reads, so a change to that is visible in the same PR as an expected.txt diff.
//
// Regenerate expected.txt after an intended change:  CVC_UPDATE_GOLDENS=1 state_exec_corpus_test
//
// It also reads the corpus as clew (docs/CLEW.md) and checks which scripts read differently, and
// checks that each `clew` block in the docs reads as the `lisp` block it is paired with.

#include "state_exec_grammar_dump.h"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iostream>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace fs = std::filesystem;
namespace dump = cvc::state_exec::grammar_dump;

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

// A fenced code block of a Markdown file: its info string ("lisp", "clew") and its text.
struct code_block {
  std::string lang;
  std::string text;
  std::size_t line = 0; // the line of its opening fence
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
// block must read without error.
TEST(StateExecCorpus, EveryClewBlockInTheDocsReadsAsItsLispBlock) {
  const fs::path docs =
      corpus_dir().parent_path().parent_path().parent_path().parent_path() / "docs";
  ASSERT_TRUE(fs::is_directory(docs)) << docs;
  std::size_t pairs = 0;
  for (const auto &entry : fs::recursive_directory_iterator(docs)) {
    if (!entry.is_regular_file() || entry.path().extension() != ".md")
      continue;
    const std::vector<code_block> blocks = code_blocks(read_file(entry.path()));
    for (std::size_t i = 0; i < blocks.size(); ++i) {
      if (blocks[i].lang != "clew")
        continue;
      const std::string where =
          entry.path().filename().string() + ":" + std::to_string(blocks[i].line);
      const std::string clew = dump::dump_all(blocks[i].text, clew_options());
      EXPECT_NE(clew.rfind("!error", 0), 0u) << where << ": " << clew << "\n" << blocks[i].text;
      if (i == 0 || blocks[i - 1].lang != "lisp")
        continue;
      ++pairs;
      EXPECT_EQ(clew, dump::dump_all(blocks[i - 1].text))
          << where << ": the clew block reads differently from the lisp block before it\n--- lisp\n"
          << blocks[i - 1].text << "--- clew\n"
          << blocks[i].text;
    }
  }
  EXPECT_GE(pairs, 6u); // docs/CLEW.md's
}
