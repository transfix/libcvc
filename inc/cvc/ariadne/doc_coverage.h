/**
 * @file doc_coverage.h
 * @brief Coverage of .ari documents, parse layer: which of a document's elements the loader read.
 *
 * The plan is transfix/workstreams `ariadne-coverage/PLAN.md` (ACV). This file holds its
 * document layer as far as the loader goes (2.1, 3.3; stage ACV-4):
 *
 * - doc_coverage: the document table. With coverage on, the loader records each element it
 *   consumes (doc_element_kind) by where it is written: its file, line and column. A template's
 *   instance (an include:'s unit, a use:'s prototype) records the template's own position, so a
 *   component instantiated twice is one element parsed twice. Each element's index (1, 2, ...) is
 *   the `origin` the loader puts on the WidgetNode or SceneNode it made, for the runtime layer.
 *   Each DSL scalar the loader reads (a YAML string starting with `(`, the corpus's rule) is
 *   registered with the DSL registry (state_exec/coverage.h) by its text and where its text
 *   starts, so a program the runtime parses from that text is credited there (ACV-D3).
 * - coverage_tables, exec_coverage(app): who owns them. The app does, as its own per-app state
 *   (app::slot): never a static or a thread-local. exec_coverage(app) is null until a host calls
 *   enable_exec_coverage(app); while it is null, the loader records nothing.
 * - census_file: the static walk of one file. It lists every element and DSL scalar of the file
 *   under the loader's own rules, by running the loader over it with every units: template and
 *   every prototypes: entry instantiated once: the units nothing includes and the library entries
 *   nothing imports are counted too, so a file no test loads is in the denominator at 0 %.
 * - write_parse_lcov, code_base: the parse layer as lcov, and the list of files a repository
 *   measures (tools/ari_coverage/code_base.txt in libcvc; each repository supplies its own). Paths
 *   and roots are inputs: nothing here assumes libcvc's layout.
 *
 * The runtime layer (ACV-5; PLAN 2.2, 3.3, 3.5), here too:
 *
 * - What the runtime realized: doc_coverage::realized, by the origin a widget or a scene node
 *   carries; a site (an include:, a use:) realizes its instance with it (realizes()). A UI
 *   predicate's arms (seen truthy, seen falsy), by the widget that has it (predicate_site()). How
 *   each program run ended (ok, raised, killed, parked), by its text, as ACV-D3 credits shared
 *   text.
 * - The shard: coverage_tables::shard() gives the parse and runtime layers as an `ari-coverage/1`
 *   file (state_exec/coverage_file.h), which the app writes into its directory when it is destroyed
 *   (enable_exec_coverage_from_env, CVC_ARI_COVERAGE), with the DSL layer: what the schedulers
 *   bound to the app's registry ran (bind_exec_coverage, and the Runtime's groups and lanes),
 *   credited where each form is written (coverage_registry::collect).
 * - The report: coverage_report() adds the shards up over a code base's census and gives lcov and
 *   a Markdown summary, which `ari coverage report` writes.
 */
#ifndef CVC_ARIADNE_DOC_COVERAGE_H
#define CVC_ARIADNE_DOC_COVERAGE_H

#include <array>
#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/coverage.h>
#include <cvc/state/state_exec/coverage_file.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace cvc {
class app;
}

