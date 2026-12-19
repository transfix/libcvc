/**
 * @file coverage_report.h
 * @brief DSL coverage reports: what DSL text could count, and what the shards say it did, as lcov.
 *
 * The plan is transfix/workstreams `ariadne-coverage/PLAN.md` (ACV, 2.4 and 3.5). A report's
 * denominator is static: every form written, run or not. dsl_model finds it by parsing the text
 * the way a run does (a coverage_registry), so its positions are the keys a run's shard has
 * (coverage_registry::collect). dsl_counts reads a sum's `dsl` layer for one file, and dsl_report
 * puts the two together as lcov counts them: lines (DA), branches (BRDA) and functions (FN, FNDA).
 * `ari coverage report` and `cvc coverage report` use it for the DSL text of .ari documents and
 * for .sx scripts, and dsl_shard is the shard a host writes.
 */
#ifndef CVC_STATE_EXEC_COVERAGE_REPORT_H
#define CVC_STATE_EXEC_COVERAGE_REPORT_H

#include <cstdint>
#include <cvc/state/state_exec/coverage.h>
#include <cvc/state/state_exec/coverage_file.h>
#include <cvc/state/state_exec/parser.h> // text_dialect
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace cvc::state_exec {

/// A position in a file: its line and column, 1-based.
using file_at = std::pair<std::uint32_t, std::uint32_t>;

/// What DSL text written in one file could count: each code form (and macro template), each
/// decision with its arms, and each function with its name, by where each starts in the file.
struct dsl_model {
  std::set<file_at> forms;
  std::map<file_at, std::uint32_t> decisions; ///< how many arms
  std::map<file_at, std::string> functions;   ///< the defun's name, `Class.method`, or `lambda`

  /// Add `text`, written at `origin` (in this model's file) in `dialect` (docs/CLEW.md). False,
  /// adding nothing, when it does not parse, with the parser's message in `error`.
  bool add(const std::string &text, const source_origin &origin, std::string *error = nullptr,
           text_dialect dialect = text_dialect::sexp);
};

/// The `dsl` layer's counts for one file (coverage_registry::collect's records).
struct dsl_counts {
  std::map<file_at, std::uint64_t> forms;             ///< `hits` of code forms, macro templates
  std::map<file_at, std::vector<std::uint64_t>> arms; ///< `branch`: by arm
  std::map<file_at, std::uint64_t> calls;             ///< `function`: `calls`

  /// Add one record of the layer, whose file is this one's.
  void add(const coverage_record_key &key, const std::map<std::string, std::uint64_t> &counters);
};

/// One file's DSL lines, branches and functions, as lcov counts them. A position the shards
/// counted that the model does not have (text that changed since the run) is reported too, so no
/// count is dropped.
struct dsl_lcov {
  /// DA: each line a form starts on, with the most any form starting on it ran.
  std::map<std::uint32_t, std::uint64_t> lines;
  struct branch {
    std::uint32_t line = 0;
    std::vector<std::uint64_t> arms;
    bool reached = false; ///< its form ran (lcov's `-` for each arm when it did not)
  };
  std::vector<branch> branches; ///< BRDA, in position order
  struct function {
    std::uint32_t line = 0;
    std::string name; ///< unique in the file: a name used twice gets `@line:column`
    std::uint64_t calls = 0;
  };
  std::vector<function> functions; ///< FN and FNDA, in position order
};

/// What `model` could count, with what `counts` says ran.
dsl_lcov dsl_report(const dsl_model &model, const dsl_counts &counts);

/// The shard of what `registry` counted (ari-coverage/1, coverage_file.h): `host`, this process,
/// the library's version, the registry's unmapped and anonymous hits, and its `dsl` layer
/// (coverage_registry::collect). Merge what the schedulers counted into the registry first
/// (scheduler::merge_coverage). `cvc exec --coverage` writes one; an Ariadne host's adds its
/// document layers to it.
coverage_file dsl_shard(const coverage_registry &registry, const std::string &host);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_COVERAGE_REPORT_H
