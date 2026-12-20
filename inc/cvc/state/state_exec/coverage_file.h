/**
 * @file coverage_file.h
 * @brief The coverage shard file, `ari-coverage/1`: what one program wrote, and the sum of many.
 *
 * The plan is transfix/workstreams `ariadne-coverage/PLAN.md` (ACV, 3.4 and 3.5). Each program
 * that measures coverage (an Ariadne host's app, ari-sandbox, and `cvc exec` once ACV-3 lands)
 * writes one shard per app per OS process at teardown, `<dir>/<host>-<pid>-<seq>.json`. A shard
 * names what it counted by where it is written and what it is, (file, line, column, kind), never
 * by address, so shards from different processes and hosts add up by plain addition.
 *
 * This is the format's core. It knows nothing of Ariadne: a record is a position, a kind and named
 * counters, in a named layer. The layers so far:
 *
 * - `parse` (ACV-4): a document's elements the loader read; counter `parsed`.
 * - `runtime` (ACV-5): what an Ariadne runtime realized (counter `realized`), a UI predicate's
 *   arms (`true`, `false`), and how its programs ended (`runs`, `ok`, `raised`, `killed`,
 *   `parked`).
 * - `dsl` (ACV-2, ACV-3): the state_exec forms, arms and functions that ran. A shard without the
 *   layer did not measure it, which a report says ("not measured", never uncovered).
 *
 * A record credited through program text that is written in more than one place (ACV-D3) is
 * `shared`; a strict report leaves such counts out.
 *
 * ACV-8: a shard may also say which test counted what. Its `tests` hold, for each document test
 * that ran (its document's file and its name), the records of the counts made while it ran, in
 * the same layers. Every such count is in the shard's layers too: the tests break the totals down,
 * and a reader that knows nothing of them reads the same totals. A shard with no tests has no
 * `tests` member.
 */
#ifndef CVC_STATE_EXEC_COVERAGE_FILE_H
#define CVC_STATE_EXEC_COVERAGE_FILE_H

#include <compare>
#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace cvc::state_exec {

/// The format a shard says it is in.
inline constexpr const char *kCoverageFormat = "ari-coverage/1";
/// The environment variable that turns coverage on: the directory shards are written to.
inline constexpr const char *kCoverageEnv = "CVC_ARI_COVERAGE";

/// What a record counts: where it is written, what it is, and whether it was credited through
/// shared text. Two records with the same key add up.
struct coverage_record_key {
  std::string file;         ///< '/'-separated, as the program that counted it named it
  std::uint32_t line = 0;   ///< 1-based
  std::uint32_t column = 0; ///< 1-based, in bytes
  std::string kind;         ///< `widget`, `predicate`, `program`, `block`, ... (the layer's)
  bool shared = false;      ///< credited through text with other origins too (ACV-D3)
  auto operator<=>(const coverage_record_key &) const = default;
  bool operator==(const coverage_record_key &) const = default;
};

/// One record: a key and its named counters.
struct coverage_record {
  coverage_record_key key;
  std::map<std::string, std::uint64_t> counts;
};

/// A test a shard counted on its own (ACV-8): a document test, by its document's file (named as
/// the records name files) and its name.
struct coverage_test_key {
  std::string file;
  std::string name;
  auto operator<=>(const coverage_test_key &) const = default;
  bool operator==(const coverage_test_key &) const = default;
};

/// Records by layer name.
using coverage_layers = std::map<std::string, std::vector<coverage_record>>;

/// One shard: what one app (or one `cvc exec` run) in one OS process counted.
struct coverage_file {
  std::string host;            ///< the program that wrote it: ari, arigl, ari-sandbox, ...
  std::int64_t pid = 0;        ///< its OS process
  std::uint64_t seq = 0;       ///< which of its process's shards (write_shard picks a free one)
  std::string version;         ///< libcvc's version
  std::uint64_t unmapped = 0;  ///< DSL hits on lists no program registered (coverage_registry)
  std::uint64_t anonymous = 0; ///< DSL hits on programs with no origin
  /// The layers it measured, each a list of records. A layer it did not measure is absent.
  coverage_layers layers;
  /// ACV-8: the part of those counts made while each test ran (see the file comment).
  std::map<coverage_test_key, coverage_layers> tests;
};

/// `f` as JSON: its records sorted by key, so the same counts give the same text.
std::string to_json(const coverage_file &f);
/// Read a shard's text. False, with `error`, when it is not an `ari-coverage/1` shard.
bool from_json(std::string_view text, coverage_file &out, std::string *error = nullptr);

/// This OS process's id.
std::int64_t current_pid();

/// Write `f` into `dir` (made when missing) as `<host>-<pid>-<seq>.json`, `seq` the first number
/// from `f.seq` up whose file does not exist yet (it is created exclusively, so two apps of one
/// process never share one). Sets `f.seq`. Returns the file's path, or empty with `error`.
std::string write_shard(const std::string &dir, coverage_file &f, std::string *error = nullptr);

/// The sum of many shards: each layer's counters added by key. Addition does not depend on the
/// order the shards come in.
class coverage_sum {
public:
  using counters = std::map<std::string, std::uint64_t>;
  using layer = std::map<coverage_record_key, counters>;
  using layers = std::map<std::string, layer>;

  void add(const coverage_file &f);

  std::size_t shards() const { return _shards; }
  std::uint64_t unmapped() const { return _unmapped; }
  std::uint64_t anonymous() const { return _anonymous; }
  /// How many shards each host wrote.
  const std::map<std::string, std::size_t> &hosts() const { return _hosts; }
  /// Whether any shard measured `name`.
  bool has_layer(const std::string &name) const { return _layers.count(name) != 0; }
  /// Layer `name` (empty when no shard measured it).
  const layer &get(const std::string &name) const;
  /// One counter of one key (0 when it was never counted).
  std::uint64_t count(const std::string &layer_name, const coverage_record_key &key,
                      const std::string &counter) const;
  /// ACV-8: each test's part of the sum, by layer (coverage_file::tests, added up the same way).
  const std::map<coverage_test_key, layers> &tests() const { return _tests; }
  /// The sum as one shard (host "sum", pid 0), for a report to keep.
  coverage_file as_file() const;

  bool operator==(const coverage_sum &) const = default;

private:
  std::size_t _shards = 0;
  std::uint64_t _unmapped = 0, _anonymous = 0;
  std::map<std::string, std::size_t> _hosts;
  layers _layers;
  std::map<coverage_test_key, layers> _tests;
  layer _none; // what get() gives for a layer no shard measured: always empty
};

/// Every shard in `dir` (`*.json`, not its subdirectories), in file-name order. A file that is not
/// a shard is skipped with a line in `errors`.
std::vector<coverage_file> read_shards(const std::string &dir,
                                       std::vector<std::string> *errors = nullptr);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_COVERAGE_FILE_H