namespace cvc::ariadne {

/// What a document element is (PLAN 2.1): a YAML node the loader turns into part of the document.
enum class doc_element_kind : std::uint8_t {
  block,      ///< a top-level key of a document, a load: fragment or an import:ed library
  widget,     ///< a widget of any kind (a window, a menu, a menu item, ...)
  include,    ///< an include: site (its unit's widgets are elements of the unit's file)
  load,       ///< a load: site
  mount,      ///< a mounts: slot
  scene_node, ///< a scene node: in scene:, scenes:, assets: or a prototype
  use,        ///< a use: site (its prototype's nodes are elements of the prototype)
  data,       ///< a data: entry
  import,     ///< an import: entry
  function,   ///< a (defun ...) form of a functions: block
  config,     ///< a key of a top-level block that is only settings (meta:, args:, state:, ...)
};
inline constexpr std::size_t kDocElementKinds = 11;

/// Whether the runtime realizes an element of `kind` (PLAN 2.2, ACV-D6): a widget, a site that
/// stands for one (include:, load:, mounts:), a scene node or a use:, a data: entry. The others
/// (blocks, config keys, imports, functions) are covered once a load read them.
bool realizable(doc_element_kind kind);

/// Which UI predicate of a widget (doc_coverage::predicate).
enum class doc_predicate : std::uint8_t { visible_when, enabled_when, disabled_when };

/// How a program run ended (doc_coverage::program_ended).
enum class program_end : std::uint8_t {
  ok,     ///< it finished normally
  raised, ///< an exception nothing caught ended it
  killed, ///< a step, time or memory cap, a syntax error, or a kill ended it
};

/// The name of a kind, as reports and keys spell it.
const char *to_string(doc_element_kind kind);

/// One element: where it is written, and what it is. (file, line, column, kind) is its identity.
struct doc_element {
  std::string file;         ///< the file, '/'-separated, as the loader named it
  std::uint32_t line = 0;   ///< 1-based
  std::uint32_t column = 0; ///< 1-based, in bytes
  doc_element_kind kind = doc_element_kind::block;
  std::string key_path; ///< its YAML key path (`root[3]`, `units.card`); census_file fills it in
  std::uint64_t parsed = 0; ///< how many times the loader read it
};

/// One DSL scalar: a YAML string that starts with `(`, where its node and its text start.
struct doc_scalar {
  std::string file;
  std::uint32_t line = 0;                ///< the scalar's node (its indicator or quote): 1-based
  std::uint32_t column = 0;              ///< 1-based, in bytes
  cvc::state_exec::source_origin origin; ///< where its text starts in the file, and its style
  std::string text;     ///< census_file: the file's own text; the table: the text last read
  std::string key_path; ///< census_file fills it in
  std::uint64_t parsed = 0;
};

/// The document table: what the loader read, by where it is written. Thread-safe: every member
/// takes the table's mutex. Touched only while a document loads (never per frame).
class doc_coverage {
public:
  /// `dsl`: the registry DSL scalars are registered with (null: they are only listed).
  explicit doc_coverage(cvc::state_exec::coverage_registry *dsl = nullptr);
  ~doc_coverage();
  doc_coverage(const doc_coverage &) = delete;
  doc_coverage &operator=(const doc_coverage &) = delete;

  /// The loader read an element: count it. Returns its origin: its index in the table (1, 2,
  /// ...), the same one each time it is read. 0 for an empty file (a document from a string).
  std::uint32_t parsed(std::string_view file, std::uint32_t line, std::uint32_t column,
                       doc_element_kind kind);
  /// The loader read a DSL scalar, whose node is at (line, column) of `file`: list it, and
  /// register `text` with the registry at where the text starts (its style read from the file).
  /// `text` is the text the runtime will run: for a template's instance, with its args in.
  void dsl_scalar(std::string_view file, std::uint32_t line, std::uint32_t column,
                  std::string_view text);
  /// The loader read a (defun ...) form of a functions: block whose scalar node is at (line,
  /// column) of `file`; the form starts `offset` bytes into the scalar's text `scalar`. Counts the
  /// form as a function element (returning its origin) and registers its text where it starts.
  std::uint32_t function_form(std::string_view file, std::uint32_t line, std::uint32_t column,
                              std::string_view scalar, std::size_t offset, std::string_view form);

  /// The scalar whose node is at (line, column) of `file` was written in clew (docs/CLEW.md) and
  /// is read as the s-expressions it reads into: `remap` maps their lists back to its clew lines
  /// (clew_to_sexp). Its text, and each of its function forms, is registered with it from then
  /// on. Before dsl_scalar or function_form is told of the scalar.
  void written_in_clew(std::string_view file, std::uint32_t line, std::uint32_t column,
                       std::vector<cvc::state_exec::text_remap> remap);

  /// Where the text of the scalar whose node is at (line, column) of `file` starts, and its
  /// style, read from the file (a style it cannot read, as a plain scalar at the node). A tag
  /// before the style's indicator (`!clew |`) is passed over.
  cvc::state_exec::source_origin scalar_origin(std::string_view file, std::uint32_t line,
                                               std::uint32_t column);

