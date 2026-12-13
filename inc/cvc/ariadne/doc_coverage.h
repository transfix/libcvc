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
 * The runtime layer (realized %), the DSL layer (executed %) and the shard files are later stages
 * (ACV-5, ACV-2, ACV-3).
 */
#ifndef CVC_ARIADNE_DOC_COVERAGE_H
#define CVC_ARIADNE_DOC_COVERAGE_H

#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/coverage.h>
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
};
inline constexpr std::size_t kDocElementKinds = 10;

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

  /// Where the text of the scalar whose node is at (line, column) of `file` starts, and its
  /// style, read from the file (a style it cannot read, as a plain scalar at the node).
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
  std::map<std::string, std::vector<std::size_t>> _lines; // each file's line starts

  cvc::state_exec::source_origin origin_locked(const std::string &file, std::uint32_t line,
                                               std::uint32_t column); // _mutex held
  const std::string *file_text(const std::string &file);              // _mutex held
};

/// What an app's coverage holds (PLAN 3.1, 3.3): the DSL registry and the document table, which
/// registers its DSL scalars with it.
struct coverage_tables {
  cvc::state_exec::coverage_registry dsl;
  doc_coverage doc{&dsl};
};

/// `app`'s coverage tables, or null while coverage is off for it (the default). One look-up of the
/// app's slot: a load makes one, not one per element.
coverage_tables *exec_coverage(cvc::app &app);
/// Turn coverage on for `app`: its tables, made at the first call, the same ones after it. The
/// app owns them; they go with it.
coverage_tables &enable_exec_coverage(cvc::app &app);

// -- The static walk --------------------------------------------------------------------------

/// What census_file found in one file.
struct doc_census {
  std::string file; ///< the file as the loader names it (doc_coverage::normal_file)
  std::vector<doc_element> elements; ///< in file order; `parsed` is 0
  std::vector<doc_scalar> scalars;   ///< in file order, with the file's own text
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
/// (".ari") found by walking `root`, each in the area code_base_area gives it.
std::vector<std::vector<std::string>> code_base_files(const code_base &cb, const std::string &root,
                                                      const std::string &extension = ".ari");

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_DOC_COVERAGE_H