  /// The element `origin` names (parsed()'s value); an empty one for 0 or one never given.
  doc_element element(std::uint32_t origin) const;
  /// Every element and scalar recorded, in the order first read.
  std::vector<doc_element> elements() const;
  std::vector<doc_scalar> scalars() const;
  std::size_t size() const;
  /// How many times the loader read the element at (file, line, column) of `kind`; 0 if never.
  std::uint64_t count(std::string_view file, std::uint32_t line, std::uint32_t column,
                      doc_element_kind kind) const;

  // -- The runtime layer (ACV-5) --------------------------------------------------------------

  /// The runtime realized the element `origin` (a widget drawn past its visibility gate, a
  /// dialog or menu opened, a scene node built, a data: entry loaded or failed, a mount opened),
  /// and with it what it realizes (realizes()). 0 is no element: nothing is counted.
  void realized(std::uint32_t origin);
  /// The loader made `site` (an include: or use: site, a load: site) into the widget or node
  /// whose own element is `instance`: realizing the site realizes the instance too.
  void realizes(std::uint32_t site, std::uint32_t instance);
  /// The element realizing `site` realizes too (realizes()); 0 for none.
  std::uint32_t instance_of(std::uint32_t site) const;
  /// How many times the element `origin` was realized (counting it through a site too).
  std::uint64_t realized_count(std::uint32_t origin) const;

  /// The widget whose element is `origin` has predicate `which` written at the scalar whose node
  /// is at (line, column) of `file` (an include: site's own, or its unit's).
  void predicate_site(std::uint32_t origin, doc_predicate which, std::string_view file,
                      std::uint32_t line, std::uint32_t column);
  /// The widget whose element is `origin` (or the instance it realizes) evaluated `which` to
  /// `value`. A widget with no such site counts as anonymous.
  void predicate(std::uint32_t origin, doc_predicate which, bool value);
  /// Where a predicate is written: where its scalar's text starts.
  struct predicate_place {
    std::string file;
    std::uint32_t line = 0, column = 0;
    doc_predicate which = doc_predicate::visible_when;
  };
  /// Every place predicate_site() recorded, each once, in (file, line, column) order.
  std::vector<predicate_place> predicate_places() const;

  /// A program whose text is `text` started; then it parked (it was still running at a sweep,
  /// counted once per run by the caller), and it ended. Each is credited to every origin the
  /// registry has for the text (ACV-D3: shared when there are two or more); text with none is
  /// anonymous. `text` is the program's own, without the functions of its scope run ahead of it.
  void program_started(std::string_view text);
  void program_parked(std::string_view text);
  void program_ended(std::string_view text, program_end how);

  /// Runtime counts that found no origin: predicates of widgets with no site, programs whose
  /// text the registry does not know.
  std::uint64_t anonymous() const;

  /// SH17 a program the shell starts in a sandboxed application's own process: the origins
  /// recorded for `text`, as text to send with it (a line each); and, in that process, those
  /// origins recorded for the text again, so what it counts there is counted where it is written.
  std::string origins_text(std::string_view text) const;
  void add_origins_text(std::string_view text, std::string_view origins);

  /// The parse and runtime layers as shard records (coverage_file.h), each keyed by where its
  /// element, predicate or program is written; and (ACV-8) the part of the runtime counts made in
  /// each context the registry put in force (a document test), as that test's runtime layer.
  void collect(cvc::state_exec::coverage_file &out) const;

  cvc::state_exec::coverage_registry *dsl() const { return _dsl; }

  /// A file name as the table keeps it: '/'-separated, lexically normal.
  static std::string normal_file(std::string_view file);

private:
  using key = std::tuple<std::string, std::uint32_t, std::uint32_t, std::uint8_t>;
  mutable std::mutex _mutex;
  cvc::state_exec::coverage_registry *_dsl;
  std::vector<doc_element> _elements; // [origin - 1]
  std::map<key, std::uint32_t> _by_key;
  std::vector<doc_scalar> _scalars;
  std::map<key, std::size_t> _scalar_by_key;
  std::map<std::string, std::string> _files; // the text of each file read (scalar styles)
  // written_in_clew's maps, by the scalar's node: (file, line, column).
  std::map<std::tuple<std::string, std::uint32_t, std::uint32_t>,
           std::vector<cvc::state_exec::text_remap>>
      _clew;
  std::map<std::string, std::vector<std::size_t>> _lines; // each file's line starts

  // The runtime layer: per element (by origin - 1) its realized count and what it realizes; each
  // widget's predicate sites, by (origin, which), where the scalar's text starts; their arms by
  // that position; and program runs by the registry's origin id and whether the text is shared.
  std::vector<std::uint64_t> _realized;
  std::vector<std::uint32_t> _instance;
  using place = std::tuple<std::string, std::uint32_t, std::uint32_t>;
  std::map<std::pair<std::uint32_t, std::uint8_t>, place> _predicate_sites;
  std::map<place, std::array<std::uint64_t, 2>> _predicates; // [0] truthy, [1] falsy
  struct program_counts {
    std::uint64_t runs = 0, ok = 0, raised = 0, killed = 0, parked = 0;
  };
  std::map<std::pair<std::uint32_t, bool>, program_counts> _programs;
  std::uint64_t _anonymous = 0;
  // ACV-8: the part of those counts made in each context (the registry's, in force when they were
  // counted): realized by origin - 1, predicate arms by place, programs as _programs.
  struct context_counts {
    std::map<std::uint32_t, std::uint64_t> realized;
    std::map<place, std::array<std::uint64_t, 2>> predicates;
    std::map<std::pair<std::uint32_t, bool>, program_counts> programs;
  };
  std::map<std::uint32_t, context_counts> _contexts;

  // The context in force: the registry's (0: none, or no registry).
  std::uint32_t context() const;

  void program_event(std::string_view text, int what); // -1 started, -2 parked, else program_end
  // The origins recorded for a program's own text.
  std::vector<std::uint32_t> program_origins(std::string_view text) const;

  cvc::state_exec::source_origin origin_locked(const std::string &file, std::uint32_t line,
                                               std::uint32_t column); // _mutex held
  const std::string *file_text(const std::string &file);              // _mutex held
};

/// What an app's coverage holds (PLAN 3.1, 3.3): the DSL registry and the document table, which
/// registers its DSL scalars with it; and, when the app writes a shard, where and as whom.
struct coverage_tables {
  cvc::state_exec::coverage_registry dsl;
  doc_coverage doc{&dsl};
  std::string shard_dir; ///< where the app writes its shard when it goes; empty: it writes none
  std::string host;      ///< the shard's host (the program's name)
  /// Where the shard goes in place of shard_dir when the app goes: its JSON (coverage_file.h
  /// to_json), false if it could not take it. A confined ari-sandbox sends it to the shell, which
  /// writes it (SH17e: its process may not write a file). Unset: shard_dir's file.
  std::function<bool(const std::string &json)> shard_sink;

  /// The tables as a shard: the parse and runtime layers, the registry's unmapped count, and the
  /// anonymous counts of both. Its pid is this process's.
  cvc::state_exec::coverage_file shard() const;
  /// Write shard() into shard_dir (coverage_file.h write_shard). Empty with `error` when it could
  /// not; empty with no error when shard_dir is empty.
  std::string write_shard(std::string *error = nullptr) const;
};

/// `app`'s coverage tables, or null while coverage is off for it (the default). One look-up of the
/// app's slot: a load makes one, not one per element.
coverage_tables *exec_coverage(cvc::app &app);
/// Turn coverage on for `app`: its tables, made at the first call, the same ones after it. The
/// app owns them; they go with it.
coverage_tables &enable_exec_coverage(cvc::app &app);
/// Count what `app`'s exec scheduler runs into exec_coverage(app)'s DSL registry, until the app
/// stops (its slot then merges and unbinds it, before the registry goes). Call it on the thread
/// that pumps that scheduler, outside a pump: a Runtime's constructor does, and ari-sandbox for its
/// replica. The first call binds it; a later one changes nothing. Null, binding nothing, while
/// coverage is off for `app`.
coverage_tables *bind_exec_coverage(cvc::app &app);
/// Turn coverage on for `app` when the environment asks (CVC_ARI_COVERAGE=<dir>, read here, at
/// most once per app): its tables then write their shard into <dir> as the app goes, named for
/// `host` (empty: this program's file name). Null when the variable is unset or empty and the app
/// has no tables. Every Ariadne host calls it as it makes its runtime (Runtime's constructor) and
/// ari-sandbox for its replica's app; a browser build never does.
coverage_tables *enable_exec_coverage_from_env(cvc::app &app, std::string_view host = {});

/// Set CVC_ARI_COVERAGE to `dir`, made absolute, for this process and those it starts (a
/// sandboxed application's, SH17): what a host's --coverage DIR does, before it makes its app.
/// Returns the absolute directory. An empty `dir` turns it off (for the apps made after).
std::string set_coverage_env(const std::string &dir);

// -- The static walk --------------------------------------------------------------------------

/// What census_file found in one file.
struct doc_census {
  std::string file; ///< the file as the loader names it (doc_coverage::normal_file)
  std::vector<doc_element> elements; ///< in file order; `parsed` is 0
  std::vector<doc_scalar> scalars;   ///< in file order, with the file's own text
  /// Its widgets' predicates (visible_when, enabled_when, disabled_when), in file order.
  std::vector<doc_coverage::predicate_place> predicates;
  /// Positions the loader recorded in this file at which the file has no YAML node of that kind
  /// (`kind line:column`): a disagreement between what the loader records and the file. Empty
  /// when they agree.
  std::vector<std::string> unplaced;
  std::string error; ///< the file could not be read or parsed (nothing else is filled in)
};

/// Every element and DSL scalar of the .ari file `path`, as the loader reads them: the loader runs
/// over it (resolving its imports through `app`, as a load would) with a table of its own, and
/// then instantiates each of the file's units: templates and prototypes: entries once, with the
/// args they declare. A required custom the app lacks does not stop it. Only the file's own
/// elements are returned (an import's are its own file's). Without yaml-cpp, an error.
doc_census census_file(cvc::app &app, const std::string &path);

// -- lcov ---------------------------------------------------------------------------------------

/// How write_parse_lcov names files.
struct lcov_options {
  /// Prefix rewrites, FROM -> TO, the first that matches applied (an installed path to the source
  /// path, or an absolute path to one relative to the repository: {"/abs/repo/", ""}).
  std::vector<std::pair<std::string, std::string>> map;
  std::string test_name; ///< the TN: line (empty: none)
};

/// The parse figures of one file.
struct parse_summary {
  std::size_t lines_found = 0, lines_hit = 0;       ///< lines an element starts on
  std::size_t elements_found = 0, elements_hit = 0; ///< elements
};
/// `census`'s figures, an element counting as hit when `parsed` gives it a count above 0.
parse_summary summarize(const doc_census &census,
                        const std::function<std::uint64_t(const doc_element &)> &parsed);

/// The parse layer of `files` as lcov: for each file, a DA record for each line an element
/// starts on, its count the most any element starting there was read (`parsed`), then LF/LH.
std::string write_parse_lcov(const std::vector<doc_census> &files,
                             const std::function<std::uint64_t(const doc_element &)> &parsed,
                             const lcov_options &options = {});

/// The path `file` is written as under `options.map`.
std::string mapped_path(const std::string &file, const lcov_options &options);

// -- The code base ------------------------------------------------------------------------------

/// The files a repository measures (PLAN 3.5, ACV-D4): areas of files, each gated or reported,
/// and files left out. Read from a text file with one rule a line, `#` starting a comment:
///
///     gate    <area> <glob>   the area's files count toward the gated figure
///     report  <area> <glob>   the area's files are reported, not gated
///     exclude <glob>          no area takes these (test documents)
///
/// A glob is a '/'-separated path relative to the repository root: `**` is any number of
/// directories, `*` and `?` match within a name. A file goes to the first area whose glob
/// matches it, unless an exclude matches it.
struct code_base {
  struct area {
    std::string name;
    bool gated = false;
    std::vector<std::string> globs;
  };
  std::vector<area> areas;
  std::vector<std::string> exclude;
};

/// Parse a code-base file's text. False, with `error` (line and why), when a line is malformed.
bool parse_code_base(std::string_view text, code_base &out, std::string *error = nullptr);
/// Whether `path` ('/'-separated, relative) matches `glob`.
bool glob_match(std::string_view glob, std::string_view path);
/// The area `relative` belongs to (its index in `cb.areas`), or -1.
int code_base_area(const code_base &cb, std::string_view relative);
/// Each area's files under `root`, relative to it and '/'-separated, sorted: `extension`'s files
/// (".ari", or ".sx" and ".clew" for state_exec scripts) found by walking `root`, each in the area
/// code_base_area gives it.
std::vector<std::vector<std::string>> code_base_files(const code_base &cb, const std::string &root,
                                                      const std::string &extension = ".ari");

// -- The report (`ari coverage report`) -------------------------------------------------------

/// How coverage_report reads shards and names files.
struct report_options {
  /// The repository root: the code base's globs are relative to it, and lcov names files relative
  /// to it.
  std::string root;
  /// Rewrites of the files the shards name, FROM -> TO, the first that matches applied, before
  /// they are matched to the code base's (an installed path to the source path). A file still
  /// relative after them is taken relative to `root`.
  std::vector<std::pair<std::string, std::string>> map;
  /// ACV-D3: a count credited through text written in more than one place does not count.
  bool strict = false;
  std::string test_name; ///< lcov's TN:
};

/// One file's figures (PLAN 2.4).
struct file_figures {
  std::string file; ///< relative to the root, '/'-separated
  std::string area;
  bool gated = false;
  std::size_t elements = 0, parsed = 0;             ///< parsed %: elements the loader read
  std::size_t realizable = 0, realized = 0;         ///< realized %: realizable elements realized
  std::size_t lines = 0, lines_hit = 0;             ///< document %: the lcov DA lines
  std::size_t dsl_lines = 0;                        ///< lines a DSL code form starts on
  bool dsl_measured = false;                        ///< whether any shard has the DSL layer
  std::size_t branches = 0, branches_hit = 0;       ///< UI predicate and DSL decision arms (BRDA)
  std::size_t functions = 0, functions_hit = 0;     ///< DSL functions (FN; called: FNDA above 0)
  std::size_t programs = 0, programs_run = 0;       ///< document programs (FN, FNDA above 0)
  std::uint64_t raised = 0, killed = 0, parked = 0; ///< how its program runs ended
  std::string error;                                ///< the census could not read it
};

/// A report over a code base.
struct coverage_report_result {
  std::vector<file_figures> files; ///< every code-base file, in area then path order
  std::string lcov;
  std::string summary; ///< Markdown: the figures per area and per file
  std::size_t shards = 0;
  std::uint64_t unmapped = 0, anonymous = 0;
  std::size_t tests = 0; ///< ACV-8: the tests the shards counted on their own (each an lcov TN)
  std::vector<std::string> warnings; ///< files the census could not read, shard files unmatched
};

/// The coverage of `cb`'s files under `opts.root`, from the shards added up in `sum`, each file
/// walked statically (census_file, through `app` for its imports) so a file no run loaded is in
/// the denominator at 0 %. A line is covered by the strongest rule for what starts on it (PLAN
/// 2.4): a DSL form when the DSL layer was measured (else the line is "not measured", with no DA
/// record), else a realizable element realized, else an element read. Predicates are BRDA records
/// (truthy, falsy) and document programs FN records named by their key path.
///
/// ACV-8: when the shards counted tests on their own (`ari test` with coverage), each file has a
/// record under `opts.test_name` for what ran outside every test (every line, branch and function,
/// at 0 when nothing ran it), then one per test that ran any of it, under the test's own name
/// (`<document>__<test>`, characters other than [A-Za-z0-9_] as '_'), with only what it ran. lcov
/// adds a file's records up: what is hit, and so every figure, is as in a report without tests (a
/// line's count can differ, each record taking its line's strongest rule from its own counts), and
/// genhtml's --show-details lists the tests that ran each line.
coverage_report_result coverage_report(cvc::app &app, const code_base &cb,
                                       const cvc::state_exec::coverage_sum &sum,
                                       const report_options &opts);

/// `<program> coverage report ...`: `ari coverage` and `cvc coverage` (ACV-3), with `args` the
/// arguments after `coverage`. The shards in a directory added up over a code base's .ari
/// documents and .sx scripts (coverage_report), written as lcov and a Markdown summary. Exits 0,
/// 1 when it failed, 2 for a bad command line.
int coverage_command(const std::vector<std::string> &args, const std::string &program);

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_DOC_COVERAGE_H
