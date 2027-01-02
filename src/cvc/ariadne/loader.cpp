// Ariadne — the .ari YAML loader (see the header). Parses a .ari document into a
// cvc::ariadne Widget tree. Pure libcvc: it produces the backend-neutral tree,
// unaware of any UI toolkit. Optional yaml-cpp dependency — when libcvc is built
// without it (CVC_ARIADNE_HAVE_YAML undefined), load_* return an error and
// have_yaml() is false, so the rest of Ariadne still builds and runs.
//
// Slice 2 adds the meta block (§3.1a): document provenance and the min_libcvc
// LOAD GATE (checked first — a document that needs a newer libcvc fails to load
// rather than half-rendering), plus semantic validation surfaced as warnings.

#include "heatmap_emit.h"

#include <algorithm>
#include <atomic> // set_test_run's flag
#include <cctype>
#include <charconv> // from_chars: a test's max_steps:
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/appearance.h> // appearance: (ARIADNE_THEMES.md 4.1)
#include <cvc/ariadne/ariadne.h>    // has_widget_type (custom-widget load-time check)
#include <cvc/ariadne/color_value.h>
#include <cvc/ariadne/doc_coverage.h> // ACV-4 what a load read, with coverage on
#include <cvc/ariadne/fmt.h> // kClewProgramBlocks, for_each_clew_handler: what dsl: clew makes clew
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/main_window.h> // main_window: (ARIADNE_SHELL.md 4.14)
#include <cvc/ariadne/media.h>       // §5.11 image: fit / shape / URI src
#include <cvc/ariadne/mount_scene.h> // ARIADNE_SHELL.md 4.3 a mount's scene and datasets
#include <cvc/ariadne/requires.h>    // free_heads: a granted function brings the ones it calls
#include <cvc/ariadne/sandbox.h>     // ARIADNE_SHELL.md 4.12 what a sandboxed mount may read (SH12)
#include <cvc/ariadne/saved_settings.h> // saved: (ARIADNE_SHELL.md 4.13)
#include <cvc/ariadne/uri.h>            // §12/§13 import: resolve library URIs (file/state/http)
#include <cvc/core/app.h>               // app.slot: the app's block parsers
#include <cvc/core/config.h>            // CVC_VERSION_STRING (generated from project(VERSION))
#include <cvc/core/sim_tick.h>          // sim_rate_valid: scene: clock: hz
// §12 channel lint: parse a script (parser.h) and walk its value_t / symbol / list_ptr AST
// (types.h) for the static msg-* channel references.
#include <cvc/state/state_exec/builtins.h>     // literal_state_path: a channel written @chan
#include <cvc/state/state_exec/channel_flow.h> // IO-1: a channels: entry's capacity and full
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/printer.h> // clew_to_sexp: a document's clew fields
#include <cvc/state/state_exec/stdio_binding.h> // IO-2: the reserved stdio names
#include <cvc/state/state_exec/types.h>
#include <cvc/tf/model.h> // tf_editor presets + the scene transfer_function: model
#include <cvc/tf/vinay.h> // the scene transfer_function: vinay: import
#include <filesystem>     // §12 import: dirname of a resolved library for nested bases
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#ifdef CVC_ARIADNE_HAVE_YAML
#include <yaml-cpp/yaml.h>
#endif

#ifdef CVC_ARIADNE_HAVE_JSONSCHEMA
#include <nlohmann/json-schema.hpp> // pulls in <nlohmann/json.hpp>
#endif

namespace cvc {
namespace ariadne {

// ---- version helpers (available in both builds; no yaml needed) -------------

namespace {
std::vector<int> parse_semver(const std::string &v) {
  std::vector<int> out;
  std::string cur;
  for (char c : v) {
    if (c == '-' || c == '+')
      break; // drop any pre-release / build metadata
    if (c == '.') {
      out.push_back(cur.empty() ? 0 : std::atoi(cur.c_str()));
      cur.clear();
    } else if (c >= '0' && c <= '9') {
      cur += c;
    } else if (c == ' ' || c == 'v' || c == 'V') {
      continue; // tolerate a leading 'v' / stray spaces
    } else {
      break; // a non-numeric component ends the version
    }
  }
  if (!cur.empty())
    out.push_back(std::atoi(cur.c_str()));
  return out;
}
} // namespace

bool version_at_least(const std::string &have, const std::string &need) {
  const std::vector<int> h = parse_semver(have), n = parse_semver(need);
  for (std::size_t i = 0; i < 3; ++i) {
    const int hi = i < h.size() ? h[i] : 0;
    const int ni = i < n.size() ? n[i] : 0;
    if (hi != ni)
      return hi > ni;
  }
  return true; // equal → satisfies ">="
}

std::string libcvc_version() { return CVC_VERSION_STRING; }

// ---- custom top-level block registry (both builds; no yaml needed) ----------

namespace {
// An app's custom top-level block parsers (register_ari_block).
struct block_table {
  static constexpr const char *app_slot = "cvc.ariadne.ari-blocks";
  std::mutex m;
  std::map<std::string, AriBlockParser> parsers;
};
// The top-level keys the loader reads itself (builtin_ari_blocks).
constexpr const char *kBuiltinBlocks[] = {
    "meta",         "menubar",   "windows",      "overlays",      "root",          "children",
    "scene",        "customs",   "init",         "on_tick",       "on_key",        "on_pointer",
    "on_signal",    "units",     "import",       "channels",      "lint",          "args",
    "requires",     "keys",      "windows_menu", "tests",         "functions",     "data",
    "assets",       "scenes",    "clock",        "menu_collapse", "notifications", "prototypes",
    "context_menu", "state",     "main_window",  "front",         "contributes",   "shares",
    "saved",        "app_menus", "dsl",          "theme",         "appearance",    "target"};
bool is_builtin_block(const std::string &k) {
  for (const char *b : kBuiltinBlocks)
    if (k == b)
      return true;
  return false;
}
// The parser `app` has for block `key`, or none.
AriBlockParser find_ari_block(cvc::app &app, const std::string &key) {
  block_table &t = app.slot<block_table>();
  std::lock_guard<std::mutex> lock(t.m);
  auto it = t.parsers.find(key);
  return it != t.parsers.end() ? it->second : AriBlockParser{};
}
} // namespace

void register_ari_block(cvc::app &app, const std::string &key, AriBlockParser parse) {
  if (!parse || is_builtin_block(key)) // built-ins own their own dispatch
    return;
  block_table &t = app.slot<block_table>();
  std::lock_guard<std::mutex> lock(t.m);
  t.parsers[key] = std::move(parse);
}

bool has_ari_block(cvc::app &app, const std::string &key) {
  return static_cast<bool>(find_ari_block(app, key));
}

std::vector<std::string> builtin_ari_blocks() {
  return std::vector<std::string>(std::begin(kBuiltinBlocks), std::end(kBuiltinBlocks));
}

namespace {
// The scene node types the loader and cvcGL build themselves (builtin_scene_node_types).
constexpr const char *kBuiltinSceneNodeTypes[] = {"geometry", "volume", "volren", "volslice",
                                                  "group"};
bool is_builtin_scene_node_type(const std::string &type) {
  for (const char *t : kBuiltinSceneNodeTypes)
    if (type == t)
      return true;
  return false;
}
} // namespace

std::vector<std::string> builtin_scene_node_types() {
  return std::vector<std::string>(std::begin(kBuiltinSceneNodeTypes),
                                  std::end(kBuiltinSceneNodeTypes));
}

// ---- the .ari schema (docs/ARIADNE.md §14) ----------------------------------
// src/cvc/ariadne/schema/ari.v1.schema.json, compiled in by CMake/CvcEmbedText.cmake.
namespace detail {
extern const unsigned char ari_schema_text[];
extern const std::size_t ari_schema_text_size;
} // namespace detail

std::string ari_schema_json() {
  return std::string(reinterpret_cast<const char *>(detail::ari_schema_text),
                     detail::ari_schema_text_size);
}

// ---- §14.5 custom types' schemas ----------------------------------------------------------------
namespace {
// An app's custom schemas (register_custom_schema), by kind and name, as registered; and how many
// registrations there have been, which a compiled check compares to know it is stale.
struct custom_schema_table {
  static constexpr const char *app_slot = "cvc.ariadne.custom-schemas";
  std::mutex m;
  std::map<std::pair<CustomSchemaKind, std::string>, std::string> schemas;
  std::uint64_t generation = 0;
};

bool custom_schema_name_ok(const std::string &name) {
  if (name.empty())
    return false;
  for (const char c : name)
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-' && c != '.')
      return false;
  return true;
}

#ifdef CVC_ARIADNE_HAVE_JSONSCHEMA
using sjson = nlohmann::json;

// "^(a|b|c)$": a pattern that takes exactly the keys of `props`.
std::string names_pattern(const sjson &props) {
  std::string out;
  for (const auto &kv : props.items())
    out += (out.empty() ? "" : "|") + kv.key();
  return "^(" + out + ")$";
}

// A custom widget or node type's entry: its own keys (`own`), the shared ones (`$defs/<shared>`,
// by reference for their values and by the pattern of their names; none when `shared` is empty),
// x- keys, and closed unless `own` says otherwise: the shape every w_<type>, n_<type> and
// p_<generator> of the schema has.
sjson custom_entry(sjson own, const std::string &shared, const sjson &defs) {
  own["type"] = "object";
  if (!shared.empty()) {
    sjson all = sjson::array({{{"$ref", "#/$defs/" + shared}}});
    if (own.contains("allOf") && own["allOf"].is_array())
      for (sjson &e : own["allOf"])
        all.push_back(std::move(e));
    own["allOf"] = std::move(all);
  }
  if (!own.contains("patternProperties") || !own["patternProperties"].is_object())
    own["patternProperties"] = sjson::object();
  if (!shared.empty())
    own["patternProperties"][names_pattern(defs.at(shared).at("properties"))] = true;
  own["patternProperties"]["^x-"] = true;
  if (!own.contains("additionalProperties"))
    own["additionalProperties"] = false;
  return own;
}

// `entry` as $defs/<def>, the entry of `name` in the dispatch $defs/<dispatch>: an allOf of
// {if: <key> is <name>, then: ...} cases, the last the open fallback for every other name (its
// if: <key> is none of them). `then` is what the case holds the map to. A name the schema has a
// case for keeps its case, which now names this entry.
void add_case(sjson &defs, const std::string &dispatch, const std::string &key,
              const std::string &def, const std::string &name, sjson entry, sjson then) {
  defs[def] = std::move(entry);
  sjson &cases = defs.at(dispatch).at("allOf");
  for (const sjson &c : cases)
    if (c.value(sjson::json_pointer("/if/properties/" + key + "/const"), std::string()) == name)
      return;
  cases.insert(cases.end() - 1,
               sjson{{"if", {{"required", {key}}, {"properties", {{key, {{"const", name}}}}}}},
                     {"then", std::move(then)}});
  cases.back().at("if").at("properties").at(key).at("not").at("enum").push_back(name);
}

// The schema `app` checks with: the .ari schema and its custom schemas. `generation` (if given)
// gets the count of registrations it holds.
sjson effective_schema(cvc::app &app, std::uint64_t *generation) {
  sjson root = sjson::parse(ari_schema_json());
  custom_schema_table &t = app.slot<custom_schema_table>();
  std::lock_guard<std::mutex> lock(t.m);
  if (generation)
    *generation = t.generation;
  sjson &defs = root.at("$defs");
  for (const auto &kv : t.schemas) {
    sjson own = sjson::parse(kv.second); // it parsed when it was registered
    const std::string &name = kv.first.second;
    switch (kv.first.first) {
    case CustomSchemaKind::Widget:
      add_case(defs, "custom_widget", "type", "w_" + name, name,
               custom_entry(std::move(own), "widget_common", defs),
               {{"$ref", "#/$defs/w_" + name}});
      break;
    case CustomSchemaKind::Node:
      add_case(defs, "node_typed", "type", "n_" + name, name,
               custom_entry(std::move(own), "node_custom", defs), {{"$ref", "#/$defs/n_" + name}});
      break;
    case CustomSchemaKind::Generator:
      add_case(defs, "data_generate", "generate", "p_" + name, name,
               custom_entry(std::move(own), "", defs),
               {{"properties", {{"params", {{"$ref", "#/$defs/p_" + name}}}}}});
      break;
    case CustomSchemaKind::Block:
      defs.at("document").at("properties")[name] = std::move(own);
      break;
    }
  }
  return root;
}

std::uint64_t custom_schema_generation(cvc::app &app) {
  custom_schema_table &t = app.slot<custom_schema_table>();
  std::lock_guard<std::mutex> lock(t.m);
  return t.generation;
}
#endif // CVC_ARIADNE_HAVE_JSONSCHEMA
} // namespace

std::string register_custom_schema(cvc::app &app, CustomSchemaKind kind, const std::string &name,
                                   const std::string &schema_json) {
  using Kind = CustomSchemaKind;
  if (!custom_schema_name_ok(name))
    return "'" + name + "' is not a type name (letters, digits, '_', '-' and '.')";
  if ((kind == Kind::Widget && is_builtin_widget_type(name)) ||
      (kind == Kind::Node && is_builtin_scene_node_type(name)) ||
      (kind == Kind::Block && is_builtin_block(name)))
    return "'" + name + "' is built in: its schema is the .ari schema's own";
#ifdef CVC_ARIADNE_HAVE_JSONSCHEMA
  try {
    const sjson s = sjson::parse(schema_json);
    if (!s.is_object())
      return "the schema is not a JSON object";
    if (kind != Kind::Block && s.contains("properties") && !s["properties"].is_object())
      return "the schema's properties is not an object";
  } catch (const std::exception &e) {
    return std::string("the schema does not parse: ") + e.what();
  }
#endif
  custom_schema_table &t = app.slot<custom_schema_table>();
  std::lock_guard<std::mutex> lock(t.m);
  t.schemas[{kind, name}] = schema_json;
  ++t.generation;
  return std::string();
}

bool has_custom_schema(cvc::app &app, CustomSchemaKind kind, const std::string &name) {
  custom_schema_table &t = app.slot<custom_schema_table>();
  std::lock_guard<std::mutex> lock(t.m);
  return t.schemas.count({kind, name}) != 0;
}

std::string ari_schema_json(cvc::app &app) {
#ifdef CVC_ARIADNE_HAVE_JSONSCHEMA
  if (custom_schema_generation(app) != 0)
    return effective_schema(app, nullptr).dump(2) + "\n";
#else
  (void)app;
#endif
  return ari_schema_json();
}

std::string SchemaIssue::text() const {
  std::string out = source;
  if (!out.empty() && line > 0)
    out += ":" + std::to_string(line) + (column > 0 ? ":" + std::to_string(column) : "");
  else if (out.empty() && line > 0)
    out = "line " + std::to_string(line) + (column > 0 ? ":" + std::to_string(column) : "");
  for (const std::string *part : {&context, &pointer})
    if (!part->empty())
      out += (out.empty() ? "" : ": ") + *part;
  return out + (out.empty() ? "" : ": ") + message;
}

bool have_jsonschema() {
#ifdef CVC_ARIADNE_HAVE_JSONSCHEMA
  return true;
#else
  return false;
#endif
}

// §12.5: a file's mtime as an int64 (implementation-defined ticks — only equality/inequality is
// meaningful), or 0 when the file is missing/unreadable. Always available (no yaml needed).
std::int64_t file_mtime(const std::string &path) {
  std::error_code ec;
  const std::filesystem::file_time_type t = std::filesystem::last_write_time(path, ec);
  return ec ? 0 : static_cast<std::int64_t>(t.time_since_epoch().count());
}

// §12.5 hot-reload polling — see loader.h. Always available (no yaml needed): compares each
// source's on-disk mtime to a caller-held stamp. First sight of a path records its stamp and is
// NOT a change (the caller just loaded it — or, when `stamps` is seeded with LoadResult::
// source_stamps, a difference from the load-time stamp IS caught); a later differing mtime is a
// change. A missing/unreadable file is skipped (a mid-write flicker must not thrash a reload).
// Prunes stamps for paths no longer in `sources` so the map stays bounded and a re-added path is
// re-baselined. Never throws.
bool sources_changed(const std::vector<std::string> &sources,
                     std::map<std::string, std::int64_t> &stamps) {
  bool changed = false;
  for (const std::string &p : sources) {
    const std::int64_t mtime = file_mtime(p);
    if (mtime == 0)
      continue; // missing/unreadable -> treat as unchanged
    const auto it = stamps.find(p);
    if (it == stamps.end())
      stamps.emplace(p, mtime); // baseline; not a change
    else if (it->second != mtime) {
      it->second = mtime;
      changed = true;
    }
  }
  // Prune stamps for sources that dropped out of the graph (bounds growth; re-baselines a path
  // that later returns). Walk whenever there are stamps — NOT gated on size, because a live source
  // that is missing/unreadable this poll is skipped above (never stamped) yet still occupies a
  // `sources` slot, so a size comparison can hide a genuinely-stale entry.
  if (!stamps.empty()) {
    const std::set<std::string> live(sources.begin(), sources.end());
    for (auto it = stamps.begin(); it != stamps.end();)
      it = live.count(it->first) ? std::next(it) : stamps.erase(it);
  }
  return changed;
}

namespace {
// The widget types the loader builds itself (each is a .ari key: `slider_int: Speed`). Anything
// else is a custom type, drawn by register_widget_type / a backend-native widget.
// ORDER MATTERS: the short-form dispatch (widget_type) takes the FIRST of these present as a key,
// so color comes last — a tf_editor's own config may carry a `color:` node list, and a text, radio,
// button or menu item a `color:` of its own (§5.26) — and progress and plot precede overlay, their
// caption. A chart's keys name no widget type, nor do a heatmap's, a canvas's, a settings editor's,
// a table's or a tree's.
constexpr const char *kBuiltinWidgetTypes[] = {
    "group",        "menubar",      "menu",         "menu_item",   "window",    "progress",
    "plot",         "chart",        "settings",     "overlay",     "panel",     "text",
    "checkbox",     "slider_int",   "slider_float", "combo",       "radio",     "radio_row",
    "input_text",   "input_int",    "tf_editor",    "image",       "button",    "separator",
    "windows_menu", "spinner",      "video",        "audio",       "text_view", "message_input",
    "tray_icon",    "tabs",         "list",         "heatmap",     "canvas",    "table",
    "tree",         "app_settings", "message_box",  "file_dialog", "color",     "app_menus",
    "app_menu"};
} // namespace

bool is_builtin_widget_type(const std::string &type) {
  for (const char *k : kBuiltinWidgetTypes)
    if (type == k)
      return true;
  return false;
}

std::vector<std::string> builtin_widget_types() {
  return std::vector<std::string>(std::begin(kBuiltinWidgetTypes), std::end(kBuiltinWidgetTypes));
}

namespace {
// §13 whether the app runs documents' tests: the app's own (app::slot), off until DocumentTest
// turns it on.
struct test_run_slot {
  static constexpr const char *app_slot = "cvc.ariadne.test-run";
  std::atomic<bool> on{false};
};
} // namespace

void set_test_run(cvc::app &app, bool on) {
  app.slot<test_run_slot>().on.store(on, std::memory_order_release);
}

bool test_run(cvc::app &app) {
  return app.slot<test_run_slot>().on.load(std::memory_order_acquire);
}

#ifdef CVC_ARIADNE_HAVE_YAML

namespace {

// Not inlined into its caller: the parse goes down the document a level at a time (parse_seq,
// parse_widget, parse_widget_impl, the kind's own parse), and MSVC gives a function one frame for
// every branch's locals, a Widget about 3 KB of them. So what a level does besides going down
// goes in a function of its own, and the frames on the way down stay small (§6.7).
#if defined(_MSC_VER)
#define CVC_ARI_NOINLINE __declspec(noinline)
#else
#define CVC_ARI_NOINLINE __attribute__((noinline))
#endif

struct Ctx;

// §6.7 how deep the parse is: the widgets being parsed, outermost first, each with the Ctx it is
// parsed in (a load:'s fragment has its own), across the whole document. An include: or load:
// entry is a level of its own, and the unit's or fragment's widgets go on below it. One for a
// load, shared with its fragments' sub-Ctxs like mount_count. The first widget past `limit` is
// refused: the parse stops, and the load fails with `error`, at `source`:`line`:`column`.
struct Nesting {
  struct Level {
    const YAML::Node *node;
    const Ctx *ctx;
  };
  std::size_t limit = kMaxNesting;
  std::vector<Level> path;
  bool refused = false;
  std::string error, source;
  int line = 0, column = 0;
};

// ACV-4 coverage (doc_coverage.h): what a load with coverage on records into, one for the whole
// load, which its Ctxs (a load: fragment's too) point at. A clone (an include:'s unit, a use:'s
// prototype, a slot's widgets) has no positions of its own: `clones` holds each of its nodes with
// the position of the node it was cloned from (cov_cloned), while the clone is parsed.
struct CovLoad {
  doc_coverage *table = nullptr;
  bool census = false; // census_file's: a required custom the app lacks does not stop the load
  struct cloned {
    YAML::Node node;
    std::string file;
    std::uint32_t line = 0, column = 0;
  };
  std::vector<cloned> clones;
};

struct Ctx {
  // The app whose registries the document is checked against: its widget types, .ari blocks and
  // data decoders. Set by load_node; a sub-Ctx carries it.
  cvc::app *app = nullptr;

  std::vector<std::string> warnings;
  void warn(std::string m) { warnings.push_back(std::move(m)); }

  // §12 modularization: in-document reusable widget templates (the `units:` block), stored as
  // raw YAML; an `include:` clones the template, substitutes its args (`{name}` tokens) into
  // the cloned scalar values, and parses it. `expanding` holds the unit names currently on the
  // expansion stack — refusing to re-enter one catches BOTH direct/indirect recursion (a→b→a)
  // AND a fan-out bomb (a unit including itself N times), where a mere depth cap would let the
  // count explode exponentially.
  std::map<std::string, YAML::Node> units;
  std::set<std::string> expanding;

  // The document's `prototypes:`, scene-node templates stored raw like units, which a node's
  // `use:` instantiates (expand_use). `using_protos` is their expansion stack (a cycle guard, as
  // `expanding` is for units). `proto_assets` are the hidden assets the instances' meshes share,
  // id -> the part's { source, fit }, in the order first used: the load adds them to every
  // scene's assets.
  std::map<std::string, YAML::Node> prototypes;
  std::set<std::string> using_protos;
  std::vector<std::pair<std::string, YAML::Node>> proto_assets;
  // §14 the expansions already checked against the schema: a prototype's name and its args.
  std::set<std::string> checked_uses;

  // §12 cross-file libraries: `import:` merges another .ari file's units in. base_dir is the
  // importing file's directory (relative imports resolve against it; empty for load_string).
  // imported holds the canonical paths already pulled in — dedup + cycle guard (a → b → a).
  std::string base_dir;
  std::set<std::string> imported;

  // §12 module mounts: `load:` mounts a fragment as an ISOLATED sub-module (its own units, its
  // own chroot sub-prefix). `mounting` is the resolved-URI stack — refusing a canonical already
  // on it stops a mount cycle (a→b→a) and, with a depth cap, a runaway chain. `mount_ids` are
  // the mount ids (`as:`) already used AT THIS level, so a default/duplicate id is disambiguated
  // rather than colliding two fragments onto one sub-prefix. `mount_count` is a document-wide
  // SHARED total-mount counter (the depth cap alone lets a branching graph fan out K^depth, since
  // the cycle guard only blocks re-mounting an ANCESTOR, not sibling reuse) — a fresh sub-Ctx
  // copies the shared_ptr, so the count aggregates across the whole mount graph.
  std::set<std::string> mounting;
  std::set<std::string> mount_ids;
  std::shared_ptr<int> mount_count;

  // §6.7 how deep the parse is, shared across the mount graph like mount_count.
  std::shared_ptr<Nesting> nesting;

  // §12.5 hot-reload: the local FILE paths read across this document's whole import/mount graph,
  // shared (like mount_count) so a fresh sub-Ctx contributes to the one list. Copied into
  // LoadResult::sources for a host to watch. state/http canonicals are skipped (not watchable).
  // source_stamps captures each file's mtime AT READ TIME (paired with sources) -> LoadResult, so
  // a host can seed the change-poll baseline with load-time values.
  std::shared_ptr<std::vector<std::string>> sources;
  std::shared_ptr<std::map<std::string, std::int64_t>> source_stamps;

  // §6.6 functions: the functions this scope's programs can call, in definition order: imported,
  // then the document's own; in a module, granted by its mount, then its own. `granted` names
  // the ones its mount granted, so a module that redefines one is told.
  std::vector<FunctionDef> functions;
  std::set<std::string> granted;

  // ARIADNE_SHELL.md 4.5 what the document being parsed holds: its mount's grants (null: it is the
  // outermost document, alone), which bound what its own load:s grant theirs. A sub-Ctx gets its
  // fragment's (open_mount), and `asks` its fragment's requires:, parsed once there.
  std::shared_ptr<const MountGrants> held;
  std::vector<HostRequirement> asks;
  // load_mount's: what a mounts: entry grants and the argv it passes, in place of the site's own
  // grants:/deny: and argv: keys. Read for the top site alone; a sub-Ctx never has them.
  const GrantSet *site_grants = nullptr;
  const std::vector<std::string> *site_argv = nullptr;
  // load_mount's: the fragment opens as a mounts: entry, an application, so its relay: block is
  // carried for the host to join (transfix/libcvc#1683), and its saved: keys for the host to keep
  // (#2030). Read for the top site alone.
  bool site_is_app = false;
  // ARIADNE_SHELL.md 4.12 (SH12) who a mounts: entry's document runs as, when that is sandboxed:
  // every document, import and colour table it reads must be one sandbox_uri_refusal allows, and
  // a python: block in any of its fragments refuses it. Null: trusted, as before. A sub-Ctx keeps
  // it: what a sandboxed document loads runs as it does.
  std::shared_ptr<const ScopePrincipal> sandbox;
  // load_mount's: who the document holding the slot runs as, when its caller says (MountRequest::
  // parent_principal), for a test suite's target (docs/ARIADNE.md §13, read_suite_target). Read for
  // the top site alone.
  std::shared_ptr<const ScopePrincipal> mount_parent;

  // §14 the .ari schema: the file being parsed (SchemaIssue::source; "" for a string), and the
  // issues found across the whole import/mount graph — shared, like `sources`, so a sub-Ctx adds
  // to the one list. Null when nothing is checked (no validator in this build).
  std::string source;
  std::shared_ptr<std::vector<SchemaIssue>> schema_issues;
  // The file each unit came from (its library's, or this document's), for its include:s' issues.
  std::map<std::string, std::string> unit_sources;

  // ACV-4 coverage: what the load records, shared by its Ctxs. Null with coverage off: then the
  // loader records nothing.
  CovLoad *cov = nullptr;

  // docs/CLEW.md the code in a document's tests that read_clew_fields read from clew, each node
  // with its text as written, so a failed step is named as it is written (parse_tests).
  std::vector<std::pair<YAML::Node, std::string>> clew_test_code;
};

// §12.5: record a resolved FILE canonical for hot-reload watching — skip a state/http canonical
// (has "://", not file-watchable) and dedup. Shared across the whole import/mount graph.
void note_source(Ctx &ctx, const std::string &canonical) {
  if (!ctx.sources || canonical.empty() || canonical.find("://") != std::string::npos)
    return;
  std::vector<std::string> &v = *ctx.sources;
  if (std::find(v.begin(), v.end(), canonical) == v.end()) {
    v.push_back(canonical);
    if (ctx.source_stamps) // stamp its mtime at read time for the hot-reload baseline
      (*ctx.source_stamps)[canonical] = file_mtime(canonical);
  }
}

// The resolver, as the document being parsed may use it: a sandboxed mount's (Ctx::sandbox) URI is
// refused, naming why, before a byte of it is read when the sandbox does not let it read it
// (ARIADNE_SHELL.md 4.12, SH12).
UriResult resolve_for(const Ctx &ctx, const std::string &uri, const std::string &base) {
  if (ctx.sandbox)
    if (std::string why = sandbox_uri_refusal(*ctx.sandbox, uri, base); !why.empty()) {
      UriResult r;
      r.error = std::move(why);
      return r;
    }
  return resolve(*ctx.app, uri, base);
}

// ---- ACV-4 coverage: what the loader read (doc_coverage.h) ------------------------------------
// Each hook below runs only with Ctx::cov set: a load with coverage off does none of it.

// A YAML string the corpus counts as DSL: its first character that is not white space or in a `;`
// comment is `(`. A program may open with comment lines (ACV-9: 4.0.19 left such a program out of
// the census, so its runs counted for none), as coverage_registry::add_text trims them.
bool is_dsl_text(const std::string &s) {
  for (std::size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (c == ';')
      while (i + 1 < s.size() && s[i + 1] != '\n')
        ++i;
    else if (!std::isspace(static_cast<unsigned char>(c)))
      return c == '(';
  }
  return false;
}

// Where `n` is written: its file and 1-based line and column, or no file when it has no position
// (a node the loader made). A clone's node has the position of the node it was cloned from; any
// other is at its mark in `file`, the file being parsed.
struct CovAt {
  const std::string *file = nullptr;
  std::uint32_t line = 0, column = 0;
};
CovAt cov_at(const Ctx &ctx, const YAML::Node &n, const std::string &file) {
  if (!n.IsDefined())
    return {};
  for (auto it = ctx.cov->clones.rbegin(); it != ctx.cov->clones.rend(); ++it)
    if (it->node.is(n))
      return {&it->file, it->line, it->column};
  // YAML::Clone marks each node of a clone (0, 0, 0); a node the loader made has no mark.
  const YAML::Mark m = n.Mark();
  if (file.empty() || m.is_null() || (m.pos == 0 && m.line == 0 && m.column == 0))
    return {};
  return {&file, static_cast<std::uint32_t>(m.line) + 1, static_cast<std::uint32_t>(m.column) + 1};
}

// Count the element `n` (a `kind`) as read, in `file` (null: the file being parsed). Its origin
// (doc_coverage::parsed), 0 when it has no position.
std::uint32_t cov_parsed(const Ctx &ctx, const YAML::Node &n, doc_element_kind kind,
                         const std::string *file = nullptr) {
  const CovAt at = cov_at(ctx, n, file ? *file : ctx.source);
  return at.file ? ctx.cov->table->parsed(*at.file, at.line, at.column, kind) : 0;
}

// The element a widget list item is: an include:, load: or mounts: site, or a widget.
doc_element_kind cov_widget_kind(const YAML::Node &n) {
  if (!n.IsMap())
    return doc_element_kind::widget;
  if (n["include"].IsDefined())
    return doc_element_kind::include;
  if (n["load"].IsDefined())
    return doc_element_kind::load;
  return n["mounts"].IsDefined() ? doc_element_kind::mount : doc_element_kind::widget;
}

// ACV-4/5: the widget list item `n`, just parsed into `w`, is an element. `w` carries its origin.
// An include: site (or a load: site) whose parse gave `w` its unit's root's origin first is the
// site: realizing it realizes the root too (doc_coverage::realizes). The predicates `n` has are
// recorded where they are written, for the runtime's arms.
void cov_widget(const Ctx &ctx, const YAML::Node &n, Widget &w) {
  const std::uint32_t origin = cov_parsed(ctx, n, cov_widget_kind(n));
  if (origin == 0)
    return;
  doc_coverage &t = *ctx.cov->table;
  if (w.origin != 0 && w.origin != origin)
    t.realizes(origin, w.origin);
  w.origin = origin;
  if (!n.IsMap())
    return;
  for (const auto &[key, which] : {std::pair{"visible_when", doc_predicate::visible_when},
                                   std::pair{"enabled_when", doc_predicate::enabled_when},
                                   std::pair{"disabled_when", doc_predicate::disabled_when}})
    if (const YAML::Node p = n[key]; p && p.IsScalar())
      if (const CovAt at = cov_at(ctx, p, ctx.source); at.file)
        t.predicate_site(origin, which, *at.file, at.line, at.column);
}

// Note `clone`, just made from `from` (YAML::Clone), node for node: each at the position of its
// node in `from`, whose own marks are in `file`.
void cov_cloned(Ctx &ctx, const YAML::Node &clone, const YAML::Node &from,
                const std::string &file) {
  if (const CovAt at = cov_at(ctx, from, file); at.file)
    ctx.cov->clones.push_back({clone, *at.file, at.line, at.column});
  if (clone.IsMap() && from.IsMap()) {
    for (auto c = clone.begin(), f = from.begin(); c != clone.end() && f != from.end(); ++c, ++f)
      cov_cloned(ctx, c->second, f->second, file);
  } else if (clone.IsSequence() && from.IsSequence()) {
    for (auto c = clone.begin(), f = from.begin(); c != clone.end() && f != from.end(); ++c, ++f)
      cov_cloned(ctx, *c, *f, file);
  }
}

// A YAML::Clone of `from` (its marks in `file`), noted when coverage is on.
YAML::Node cov_clone(Ctx &ctx, const YAML::Node &from, const std::string &file) {
  YAML::Node c = YAML::Clone(from);
  if (ctx.cov)
    cov_cloned(ctx, c, from, file);
  return c;
}

// Register the DSL scalars of `n`, an instance just made (its args in), each where the template's
// scalar it was cloned from is written: the text the runtime runs, at the template's origin.
void cov_scalars(const Ctx &ctx, const YAML::Node &n) {
  if (n.IsScalar()) {
    if (is_dsl_text(n.Scalar()))
      if (const CovAt at = cov_at(ctx, n, ctx.source); at.file)
        ctx.cov->table->dsl_scalar(*at.file, at.line, at.column, n.Scalar());
  } else if (n.IsMap()) {
    for (const auto &kv : n)
      cov_scalars(ctx, kv.second);
  } else if (n.IsSequence()) {
    for (const auto &c : n)
      cov_scalars(ctx, c);
  }
}

// Where the value `tokens` names is in `root` (with `key`, where its last token's key is): null
// when the walk leaves the tree, or the node has no position (a clone).
YAML::Mark mark_at(const YAML::Node &root, const std::vector<std::string> &tokens, bool key) {
  // reset() rebinds `n`: assigning one YAML::Node to another would overwrite the document.
  YAML::Node n;
  n.reset(root);
  YAML::Mark at = n.Mark();
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    bool found = false;
    if (n.IsMap()) {
      for (const auto &kv : n)
        if (kv.first.IsScalar() && kv.first.Scalar() == tokens[i]) {
          at = key && i + 1 == tokens.size() ? kv.first.Mark() : kv.second.Mark();
          n.reset(kv.second);
          found = true;
          break;
        }
    } else if (n.IsSequence()) {
      char *end = nullptr;
      const unsigned long k = std::strtoul(tokens[i].c_str(), &end, 10);
      if (end && *end == '\0' && k < n.size()) {
        const YAML::Node item = n[k];
        n.reset(item);
        at = n.Mark();
        found = true;
      }
    }
    if (!found)
      return YAML::Mark::null_mark();
  }
  return at;
}

// ---- §14 checking a document against the .ari schema -------------------------------------------

// What a check holds a YAML tree to: the whole document, a widget (an include: expansion, a unit)
// or a scene node (a use:'s expansion, a prototype).
enum class schema_root { document, widget, node };

#ifdef CVC_ARIADNE_HAVE_JSONSCHEMA
// The top-level blocks a document may use besides the schema's own: the ones `app` registered
// (register_ari_block) and the ones the document declares in customs: (`- block: <name>`).
std::set<std::string> allowed_blocks(cvc::app &app, const YAML::Node &doc) {
  std::set<std::string> out;
  {
    block_table &t = app.slot<block_table>();
    std::lock_guard<std::mutex> lock(t.m);
    for (const auto &kv : t.parsers)
      out.insert(kv.first);
  }
  if (doc.IsMap())
    if (const YAML::Node c = doc["customs"]; c && c.IsSequence())
      for (const YAML::Node &e : c)
        if (e.IsMap() && e["block"] && e["block"].IsScalar())
          out.insert(e["block"].Scalar());
  return out;
}

using njson = nlohmann::json;

// A YAML node as JSON for the validator. yaml-cpp scalars are untyped text: "true"/"false" become
// booleans and a scalar that is wholly a finite number a number, as the loader's flag() and num()
// read them; anything else stays a string (so "3.4.0" and "%.2f" do).
njson yaml_to_json(const YAML::Node &n) {
  switch (n.Type()) {
  case YAML::NodeType::Sequence: {
    njson a = njson::array();
    for (const YAML::Node &e : n)
      a.push_back(yaml_to_json(e));
    return a;
  }
  case YAML::NodeType::Map: {
    // A repeated key keeps the first, as the loader reads it (drop_repeated_keys, §2.1).
    njson o = njson::object();
    for (const auto &kv : n)
      if (const std::string k = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
          !o.contains(k))
        o[k] = yaml_to_json(kv.second);
    return o;
  }
  case YAML::NodeType::Scalar: {
    const std::string &s = n.Scalar();
    if (s == "true" || s == "false")
      return njson(s == "true");
    try {
      std::size_t pos = 0;
      const long long i = std::stoll(s, &pos);
      if (pos == s.size())
        return njson(i);
    } catch (...) {
    }
    try {
      std::size_t pos = 0;
      const double d = std::stod(s, &pos);
      if (pos == s.size() && std::isfinite(d))
        return njson(d);
    } catch (...) {
    }
    return njson(s);
  }
  default:
    return njson(nullptr);
  }
}

// The schema's three compiled validators — the document's, $defs/widget's for an include:
// expansion and $defs/node's for a use:'s — each built on an app at its first use: compiling the
// schema is most of a check's cost. A custom schema registered since (register_custom_schema)
// makes them stale.
struct schema_checkers {
  static constexpr const char *app_slot = "cvc.ariadne.ari-schema";
  std::mutex m;
  std::string error; // why the schema did not compile (a broken build or custom schema)
  std::unique_ptr<nlohmann::json_schema::json_validator> document, widget, node;
  std::uint64_t generation = 0; // the custom schemas' generation they were compiled with
};

// `c`'s validator for `root`, compiled now if it is not yet (or `app` registered a custom schema
// since); null (and c.error set) when the schema does not compile. Call with c.m held.
nlohmann::json_schema::json_validator *checker(cvc::app &app, schema_checkers &c,
                                               schema_root root) {
  if (const std::uint64_t now = custom_schema_generation(app); now != c.generation) {
    c.document.reset();
    c.widget.reset();
    c.node.reset();
    c.error.clear();
    c.generation = now;
  }
  std::unique_ptr<nlohmann::json_schema::json_validator> *slot = &c.document;
  if (root == schema_root::widget)
    slot = &c.widget;
  else if (root == schema_root::node)
    slot = &c.node;
  std::unique_ptr<nlohmann::json_schema::json_validator> &v = *slot;
  if (v || !c.error.empty())
    return v.get();
  try {
    njson schema = effective_schema(app, nullptr);
    if (root != schema_root::document) { // $defs/widget or $defs/node as a root of its own
      for (const char *k : {"type", "if", "then", "else"})
        schema.erase(k);
      schema["allOf"] = njson::array(
          {{{"$ref", root == schema_root::widget ? "#/$defs/widget" : "#/$defs/node"}}});
    }
    auto made = std::make_unique<nlohmann::json_schema::json_validator>();
    made->set_root_schema(std::move(schema));
    v = std::move(made);
  } catch (const std::exception &e) {
    c.error = e.what();
  }
  return v.get();
}

// What the validator reports: where, its message, and the value (a map or list only as its kind).
struct raw_issue {
  std::string pointer, message;
  njson value;
};

struct raw_collector : nlohmann::json_schema::error_handler {
  std::vector<raw_issue> found;
  void error(const njson::json_pointer &ptr, const njson &instance,
             const std::string &message) override {
    found.push_back({ptr.to_string(), message,
                     instance.is_object()  ? njson::object()
                     : instance.is_array() ? njson::array()
                                           : instance});
  }
};

std::vector<raw_issue> run_schema(cvc::app &app, const njson &instance, schema_root root) {
  schema_checkers &c = app.slot<schema_checkers>();
  raw_collector collector;
  std::lock_guard<std::mutex> lock(c.m);
  nlohmann::json_schema::json_validator *v = checker(app, c, root);
  if (!v)
    return {{"", "the .ari schema does not compile (" + c.error + ")", njson()}};
  try {
    v->validate(instance, collector);
  } catch (const std::exception &e) {
    collector.found.push_back(
        {"", std::string("the check could not run (") + e.what() + ")", njson()});
  }
  return std::move(collector.found);
}

// A key as a JSON Pointer token: its '~' and '/' escaped (~0, ~1).
std::string pointer_token(std::string t) {
  for (std::size_t at = 0; (at = t.find_first_of("~/", at)) != std::string::npos; at += 2)
    t.replace(at, 1, t[at] == '~' ? "~0" : "~1");
  return t;
}

// §6.7 whether `root` goes more than `cap` levels deep (it is level 1, and each value in a map or a
// list a level below it); when it does, `tokens` holds the keys and indices to its first value
// past `cap`, in document order. A loop, so it takes no stack a level.
bool deeper_than(const YAML::Node &root, std::size_t cap, std::vector<std::string> &tokens) {
  struct Level {
    YAML::Node node;
    YAML::const_iterator at, end;
    std::size_t index;
  };
  tokens.clear();
  if (cap == 0)
    return true;
  std::vector<Level> path;
  if (root.IsMap() || root.IsSequence())
    path.push_back({root, root.begin(), root.end(), 0});
  while (!path.empty()) {
    Level &l = path.back();
    if (l.at == l.end) {
      path.pop_back();
      if (!path.empty())
        tokens.pop_back(); // the key or index of the map or list just left
      continue;
    }
    // reset() binds `value`: assigning one YAML::Node to another would overwrite the document.
    YAML::Node value;
    if (l.node.IsMap()) {
      tokens.push_back(l.at->first.IsScalar() ? l.at->first.Scalar() : std::string());
      value.reset(l.at->second);
    } else {
      tokens.push_back(std::to_string(l.index));
      value.reset(*l.at);
    }
    ++l.at;
    ++l.index;
    if (path.size() + 1 > cap) // `value` is a level below the map or list it is in
      return true;
    if (value.IsMap() || value.IsSequence())
      path.push_back({value, value.begin(), value.end(), 0});
    else
      tokens.pop_back();
  }
  return false;
}

// A JSON Pointer's tokens ("/windows/0" -> windows, 0), unescaped.
std::vector<std::string> pointer_tokens(const std::string &p) {
  std::vector<std::string> out;
  std::size_t i = 0;
  while (i < p.size() && p[i] == '/') {
    const std::size_t end = p.find('/', i + 1);
    std::string t = p.substr(i + 1, end == std::string::npos ? std::string::npos : end - i - 1);
    for (std::size_t at = 0; (at = t.find('~', at)) != std::string::npos; ++at)
      t.replace(at, 2, at + 1 < t.size() && t[at + 1] == '1' ? "/" : "~");
    out.push_back(std::move(t));
    if (end == std::string::npos)
      break;
    i = end;
  }
  return out;
}

std::string quoted_value(const njson &v) {
  if (v.is_null())
    return "nothing";
  if (v.is_object())
    return "a map";
  if (v.is_array())
    return "a list";
  std::string s = v.is_string() ? v.get<std::string>() : v.dump();
  for (char &c : s)
    if (c == '\n' || c == '\r' || c == '\t')
      c = ' ';
  if (s.size() > 48)
    s = s.substr(0, 45) + "...";
  return "'" + s + "'";
}

// The key a validator message says the schema does not list ("validation failed for additional
// property 'bnd': instance invalid as per false-schema"), or "" for any other message. The
// validator reports it at the map that has the key. (The schema gives additionalProperties no
// schema but false, so no other message takes this form.)
std::string unknown_key_of(const std::string &m) {
  const std::string lead = "validation failed for additional property '";
  if (m.rfind(lead, 0) != 0 || m.find("false-schema") == std::string::npos)
    return std::string();
  const std::size_t b = m.find("': ", lead.size());
  return b == std::string::npos ? std::string() : m.substr(lead.size(), b - lead.size());
}

// Whether a message is a summary of alternatives none of which fit (anyOf, oneOf): the validator
// reports each alternative's own failure as well.
bool is_alternatives_summary(const std::string &m) {
  return m.find("no subschema has succeeded") != std::string::npos;
}

// The validator's message in the loader's words, the value quoted.
std::string issue_message(const raw_issue &r) {
  const std::string &m = r.message;
  const auto says = [&](const char *s) { return m.find(s) != std::string::npos; };
  if (const std::string key = unknown_key_of(m); !key.empty())
    return "unknown key '" + key + "'";
  const std::string v = quoted_value(r.value);
  if (says("unexpected instance type"))
    return v + " is the wrong type here";
  if (says("not found in required enum"))
    return v + " is not one of the values this key takes";
  if (says("required property")) {
    const std::size_t a = m.find('\''), b = m.find('\'', a + 1);
    return "missing key " +
           (a != std::string::npos && b != std::string::npos ? m.substr(a, b - a + 1) : m);
  }
  if (says("regex pattern"))
    return v + " is not in the form this key takes";
  if (says("no subschema has succeeded"))
    return v + " is not any of the forms this key takes";
  if (says("more than one subschema has succeeded"))
    return v + " fits more than one of the forms this key takes";
  if (says("not const"))
    return v + " is not the value this key takes";
  // The rest ("array has too few items", "instance is below minimum of 1", ...) read as they are,
  // the value in place of their subject.
  for (const char *subject : {"instance ", "array ", "object "})
    if (m.rfind(subject, 0) == 0)
      return v + " " + m.substr(std::string(subject).size());
  return v + ": " + m;
}

// Where `node` (a document, a widget or a scene node, as `root` says) breaks the .ari schema.
// Positions are looked up in `positions` (the node itself, or the template a clone was made from);
// an issue whose place it does not have is left at line 0. A top-level key in `allowed` is
// accepted, and with `skip_tokens` so is a string still holding a {name} token (a unit or a
// prototype checked with only the args it declares); a repeat's {i} and {key} always are. Sorted
// by position. Needs the validator.
std::vector<SchemaIssue> schema_issues(cvc::app &app, const YAML::Node &node, schema_root root,
                                       const YAML::Node &positions,
                                       const std::set<std::string> &allowed, bool skip_tokens) {
  // §6.7 the validator goes down the tree a level of YAML at a time on the native stack: a tree
  // deeper than it goes is not checked, and the one issue says where it goes past.
  if (std::vector<std::string> deep; deeper_than(node, kMaxSchemaDepth, deep)) {
    SchemaIssue i;
    for (const std::string &t : deep)
      i.pointer += "/" + pointer_token(t);
    i.message = "nested more than " + std::to_string(kMaxSchemaDepth) +
                " levels of YAML deep, the most the schema check goes (docs/ARIADNE.md §6.7): "
                "this " +
                (root == schema_root::widget ? "widget"
                 : root == schema_root::node ? "node"
                                             : "document") +
                " is not checked";
    if (const YAML::Mark mark = mark_at(positions, deep, false); !mark.is_null()) {
      i.line = mark.line + 1;
      i.column = mark.column + 1;
    }
    return {std::move(i)};
  }
  // What the validator found, the noise taken out: a repeat's {i} (and with skip_tokens any
  // {name}) a value only a copy or an include site gives; a top-level block `allowed`.
  struct found {
    raw_issue raw;
    std::string key;   // the unknown key, for an unknown-key issue
    std::string place; // the pointer to the value at fault: the key's own for an unknown key
  };
  std::vector<found> all;
  for (raw_issue &r : run_schema(app, yaml_to_json(node), root)) {
    // An error inside an allOf, anyOf or oneOf comes with "[combination: allOf / case#0] " before
    // it, and an allOf adds a summary that repeats its cases' errors: the error is the same
    // without the prefix, and the summary says nothing more.
    while (r.message.rfind("[combination: ", 0) == 0 && r.message.find("] ") != std::string::npos)
      r.message.erase(0, r.message.find("] ") + 2);
    if (r.message.rfind("at least one subschema has failed", 0) == 0)
      continue;
    if (r.value.is_string()) {
      const std::string &s = r.value.get_ref<const std::string &>();
      if (s.find("{i}") != std::string::npos || s.find("{key}") != std::string::npos)
        continue;
      if (skip_tokens) {
        const std::size_t open = s.find('{');
        if (open != std::string::npos && s.find('}', open) != std::string::npos)
          continue;
      }
    }
    found f{std::move(r), std::string(), std::string()};
    f.key = unknown_key_of(f.raw.message);
    if (!f.key.empty() && f.raw.pointer.empty() && allowed.count(f.key))
      continue;
    f.place = f.key.empty() ? f.raw.pointer : f.raw.pointer + "/" + pointer_token(f.key);
    all.push_back(std::move(f));
  }
  // Alternatives (anyOf) none of which fit: the validator reports each one's failure beside the
  // summary. A failure inside the value (an unknown key in a map form, say) says the most, so it
  // stands and the summary goes; otherwise the summary stands for the alternatives' failures at
  // the value itself.
  const auto under = [](const std::string &p, const std::string &q) {
    return p.size() > q.size() && p.compare(0, q.size(), q) == 0 && p[q.size()] == '/';
  };
  std::set<std::string> summarized, explained;
  for (const found &f : all)
    if (is_alternatives_summary(f.raw.message))
      summarized.insert(f.place);
  for (const std::string &p : summarized)
    for (const found &f : all)
      if (under(f.place, p))
        explained.insert(p);
  std::vector<SchemaIssue> out;
  std::set<std::pair<std::string, std::string>> seen;
  for (const found &f : all) {
    const bool summary = is_alternatives_summary(f.raw.message);
    if (summary ? explained.count(f.place) != 0 : summarized.count(f.place) != 0)
      continue;
    SchemaIssue i;
    i.pointer = f.raw.pointer;
    i.message = issue_message(f.raw);
    if (!seen.insert({i.pointer, i.message}).second)
      continue;
    std::vector<std::string> tokens = pointer_tokens(f.raw.pointer);
    if (!f.key.empty())
      tokens.push_back(f.key);
    const YAML::Mark mark = mark_at(positions, tokens, !f.key.empty());
    if (!mark.is_null()) {
      i.line = mark.line + 1;
      i.column = mark.column + 1;
    }
    out.push_back(std::move(i));
  }
  std::stable_sort(out.begin(), out.end(), [](const SchemaIssue &a, const SchemaIssue &b) {
    return std::make_pair(a.line, a.column) < std::make_pair(b.line, b.column);
  });
  return out;
}
#endif // CVC_ARIADNE_HAVE_JSONSCHEMA

// Check `node` (a document, a widget or a scene node, as `root` says) found in `source` against
// the schema, and add what it breaks to the load's issues and warnings. `positions` is where its
// positions are (see schema_issues); an issue without one takes `fallback`'s, in
// `fallback_source`.
void check_schema(Ctx &ctx, const YAML::Node &node, schema_root root, const std::string &source,
                  const std::string &context, const YAML::Node &positions,
                  const YAML::Mark &fallback, const std::string &fallback_source) {
#ifdef CVC_ARIADNE_HAVE_JSONSCHEMA
  if (!ctx.schema_issues)
    return;
  const std::set<std::string> allowed =
      root == schema_root::document ? allowed_blocks(*ctx.app, node) : std::set<std::string>{};
  for (SchemaIssue &i : schema_issues(*ctx.app, node, root, positions, allowed, false)) {
    i.source = source;
    i.context = context;
    if (i.line == 0 && !fallback.is_null()) {
      i.source = fallback_source;
      i.line = fallback.line + 1;
      i.column = fallback.column + 1;
    }
    // A unit included in several places breaks the schema in its template once.
    const std::string text = i.text();
    if (std::any_of(ctx.schema_issues->begin(), ctx.schema_issues->end(),
                    [&](const SchemaIssue &o) { return o.text() == text; }))
      continue;
    ctx.warn("ari: schema: " + text);
    ctx.schema_issues->push_back(std::move(i));
  }
#else
  (void)ctx, (void)node, (void)root, (void)source, (void)context, (void)positions, (void)fallback,
      (void)fallback_source;
#endif
}

bool has(const YAML::Node &n, const char *key) { return n[key].IsDefined(); }

std::string str(const YAML::Node &n, const char *key, const std::string &dflt = std::string()) {
  const YAML::Node v = n[key];
  if (v && v.IsScalar())
    return v.Scalar();
  return dflt;
}

double num(const YAML::Node &n, const char *key, double dflt) {
  const YAML::Node v = n[key];
  if (v && v.IsScalar()) {
    try {
      return v.as<double>();
    } catch (const std::exception &) {
    }
  }
  return dflt;
}

// A scalar as a number into `out`: false, and `out` untouched, for anything else. A value of the
// wrong type only warns (ARIADNE_SPEC.md 4.3; the schema check says where), so no read throws.
bool number_into(const YAML::Node &v, double &out) {
  if (!v || !v.IsScalar())
    return false;
  try {
    out = v.as<double>();
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

// The first `n` (at most 4) items of the list `v` as numbers into `out`: all of them, or none (a
// short list, an item that is not a number), and the key keeps its default (§4.3).
template <class T> bool numbers_into(const YAML::Node &v, std::size_t n, T *out) {
  if (!v || !v.IsSequence() || v.size() < n || n > 4)
    return false;
  double d[4];
  for (std::size_t i = 0; i < n; ++i)
    if (!number_into(v[i], d[i]))
      return false;
  for (std::size_t i = 0; i < n; ++i)
    out[i] = static_cast<T>(d[i]);
  return true;
}

// A scalar as a flag (ARIADNE_SPEC.md 2.2); `dflt` for anything else.
bool flag_scalar(const YAML::Node &v, bool dflt) {
  if (!v || !v.IsScalar())
    return dflt;
  // Case-insensitive over the YAML boolean spellings (yaml-cpp's Scalar() is the raw,
  // UNNORMALIZED text, so "True"/"YES"/"On" would otherwise miss) — keeps "1"/"0" too.
  // This matters most for `required:` on a customs entry, a fail-fast SAFETY flag.
  std::string s = v.Scalar();
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  if (s == "true" || s == "1" || s == "yes" || s == "on" || s == "y")
    return true;
  if (s == "false" || s == "0" || s == "no" || s == "off" || s == "n")
    return false;
  return dflt;
}

bool flag(const YAML::Node &n, const char *key, bool dflt = false) {
  return flag_scalar(n[key], dflt);
}

std::string action(const YAML::Node &n) {
  const YAML::Node v = n["on"];
  if (v && v.IsScalar())
    return v.Scalar();
  return std::string();
}

// The parse goes down the document a level at a time through these. Each builds its widget in
// place, in `w`, which comes in as a default Widget (an empty group), so no Widget is copied or
// held on the way down (§6.7).
void parse_widget(Ctx &ctx, const YAML::Node &n, Widget &w);
void expand_include(Ctx &ctx, const YAML::Node &n, Widget &w); // §12 include: a units: template
// What expand_load tells a caller that asks (load_mount): why the fragment was not mounted, where
// its bytes came from, and whether it has a scene (scene: or scenes:, drawn by a host with one).
struct LoadOutcome {
  std::string error;
  std::string canonical;
  bool has_scene = false;
  std::vector<TestSpec> tests;                    // the fragment's tests:
  std::map<std::string, InputScript> test_inputs; // ... and their scripts (§13)
};
void expand_load(Ctx &ctx, const YAML::Node &n, Widget &w,
                 LoadOutcome *outcome = nullptr);            // §12 load: an isolated fragment
void parse_mounts(Ctx &ctx, const YAML::Node &n, Widget &w); // ARIADNE_SHELL.md 4.2 mounts:
Meta parse_meta(const YAML::Node &m);                        // a document's meta: block
std::string schema_version_refusal(const Meta &meta, const std::string &what); // §14.1
std::vector<HostRequirement> parse_requires(Ctx &ctx, const YAML::Node &n,
                                            const std::string &where = ""); // §7.6
std::vector<ArgSpec> parse_args(Ctx &ctx, const YAML::Node &a, std::string &error); // §5.6
void parse_tests(Ctx &ctx, const YAML::Node &t, std::vector<TestSpec> &out,
                 std::map<std::string, InputScript> &inputs,
                 const std::string &where = "");                                      // §13 tests:
StateSeeds parse_state(Ctx &ctx, const YAML::Node &n, const std::string &where = ""); // §5.3
// ARIADNE_SHELL.md 4.13 a document's or a mounts: entry's saved: keys (transfix/libcvc#2030).
std::vector<std::string> parse_saved(Ctx &ctx, const YAML::Node &n, const std::string &where = "");
void parse_document(Ctx &ctx, const YAML::Node &doc, Widget &w); // §12 a document, or a fragment
// §9 a document's (or a fragment's) prototypes:, scene:, data:, assets: and scenes:.
void parse_scene_blocks(Ctx &ctx, const YAML::Node &doc, Scene &scene, std::vector<Scene> &scenes,
                        std::vector<DataSpec> &data);
Value to_value(const YAML::Node &n); // defined below; used by the Kind::Custom fallback
std::string start_maximized(Ctx &ctx, const YAML::Node &n, const std::string &label); // §5.9

// Widget keys the loader consumes directly; everything else on a custom widget flows
// into Widget::props for a registered emit fn to read.
inline bool known_widget_key(const std::string &k) {
  return k == "type" || k == "title" || k == "label" || k == "widget" || k == "bind" || k == "on" ||
         k == "on_click" || k == "on_hover" || k == "on_drag" || k == "on_drag_start" ||
         k == "on_drag_end" || k == "on_hover_end" || k == "hover" || k == "children" ||
         k == "items" || k == "id" || k == "visible_when" || k == "enabled_when" ||
         k == "disabled_when" || k == "tooltip" || k == "repeat" || k == "autofocus" ||
         k == "context_menu";
}

// keys: (keys.h) -- each entry a rebindable action: its label, its default key(s), its on:.
std::vector<KeyBinding> parse_keys(Ctx &ctx, const YAML::Node &n) {
  std::vector<KeyBinding> out;
  if (!n)
    return out;
  if (!n.IsMap()) {
    ctx.warn("ari: keys: must be a map of named actions — ignored");
    return out;
  }
  for (const auto &kv : n) {
    KeyBinding b;
    b.id = kv.first.Scalar();
    const YAML::Node &e = kv.second;
    if (!e.IsMap()) {
      ctx.warn("ari: keys." + b.id + ": must be a map (label, key, on) — ignored");
      continue;
    }
    b.label = str(e, "label");
    if (const YAML::Node k = e["key"]; k && k.IsSequence()) {
      for (const YAML::Node &one : k)
        if (one.IsScalar())
          b.keys.push_back(one.Scalar());
    } else if (k && k.IsScalar()) {
      b.keys.push_back(k.Scalar());
    }
    if (b.keys.empty())
      ctx.warn("ari: keys." + b.id + ": no key: — it does nothing until one is bound");
    b.on = str(e, "on");
    out.push_back(std::move(b));
  }
  return out;
}

// A colour as a document writes one (color_value.h): "#rrggbb", "#rgb", c0..c7, "r,g,b", or
// [r, g, b] with each 0..1.
bool yaml_color(const YAML::Node &n, float rgb[3]) {
  if (n && n.IsScalar())
    return parse_color_text(n.Scalar(), rgb);
  if (!n || !n.IsSequence() || n.size() != 3)
    return false;
  std::string joined;
  for (const YAML::Node &c : n) {
    if (!c.IsScalar())
      return false;
    joined += (joined.empty() ? "" : ",") + c.Scalar();
  }
  return parse_color_text(joined, rgb);
}

// A `heatmap:` (Kind::Heatmap): its subtree at `bind`, the `ramp:` stops ([at, colour], sorted
// by at), the layout (cell_size, gap, labels), the legend, the mark's colour, and pick / on:.
// on_click, on_hover and tooltip are read with every widget's keys, and are per cell here.
CVC_ARI_NOINLINE void parse_heatmap(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                    Widget &w) {
  const std::string name = "ari: heatmap '" + label + "'";
  w = heatmap(label, str(n, "bind"));
  if (w.bind.empty())
    ctx.warn(name + " has no bind: — it draws nothing");
  HeatmapOptions &o = w.heatmap;
  if (const YAML::Node r = n["ramp"]; r && !r.IsSequence()) {
    ctx.warn(name + " ramp: must be a list of [value, colour] — one grey");
  } else if (r) {
    for (const YAML::Node &e : r) {
      HeatmapStop stop;
      bool ok = e.IsSequence() && e.size() == 2 && e[0].IsScalar();
      if (ok) {
        try {
          stop.at = e[0].as<double>();
        } catch (const std::exception &) {
          ok = false;
        }
      }
      ok = ok && std::isfinite(stop.at) && yaml_color(e[1], stop.rgb);
      if (!ok) {
        ctx.warn(name + " has a ramp stop that is not [value, \"#rrggbb\" or [r, g, b]] — skipped");
        continue;
      }
      o.ramp.push_back(stop);
    }
    std::stable_sort(o.ramp.begin(), o.ramp.end(),
                     [](const HeatmapStop &a, const HeatmapStop &b) { return a.at < b.at; });
  }
  if (has(n, "cell_size")) {
    const double v = num(n, "cell_size", 28.0);
    if (v > 0.0)
      o.cell_size = static_cast<float>(v);
    else
      ctx.warn(name + " cell_size must be > 0 — 28");
  }
  if (has(n, "gap")) {
    const double v = num(n, "gap", 2.0);
    if (v >= 0.0)
      o.gap = static_cast<float>(v);
    else
      ctx.warn(name + " gap must be >= 0 — 2");
  }
  // labels: {rows, cols} flags; or one flag for both (labels: false, or none).
  if (const YAML::Node l = n["labels"]; l && l.IsMap()) {
    o.row_labels = flag(l, "rows", true);
    o.col_labels = flag(l, "cols", true);
  } else if (l && l.IsScalar()) {
    o.row_labels = o.col_labels = l.Scalar() != "none" && flag(n, "labels", true);
  }
  // legend: none (the default), bottom or right; a boolean is bottom or none.
  if (const YAML::Node l = n["legend"]; l && l.IsScalar()) {
    const std::string v = l.Scalar();
    const bool t = flag(n, "legend", true), f = flag(n, "legend", false);
    if (v == "bottom" || (t == f && t))
      o.legend = HeatmapLegend::Bottom;
    else if (v == "right")
      o.legend = HeatmapLegend::Right;
    else if (v != "none" && !(t == f && !t))
      ctx.warn(name + " legend: '" + v + "' is not bottom, right or none — none");
  }
  if (has(n, "mark_color") && !yaml_color(n["mark_color"], o.mark_rgb))
    ctx.warn(name + " mark_color: is not \"#rrggbb\" or [r, g, b] — white");
  w.pick = str(n, "pick");
  w.on = action(n); // optional: fired after a pick's writes
  if (!w.on.empty() && w.pick.empty())
    ctx.warn(name + " has on: but no pick: — on: runs after a pick; use on_click: for any click");
}

// A `canvas:` (Kind::Canvas, docs/roadmap/ARIADNE_CANVAS.md 3.1): its display list at `bind`
// (<bind>.shapes, state the Runtime reads), the box (`size:`, `fill:`), the units (`view:`, `fit:`,
// `y_up:`), the keys it keeps (`pick:`, `pointer:`, `status:`) and what a terminal draws
// (`terminal:`). on_click, on_hover, the drag handlers and tooltip are read with every widget's
// keys, and carry the canvas's own fields here.
CVC_ARI_NOINLINE void parse_canvas(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                   Widget &w) {
  const std::string name = "ari: canvas '" + label + "'";
  w = canvas(label, str(n, "bind"));
  if (w.bind.empty())
    ctx.warn(name + " has no bind: — it draws a line saying so");
  CanvasOptions &o = w.canvas;
  const auto positive = [](const YAML::Node &v, float &out) {
    if (!v || !v.IsScalar())
      return false;
    try {
      const double d = v.as<double>();
      if (!(std::isfinite(d) && d > 0.0 && d <= 1e5))
        return false;
      out = static_cast<float>(d);
      return true;
    } catch (const std::exception &) {
      return false;
    }
  };
  // size: [W, H] px, or a width (the height then follows view:'s shape).
  if (const YAML::Node s = n["size"]; s) {
    float sw = 0.0f, sh = 0.0f;
    if (s.IsSequence() && s.size() == 2 && positive(s[0], sw) && positive(s[1], sh)) {
      o.w = sw;
      o.h = sh;
    } else if (s.IsScalar() && positive(s, sw)) {
      o.w = sw;
    } else {
      ctx.warn(name + " size: is not [W, H] or a width in px, above 0 — 320 x 240");
    }
  }
  // fill: true, or a share of the room below ("N%", or 0 to 1).
  if (const YAML::Node f = n["fill"]; f && f.IsScalar()) {
    const std::string v = f.Scalar();
    double share = -1.0;
    if (!v.empty() && v.back() == '%') {
      try {
        share = std::stod(v.substr(0, v.size() - 1)) / 100.0;
      } catch (const std::exception &) {
        share = -1.0;
      }
    } else if (v == "true" || v == "false" || v == "yes" || v == "no" || v == "on" || v == "off") {
      share = flag(n, "fill", false) ? 1.0 : 0.0;
    } else {
      share = num(n, "fill", -1.0);
    }
    if (std::isfinite(share) && share >= 0.0 && share <= 1.0)
      o.fill = share;
    else
      ctx.warn(name + " fill: '" + v + "' is not true, false, \"N%\" or 0 to 1 — off");
  }
  // view: [x, y, w, h], or a key or an expression read each frame giving "x,y,w,h".
  if (const YAML::Node v = n["view"]; v && v.IsSequence()) {
    bool ok = v.size() == 4;
    double xywh[4] = {0, 0, 0, 0};
    for (std::size_t i = 0; ok && i < 4; ++i) {
      try {
        xywh[i] = v[i].as<double>();
      } catch (const std::exception &) {
        ok = false;
      }
      ok = ok && std::isfinite(xywh[i]) && std::fabs(xywh[i]) <= 1e9;
    }
    if (ok && xywh[2] > 0.0 && xywh[3] > 0.0) {
      o.view_given = true;
      o.view = CanvasView{xywh[0], xywh[1], xywh[2], xywh[3]};
    } else {
      ctx.warn(name + " view: is not [x, y, w, h] with w and h above 0 — one unit a px");
    }
  } else if (v && v.IsScalar()) {
    o.view_src = v.Scalar();
  } else if (v) {
    ctx.warn(name + " view: is not [x, y, w, h], a key or an expression — one unit a px");
  }
  if (has(n, "fit")) {
    const std::string f = str(n, "fit");
    if (!parse_canvas_fit(f, o.fit))
      ctx.warn(name + " fit: '" + f + "' is not contain, cover or fill — contain");
  }
  o.y_up = flag(n, "y_up", false);
  o.pointer = str(n, "pointer");
  o.status = str(n, "status");
  if (has(n, "terminal")) {
    const std::string t = str(n, "terminal");
    if (t == "text")
      o.terminal = CanvasTerminal::Text;
    else if (t != "picture")
      ctx.warn(name + " terminal: '" + t + "' is not picture or text — picture");
  }
  w.pick = str(n, "pick");
  w.on = action(n); // optional: fired after a pick's writes
  if (!w.on.empty() && w.pick.empty())
    ctx.warn(name + " has on: but no pick: — on: runs after a pick; use on_click: for any click");
}

// A slider's `commit:` — live (the default: every change while dragged) or release (once, at the
// end of the drag).
bool commit_on_release(Ctx &ctx, const YAML::Node &n, const std::string &label) {
  const std::string c = str(n, "commit", "live");
  if (c != "live" && c != "release")
    ctx.warn("ari: slider '" + label + "' has commit: '" + c + "' (live or release) — live");
  return c == "release";
}

// A slider's `range:` -- key (the bound key's "min" and "max" properties, lo: / hi: until it has
// them) or absent.
bool range_from_key(Ctx &ctx, const YAML::Node &n, const char *type, const std::string &label) {
  if (!has(n, "range"))
    return false;
  const std::string r = str(n, "range");
  if (r != "key")
    ctx.warn("ari: " + std::string(type) + " '" + label + "' has range: '" + r +
             "' (only key, the bound key's min and max) -- lo: and hi:");
  return r == "key";
}

// A widget list's widgets, onto the end of `out`, each parsed in place in its own slot.
void parse_seq(Ctx &ctx, const YAML::Node &seq, std::vector<Widget> &out) {
  if (!seq || !seq.IsSequence())
    return;
  out.reserve(out.size() + seq.size());
  for (const YAML::Node &item : seq) {
    out.emplace_back();
    parse_widget(ctx, item, out.back());
  }
}

// §5.30 `context_menu:` onto `w`: a list of items (as a menu's `items:`), or `{ id, items }`,
// whose `id` names the menu for `contributes: context_menus:`. `where` prefixes a warning. The
// items replace any `w` has (an include: site's menu, its unit's).
void parse_context_menu(Ctx &ctx, const YAML::Node &n, Widget &w, const std::string &where) {
  if (n.IsSequence()) {
    w.context_menu = true;
    w.context_items.clear();
    parse_seq(ctx, n, w.context_items);
    return;
  }
  if (!n.IsMap()) {
    ctx.warn("ari: " + where +
             "context_menu: is a list of items or { id: <name>, items: [...] } "
             "— ignored");
    return;
  }
  for (const auto &kv : n)
    if (kv.first.IsScalar() && kv.first.Scalar() != "id" && kv.first.Scalar() != "items")
      ctx.warn("ari: " + where + "context_menu: has no key '" + kv.first.Scalar() +
               "' (it takes id: and items:) — ignored");
  const YAML::Node id = n["id"];
  if (id && !id.IsScalar())
    ctx.warn("ari: " + where + "context_menu: id: is a name — ignored");
  else if (id)
    w.context_menu_id = id.Scalar();
  const YAML::Node items = n["items"];
  if (items && !items.IsSequence()) {
    ctx.warn("ari: " + where + "context_menu: items: is a list — ignored");
  } else if (items) {
    w.context_items.clear();
    parse_seq(ctx, items, w.context_items);
  }
  w.context_menu = true;
}

// docs/roadmap/ARIADNE_SHELL.md 4.8 `shares: { settings: { name: key } }`: the settings a document
// lets the mounts holding access.settings reach, each at host.settings.<name> in theirs. A name is
// one key segment; a key is the document's own (relative: never app-root-absolute, never empty,
// never an expression). An entry at or above a key the document's main_window: reads the user's
// answers to applications from (its bind: + ".override", 4.14, and + ".change", SH18b) is refused:
// never theirs to change; so is one at or above its canvas's list key (+ ".canvas.bind",
// docs/roadmap/ARIADNE_CANVAS.md 5.1), which decides what the document's own handlers act on.
// Null when it shares nothing.
CVC_ARI_NOINLINE std::shared_ptr<const Shares> parse_shares(Ctx &ctx, const YAML::Node &n,
                                                            const YAML::Node &main_window,
                                                            const std::string &where) {
  if (!n || n.IsNull())
    return nullptr;
  if (!n.IsMap()) {
    ctx.warn("ari: " + where + "shares: must be a map (settings:) — ignored");
    return nullptr;
  }
  // The override and change keys, without a leading '/': whether applications may take over the
  // main window, and change its look; and the canvas's list key, which list the document's own
  // handlers act on. Each with why it is never shared.
  struct Guarded {
    std::string key, leaf, why;
  };
  std::vector<Guarded> guarded;
  if (main_window && main_window.IsMap())
    if (const YAML::Node b = main_window["bind"];
        b && b.IsScalar() && !b.Scalar().empty() && b.Scalar().front() != '(') {
      const std::string at = b.Scalar().front() == '/' ? b.Scalar().substr(1) : b.Scalar();
      const auto answer = [](const char *what) {
        return std::string("whether applications may ") + what +
               " is the user's answer, never shared";
      };
      guarded.push_back({at + ".override", "override", answer("take over the main window")});
      guarded.push_back({at + ".change", "change", answer("change the main window")});
      guarded.push_back({at + ".canvas.bind", "canvas.bind",
                         "which list its canvas shows decides what the document's own handlers "
                         "act on, never shared"});
    }
  auto out = std::make_shared<Shares>();
  for (const auto &kv : n) {
    const std::string key = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
    if (key.rfind("x-", 0) == 0)
      continue;
    if (key != "settings") {
      ctx.warn("ari: " + where + "shares: has no key '" + key + "' (it takes settings:) — ignored");
      continue;
    }
    if (!kv.second.IsMap()) {
      ctx.warn("ari: " + where + "shares: settings: maps a name to a key — ignored");
      continue;
    }
    for (const auto &e : kv.second) {
      const std::string name = e.first.IsScalar() ? e.first.Scalar() : std::string();
      const std::string to = e.second.IsScalar() ? e.second.Scalar() : std::string();
      const std::string what = "shares: settings: '" + name + "'";
      const bool clean = !name.empty() && std::all_of(name.begin(), name.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-';
      });
      if (!clean) {
        ctx.warn("ari: " + where + what + " is not a name ([A-Za-z0-9_-]) — refused");
        continue;
      }
      if (to.empty() || to.front() == '/' || to.front() == '(') {
        ctx.warn("ari: " + where + what +
                 " needs a key of the document's own (not empty, not app-root-absolute, not an "
                 "expression) — refused");
        continue;
      }
      const auto above = std::find_if(guarded.begin(), guarded.end(), [&](const Guarded &g) {
        return to == g.key || g.key.rfind(to + ".", 0) == 0;
      });
      if (above != guarded.end()) {
        ctx.warn("ari: " + where + what + " (" + to + ") is at or above " + above->key +
                 ", which main_window: reads " + above->leaf + " from — refused: " + above->why);
        continue;
      }
      if (std::any_of(out->settings.begin(), out->settings.end(),
                      [&](const auto &s) { return s.first == name; })) {
        ctx.warn("ari: " + where + what + " is named twice — the first is kept");
        continue;
      }
      out->settings.emplace_back(name, to);
    }
  }
  if (out->settings.empty())
    return nullptr;
  return out;
}

std::string widget_type(const YAML::Node &n, std::string &label) {
  // An explicit `type:` naming a builtin wins over the short-form key scan: a tf_editor's config
  // may carry a `color:` node list, which the scan would otherwise take for a colour picker.
  if (const YAML::Node t = n["type"]; t && t.IsScalar() && is_builtin_widget_type(t.Scalar())) {
    const YAML::Node v = n[t.Scalar()];
    label = v && v.IsScalar() ? v.Scalar() : str(n, "title", str(n, "label", str(n, "widget")));
    return t.Scalar();
  }
  for (const char *k : kBuiltinWidgetTypes) {
    const YAML::Node v = n[k];
    if (v.IsDefined()) {
      label = v.IsScalar() ? v.Scalar() : std::string();
      return k;
    }
  }
  if (n["type"].IsDefined()) {
    label = str(n, "title", str(n, "label", str(n, "widget")));
    return n["type"].Scalar();
  }
  return std::string();
}

// ARIADNE_SHELL.md 4.9 (SH19) an `app_menus:` value: false / no / off turns the applications' menus
// off, bar / true / empty keeps them in the bar, any other text names the menu that holds them.
Widget app_menus_setting(const std::string &v) {
  std::string l = v;
  std::transform(l.begin(), l.end(), l.begin(), [](unsigned char c) { return std::tolower(c); });
  if (l == "false" || l == "no" || l == "off")
    return app_menus(std::string(), false);
  if (l.empty() || l == "true" || l == "yes" || l == "on" || l == "bar")
    return app_menus();
  return app_menus(v);
}

// A `windows_menu:` value (§5.9): false / no / off turns the menu off, true / empty keeps the
// default title, anything else is the title.
Widget windows_menu_setting(const std::string &v) {
  std::string t;
  for (char c : v)
    t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (t == "false" || t == "no" || t == "off")
    return windows_menu(std::string(), false);
  if (t == "true" || t == "yes" || t == "on")
    return windows_menu();
  return windows_menu(v);
}

// A menubar's `collapse:`, or the document's `menu_collapse:` (§5.23): auto (the default: the
// menus fold into one when they do not fit), never, or always. false / no / off read as never,
// true / yes / on as auto.
std::string menu_collapse_setting(Ctx &ctx, const YAML::Node &n) {
  if (!n || !n.IsScalar())
    return std::string();
  std::string t;
  for (char c : n.Scalar())
    t += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (t == "never" || t == "false" || t == "no" || t == "off")
    return "never";
  if (t == "always")
    return "always";
  if (t != "auto" && t != "true" && t != "yes" && t != "on")
    ctx.warn("ari: menu_collapse: '" + n.Scalar() + "' is not auto, never or always — auto");
  return "auto";
}

void parse_pos(const YAML::Node &n, Widget &w) {
  float xy[2] = {};
  if (numbers_into(n["pos"], 2, xy)) {
    w.has_pos = true;
    w.pos_x = xy[0];
    w.pos_y = xy[1];
  }
}

// A §3.0.3b size/track value: "50%" (or a bare 0<v<1 fraction) -> percent;
// "auto"/empty -> auto (fit); any other number -> pixels (extent_from_text).
Extent parse_extent(const YAML::Node &n) {
  if (!n || !n.IsScalar())
    return Extent{}; // Auto
  return extent_from_text(n.Scalar());
}

// An image:'s or a player's size: (§5.11): W (a width in px; the height follows the picture),
// "N%" (that share of the width the widget has on its line), or [W, H] (a box the picture is fitted
// to; W may be "N%", H may be auto). `w` keeps its default where the size gives no px width: it is
// then the width a backend that can't measure uses.
void parse_media_size(const YAML::Node &sz, double &w, double &h, double &fill) {
  const auto width = [&](const YAML::Node &v) {
    const std::string s = v.IsScalar() ? v.Scalar() : std::string();
    if (!s.empty() && s.back() == '%') {
      try {
        fill = std::stod(s.substr(0, s.size() - 1));
      } catch (const std::exception &) {
        fill = 0.0;
      }
      if (!(fill > 0.0))
        fill = 0.0;
      return;
    }
    w = v.as<double>(w);
  };
  if (sz && sz.IsSequence() && sz.size() >= 2) {
    width(sz[0]);
    h = sz[1].IsScalar() && sz[1].Scalar() != "auto" ? sz[1].as<double>(0.0) : 0.0;
  } else if (sz && sz.IsScalar()) {
    width(sz);
    h = 0.0;
  }
}

Size parse_size(const YAML::Node &n) {
  Size sz;
  if (!n)
    return sz;
  if (n.IsSequence() && n.size() >= 2) { // size: [w, h]
    sz.w = parse_extent(n[0]);
    sz.h = parse_extent(n[1]);
  } else if (n.IsMap()) { // size: { hint:[w,h], min:[..], max:[..] }
    auto pair = [&](const char *key, Extent &a, Extent &b) {
      const YAML::Node v = n[key];
      if (v && v.IsSequence() && v.size() >= 2) {
        a = parse_extent(v[0]);
        b = parse_extent(v[1]);
      }
    };
    pair("hint", sz.w, sz.h);
    pair("min", sz.min_w, sz.min_h);
    pair("max", sz.max_w, sz.max_h);
  }
  return sz;
}

// A layout's (or a table's) `borders: { show, color }` onto `L`.
void parse_borders(const YAML::Node &b, Layout &L) {
  if (!b || !b.IsMap())
    return;
  const std::string show = str(b, "show");
  if (show == "inner")
    L.borders = BorderShow::Inner;
  else if (show == "outer")
    L.borders = BorderShow::Outer;
  else if (show == "all")
    L.borders = BorderShow::All;
  const YAML::Node col = b["color"];
  float rgba[4] = {0.0f, 0.0f, 0.0f, 1.0f};
  if (col && col.IsSequence() && col.size() >= 3 &&
      numbers_into(col, std::min<std::size_t>(4, col.size()), rgba)) {
    L.has_border_color = true;
    std::copy(rgba, rgba + 4, L.border_color);
  }
}

Layout parse_layout(const YAML::Node &n) {
  Layout L;
  if (!n || !n.IsMap())
    return L;
  const std::string kind = str(n, "kind");
  if (kind == "horizontal")
    L.kind = LayoutKind::Horizontal;
  else if (kind == "grid")
    L.kind = LayoutKind::Grid;
  else
    L.kind = LayoutKind::Vertical;
  auto tracks = [](const YAML::Node &seq, std::vector<Track> &out) {
    if (seq && seq.IsSequence())
      for (const YAML::Node &t : seq) {
        const Extent e = parse_extent(t);
        Track tr;
        tr.unit = e.unit;
        tr.value = e.value;
        out.push_back(tr);
      }
  };
  tracks(n["col_widths"], L.col_widths);
  tracks(n["row_heights"], L.row_heights);
  L.resizable = flag(n, "resizable");
  parse_borders(n["borders"], L);
  return L;
}

// frame: { border: N } -> the widget/window border width in px; -1 = unset.
float parse_frame_border(const YAML::Node &n) {
  if (n && n.IsMap()) {
    const YAML::Node b = n["border"];
    if (b && b.IsScalar())
      try {
        return static_cast<float>(b.as<double>());
      } catch (const std::exception &) {
      }
  }
  return -1.0f;
}

// Semantic checks on a bound widget: a two-way widget with no state path is
// almost always an authoring mistake (it renders but drives nothing).
void check_bind(Ctx &ctx, const std::string &type, const std::string &label,
                const std::string &bind) {
  if (bind.empty())
    ctx.warn("ari: " + type + " '" + label + "' has no bind: — it will not read or write state");
}

// A menu_item: a toggle bound to a key, or an action.
CVC_ARI_NOINLINE void parse_menu_item(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                      Widget &w) {
  if (has(n, "bind")) {
    w = menu_toggle(label, str(n, "bind"), flag(n, "def"));
    w.on = action(n); // optional: fired after each toggle's write
    return;
  }
  const std::string on = action(n);
  const std::string key = str(n, "key"); // ARIADNE_SHELL.md 4.7 (SH19c) its keys: binding
  if (on.empty() && key.empty())
    ctx.warn("ari: menu_item '" + label + "' has neither bind: nor on: — it does nothing");
  w = menu_action(label, on);
  w.key_action = key;
  w.menu_group = str(n, "section"); // not group:, which makes a map a group widget
  w.menu_order = num(n, "order", 0.0);
  // ARIADNE_SHELL.md 4.9 its icon: a picture as a button's (a URI, a published name, an
  // expression), a list of {src, size} as meta.icons writes them, or { bind: KEY }, a set a
  // program wrote on the state tree. The backend draws the size that fits its line, or, where it
  // draws no pictures, the label alone.
  if (const YAML::Node icon = n["icon"]; icon) {
    if (icon.IsScalar()) {
      w.button_icon = icon.Scalar();
    } else if (icon.IsSequence() || (icon.IsMap() && icon["bind"])) {
      auto set = std::make_shared<MenuIcons>();
      if (icon.IsMap()) {
        set->bind = str(icon, "bind");
      } else {
        for (const YAML::Node &i : icon) {
          AppIcon a;
          a.src = i.IsScalar() ? i.Scalar() : i.IsMap() ? str(i, "src") : std::string();
          a.size = i.IsMap() ? static_cast<int>(num(i, "size", 0.0)) : 0;
          a.src = icon_uri(a.src, ctx.base_dir);
          if (!a.src.empty())
            set->list.push_back(std::move(a));
        }
      }
      w.menu_icons = std::move(set);
    } else {
      ctx.warn("ari: menu_item '" + label +
               "': icon: is a picture, a list of {src, size}, or { bind: KEY }");
    }
  }
}

// A text: a caption, a bound value, or rich text (runs:).
CVC_ARI_NOINLINE void parse_text(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                 Widget &w) {
  w = has(n, "bind") ? text_bound(label, str(n, "bind")) : text(label);
  // Its `color:` (§5.26) is parse_widget's, as a radio's, a button's and a menu item's.
  // §5.11 emoji: a state path holding a map of shortcode names to picture URIs: a `:name:` in
  // the text that it names is drawn as that picture.
  w.emoji = str(n, "emoji");
  // §5.20 runs: rich text. A list written here (a run a string, or {text, style, href,
  // on_click, tooltip}), or a state path / an expression giving one at run time.
  if (has(n, "runs")) {
    w.has_runs = true;
    const YAML::Node r = n["runs"];
    if (r.IsSequence()) {
      for (const YAML::Node &e : r) {
        TextRunSpec s;
        if (e.IsScalar()) {
          s.text = e.Scalar();
        } else if (e.IsMap()) {
          s.text = str(e, "text");
          s.style = str(e, "style");
          s.href = str(e, "href");
          s.on_click = str(e, "on_click");
          s.tooltip = str(e, "tooltip");
        } else {
          ctx.warn("ari: text '" + label + "': a run is a string or {text, style, href, ...}");
          continue;
        }
        w.runs.push_back(std::move(s));
      }
    } else if (r.IsScalar()) {
      w.runs_src = r.Scalar();
    } else {
      ctx.warn("ari: text '" + label + "': runs: is a list, a state path or an expression");
    }
    w.on_link = str(n, "on_link");
    const double ml = num(n, "max_lines", 0.0);
    w.text_max_lines = ml > 0.0 ? static_cast<int>(ml) : 0;
    w.wrap = flag(n, "wrap", true);
    // size: N (px), the widest it wraps at; [N, h] takes N
    const YAML::Node sz = n["size"];
    if (sz && sz.IsScalar())
      w.size.w = parse_extent(sz);
    else
      w.size = parse_size(sz);
  }
}

// A spinner: an activity indicator the host turns by its frame clock.
CVC_ARI_NOINLINE void parse_spinner(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                    Widget &w) {
  w = spinner(label, str(n, "bind"));
  const std::string glyphs = str(n, "glyphs", "braille");
  if (glyphs == "ascii")
    w.ascii_glyphs = true;
  else if (glyphs != "braille")
    ctx.warn("ari: spinner '" + label + "': glyphs '" + glyphs +
             "' is not braille or ascii — braille");
}

// A progress bar (read-only): bind's number over [lo, hi].
CVC_ARI_NOINLINE void parse_progress(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                     Widget &w) {
  const std::string bind = str(n, "bind");
  check_bind(ctx, "progress", label, bind);
  const double lo = num(n, "lo", 0.0), hi = num(n, "hi", 1.0);
  if (lo >= hi)
    ctx.warn("ari: progress '" + label + "' has lo >= hi");
  w = progress(label, bind, lo, hi, str(n, "overlay"));
}

// A plot (a read-only line graph): bind's comma-separated numbers.
CVC_ARI_NOINLINE void parse_plot(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                 Widget &w) {
  const std::string bind = str(n, "bind");
  check_bind(ctx, "plot", label, bind);
  const double lo = num(n, "lo", 0.0), hi = num(n, "hi", 0.0);
  const double height = num(n, "height", 60.0);
  if (!(height > 0.0))
    ctx.warn("ari: plot '" + label + "' height must be > 0 — 60");
  w = plot(label, bind, lo, hi, str(n, "overlay"), height > 0.0 ? height : 60.0);
}

// A chart's read-only curves: a plot subtree (host.set_plot's) and/or series:.
CVC_ARI_NOINLINE void parse_chart(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                  Widget &w) {
  w = chart(label, str(n, "bind"));
  if (const YAML::Node ser = n["series"]; ser && !ser.IsSequence()) {
    ctx.warn("ari: chart '" + label + "' series: must be a list — ignored");
  } else if (ser) {
    for (const YAML::Node &e : ser) {
      ChartSeriesBind sb;
      if (e.IsScalar())
        sb.bind = e.Scalar();
      else if (e.IsMap())
        sb = {str(e, "bind"), str(e, "label"), str(e, "style")};
      if (sb.bind.empty()) {
        ctx.warn("ari: chart '" + label + "' has a series with no bind: — skipped");
        continue;
      }
      w.chart_series.push_back(std::move(sb));
    }
  }
  if (w.bind.empty() && w.chart_series.empty())
    ctx.warn("ari: chart '" + label + "' has neither bind: nor series: — it draws nothing");
  // log_y: a boolean, or a state path / computed expression read each frame (a boolean spelling
  // reads the same whatever flag()'s default).
  if (const YAML::Node v = n["log_y"]; v && v.IsScalar()) {
    const bool t = flag(n, "log_y", true), f = flag(n, "log_y", false);
    w.log_y = t == f ? (t ? "1" : "0") : v.Scalar();
  }
  const std::string legend = str(n, "legend", "top");
  if (legend == "right")
    w.legend = ChartLegend::Right;
  else if (legend == "none")
    w.legend = ChartLegend::Off;
  else if (legend != "top")
    ctx.warn("ari: chart '" + label + "' legend: '" + legend + "' is not top, right or none — top");
  w.x_label = str(n, "x_label");
  // x_time: utc or local (x is Unix seconds), a flag (true: utc), or a state path / computed
  // expression read each frame.
  if (const YAML::Node v = n["x_time"]; v && v.IsScalar()) {
    const bool t = flag(n, "x_time", true), f = flag(n, "x_time", false);
    std::string named = v.Scalar();
    std::transform(named.begin(), named.end(), named.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (t == f)
      w.x_time = t ? "utc" : "";
    else if (named == "utc" || named == "local")
      w.x_time = named;
    else if (named != "none")
      w.x_time = v.Scalar();
  } else if (v) {
    ctx.warn("ari: chart '" + label + "' x_time: must be utc, local, a flag or a key — ignored");
  }
  // x_span: the width of an x window ending at the newest x: a number, or a state path / computed
  // expression read each frame. x_view: a key holding a view of it (span, hi).
  if (const YAML::Node v = n["x_span"]; v && v.IsScalar()) {
    double span = 0.0;
    if (number_into(v, span) && !(span > 0.0 && std::isfinite(span)))
      ctx.warn("ari: chart '" + label + "' x_span: must be > 0 — ignored");
    else
      w.x_span = v.Scalar();
  } else if (v) {
    ctx.warn("ari: chart '" + label + "' x_span: must be a number or a key — ignored");
  }
  w.x_view = str(n, "x_view");
  w.x_zoom = flag(n, "x_zoom", false); // the wheel zooms the window, a drag pans it
  // overview: a range selector, a strip of the whole extent with a brush on the x_view's window.
  w.overview = flag(n, "overview", false);
  if (w.overview && w.x_view.empty())
    ctx.warn("ari: chart '" + label + "' overview: has no x_view: — it moves no other chart");
  w.cursor = str(n, "cursor");
  w.pick = str(n, "pick");
  const double dflt_height = w.overview ? 48.0 : 160.0;
  const double height = num(n, "height", dflt_height);
  if (!(height > 0.0))
    ctx.warn("ari: chart '" + label + "' height must be > 0 — " +
             std::to_string(static_cast<int>(dflt_height)));
  w.plot_height = height > 0.0 ? height : dflt_height;
  w.on = action(n); // optional: fired after a pick's write
}

// A settings editor: one for every key under a state subtree, from its metadata.
CVC_ARI_NOINLINE void parse_settings(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                     Widget &w) {
  w = settings(label, std::string());
  w.settings_roots.clear();
  const auto strings = [&](const char *key) {
    std::vector<std::string> out;
    const YAML::Node v = n[key];
    if (v && v.IsScalar()) {
      out.push_back(v.Scalar());
    } else if (v && v.IsSequence()) {
      for (const YAML::Node &e : v)
        if (e.IsScalar())
          out.push_back(e.Scalar());
        else
          ctx.warn("ari: settings '" + label + "' " + key + ": entries must be text — skipped");
    } else if (v) {
      ctx.warn("ari: settings '" + label + "' " + key + ": must be text or a list — ignored");
    }
    return out;
  };
  for (std::string &r : strings("root"))
    if (!r.empty())
      w.settings_roots.push_back(std::move(r));
  if (w.settings_roots.empty())
    ctx.warn("ari: settings '" + label + "' has no root: — it shows nothing");
  w.settings_filter = strings("filter");
  // groups: each entry a key (its place in the order), {key: title}, or {key: {title, help,
  // open}}.
  if (const YAML::Node gs = n["groups"]; gs && !gs.IsSequence()) {
    ctx.warn("ari: settings '" + label + "' groups: must be a list — ignored");
  } else if (gs) {
    for (const YAML::Node &e : gs) {
      SettingsGroupSpec g;
      if (e.IsScalar()) {
        g.key = e.Scalar();
      } else if (e.IsMap() && e.size() == 1) {
        const auto kv = *e.begin();
        g.key = kv.first.Scalar();
        if (kv.second.IsScalar()) {
          g.title = kv.second.Scalar();
        } else if (kv.second.IsMap()) {
          g.title = str(kv.second, "title");
          g.help = str(kv.second, "help");
          g.open = flag(kv.second, "open", false);
        }
      }
      if (g.key.empty()) {
        ctx.warn("ari: settings '" + label +
                 "' has a groups: entry that names no key (key, {key: title} or {key: {title, "
                 "help, open}}) — skipped");
        continue;
      }
      w.settings_groups.push_back(std::move(g));
    }
  }
  w.settings_search = flag(n, "search", false);
  w.settings_readouts = flag(n, "readouts", true);
  w.settings_open = flag(n, "open", false);
  w.commit_on_release = commit_on_release(ctx, n, label);
  w.on = action(n); // optional: after each committed write or reset
}

// docs/roadmap/ARIADNE_SHELL.md 4.14 `main_window:` on the outermost document: `bind:`, the state
// subtree read each frame, and the literal fields, as leaves (main_window.h), the defaults for
// leaves the subtree does not hold. `image:` and `video:` may be a URI alone; a colour may be
// written as text or [r, g, b]; a gradient's colours as a list, each a colour or {color, at}.
// `canvas:` (docs/roadmap/ARIADNE_CANVAS.md 5.1) gives leaves (bind, view as [x, y, w, h], fit,
// y_up) and, as a canvas: widget of the block's own, the handlers, pick:, pointer:, tooltip: and
// a view: that is a key or an expression.
CVC_ARI_NOINLINE std::shared_ptr<const MainWindowSpec> parse_main_window(Ctx &ctx,
                                                                         const YAML::Node &n) {
  auto spec = std::make_shared<MainWindowSpec>();
  if (!n.IsMap()) {
    ctx.warn("ari: main_window: must be a map (show:, image:, video:, color:, gradient:, "
             "canvas:, override:, bind:) — ignored");
    return spec;
  }
  const auto scalar_text = [](const YAML::Node &v) -> std::string {
    if (v.IsScalar())
      return v.Scalar();
    if (v.IsSequence() && v.size() == 3) { // [r, g, b]
      std::string t;
      for (const YAML::Node &c : v)
        t += (t.empty() ? "" : ",") + (c.IsScalar() ? c.Scalar() : std::string());
      return t;
    }
    return std::string();
  };
  const auto put = [&](const std::string &leaf, const YAML::Node &v) {
    const std::string t = scalar_text(v);
    if (t.empty())
      ctx.warn("ari: main_window: " + leaf + " must be a value — ignored");
    else
      spec->defaults.emplace_back(leaf, t);
  };
  const auto ext = [](const std::string &k) { return k.rfind("x-", 0) == 0; }; // ignored
  for (const auto &kv : n) {
    const std::string key = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
    const YAML::Node v = kv.second;
    if (ext(key))
      continue;
    if (key == "bind") {
      spec->bind = v.IsScalar() ? v.Scalar() : std::string();
      if (spec->bind.empty() || spec->bind.front() == '(') {
        ctx.warn("ari: main_window: bind: needs a state key (bind: shell.settings.main_window)");
        spec->bind.clear();
      }
    } else if (key == "show" || key == "color" || key == "override") {
      put(key, v);
    } else if (key == "image" || key == "video") {
      if (v.IsScalar()) {
        put(key + ".src", v);
        continue;
      }
      if (!v.IsMap()) {
        ctx.warn("ari: main_window: " + key + ": is a URI or { src, fit, auth" +
                 (key == "video" ? ", loop, muted" : "") + " } — ignored");
        continue;
      }
      for (const auto &f : v) {
        const std::string fk = f.first.IsScalar() ? f.first.Scalar() : std::string();
        if (fk == "src" || fk == "fit" || fk == "auth" ||
            (key == "video" && (fk == "loop" || fk == "muted")))
          put(key + "." + fk, f.second);
        else if (!ext(fk))
          ctx.warn("ari: main_window: " + key + ": has no key '" + fk + "' — ignored");
      }
    } else if (key == "canvas") {
      if (!v.IsMap()) {
        ctx.warn("ari: main_window: canvas: is { bind, view, fit, y_up, and a canvas:'s "
                 "handlers } — ignored");
        continue;
      }
      // The handlers and what else is the document's own: a canvas: widget's keys, parsed as one.
      // Its bind: is a stand-in, so it parses as a canvas with a list: the list it shows is the
      // canvas.bind leaf's, which emit_main_canvas sets on it each frame.
      YAML::Node own(YAML::NodeType::Map);
      own["canvas"] = "main window";
      own["bind"] = "main_window.canvas";
      for (const auto &f : v) {
        const std::string fk = f.first.IsScalar() ? f.first.Scalar() : std::string();
        if (fk == "bind" || fk == "fit" || fk == "y_up") {
          put("canvas." + fk, f.second);
        } else if (fk == "view") {
          if (f.second.IsSequence()) {
            std::string t;
            for (const YAML::Node &c : f.second)
              t += (t.empty() ? "" : ",") + (c.IsScalar() ? c.Scalar() : std::string("?"));
            spec->defaults.emplace_back("canvas.view", t);
          } else {
            own["view"] = f.second; // a key or an expression, read each frame
          }
        } else if (fk == "pick" || fk == "pointer" || fk == "on" || fk == "tooltip" ||
                   fk == "on_click" || fk == "on_hover" || fk == "on_hover_end" ||
                   fk == "on_drag" || fk == "on_drag_start" || fk == "on_drag_end") {
          own[fk] = f.second;
        } else if (!ext(fk)) {
          ctx.warn("ari: main_window: canvas: has no key '" + fk + "' — ignored");
        }
      }
      auto cw = std::make_shared<Widget>();
      parse_widget(ctx, own, *cw);
      spec->canvas = std::move(cw);
    } else if (key == "gradient") {
      if (!v.IsMap()) {
        ctx.warn("ari: main_window: gradient: is { angle, colors } — ignored");
        continue;
      }
      if (v["angle"])
        put("gradient.angle", v["angle"]);
      if (const YAML::Node cs = v["colors"]; cs && !cs.IsSequence()) {
        ctx.warn("ari: main_window: gradient: colors: must be a list — ignored");
      } else if (cs) {
        int i = 0;
        for (const YAML::Node &c : cs) {
          const std::string at = std::to_string(i);
          if (c.IsMap()) {
            put("gradient.colors." + at, c["color"]);
            if (c["at"])
              put("gradient.at." + at, c["at"]);
          } else {
            put("gradient.colors." + at, c);
          }
          ++i;
        }
      }
      for (const auto &f : v) {
        const std::string fk = f.first.IsScalar() ? f.first.Scalar() : std::string();
        if (fk != "angle" && fk != "colors" && !ext(fk))
          ctx.warn("ari: main_window: gradient: has no key '" + fk + "' — ignored");
      }
    } else {
      ctx.warn("ari: main_window: has no key '" + key + "' — ignored");
    }
  }
  // The literal fields must make sense on their own: a bad one warns once, here.
  std::vector<std::string> warns;
  (void)main_window_from_leaves(
      [&](std::string_view leaf) {
        for (const auto &[k, t] : spec->defaults)
          if (k == leaf)
            return t;
        return std::string();
      },
      &warns);
  for (std::string &w : warns)
    ctx.warn(w);
  return spec;
}

// docs/roadmap/ARIADNE_THEMES.md 4.1 `appearance:` on the outermost document: `bind:`, the state
// subtree its leaves are read from, and the literal fields, as leaves (appearance.h), the defaults
// for leaves the subtree does not hold. A literal `theme:` may name a theme document by URI,
// relative to this document or cvc://, never http(s) (Q16).
CVC_ARI_NOINLINE std::shared_ptr<const AppearanceSpec> parse_appearance(Ctx &ctx,
                                                                        const YAML::Node &n) {
  auto spec = std::make_shared<AppearanceSpec>();
  spec->base = ctx.base_dir;
  if (!n.IsMap()) {
    ctx.warn("ari: appearance: must be a map (theme:, mode:, terminal:, scale:, colors:, "
             "metrics:, fonts:, bind:) — ignored");
    return spec;
  }
  const auto ext = [](const std::string &k) { return k.rfind("x-", 0) == 0; }; // ignored
  const auto key_of = [](const YAML::Node &k) { return k.IsScalar() ? k.Scalar() : std::string(); };
  // A value as a leaf's text: a scalar, or [x, y] as "x,y".
  const auto text_of = [](const YAML::Node &v) -> std::string {
    if (v.IsScalar())
      return v.Scalar();
    if (v.IsSequence() && v.size() == 2 && v[0].IsScalar() && v[1].IsScalar())
      return v[0].Scalar() + "," + v[1].Scalar();
    return std::string();
  };
  const auto put = [&](const std::string &leaf, const YAML::Node &v) {
    const std::string t = text_of(v);
    if (t.empty())
      ctx.warn("ari: appearance: " + leaf + " must be a value — ignored");
    else
      spec->defaults.emplace_back(leaf, t);
  };
  for (const auto &kv : n) {
    const std::string key = key_of(kv.first);
    const YAML::Node v = kv.second;
    if (ext(key))
      continue;
    if (key == "bind") {
      spec->bind = v.IsScalar() ? v.Scalar() : std::string();
      if (spec->bind.empty() || spec->bind.front() == '(') {
        ctx.warn("ari: appearance: bind: needs a state key (bind: shell.settings.appearance)");
        spec->bind.clear();
      }
    } else if (key == "theme") {
      const std::string t = v.IsScalar() ? v.Scalar() : std::string();
      const std::string scheme =
          t.find("://") == std::string::npos ? std::string() : t.substr(0, t.find("://"));
      if (scheme == "http" || scheme == "https")
        ctx.warn("ari: appearance: theme: " + t +
                 " is refused: a theme is read from a file or cvc://, never the network "
                 "(ARIADNE_THEMES.md Q16)");
      else
        put(key, v);
    } else if (key == "mode" || key == "terminal" || key == "scale") {
      put(key, v);
    } else if (key == "colors") {
      if (!v.IsMap()) {
        ctx.warn("ari: appearance: colors: must be a map of roles — ignored");
        continue;
      }
      for (const auto &c : v) {
        const std::string role = key_of(c.first);
        if (ext(role))
          continue;
        if (ui_role_from_name(role))
          put("colors." + role, c.second);
        else
          ctx.warn("ari: appearance: colors: has no role '" + role + "' — ignored");
      }
    } else if (key == "metrics") {
      if (!v.IsMap()) {
        ctx.warn("ari: appearance: metrics: must be a map — ignored");
        continue;
      }
      const std::vector<std::string> names = ui_metric_names();
      for (const auto &m : v) {
        const std::string name = key_of(m.first);
        if (ext(name))
          continue;
        if (std::find(names.begin(), names.end(), name) != names.end())
          put("metrics." + name, m.second);
        else
          ctx.warn("ari: appearance: metrics: has no metric '" + name + "' — ignored");
      }
    } else if (key == "fonts") {
      if (!v.IsMap()) {
        ctx.warn("ari: appearance: fonts: is { ui, mono } — ignored");
        continue;
      }
      for (const auto &f : v) {
        const std::string role = key_of(f.first);
        if (ext(role))
          continue;
        if ((role != "ui" && role != "mono") || !f.second.IsMap()) {
          ctx.warn("ari: appearance: fonts: " + role +
                   " is not ui: or mono: { family, size, weight, file } — ignored");
          continue;
        }
        for (const auto &fk : f.second) {
          const std::string k = key_of(fk.first);
          if (k == "family" || k == "size" || k == "weight" || k == "file")
            put("fonts." + role + "." + k, fk.second);
          else if (!ext(k))
            ctx.warn("ari: appearance: fonts: " + role + ": has no key '" + k + "' — ignored");
        }
      }
    } else {
      ctx.warn("ari: appearance: has no key '" + key + "' — ignored");
    }
  }
  // The literal fields must make sense on their own: a bad one warns once, here.
  std::vector<std::string> warns;
  (void)appearance_from_leaves(
      nullptr,
      [&](std::string_view leaf) {
        for (const auto &[k, t] : spec->defaults)
          if (k == leaf)
            return t;
        return std::string();
      },
      &warns);
  for (std::string &w : warns)
    ctx.warn("ari: " + w);
  return spec;
}

// docs/roadmap/ARIADNE_SHELL.md 4.14 `contributes:` (a document's or a fragment's): its `settings:`
// pages, each `{ page, section, children }` (widgets of its own) or `{ page, section, root, ... }`
// (a settings: widget over subtrees of its own; filter:, groups:, search: as that widget takes
// them); and (4.7) its `menus:`, items by the title of the menu they join, and its
// `context_menus:`, items by the id of the right-click menu they join, each list as a menu's
// `items:`. Null when it adds nothing.
CVC_ARI_NOINLINE std::shared_ptr<const Contributions>
parse_contributes(Ctx &ctx, const YAML::Node &n, const std::string &where) {
  if (!n || n.IsNull())
    return nullptr;
  if (!n.IsMap()) {
    ctx.warn("ari: " + where +
             "contributes: must be a map (settings:, menus:, context_menus:) — ignored");
    return nullptr;
  }
  auto out = std::make_shared<Contributions>();
  for (const auto &kv : n) {
    const std::string key = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
    if (key == "menus" || key == "context_menus") {
      std::vector<ContributedMenu> &into = key == "menus" ? out->menus : out->context_menus;
      const char *what = key == "menus" ? "a menu's title" : "a right-click menu's id";
      if (!kv.second.IsMap()) {
        ctx.warn("ari: " + where + "contributes: " + key + ": maps " + what +
                 " to a list of items — ignored");
        continue;
      }
      for (const auto &m : kv.second) {
        const std::string name = m.first.IsScalar() ? m.first.Scalar() : std::string();
        if (name.empty() || !m.second.IsSequence()) {
          ctx.warn("ari: " + where + "contributes: " + key + ": '" + name + "' needs " + what +
                   " and a list of items — skipped");
          continue;
        }
        ContributedMenu menu;
        menu.name = name;
        parse_seq(ctx, m.second, menu.items);
        // ARIADNE_SHELL.md 4.7 (SH19c) sorted by section: (none first), then order:, then as
        // written
        std::stable_sort(menu.items.begin(), menu.items.end(),
                         [](const Widget &a, const Widget &b) {
                           if (a.menu_group != b.menu_group)
                             return a.menu_group < b.menu_group;
                           return a.menu_order < b.menu_order;
                         });
        if (!menu.items.empty())
          into.push_back(std::move(menu));
      }
      continue;
    }
    if (key.rfind("x-", 0) == 0)
      continue;
    if (key != "settings") {
      ctx.warn("ari: " + where + "contributes: has no key '" + key + "' — ignored");
      continue;
    }
    if (!kv.second.IsSequence()) {
      ctx.warn("ari: " + where + "contributes: settings: must be a list of pages — ignored");
      continue;
    }
    for (const YAML::Node &e : kv.second) {
      if (!e.IsMap()) {
        ctx.warn("ari: " + where +
                 "contributes: settings: a page is a map (page:, children: or root:) — skipped");
        continue;
      }
      SettingsPage page;
      page.title = str(e, "page");
      page.section = str(e, "section", "applications");
      if (page.section != "applications" && page.section != "main_window") {
        ctx.warn("ari: " + where + "contributes: settings: page '" + page.title + "' section '" +
                 page.section + "' is not applications or main_window — applications is used");
        page.section = "applications";
      }
      const bool kids = e["children"].IsDefined(), root = e["root"].IsDefined();
      if (kids == root) {
        ctx.warn("ari: " + where + "contributes: settings: page '" + page.title +
                 "' needs children: or root:, not both — skipped");
        continue;
      }
      page.body.kind = Kind::Group;
      if (kids) {
        parse_seq(ctx, e["children"], page.body.children);
      } else {
        page.body.children.emplace_back();
        parse_settings(ctx, e, "", page.body.children.back());
      }
      out->pages.push_back(std::move(page));
    }
  }
  if (out->pages.empty() && out->menus.empty() && out->context_menus.empty())
    return nullptr;
  return out;
}

// docs/roadmap/ARIADNE_SHELL.md 4.14 `app_settings: <section>` (or `type: app_settings` with
// `section:`): where the running applications' pages of that section are drawn.
CVC_ARI_NOINLINE void parse_app_settings(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                         Widget &w) {
  w = Widget{};
  w.kind = Kind::AppSettings;
  std::string section = str(n, "section", label.empty() ? std::string("applications") : label);
  if (section != "applications" && section != "main_window") {
    ctx.warn("ari: app_settings: section '" + section +
             "' is not applications or main_window — applications is used");
    section = "applications";
  }
  w.bind = section;
  w.label = section;
}

// A checkbox bound to a key.
CVC_ARI_NOINLINE void parse_checkbox(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                     Widget &w) {
  const std::string bind = str(n, "bind");
  check_bind(ctx, "checkbox", label, bind);
  w = checkbox(label, bind, flag(n, "def"));
  w.on = action(n); // optional: fired after each committed write, like input_text's
}

// An integer slider bound to a key.
CVC_ARI_NOINLINE void parse_slider_int(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                       Widget &w) {
  const std::string bind = str(n, "bind");
  check_bind(ctx, "slider_int", label, bind);
  const int lo = static_cast<int>(num(n, "lo", 0)), hi = static_cast<int>(num(n, "hi", 100));
  if (lo >= hi)
    ctx.warn("ari: slider_int '" + label + "' has lo >= hi");
  w = slider_int(label, bind, lo, hi, static_cast<int>(num(n, "def", 0)));
  w.range_from_key = range_from_key(ctx, n, "slider_int", label);
  w.commit_on_release = commit_on_release(ctx, n, label);
  w.on = action(n); // fired on the commit edge (drag end / key step), not every drag frame
}

// A number slider bound to a key.
CVC_ARI_NOINLINE void parse_slider_float(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                         Widget &w) {
  const std::string bind = str(n, "bind");
  check_bind(ctx, "slider_float", label, bind);
  const double lo = num(n, "lo", 0.0), hi = num(n, "hi", 1.0);
  if (lo >= hi)
    ctx.warn("ari: slider_float '" + label + "' has lo >= hi");
  w = slider_float(label, bind, lo, hi, num(n, "def", 0.0), str(n, "fmt", "%.3f"));
  w.range_from_key = range_from_key(ctx, n, "slider_float", label);
  w.log_scale = flag(n, "log", false);
  if (w.log_scale && !(lo > 0.0))
    ctx.warn("ari: slider_float '" + label + "' has log: true and lo <= 0; drawn linear");
  w.log_scale = w.log_scale && lo > 0.0;
  w.commit_on_release = commit_on_release(ctx, n, label);
  w.on = action(n);
}

// A combo, radio or radio_row, as `type` says: a radio is a combo shown open.
CVC_ARI_NOINLINE void parse_choice(Ctx &ctx, const YAML::Node &n, const std::string &type,
                                   const std::string &label, Widget &w) {
  const std::string bind = str(n, "bind");
  check_bind(ctx, type, label, bind);
  std::vector<std::string> opts;
  const YAML::Node o = n["options"];
  // options: a SEQUENCE is a static list; a SCALAR is a §4 computed expression (a list)
  // re-evaluated each frame.
  std::string opts_expr;
  if (o && o.IsSequence()) {
    for (const YAML::Node &e : o)
      if (e.IsScalar())
        opts.push_back(e.Scalar());
  } else if (o && o.IsScalar()) {
    opts_expr = o.Scalar();
  }
  if (opts.empty() && opts_expr.empty())
    ctx.warn("ari: " + type + " '" + label + "' has no options:");
  // values: a parallel list mapping each option label -> a stored value (e.g. an int key). Each
  // entry is stringified (a YAML int/float/string all become the stored string).
  std::vector<std::string> values;
  if (const YAML::Node v = n["values"]; v && v.IsSequence())
    for (const YAML::Node &e : v)
      if (e.IsScalar())
        values.push_back(e.Scalar());
  w = combo(label, bind, std::move(opts), str(n, "default", str(n, "def")));
  w.options_expr = opts_expr;
  w.on = action(n); // optional: fired after each pick's write
  if (type != "combo") {
    w.kind = Kind::Radio;
    w.radio_row = type == "radio_row";
  }
  if (!values.empty() && !opts_expr.empty())
    ctx.warn("ari: " + type + " '" + label +
             "' has both computed options: and values: — values ignored");
  else if (!values.empty() && values.size() != w.options.size())
    ctx.warn("ari: " + type + " '" + label + "' has " + std::to_string(values.size()) +
             " values: for " + std::to_string(w.options.size()) +
             " options: — value mapping ignored");
  else
    w.values = std::move(values);
}

// A list: rows of a state array, one selected, with Add / Remove.
CVC_ARI_NOINLINE void parse_list(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                 Widget &w) {
  w.kind = Kind::List;
  w.label = label;
  w.bind = str(n, "bind");
  check_bind(ctx, "list", label, w.bind);
  w.list_field = str(n, "field", "name");
  w.list_current = str(n, "current");
  w.list_add = flag(n, "add", false);
  w.list_remove = flag(n, "remove", false);
  w.list_rows = std::max(1, static_cast<int>(num(n, "rows", 6.0)));
  if (const YAML::Node ni = n["new_item"]; ni && ni.IsMap()) {
    for (const auto &kv : ni)
      if (kv.first.IsScalar() && kv.second.IsScalar())
        w.list_new.emplace_back(kv.first.Scalar(), kv.second.Scalar());
  } else if (ni) {
    ctx.warn("ari: list '" + label + "' has a new_item: that is not a map of fields — ignored");
  }
  w.on = action(n); // optional: fired after the user selects a row
  w.on_add = str(n, "on_add");
  w.on_remove = str(n, "on_remove");
}

// A text field bound to a key.
CVC_ARI_NOINLINE void parse_input_text(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                       Widget &w) {
  const std::string bind = str(n, "bind");
  check_bind(ctx, "input_text", label, bind);
  // on: is optional (send-on-commit), so unlike button we do not warn when it is absent.
  w = input_text(label, bind, action(n), str(n, "default", str(n, "def")));
  w.password = flag(n, "password", false); // shown masked
}

// A text_view: a scrollable text buffer, bind's text, its lines split on '\n'.
CVC_ARI_NOINLINE void parse_text_view(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                      Widget &w) {
  const std::string bind = str(n, "bind");
  check_bind(ctx, "text_view", label, bind);
  w = text_view(label, bind, str(n, "on_top"));
  w.view_height = num(n, "height", 0.0);
  if (!(w.view_height >= 0.0)) {
    ctx.warn("ari: text_view '" + label + "' height must be >= 0 — 0 (the rest of the window)");
    w.view_height = 0.0;
  }
  w.follow = flag(n, "follow", true);
  w.wrap = flag(n, "wrap", true);
}

// A message_input: a field to post a message, which Enter sends to on:.
CVC_ARI_NOINLINE void parse_message_input(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                          Widget &w) {
  const std::string bind = str(n, "bind");
  check_bind(ctx, "message_input", label, bind);
  w = message_input(label, bind, action(n));
  if (w.on.empty())
    ctx.warn("ari: message_input '" + label + "' has no on: — what is sent goes nowhere");
  w.hint = str(n, "hint");
  w.multiline = flag(n, "multiline", true);
  const double lines = num(n, "max_lines", 4.0), length = num(n, "max_length", 0.0);
  if (!(lines >= 1.0))
    ctx.warn("ari: message_input '" + label + "' max_lines must be >= 1 — 4");
  if (!(length >= 0.0))
    ctx.warn("ari: message_input '" + label + "' max_length must be >= 0 — no cap");
  w.max_lines = lines >= 1.0 ? static_cast<int>(lines) : 4;
  w.max_length = length >= 0.0 ? static_cast<int>(length) : 0;
  w.send = str(n, "send");
  w.live = flag(n, "live", false);   // the draft written to bind: as it is typed
  w.on_change = str(n, "on_change"); // ... and this run each time, event.text the draft
}

// An integer field bound to a key.
CVC_ARI_NOINLINE void parse_input_int(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                      Widget &w) {
  const std::string bind = str(n, "bind");
  check_bind(ctx, "input_int", label, bind);
  const int lo = static_cast<int>(num(n, "lo", 0)), hi = static_cast<int>(num(n, "hi", 0));
  if (lo > hi)
    ctx.warn("ari: input_int '" + label + "' has lo > hi");
  w = input_int(label, bind, lo, hi, static_cast<int>(num(n, "def", 0)), action(n));
}

// §10 a transfer-function editor bound to a cvc::tf::model key.
CVC_ARI_NOINLINE void parse_tf_editor(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                      Widget &w) {
  const std::string bind = str(n, "bind");
  check_bind(ctx, "tf_editor", label, bind);
  w = tf_editor(label, bind);
  w.on = action(n); // fired after each committed model write, like input_text's
  // Every other key is the editor's config (interactive_updates, height, layers, preset, the
  // overlay source overrides, ...): kept as props, which the Runtime reads each frame.
  if (n.IsMap())
    for (const auto &kv : n) {
      if (!kv.first.IsScalar())
        continue;
      const std::string key = kv.first.Scalar();
      if (key != "tf_editor" && !known_widget_key(key))
        w.props.entries.emplace_back(key, to_value(kv.second));
    }
  if (const Value *layers = w.props.find("layers"); layers && layers->kind == Value::Kind::Sequence)
    for (const Value &l : layers->items)
      if (l.scalar != "histogram" && l.scalar != "contour_spectrum" && l.scalar != "contour_tree")
        ctx.warn("ari: tf_editor '" + label + "' has an unknown layer '" + l.scalar +
                 "' (histogram | contour_spectrum | contour_tree)");
  if (const Value *preset = w.props.find("preset"); preset && !preset->scalar.empty()) {
    const auto &names = cvc::tf::model::preset_names();
    if (std::find(names.begin(), names.end(), preset->scalar) == names.end())
      ctx.warn("ari: tf_editor '" + label + "' has an unknown preset '" + preset->scalar + "'");
  }
}

// §G7 an RGB picker bound to an "r,g,b" key.
CVC_ARI_NOINLINE void parse_color(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                  Widget &w) {
  const std::string bind = str(n, "bind");
  check_bind(ctx, "color", label, bind);
  w = color_widget(label, bind, str(n, "default", str(n, "def")));
  w.on = action(n);
  // fmt: rgb (a field per channel, the default) or hex (one "#rrggbb" field).
  w.fmt = str(n, "fmt", "rgb");
  if (w.fmt != "rgb" && w.fmt != "hex") {
    ctx.warn("ari: color '" + label + "': fmt '" + w.fmt + "' is not rgb or hex -- rgb");
    w.fmt = "rgb";
  }
}

// An image: a host-published image, or a picture by URI (§5.11).
CVC_ARI_NOINLINE void parse_image(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                  Widget &w) {
  // size: W (a width; the height follows the picture), "N%" (that share of the line's width) or
  // [W, H] (a box the picture is fitted to).
  double w_px = 256.0, h_px = 0.0, fill = 0.0;
  parse_media_size(n["size"], w_px, h_px, fill);
  w = image_widget(label, str(n, "src"), w_px);
  w.img_h = h_px;
  w.img_fill = fill;
  w.img_max_h = num(n, "max_height", 0.0);
  w.img_max_aspect = num(n, "max_aspect", 0.0);
  if (w.img_max_aspect != 0.0 && w.img_max_aspect < 1.0) {
    ctx.warn("ari: image '" + label + "': max_aspect: " + str(n, "max_aspect") +
             " is under 1 (a box's long side over its short one) — ignored");
    w.img_max_aspect = 0.0;
  }
  w.bind = str(n, "bind"); // optional: the image name or URI comes from this key instead of src
  w.media_auth = str(n, "auth");
  w.media_status = str(n, "status");
  if (has(n, "fit") && !media::parse_fit(str(n, "fit"), w.img_fit))
    ctx.warn("ari: image '" + label + "': fit: '" + str(n, "fit") +
             "' is not contain, cover or fill — using contain");
  if (has(n, "shape") && !media::parse_shape(str(n, "shape"), w.img_shape))
    ctx.warn("ari: image '" + label + "': shape: '" + str(n, "shape") +
             "' is not rect or circle — using rect");
  if (!w.media_auth.empty() && !w.src.empty() && w.src[0] != '(' && !media::is_uri(w.src))
    ctx.warn("ari: image '" + label + "': auth: is for a picture by URL (src: https://...)");
  w.fullscreen_control = flag(n, "fullscreen", false); // §5.13 a click shows it alone
  w.badge = str(n, "badge");                           // §5.11 a label over the picture ("+3")
  w.save_menu = flag(n, "save", true); // §5.29 false: no Save image... in its context menu
}

// §5.13 a video or audio player, as `type` says: a source, controls, state keys.
CVC_ARI_NOINLINE void parse_media(Ctx &ctx, const YAML::Node &n, const std::string &type,
                                  const std::string &label, Widget &w) {
  w.kind = type == "video" ? Kind::Video : Kind::Audio;
  w.label = label;
  w.src = str(n, "src");
  w.media_auth = str(n, "auth");
  w.poster = str(n, "poster");
  w.bind = str(n, "bind");
  w.img_size = type == "video" ? 480.0 : 320.0;
  w.img_h = type == "video" ? 270.0 : 0.0;
  parse_media_size(n["size"], w.img_size, w.img_h, w.img_fill);
  w.img_max_h = num(n, "max_height", 0.0);
  if (has(n, "fit") && !media::parse_fit(str(n, "fit"), w.img_fit))
    ctx.warn("ari: " + type + " '" + label + "': fit: '" + str(n, "fit") +
             "' is not contain, cover or fill — using contain");
  // controls: false is a decorative picture (an avatar, a banner): it plays by itself, looping,
  // silent, unless the document says otherwise.
  w.controls = flag(n, "controls", true);
  w.autoplay = flag(n, "autoplay", !w.controls);
  w.loop = flag(n, "loop", !w.controls);
  w.muted = flag(n, "muted", !w.controls);
  if (has(n, "shape") && !media::parse_shape(str(n, "shape"), w.img_shape))
    ctx.warn("ari: " + type + " '" + label + "': shape: '" + str(n, "shape") +
             "' is not rect or circle — using rect");
  w.media_status = str(n, "status");
  w.fullscreen_control = flag(n, "fullscreen", false); // §5.13 a Full screen button
  if (w.fullscreen_control && w.kind == Kind::Audio)
    ctx.warn("ari: audio '" + label + "': fullscreen: is for a picture (image:, video:)");
  w.badge = str(n, "badge");           // §5.11 a label over the picture
  w.save_menu = flag(n, "save", true); // §5.29 false: no Save video... in its context menu
  if (!w.badge.empty() && w.kind == Kind::Audio)
    ctx.warn("ari: audio '" + label + "': badge: is for a picture (image:, video:)");
  if (w.src.empty())
    ctx.warn("ari: " + type + " '" + label + "' has no src: — it plays nothing");
}

// A button: its on: action, and a picture in place of its label (§5.27).
CVC_ARI_NOINLINE void parse_button(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                   Widget &w) {
  const std::string on = action(n);
  if (on.empty())
    ctx.warn("ari: button '" + label + "' has no on: action");
  w = button(label, on);
  // §5.27 a picture in place of the label, and the pressed-in look of the chosen one
  w.button_icon = str(n, "icon");
  w.media_auth = str(n, "auth");
  w.icon_size = static_cast<float>(std::max(0.0, num(n, "icon_size", 0.0)));
  w.default_button = flag(n, "default", false); // §5.10 Enter in its form's text fields presses it
  if (has(n, "selected")) {
    const YAML::Node s = n["selected"];
    const std::string v = s.IsScalar() ? s.Scalar() : std::string();
    if (v == "true" || v == "yes" || v == "on")
      w.selected = "true";
    else if (v == "false" || v == "no" || v == "off")
      w.selected = "false"; // one of a row, never the chosen one: drawn raised with the others
    else if (v.empty())
      w.selected.clear();
    else if (v.front() == '(') // an expression, read each frame
      w.selected = v;
    else
      ctx.warn("ari: button '" + label + "': selected: '" + v +
               "' is not true, false or an expression");
  }
  if (!w.button_icon.empty() && label.empty())
    ctx.warn("ari: button with icon: has no label: it shows nothing where the picture can't");
}

// A widget given as a word or a text (`- separator`, `- clock`, `- Hello`): a separator, the
// Windows menu, the tray's clock or bell, a spinner, else a text of it.
CVC_ARI_NOINLINE void parse_scalar_widget(const YAML::Node &n, Widget &w) {
  const std::string s = n.Scalar();
  if (s == "separator")
    w = separator();
  else if (s == "windows_menu")
    w = windows_menu();
  else if (s == "app_menus") // ARIADNE_SHELL.md 4.9 (SH19) the applications' menus, here
    w = app_menus();
  else if (s == "clock") // §5.22: the tray's clock, placed here among a menubar's tray icons
    w = tray_clock();
  else if (s == "bell") // §5.24: the tray's bell, placed here among a menubar's tray icons
    w = tray_bell();
  else if (s == "spinner")
    w = spinner("");
  else
    w = text(s);
}

// §5.32 a message box or a file dialog: the Runtime shows it, modal, while its `show:` key is true,
// writes the answer to `bind:` and runs `on:`. A message box's label is its text (an expression is
// read when it opens), and its buttons are `buttons:` (default OK); a file dialog's label is its
// title, and `accept:` what it takes (a list, or one comma-separated text).
CVC_ARI_NOINLINE void parse_dialog(Ctx &ctx, const YAML::Node &n, const std::string &type,
                                   const std::string &label, Widget &w) {
  const bool box = type == "message_box";
  w.kind = box ? Kind::MessageDialog : Kind::FileDialog;
  w.label = label;
  w.id = str(n, "id");
  w.bind = str(n, "bind");
  w.on = action(n);
  w.dialog.show = str(n, "show");
  if (w.dialog.show.empty())
    ctx.warn("ari: " + type + " '" + label + "' has no show: key, so it never opens");
  const auto words = [](const YAML::Node &v) {
    std::vector<std::string> out;
    if (v && v.IsSequence()) {
      for (const YAML::Node &e : v)
        if (e.IsScalar() && !e.Scalar().empty())
          out.push_back(e.Scalar());
    } else if (v && v.IsScalar()) {
      std::string item;
      for (const char c : v.Scalar() + ",") {
        if (c != ',') {
          item += c;
          continue;
        }
        const std::size_t a = item.find_first_not_of(" 	"), b = item.find_last_not_of(" 	");
        if (a != std::string::npos)
          out.push_back(item.substr(a, b - a + 1));
        item.clear();
      }
    }
    return out;
  };
  if (box) {
    w.dialog.title = str(n, "title");
    w.dialog.kind = str(n, "kind");
    if (!w.dialog.kind.empty() && w.dialog.kind != "info" && w.dialog.kind != "warning" &&
        w.dialog.kind != "error" && w.dialog.kind != "question") {
      ctx.warn("ari: message_box '" + label + "' kind: '" + w.dialog.kind +
               "' is not info, warning, error or question — info");
      w.dialog.kind.clear();
    }
    w.dialog.input = str(n, "input");
    w.password = flag(n, "password", false);
    w.options = words(n["buttons"]);
  } else {
    w.dialog.dir = str(n, "dir");
    w.options = words(n["accept"]);
  }
}

// A widget of a kind that holds no widgets, by `type`, into `w`: false when `type` is not one.
// Never on the way down, so its frame may be as large as its branches make it.
CVC_ARI_NOINLINE bool parse_leaf(Ctx &ctx, const YAML::Node &n, const std::string &type,
                                 const std::string &label, Widget &w) {
  if (type == "separator")
    w = separator();
  else if (type == "windows_menu") // §5.9: `windows_menu: View` puts the built-in Windows menu here
    w = windows_menu_setting(label);
  else if (type == "app_menus") // ARIADNE_SHELL.md 4.9 (SH19) the applications' menus, here
    w = app_menus();
  else if (type == "app_menu") { // ... one application's, by its mount id
    parse_menu_item(ctx, n, label, w);
    w.kind = Kind::AppMenu;
    w.bind = str(n, "app");
    if (w.bind.empty())
      ctx.warn("ari: app_menu '" + label + "' has no app: — it is a plain item");
  } else if (type == "menu_item")
    parse_menu_item(ctx, n, label, w);
  else if (type == "text")
    parse_text(ctx, n, label, w);
  else if (type == "spinner")
    parse_spinner(ctx, n, label, w);
  else if (type == "progress")
    parse_progress(ctx, n, label, w);
  else if (type == "plot")
    parse_plot(ctx, n, label, w);
  else if (type == "chart")
    parse_chart(ctx, n, label, w);
  else if (type == "heatmap") // a grid of cells from a subtree, coloured by a ramp
    parse_heatmap(ctx, n, label, w);
  else if (type == "canvas") // the shapes a program keeps in state, drawn in their own units
    parse_canvas(ctx, n, label, w);
  else if (type == "settings")
    parse_settings(ctx, n, label, w);
  else if (type == "app_settings") // ARIADNE_SHELL.md 4.14 the applications' settings pages
    parse_app_settings(ctx, n, label, w);
  else if (type == "checkbox")
    parse_checkbox(ctx, n, label, w);
  else if (type == "slider_int")
    parse_slider_int(ctx, n, label, w);
  else if (type == "slider_float")
    parse_slider_float(ctx, n, label, w);
  else if (type == "combo" || type == "radio" || type == "radio_row")
    parse_choice(ctx, n, type, label, w);
  else if (type == "list")
    parse_list(ctx, n, label, w);
  else if (type == "input_text")
    parse_input_text(ctx, n, label, w);
  else if (type == "text_view")
    parse_text_view(ctx, n, label, w);
  else if (type == "message_input")
    parse_message_input(ctx, n, label, w);
  else if (type == "input_int")
    parse_input_int(ctx, n, label, w);
  else if (type == "tf_editor")
    parse_tf_editor(ctx, n, label, w);
  else if (type == "color")
    parse_color(ctx, n, label, w);
  else if (type == "image")
    parse_image(ctx, n, label, w);
  else if (type == "video" || type == "audio")
    parse_media(ctx, n, type, label, w);
  else if (type == "button")
    parse_button(ctx, n, label, w);
  else if (type == "message_box" || type == "file_dialog")
    parse_dialog(ctx, n, type, label, w);
  else
    return false;
  return true;
}

// The kinds that hold widgets go on down: each fills in its own keys, parses its widgets into
// `w`, and leaves the rest of its keys to a function of its own, so that what stays in its frame
// on the way down is a few YAML nodes.

// A menubar: its menus and tray icons (children:, or items:), and how it collapses (§5.23).
CVC_ARI_NOINLINE void parse_menubar(Ctx &ctx, const YAML::Node &n, Widget &w) {
  w.kind = Kind::Menubar;
  parse_seq(ctx, has(n, "children") ? n["children"] : n["items"], w.children);
  w.collapse = menu_collapse_setting(ctx, has(n, "collapse") ? n["collapse"] : YAML::Node());
}

// A menu: its items (items:, or children:).
CVC_ARI_NOINLINE void parse_menu(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                 Widget &w) {
  w.kind = Kind::Menu;
  w.label = label;
  // ARIADNE_SHELL.md 4.9 (SH19) the application's own menu, spliced into its menu when mounted
  if (const std::string role = str(n, "role"); role == "app")
    w.app_role = true;
  else if (!role.empty())
    ctx.warn("ari: menu '" + label + "': role: '" + role + "' is not a role (app); ignored");
  parse_seq(ctx, has(n, "items") ? n["items"] : n["children"], w.children);
}

// A tray icon's keys besides its items: its tone, and §5.22 `icon:`, a picture in place of the
// glyph (a URI, a published image, or an expression), round, the bar's height: the glyph shows
// until it is ready.
CVC_ARI_NOINLINE void tray_icon_keys(const YAML::Node &n, const std::string &label, Widget &w) {
  w.label = label;
  w.badge = str(n, "badge");
  w.on = action(n);
  w.tone = str(n, "tone");
  w.button_icon = str(n, "icon");
  w.media_auth = str(n, "auth");
}

// A tray icon, at the menubar's right end: with items:, a click opens them as a menu.
CVC_ARI_NOINLINE void parse_tray_icon(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                      Widget &w) {
  w.kind = Kind::TrayIcon;
  tray_icon_keys(n, label, w);
  parse_seq(ctx, n["items"], w.children);
}

// A window's (or an overlay's) keys besides its children.
CVC_ARI_NOINLINE void window_keys(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                  Widget &w) {
  w.id = str(n, "id");
  w.bind =
      str(n, "bind"); // optional: a computed/state-bound VISIBLE TITLE (else the `window:` label)
  parse_pos(n, w);
  w.size = parse_size(n["size"]);                     // §3.0.3b window sizing (%/px/auto)
  w.layout = parse_layout(n["layout"]);               // §3.0.3b window-body layout (grid/tracks)
  w.frame_border = parse_frame_border(n["frame"]);    // §3.0.3b border width
  w.closable = flag(n, "closable", true);             // §5.9 a close (X) button + tree.<id>.open
  w.maximizable = flag(n, "maximizable", true);       // §5.9 a maximize button + .maximized
  w.start_maximized = start_maximized(ctx, n, label); // §5.9 maximized: true | phone
  w.resizable = flag(n, "resizable", true);           // §5.9 the user resizes it by an edge
  w.modal = flag(n, "modal", false);                  // §5.32 the others take no input meanwhile
  w.drag_anywhere = flag(n, "drag_anywhere", false);  // §5.9 its body moves it too
}

// A window or an overlay: its title (the label) and its children.
CVC_ARI_NOINLINE void parse_window(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                   Widget &w) {
  w.kind = Kind::Window;
  w.label = label;
  parse_seq(ctx, n["children"], w.children);
  window_keys(ctx, n, label, w);
}

// The title of tab bar `w`'s last tab, from its node `k`: its tab: (else its label:, or title:,
// as a group keeps no label of its own), else the child's label, else its place.
CVC_ARI_NOINLINE void tab_title(const YAML::Node &k, Widget &w) {
  std::string title = k.IsMap() ? str(k, "tab", str(k, "label", str(k, "title"))) : std::string();
  if (title.empty())
    title = w.children.back().label;
  if (title.empty())
    title = "Tab " + std::to_string(w.children.size());
  w.tab_titles.push_back(std::move(title));
}

// A tab bar over options: alone (no children): the options, or a computed list of them, and
// the values they store.
CVC_ARI_NOINLINE void tab_options(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                  Widget &w) {
  const YAML::Node o = n["options"];
  if (o && o.IsSequence()) {
    for (const YAML::Node &e : o)
      if (e.IsScalar())
        w.options.push_back(e.Scalar());
  } else if (o && o.IsScalar()) {
    w.options_expr = o.Scalar();
  }
  if (const YAML::Node v = n["values"]; v && v.IsSequence() && w.options_expr.empty()) {
    for (const YAML::Node &e : v)
      if (e.IsScalar())
        w.values.push_back(e.Scalar());
    if (w.values.size() != w.options.size()) {
      ctx.warn("ari: tabs '" + label + "' has " + std::to_string(w.values.size()) +
               " values: for " + std::to_string(w.options.size()) +
               " options: — value mapping ignored");
      w.values.clear();
    }
  }
  if (w.options.empty() && w.options_expr.empty())
    ctx.warn("ari: tabs '" + label + "' has neither children: nor options:");
}

// A tab bar's keys besides its tabs.
CVC_ARI_NOINLINE void tabs_keys(const YAML::Node &n, const std::string &label, Widget &w) {
  w.kind = Kind::Tabs;
  w.label = label;
  w.bind = str(n, "bind");
  w.on = action(n); // optional: fired after the user picks another tab
  w.sdef = str(n, "default", str(n, "def"));
}

// A tab bar bound to a key: over its children, one tab a child, or over options: alone.
CVC_ARI_NOINLINE void parse_tabs(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                 Widget &w) {
  tabs_keys(n, label, w);
  const YAML::Node kids = n["children"];
  if (!(kids && kids.IsSequence() && kids.size() > 0)) {
    tab_options(ctx, n, label, w);
    return;
  }
  w.children.reserve(kids.size());
  for (const YAML::Node &k : kids) {
    w.children.emplace_back();
    parse_widget(ctx, k, w.children.back());
    tab_title(k, w);
  }
}

// A table's rows' or a tree's nodes' selection: `select:` (none, single or multi; a flag is single
// or none; `dflt` without one, or single when a selection: key is given), the `selection:` key it
// is kept at, and the `on_select:` and `on_activate:` handlers.
CVC_ARI_NOINLINE void parse_row_select(Ctx &ctx, const YAML::Node &n, const std::string &name,
                                       SelectMode dflt, RowSelect &out) {
  out.selection = str(n, "selection");
  out.on_select = str(n, "on_select");
  out.on_activate = str(n, "on_activate");
  out.mode = !out.selection.empty() && dflt == SelectMode::Off ? SelectMode::Single : dflt;
  if (const YAML::Node s = n["select"]; s) {
    const std::string v = s.IsScalar() ? s.Scalar() : std::string();
    if (v == "none")
      out.mode = SelectMode::Off;
    else if (v == "single")
      out.mode = SelectMode::Single;
    else if (v == "multi" || v == "multiple")
      out.mode = SelectMode::Multi;
    else if (s.IsScalar() && (flag_scalar(s, false) || !flag_scalar(s, true)))
      out.mode = flag_scalar(s, false) ? SelectMode::Single : SelectMode::Off;
    else
      ctx.warn(name + ": select: '" + v + "' is not none, single or multi — ignored");
  }
  if (out.mode == SelectMode::Off && !out.on_select.empty())
    ctx.warn(name + ": on_select: with select: none never runs");
}

// A table's `columns:` or `cells:` from state, `{bind: <key>}`: the key. A bind: that is no state
// key (none, or an expression) is none; another key beside it is ignored. Both warn.
CVC_ARI_NOINLINE std::string table_state_key(Ctx &ctx, const YAML::Node &m,
                                             const std::string &where) {
  for (const auto &kv : m)
    if (kv.first.IsScalar() && kv.first.Scalar() != "bind" && kv.first.Scalar().rfind("x-", 0) != 0)
      ctx.warn(where + " " + kv.first.Scalar() + ": is not { bind } — ignored");
  std::string key = str(m, "bind");
  const std::size_t at = key.find_first_not_of(" \t\r\n");
  if (at == std::string::npos) {
    ctx.warn(where + " has no bind: — none");
    key.clear();
  } else if (key[at] == '(') {
    ctx.warn(where + " {bind} takes a state key, not an expression — none");
    key.clear();
  }
  return key;
}

// A table's keys besides its cells: the sort's bind and on:, its columns (each a label, a width as
// a col_widths entry takes it, and a sort key; or `{bind: key}`, from state each frame), rows:,
// and the grid they make (resizable: by default, borders:, the header row); and its rows'
// selection (parse_row_select) with row_key:.
CVC_ARI_NOINLINE void table_keys(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                 Widget &w) {
  const std::string name = "ari: table '" + (has(n, "id") ? str(n, "id") : label) + "'";
  std::vector<TableColumn> columns;
  std::string columns_bind;
  if (const YAML::Node cols = n["columns"]; cols && cols.IsSequence()) {
    for (const YAML::Node &c : cols) {
      TableColumn col;
      if (c.IsMap()) {
        col.label = str(c, "label");
        const Extent e = parse_extent(c["width"]);
        col.width.unit = e.unit;
        col.width.value = e.value;
        col.sort = str(c, "sort");
      } else if (c.IsScalar()) {
        col.label = c.Scalar(); // a column with only its label
      } else {
        ctx.warn(name + " has a column that is not { label, width, sort } — an empty one");
      }
      columns.push_back(std::move(col));
    }
  } else if (cols && cols.IsMap()) {
    columns_bind = table_state_key(ctx, cols, name + ": columns:");
  }
  if (columns.empty() && columns_bind.empty())
    ctx.warn(name + " has no columns: — it draws nothing");
  w = table(std::string(), std::move(columns), str(n, "rows"), {}, str(n, "bind"), action(n),
            flag(n, "resizable", true));
  w.label = label;
  parse_borders(n["borders"], w.layout);
  w.layout.fill = flag(n, "fill"); // the rest of its window, both ways
  if (!has(n, "rows"))
    ctx.warn(name + " has no rows: — it draws its header alone");
  const bool selects = has(n, "select") || has(n, "selection") || has(n, "on_select") ||
                       has(n, "on_activate") || has(n, "row_key");
  if (selects || !columns_bind.empty()) {
    auto spec = std::make_shared<TableSpec>(*w.table);
    spec->columns_bind = std::move(columns_bind);
    if (selects) {
      parse_row_select(ctx, n, name, SelectMode::Off, spec->select);
      spec->row_key = str(n, "row_key");
      if (!spec->row_key.empty() && spec->select.mode == SelectMode::Off)
        ctx.warn(name + ": row_key: names rows for a selection, and it has no select: — unused");
    }
    w.table = std::move(spec);
  }
}

// A tree over the children of its bind: (each node opening onto its own), selected into a key,
// with its label field, how deep it goes, its height and its handlers.
CVC_ARI_NOINLINE void parse_tree(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                 Widget &w) {
  const std::string name = "ari: tree '" + (has(n, "id") ? str(n, "id") : label) + "'";
  w = tree(std::string(), str(n, "bind"));
  w.label = label;
  auto spec = std::make_shared<TreeSpec>();
  parse_row_select(ctx, n, name, SelectMode::Single, spec->select);
  spec->field = str(n, "field");
  spec->on_expand = str(n, "on_expand");
  spec->empty = str(n, "empty");
  for (auto [key, out] : {std::pair<const char *, int *>{"depth", &spec->depth},
                          std::pair<const char *, int *>{"rows", &spec->rows}}) {
    if (!has(n, key))
      continue;
    const double v = num(n, key, -1.0);
    if (v < 0.0)
      ctx.warn(name + ": " + key + ": is a count, 0 or more — ignored");
    else
      *out = static_cast<int>(std::min(v, 1e6));
  }
  w.tree = std::move(spec);
  if (w.bind.empty())
    ctx.warn(name + " has no bind: — it has no root, and shows nothing");
}

// A table: its keys, then its cells (the row template, one per column), as many as it has columns;
// or `cells: {bind: key}`, row i's column j the text at <key>.<i>.<j>. Columns and cells from
// state go together: one from state with the other a list warns, and draws what it can (a list of
// cells under columns from state: column j the list's cell j, empty past its end; cells from state
// under a list of columns: those columns, each row's cells from state).
CVC_ARI_NOINLINE void parse_table(Ctx &ctx, const YAML::Node &n, const std::string &label,
                                  Widget &w) {
  table_keys(ctx, n, label, w);
  const std::string name = "ari: table '" + (has(n, "id") ? str(n, "id") : label) + "'";
  const bool columns_bound = !w.table->columns_bind.empty();
  if (const YAML::Node cells = n["cells"]; cells && cells.IsMap()) {
    auto spec = std::make_shared<TableSpec>(*w.table);
    spec->cells_bind = table_state_key(ctx, cells, name + ": cells:");
    if (!spec->cells_bind.empty() && !columns_bound && !spec->columns.empty())
      ctx.warn(name + ": cells: {bind} under a columns: list — row i's column j is the text at " +
               spec->cells_bind + ".<i>.<j>; give columns: {bind} too, or a cell per column");
    w.table = std::move(spec);
    return;
  }
  parse_seq(ctx, n["cells"], w.children);
  const std::size_t cols = w.table->columns.size(), cells = w.children.size();
  if (columns_bound && cells > 0)
    ctx.warn(name + ": columns: {bind} over a cells: list — column j draws the list's cell j, and "
                    "a column past its end is empty; give cells: {bind} too");
  else if (columns_bound)
    ctx.warn(name + " has no cells: — its rows are empty; give cells: {bind}");
  else if (cells != cols && cols > 0)
    ctx.warn(name + " has " + std::to_string(cells) + " cells: for " + std::to_string(cols) +
             " columns: — " +
             (cells > cols ? "the extra cells are dropped" : "the missing cells are empty"));
  if (cells > cols && !columns_bound)
    w.children.erase(w.children.begin() + static_cast<std::ptrdiff_t>(cols), w.children.end());
  for (Widget &c : w.children)
    if (!c.repeat.empty()) {
      ctx.warn(name + ": a cell's repeat: is ignored — rows: repeats the cells");
      c.repeat.clear();
    }
}

// A custom widget's props: every key the loader does not read itself, for its emit fn; and a
// warning when no handler is registered for `type`.
CVC_ARI_NOINLINE void custom_props(Ctx &ctx, const YAML::Node &n, const std::string &type,
                                   Widget &w) {
  w.props.kind = Value::Kind::Map;
  if (n.IsMap())
    for (const auto &kv : n) {
      if (!kv.first.IsScalar())
        continue;
      const std::string key = kv.first.Scalar();
      // known_widget_key already excludes "type"; do NOT also skip a prop whose name
      // equals the type VALUE (e.g. `gauge: 0.8` on `type: gauge`) — that dropped
      // real config. Matches the scene-node capture.
      if (!known_widget_key(key))
        w.props.entries.emplace_back(key, to_value(kv.second));
    }
  if (!has_widget_type(*ctx.app, type))
    ctx.warn("ari: widget type '" + type +
             "' has no registered handler (register_widget_type) — draws a placeholder");
}

// A CUSTOM widget type (§ extensibility), kept as Kind::Custom with its props and children, for a
// registered emit fn (register_widget_type) to render. (No longer silently collapsed to an empty
// group.) An unregistered type draws a labelled placeholder at emit; validation still warns if it
// is a typo.
CVC_ARI_NOINLINE void parse_custom(Ctx &ctx, const YAML::Node &n, const std::string &type,
                                   const std::string &label, Widget &w) {
  w.kind = Kind::Custom;
  w.custom_type = type;
  w.label = label;
  w.bind = str(n, "bind");
  w.on = action(n);
  parse_seq(ctx, n["children"].IsDefined() ? n["children"] : n["items"], w.children);
  custom_props(ctx, n, type, w);
}

// A map with no `type:` and no short-form key whose first key is not children: — a typo'd widget
// (e.g. `- frobnicate: ...`), said so: a custom widget is declared with `type:`, so a lone unknown
// key is more likely a mistake.
CVC_ARI_NOINLINE void warn_unknown_widget_key(Ctx &ctx, const YAML::Node &n) {
  std::string first_key;
  for (const auto &kv : n) {
    first_key = kv.first.Scalar();
    break;
  }
  ctx.warn("ari: unrecognized widget key '" + first_key +
           "' — not a known widget type; loaded as an empty group");
}

// §3.0.3b a group's layout (a grid / sized tracks) and size.
CVC_ARI_NOINLINE void group_keys(const YAML::Node &n, Widget &w) {
  w.layout = parse_layout(n["layout"]);
  w.size = parse_size(n["size"]);
  w.max_width = std::max(0.0, num(n, "max_width", 0.0));
  w.scroll = flag(n, "scroll");
}

// A group or a panel, or a map with no widget type, `type` empty: a bare `{ children: [...] }` is a
// valid anonymous group.
CVC_ARI_NOINLINE void parse_group(Ctx &ctx, const YAML::Node &n, const std::string &type,
                                  Widget &w) {
  if (type.empty() && !has(n, "children") && n.size() > 0)
    warn_unknown_widget_key(ctx, n);
  parse_seq(ctx, n["children"], w.children); // `w` is a group already
  group_keys(n, w);
}

// The widget `n` is, built in `w`: a word or a text, an include: or a load: entry, a kind with no
// widgets of its own (parse_leaf), or one with some, which goes on down. Every function on the way
// down keeps a small frame (§6.7); parse_leaf, which never goes down, holds the rest.
void parse_widget_impl(Ctx &ctx, const YAML::Node &n, Widget &w) {
  if (n.IsScalar()) {
    parse_scalar_widget(n, w);
    return;
  }
  if (!n.IsMap()) {
    ctx.warn("ari: a widget list item is neither a map nor a scalar — ignored");
    return; // an empty group
  }

  // §12 modularization: `include: <unit>` instantiates an in-document `units:` template with
  // its args substituted. Handled before the widget-type dispatch (include is not a widget kind).
  if (n["include"].IsDefined()) {
    expand_include(ctx, n, w);
    return;
  }
  // §12 module mount: `load: <uri>` mounts an external .ari fragment as an isolated, scoped
  // sub-module. Also handled before the widget-type dispatch (load is not a widget kind).
  if (n["load"].IsDefined()) {
    expand_load(ctx, n, w);
    return;
  }
  // docs/roadmap/ARIADNE_SHELL.md 4.2 `mounts: <key>`: the mounts the Runtime makes at run time,
  // one per child of the key. Not a widget type either: the loader reads only the slot.
  if (n["mounts"].IsDefined()) {
    parse_mounts(ctx, n, w);
    return;
  }

  std::string label;
  const std::string type = widget_type(n, label);
  if (type == "menubar")
    parse_menubar(ctx, n, w);
  else if (type == "menu")
    parse_menu(ctx, n, label, w);
  else if (type == "tray_icon") // an icon at the menubar's right end
    parse_tray_icon(ctx, n, label, w);
  else if (type == "window" || type == "overlay")
    parse_window(ctx, n, label, w);
  else if (type == "tabs")
    parse_tabs(ctx, n, label, w);
  else if (type == "tree")
    parse_tree(ctx, n, label, w);
  else if (type == "table")
    parse_table(ctx, n, label, w);
  else if (parse_leaf(ctx, n, type, label, w))
    return;
  else if (!type.empty() && type != "group" && type != "panel")
    parse_custom(ctx, n, type, label, w);
  else
    parse_group(ctx, n, type, w);
}

// Build the kind-specific widget, then attach the fields common to EVERY kind. Keeps
// per-kind branches focused on their own params and guarantees a new shared field is
// wired for all kinds at once. §4 read-lane: visible_when is a state_exec predicate the
// Runtime re-evaluates each frame (empty = always visible).
// §3 `repeat: {children: key}`: the template is drawn once per child of the state key, each
// instance named by its child (`{key}`), not by its place.
void parse_repeat_children(Ctx &ctx, const YAML::Node &rep, Widget &w) {
  const std::string where = "'" + (w.id.empty() ? w.label : w.id) + "': ";
  for (const auto &kv : rep)
    if (kv.first.IsScalar() && kv.first.Scalar() != "children")
      ctx.warn("ari: " + where + "repeat: has an unknown key '" + kv.first.Scalar() +
               "' (it takes a count, or {children: key}) — ignored");
  const std::string key = str(rep, "children");
  if (key.empty()) {
    ctx.warn("ari: " + where + "repeat: {children: ...} needs a state key — not repeated");
    return;
  }
  if (key.front() == '(') {
    ctx.warn("ari: " + where + "repeat: {children: " + key +
             "} takes a state key, not an expression — not repeated");
    return;
  }
  w.repeat = key;
  w.repeat_children = true;
}

// True if any widget in the subtree (excluding the root) carries a `repeat`. A loop over a list of
// the widgets still to look in, not a call a level (§6.7).
bool any_descendant_repeats(const Widget &w) {
  std::vector<const Widget *> todo{&w};
  while (!todo.empty()) {
    const Widget *at = todo.back();
    todo.pop_back();
    for (const Widget &c : at->children) {
      if (!c.repeat.empty())
        return true;
      todo.push_back(&c);
    }
  }
  return false;
}

// §5.12 background: on a window / overlay / group — a map (src | bind, auth, fit, opacity,
// terminal, banner_rows, status), or a bare URI or image name for src.
// §5.26 whether a colour's text is an expression, computed each frame: it starts with '('.
bool is_color_expr(const std::string &s) {
  const std::size_t at = s.find_first_not_of(" \t\n\r");
  return at != std::string::npos && s[at] == '(';
}

// §5.26 three numbers [r, g, b] (0..1, clamped) in `c` into out; false for anything else.
bool rgb_seq(const YAML::Node &c, float out[3]) {
  if (!c.IsSequence() || c.size() < 3)
    return false;
  float v[3];
  for (std::size_t i = 0; i < 3; ++i) {
    if (!c[i].IsScalar())
      return false;
    try {
      v[i] = c[i].as<float>();
    } catch (const std::exception &) {
      return false;
    }
  }
  for (int i = 0; i < 3; ++i)
    out[i] = std::clamp(v[i], 0.0f, 1.0f);
  return true;
}

// §5.26 one colour as a document writes it: [r, g, b], "#rrggbb", c0..c7 or "r,g,b" (into
// `fixed`), or { bind: key } read each frame, or "(expr)" computed each frame (into `src`). False
// when it is none of them (`fixed` and `src` untouched); "none" is no colour, and true.
bool one_color(const YAML::Node &c, ItemColor &fixed, std::string &src) {
  if (c.IsMap()) {
    src = str(c, "bind");
    return !src.empty();
  }
  if (c.IsSequence())
    return (fixed.set = rgb_seq(c, fixed.rgb));
  if (!c.IsScalar())
    return false;
  const std::string &s = c.Scalar();
  if (is_color_expr(s)) {
    src = s;
    return true;
  }
  if (is_no_color(s))
    return true;
  return (fixed.set = parse_color_text(s, fixed.rgb));
}

constexpr const char *kColorForms =
    "[r, g, b], \"#rrggbb\", c0..c7, { bind: <key> } or an expression";

// §10.2 one of a tooltip's sizes: px (a number, 0 or more), or "N%" of the screen (0 to 100).
bool tooltip_extent(const YAML::Node &v, TooltipExtent &out) {
  if (!v || !v.IsScalar())
    return false;
  std::string s = v.Scalar();
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
    s.pop_back();
  const bool percent = !s.empty() && s.back() == '%';
  if (percent)
    s.pop_back();
  if (s.empty())
    return false;
  char *end = nullptr;
  const double d = std::strtod(s.c_str(), &end);
  if (end != s.c_str() + s.size() || !std::isfinite(d) || d < 0.0 || (percent && d > 100.0))
    return false;
  out.value = static_cast<float>(d);
  out.percent = percent;
  return true;
}

void read_font(Ctx &ctx, const YAML::Node &n, WidgetFont &f, const std::string &p);

// §10.2 `tooltip:` written as a map: `text:` (Widget::tooltip, text or an expression) and how the
// tooltip looks (Widget::tooltip_spec). A key not known, or a value that does not read, warns, and
// that key is left out. A map with neither text: nor image: is no tooltip.
void parse_tooltip(Ctx &ctx, const YAML::Node &t, Widget &w) {
  TooltipSpec &sp = w.tooltip_spec;
  TooltipOptions &o = sp.look;
  const std::string where = "ari: '" + w.label + "' tooltip ";
  const auto bad = [&](const std::string &key, const std::string &is) {
    ctx.warn(where + key + ": is " + is + " — left out");
  };
  for (const auto &kv : t) {
    const std::string k = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
    const YAML::Node v = kv.second;
    if (k == "text") {
      if (v.IsScalar())
        w.tooltip = v.Scalar();
      else
        bad(k, "text, or an expression");
    } else if (k == "width" || k == "height" || k == "max_width" || k == "max_height") {
      TooltipExtent &e = k == "width"       ? o.width
                         : k == "height"    ? o.height
                         : k == "max_width" ? o.max_width
                                            : o.max_height;
      if (!tooltip_extent(v, e))
        bad(k, "px (0 or more) or \"N%\" of the screen");
    } else if (k == "font") {
      read_font(ctx, v, o.font, where); // §10.2 `font:`'s forms, as on a widget
    } else if (k == "color" || k == "background") {
      ItemColor &c = k == "color" ? o.color : o.background;
      std::string &src = k == "color" ? sp.color_src : sp.background_src;
      if (!one_color(v, c, src))
        bad(k, kColorForms);
    } else if (k == "border") {
      if (v.IsScalar() && v.Scalar() == "none")
        o.no_border = true;
      else if (!one_color(v, o.border, sp.border_src))
        bad(k, std::string(kColorForms) + ", or none");
    } else if (k == "padding") {
      double d = 0.0;
      float xy[2] = {0.0f, 0.0f};
      if (number_into(v, d))
        xy[0] = xy[1] = static_cast<float>(d);
      else if (!(v.IsSequence() && v.size() == 2 && numbers_into(v, 2, xy))) {
        bad(k, "px, one number or [x, y], each 0 to 64");
        continue;
      }
      if (xy[0] < 0.0f || xy[0] > 64.0f || xy[1] < 0.0f || xy[1] > 64.0f) {
        bad(k, "px, one number or [x, y], each 0 to 64");
        continue;
      }
      o.pad_x = xy[0];
      o.pad_y = xy[1];
    } else if (k == "image") {
      if (v.IsScalar()) {
        sp.image_src = v.Scalar();
      } else if (v.IsMap()) {
        sp.image_src = str(v, "src");
        sp.image_bind = str(v, "bind");
        sp.image_auth = str(v, "auth");
        sp.image_status = str(v, "status");
        for (const auto &f : v) {
          const std::string fk = f.first.IsScalar() ? f.first.Scalar() : std::string();
          if (fk != "src" && fk != "bind" && fk != "auth" && fk != "status" &&
              fk.rfind("x-", 0) != 0)
            ctx.warn(where + "image: has no key '" + fk + "' (src, bind, auth, status) — ignored");
        }
        if (sp.image_src.empty() && sp.image_bind.empty())
          bad(k, "a picture: a URI or a published image's name, or a map with src: or bind:");
      } else {
        bad(k, "a picture: a URI or a published image's name, or a map with src: or bind:");
      }
    } else if (k.rfind("x-", 0) != 0) {
      ctx.warn(where + "has no key '" + k +
               "' (text, width, height, max_width, max_height, font, color, background, border, "
               "padding, image) — ignored");
    }
  }
  if (w.tooltip.empty() && sp.image_src.empty() && sp.image_bind.empty()) {
    ctx.warn(where + "has neither text: nor image: — no tooltip");
    sp = TooltipSpec();
  }
}

// §5.26 a text's, radio's, button's or menu item's `color:`. On a radio it may also be a list, one
// colour per option: [c0, c1, ...] or "c0;c1;...".
void parse_item_color(Ctx &ctx, const YAML::Node &c, Widget &w) {
  ItemColor fixed;
  if (one_color(c, fixed, w.color_src)) {
    w.has_text_color = fixed.set;
    std::copy(fixed.rgb, fixed.rgb + 3, w.text_color);
    return;
  }
  if (w.kind == Kind::Radio) {
    std::vector<ItemColor> list;
    bool ok = c.IsScalar() && parse_color_list(c.Scalar(), list);
    if (c.IsSequence()) {
      ok = true;
      for (const YAML::Node &e : c) {
        ItemColor ic;
        std::string dynamic;
        if (!one_color(e, ic, dynamic) || !dynamic.empty()) {
          ok = false;
          break;
        }
        list.push_back(ic);
      }
    }
    if (ok) {
      w.option_colors = std::move(list);
      return;
    }
  }
  ctx.warn("ari: '" + w.label + "' color: is " + kColorForms +
           (w.kind == Kind::Radio ? ", or a list of colours, one per option" : "") +
           " — drawn in the default colour");
}

void parse_background(Ctx &ctx, const YAML::Node &n, Widget &w) {
  if (w.kind != Kind::Window && w.kind != Kind::Group && w.kind != Kind::Canvas) {
    ctx.warn("ari: background: is for a window, overlay, group or canvas — ignored");
    return;
  }
  Background &bg = w.background;
  if (n.IsScalar()) {
    bg.src = n.Scalar();
    return;
  }
  if (n.IsSequence()) { // §5.26 `background: [r, g, b]`: a fill
    bg.color.set = rgb_seq(n, bg.color.rgb);
    if (!bg.color.set)
      ctx.warn("ari: background: a list is a colour, [r, g, b] — ignored");
    return;
  }
  if (!n.IsMap()) {
    ctx.warn("ari: background: must be a map (src, color, fit, opacity, ...) or a URL — ignored");
    return;
  }
  if (const YAML::Node c = n["color"]; c && !one_color(c, bg.color, bg.color_src))
    ctx.warn(std::string("ari: background color: is ") + kColorForms + " — ignored");
  bg.src = str(n, "src");
  bg.bind = str(n, "bind");
  bg.auth = str(n, "auth");
  bg.status = str(n, "status");
  if (has(n, "fit") && !media::parse_fit(str(n, "fit"), bg.fit))
    ctx.warn("ari: background fit: '" + str(n, "fit") +
             "' is not contain, cover or fill — using cover");
  bg.opacity = static_cast<float>(std::clamp(num(n, "opacity", 1.0), 0.0, 1.0));
  const std::string term = str(n, "terminal", "behind");
  if (term == "banner")
    bg.terminal = BackdropTerminal::Banner;
  else if (term == "none")
    bg.terminal = BackdropTerminal::Off;
  else if (term != "behind")
    ctx.warn("ari: background terminal: '" + term + "' is not behind, banner or none");
  bg.banner_rows = std::clamp(static_cast<int>(num(n, "banner_rows", 6.0)), 1, 60);
  if (!bg.any())
    ctx.warn("ari: background: has no src:, bind: or color: — nothing to draw");
}

// ARIADNE_SPEC.md 10.2 `font:` a family's name, or a map of family, size, weight and style: a
// widget's, or a tooltip's (`p` starts each warning: "ari: ", or the tooltip's "ari: 'Go' tooltip
// "). A value that is not one warns and is left unset, so the font around it stands.
void read_font(Ctx &ctx, const YAML::Node &n, WidgetFont &f, const std::string &p) {
  if (n.IsScalar()) {
    double size = 0.0;
    if (n.Scalar().empty() || number_into(n, size))
      ctx.warn(p + "font: '" + n.Scalar() +
               "' is not a family's name (a size is {size: N}) — ignored");
    else
      f.family = n.Scalar();
    return;
  }
  if (!n.IsMap()) {
    ctx.warn(p + "font: must be a family's name or a map (family, size, weight, style) — ignored");
    return;
  }
  for (const auto &kv : n) {
    const std::string k = kv.first.Scalar();
    const YAML::Node v = kv.second;
    const std::string s = v.IsScalar() ? v.Scalar() : std::string();
    double x = 0.0;
    if (k == "family") {
      if (s.empty() || number_into(v, x))
        ctx.warn(p + "font family: is a family's name (ui, mono or an installed one) — ignored");
      else
        f.family = s;
    } else if (k == "size") {
      if (!s.empty() && s.back() == '%') {
        const YAML::Node pct(s.substr(0, s.size() - 1));
        if (number_into(pct, x) && x > 0.0)
          f.size = Extent{Unit::Percent, static_cast<float>(x)};
        else
          ctx.warn(p + "font size: '" + s + "' is not a percent above 0 — ignored");
      } else if (number_into(v, x) && x > 0.0) {
        f.size = Extent{Unit::Px, static_cast<float>(x)};
      } else {
        ctx.warn(p + "font size: '" + s + "' is not px above 0 or a percent — ignored");
      }
    } else if (k == "weight") {
      if (s == "normal" || s == "regular")
        f.weight = 400;
      else if (s == "bold")
        f.weight = 700;
      else if (number_into(v, x) && x >= 100.0 && x <= 900.0)
        f.weight = static_cast<int>(x);
      else
        ctx.warn(p + "font weight: '" + s + "' is not 100 to 900, normal or bold — ignored");
    } else if (k == "style") {
      if (s == "normal")
        f.italic = 0;
      else if (s == "italic")
        f.italic = 1;
      else
        ctx.warn(p + "font style: '" + s + "' is not normal or italic — ignored");
    } else {
      ctx.warn(p + "font: has no key '" + k + "' (family, size, weight, style) — ignored");
    }
  }
  if (n.size() == 0)
    ctx.warn(p + "font: {} sets nothing — ignored");
}

// §5.9 a window's `maximized:`, the maximize it starts with until the user picks: true, false, or
// phone (maximized only where the view is a phone's).
std::string start_maximized(Ctx &ctx, const YAML::Node &n, const std::string &label) {
  const std::string v = str(n, "maximized");
  if (v == "true" || v == "yes" || v == "on")
    return "true";
  if (v == "phone")
    return "phone";
  if (!v.empty() && v != "false" && v != "no" && v != "off")
    ctx.warn("ari: window '" + label + "': maximized: '" + v + "' is not true, false or phone");
  return std::string();
}

// The keys any widget takes, from `n` onto `w` after its kind's own; a right-click menu is
// widget_context_menu's. Each is assigned only when the node actually carries it. For a plain
// widget the node IS its own definition (so an absent key = the "" default, unchanged). But for an
// `include:` node, parse_widget_impl already built the EXPANDED unit widget with these
// fields set from the TEMPLATE — an unconditional overwrite here would erase them (the
// include node has none). Present-guarding preserves the template's fields; an include site
// that DOES set one overrides for that instance.
CVC_ARI_NOINLINE void common_keys(Ctx &ctx, const YAML::Node &n, Widget &w) {
  // `id:` names any widget (the window branch reads it too): the stable identity a backend keys
  // per-instance state on and the core persists view state under (tree.<id>.*). An include site
  // may override the unit's.
  if (has(n, "id"))
    w.id = str(n, "id");
  if (has(n, "visible_when"))
    w.visible_when = str(n, "visible_when");
  if (has(n, "enabled_when"))
    w.enabled_when = str(n, "enabled_when");
  if (has(n, "disabled_when"))
    w.disabled_when = str(n, "disabled_when");
  if (const YAML::Node t = n["tooltip"]; t && t.IsMap())
    parse_tooltip(ctx, t, w); // §10.2 text: and the tooltip's options
  else if (has(n, "tooltip"))
    w.tooltip = str(n, "tooltip"); // literal, or a computed expr (starts with '(')
  if (has(n, "autofocus"))
    w.autofocus = flag(n, "autofocus", false);
  if (const YAML::Node rep = n["repeat"]; rep && rep.IsMap())
    parse_repeat_children(ctx, rep, w); // §3: {children: key} -> once per child of the key
  else if (has(n, "repeat"))
    w.repeat = str(n, "repeat"); // §3: a count expression -> emit this template N times
  // A custom type's background: is one of its props, its handler's to read (ARIADNE_SPEC.md 10.4).
  if (has(n, "background") && w.kind != Kind::Custom)
    parse_background(ctx, n["background"], w);
  // Its font: too; on any other widget the font it and its subtree are drawn in (10.2).
  if (has(n, "font") && w.kind != Kind::Custom)
    read_font(ctx, n["font"], w.font, "ari: ");
  // §5.26 a colour, written here or computed each frame. The other kinds that take a `color:`
  // key (the colour picker, whose label it is, a tf_editor, a custom type) read their own.
  if (has(n, "color") && (w.kind == Kind::Text || w.kind == Kind::Radio || w.kind == Kind::Button ||
                          w.kind == Kind::MenuItemAction || w.kind == Kind::MenuItemToggle))
    parse_item_color(ctx, n["color"], w);
  if (has(n, "on_click"))
    w.on_click = str(n, "on_click"); // §4.6 widget-level click handler (any kind); like `on`
  if (has(n, "on_hover"))
    w.on_hover = str(n, "on_hover"); // §4.6 continuous: fires each frame the item is hovered
  if (has(n, "on_drag"))
    w.on_drag = str(n, "on_drag"); // §4.6 continuous: fires each frame the item is dragged
  if (has(n, "on_drag_start"))
    w.on_drag_start = str(n, "on_drag_start"); // §4.6 edge: gesture begin (item activated)
  if (has(n, "on_drag_end"))
    w.on_drag_end = str(n, "on_drag_end"); // §4.6 edge: gesture end (item deactivated)
  if (has(n, "on_hover_end"))
    w.on_hover_end = str(n, "on_hover_end"); // §4.6 edge: the pointer left the item
  if (has(n, "hover")) {                     // §4.6 a group drawn lit while the pointer is over it
    const std::string h = str(n, "hover");
    if (h == "highlight")
      w.hover_highlight = true;
    else if (h != "none")
      ctx.warn("ari: hover: '" + h + "' is not highlight or none — ignored");
  }
}

// §5.30 a right-click menu over a window, a group, a table, a tree, a canvas or a viewport (a scene
// view: any custom widget is one item, and a viewport adds its pick to the menu's event, a canvas
// the shape and point where it opened).
CVC_ARI_NOINLINE void widget_context_menu(Ctx &ctx, const YAML::Node &n, Widget &w) {
  if (w.kind == Kind::Window || w.kind == Kind::Group || w.kind == Kind::Custom ||
      w.kind == Kind::Table || w.kind == Kind::Tree || w.kind == Kind::Canvas)
    parse_context_menu(ctx, n["context_menu"], w, "'" + (w.id.empty() ? w.label : w.id) + "': ");
  else
    ctx.warn("ari: '" + (w.id.empty() ? w.label : w.id) +
             "': context_menu: goes on a window, a group, a viewport, a table, a tree, a canvas "
             "or the document — ignored here");
}

// Nested repeat is single-level: only one `{i}` token exists, so an inner repeat cannot
// reference the outer index. Surface it rather than let it silently alias state.
// A repeated mount is not nested: the module's repeats are its own, at its instance's
// sub-prefix, so its {i} never needed the outer one.
CVC_ARI_NOINLINE void warn_nested_repeat(Ctx &ctx, const Widget &w) {
  if (!w.repeat.empty() && w.scope.empty() && any_descendant_repeats(w))
    ctx.warn("ari: nested 'repeat' is not supported (a single {i} index) — the inner repeat "
             "cannot see the outer index");
}

// §6.7 the widget the parse is in: what to say where the nesting limit stops it.
struct Place {
  std::string source; // the file ("" for a document given as a string)
  YAML::Mark mark = YAML::Mark::null_mark();
};

// The keys and indices from `from` down to `to`, a widget a few levels inside it (children: 3,
// context_menu: items: 0), onto `out`: false when it is not there.
bool tokens_to(const YAML::Node &from, const YAML::Node &to, std::vector<std::string> &out,
               int levels = 3) {
  if (from.is(to))
    return true;
  if (levels == 0)
    return false;
  if (from.IsMap()) {
    for (const auto &kv : from) {
      if (!kv.first.IsScalar())
        continue;
      out.push_back(kv.first.Scalar());
      if (tokens_to(kv.second, to, out, levels - 1))
        return true;
      out.pop_back();
    }
  } else if (from.IsSequence()) {
    for (std::size_t i = 0; i < from.size(); ++i) {
      out.push_back(std::to_string(i));
      if (tokens_to(from[i], to, out, levels - 1))
        return true;
      out.pop_back();
    }
  }
  return false;
}

// Where the widget or scene node at `path[i]` is written: its own position, in its Ctx's file; or,
// in an include:'s expansion (a copy, whose positions are all line 1, column 1), the same place in
// the unit, in the unit's file (the unit's top where the include fills slots, which moves the
// unit's items); a scene node in a use:'s expansion, the same place in the prototype. It is in an
// expansion when an include: (or use:) entry is above it in the same document: a load: entry
// between starts a document of its own, read from its file.
Place place_of(const std::vector<Nesting::Level> &path, std::size_t i) {
  const Nesting::Level &at = path[i];
  for (std::size_t top = i; top > 0; --top) {
    const Nesting::Level &site = path[top - 1];
    if (site.ctx != at.ctx)
      break; // the load: entry of the fragment `at` is in
    if (!site.node->IsMap())
      continue;
    // A scene node's use: names one of the document's prototypes (only scene nodes are parsed
    // once they are collected, so a widget's path never finds one).
    const bool use = has(*site.node, "use") && site.ctx->prototypes.count(str(*site.node, "use"));
    if (!use && !has(*site.node, "include"))
      continue;
    const std::string name = str(*site.node, use ? "use" : "include");
    const std::map<std::string, YAML::Node> &templates =
        use ? site.ctx->prototypes : site.ctx->units;
    const auto unit = templates.find(name);
    if (unit == templates.end()) // (it expanded, so it is there)
      return {site.ctx->source, YAML::Mark::null_mark()};
    const auto file = use ? site.ctx->unit_sources.end() : site.ctx->unit_sources.find(name);
    Place p{file != site.ctx->unit_sources.end() ? file->second : site.ctx->source,
            unit->second.Mark()};
    if (!use && has(*site.node, "slots"))
      return p;
    std::vector<std::string> tokens;
    for (std::size_t k = top; k < i; ++k)
      if (!tokens_to(*path[k].node, *path[k + 1].node, tokens))
        return p;
    if (const YAML::Mark m = mark_at(unit->second, tokens, false); !m.is_null())
      p.mark = m;
    return p;
  }
  return {at.ctx->source, at.node->Mark()};
}

// `p` as a compiler writes a place: file:line:column ("line L:C" for a string), or "".
std::string place_text(const Place &p) {
  if (p.mark.is_null())
    return p.source;
  const std::string at = std::to_string(p.mark.line + 1) + ":" + std::to_string(p.mark.column + 1);
  return p.source.empty() ? "line " + at : p.source + ":" + at;
}

// A YAML parse error's text. YAML reserves `@` and `` ` `` at the start of a plain value, so a DSL
// field written as `visible_when: @ui.flag` (STATE_EXEC_GRAMMAR.md, "State references") stops
// yaml-cpp with "unknown token" before the DSL sees it; the error then says how to write it.
std::string yaml_error_text(const std::exception &e) {
  std::string text = e.what();
  const auto *yaml = dynamic_cast<const YAML::Exception *>(&e);
  if (yaml && yaml->msg == YAML::ErrorMsg::UNKNOWN_TOKEN)
    text += " (YAML reserves @ and ` at the start of a plain value: quote a DSL field that starts "
            "with one, as '@ui.flag', or write (ref \"ui.flag\"))";
  return text;
}

// §2.1 a file holds one YAML document: the first of those `all` reads (a YAML::LoadAll), and in
// `more` whether any follow it, which the reader warns about (warn_more_documents). When a later
// one does not parse, `first` reads the first alone, and throws if the first is the bad one.
template <class All, class First>
YAML::Node first_document(const All &all, const First &first, bool &more) {
  std::vector<YAML::Node> docs;
  try {
    docs = all();
  } catch (const YAML::BadFile &) {
    throw;
  } catch (const YAML::Exception &) {
    YAML::Node one = first();
    more = true;
    return one;
  }
  more = docs.size() > 1;
  return docs.empty() ? YAML::Node() : docs.front();
}

// §2.1 the warning for a file (`file`, "" for a string) that holds more than one YAML document.
void warn_more_documents(Ctx &ctx, bool more, const std::string &file) {
  if (more)
    ctx.warn("ari: " + (file.empty() ? std::string("the document") : file) +
             " holds more than one YAML document — a file holds one, so only the first is read");
}

// §2.1 a map must not repeat a key. Each repeat in `root` (a file's document; `file` its path, ""
// for a string) warns at its place and is removed, so every reader of the map, by lookup, by
// iteration or by the schema check, reads the first. A loop over a list, not a call a level
// (§6.7). Each container is walked once, by its place in the text: an alias shares its anchor's
// node, so it is neither walked nor warned about again.
CVC_ARI_NOINLINE void drop_repeated_keys(Ctx &ctx, const YAML::Node &root,
                                         const std::string &file) {
  std::set<int> walked; // the text positions of the containers walked
  std::vector<YAML::Node> todo{root};
  while (!todo.empty()) {
    YAML::Node n = todo.back();
    todo.pop_back();
    if (!n.IsMap() && !n.IsSequence())
      continue;
    if (const YAML::Mark m = n.Mark(); !m.is_null() && !walked.insert(m.pos).second)
      continue;
    if (n.IsSequence()) {
      for (const YAML::Node &e : n)
        todo.push_back(e);
      continue;
    }
    std::map<std::string, YAML::Mark> first;
    std::vector<YAML::Node> repeats; // each the repeated key's own node: remove() takes that pair
    for (const auto &kv : n) {
      if (kv.first.IsScalar()) {
        const auto [at, fresh] = first.emplace(kv.first.Scalar(), kv.first.Mark());
        if (!fresh) {
          const std::string was = at->second.is_null()
                                      ? std::string()
                                      : " at line " + std::to_string(at->second.line + 1);
          ctx.warn("ari: " + place_text({file, kv.first.Mark()}) + ": key '" + kv.first.Scalar() +
                   "' repeats the one" + was +
                   " — a map must not repeat a key, so the first is read");
          repeats.push_back(kv.first);
          continue;
        }
      }
      todo.push_back(kv.second);
    }
    for (const YAML::Node &k : repeats)
      n.remove(k);
  }
}

// A clew error: its text, "<file>:<line>:<column>: <message>", and its place in the file when the
// file can be read (`line` 0 when not).
struct ClewError {
  std::string text;
  int line = 0, column = 0;
};

// A clew field: `n`'s text, read as clew, replaced in place by the s-expressions it reads into
// (clew_to_sexp). The node keeps its place and tag, so what reads the field, and coverage
// (written_in_clew), find it where it is written. False, with `error` set, for a clew error, at
// its place in the file when the file can be read.
bool read_clew_field(Ctx &ctx, YAML::Node n, const std::string &file, ClewError &error) {
  namespace se = cvc::state_exec;
  const YAML::Mark m = n.Mark();
  const std::string text = n.Scalar();
  std::vector<se::text_remap> remap;
  std::string sexp;
  try {
    sexp = se::clew_to_sexp(text, ctx.cov && !m.is_null() ? &remap : nullptr);
  } catch (const se::parse_error &e) {
    // Where the error is in the file: its place in the field's text, through the field's style
    // (read from the file); without the file, the field's place and the error's in its text.
    const std::string where = file.empty() ? std::string("<string>") : file;
    const auto line = static_cast<std::uint32_t>(e.line());
    const auto column = static_cast<std::uint32_t>(e.col());
    se::file_position at;
    if (!file.empty() && !m.is_null()) {
      doc_coverage probe;
      at = se::map_to_file(probe.scalar_origin(file, static_cast<std::uint32_t>(m.line) + 1,
                                               static_cast<std::uint32_t>(m.column) + 1),
                           line, column);
    }
    if (at.line != 0) {
      error.text = where + ":" + std::to_string(at.line) + ":" + std::to_string(at.column) +
                   ": clew: " + e.what();
      error.line = static_cast<int>(at.line);
      error.column = static_cast<int>(at.column);
    } else if (!m.is_null()) {
      error.text = where + ":" + std::to_string(m.line + 1) + ":" + std::to_string(m.column + 1) +
                   ": clew, at line " + std::to_string(line) + ", column " +
                   std::to_string(column) + " of the field: " + e.what();
    } else {
      error.text = where + ": clew, at line " + std::to_string(line) + ", column " +
                   std::to_string(column) + " of a field: " + e.what();
    }
    return false;
  }
  // A one-line field reads back as one line: the printed script's newline goes.
  if (!sexp.empty() && sexp.back() == '\n' && (text.empty() || text.back() != '\n'))
    sexp.pop_back();
  if (ctx.cov && !m.is_null() && !file.empty())
    ctx.cov->table->written_in_clew(file, static_cast<std::uint32_t>(m.line) + 1,
                                    static_cast<std::uint32_t>(m.column) + 1, std::move(remap));
  n = sexp;
  return true;
}

// docs/CLEW.md: the clew fields of `root`, a file's document (`file` its path, "" for a string),
// read as the s-expressions they read into, in place, before anything else reads them. A clew
// field is a text tagged !clew, anywhere, and in a document whose dsl: is clew, the texts of its
// program blocks (kClewProgramBlocks; each test of tests:), of its widgets', menus', keys' and
// scene nodes' handlers and predicates (for_each_clew_handler), and the code in its tests: a test
// map's run:, a step's run: and a wait's expression (for_each_clew_test_field). Every other step
// field (a key, typed text, a target, a number) is read as written. A !clew on a map or a list
// warns and is ignored. False, with `error` set, for a clew error or a dsl: that is neither sexp
// nor clew.
CVC_ARI_NOINLINE bool read_clew_fields(Ctx &ctx, const YAML::Node &root, const std::string &file,
                                       ClewError &error) {
  const auto at = [&file](const YAML::Mark &m) {
    return (file.empty() ? std::string("<string>") : file) + ":" + std::to_string(m.line + 1) +
           ":" + std::to_string(m.column + 1);
  };
  // The code in the tests that is read from clew below, by a !clew tag or the document's
  // dsl: clew, as written: a failed step is named so (parse_tests).
  if (root.IsMap()) {
    const YAML::Node dsl = root["dsl"];
    const bool doc_clew = dsl && dsl.IsScalar() && dsl.Scalar() == "clew";
    for_each_clew_test_field(root, [&](const YAML::Node &t) {
      if (doc_clew || t.Tag() == "!clew")
        ctx.clew_test_code.emplace_back(t, t.Scalar());
    });
  }
  // Every text tagged !clew: a loop over a list, as drop_repeated_keys walks (§6.7). Each node is
  // read once, by its place in the text: an alias shares its anchor's node.
  std::set<int> walked;
  std::vector<YAML::Node> todo{root};
  while (!todo.empty()) {
    YAML::Node n = todo.back();
    todo.pop_back();
    if (!n.IsDefined())
      continue;
    if (const YAML::Mark m = n.Mark(); !m.is_null() && !walked.insert(m.pos).second)
      continue;
    if (n.Tag() == "!clew") {
      if (n.IsScalar()) {
        if (!read_clew_field(ctx, n, file, error))
          return false;
      } else {
        ctx.warn("ari: " + at(n.Mark()) + ": !clew tags a " + (n.IsMap() ? "map" : "list") +
                 ", not a text: it is read as written");
      }
    }
    if (n.IsMap()) {
      for (const auto &kv : n)
        todo.push_back(kv.second);
    } else {
      for (const auto &c : n)
        todo.push_back(c);
    }
  }
  if (!root.IsMap())
    return true;
  const YAML::Node dsl = root["dsl"];
  if (!dsl)
    return true;
  const std::string how = dsl.IsScalar() ? dsl.Scalar() : std::string();
  if (how != "sexp" && how != "clew") {
    error.text =
        at(dsl.Mark()) + ": dsl: is sexp or clew, not " +
        (dsl.IsScalar() ? "'" + how + "'" : std::string("a ") + (dsl.IsMap() ? "map" : "list"));
    if (!file.empty() && !dsl.Mark().is_null()) {
      error.line = dsl.Mark().line + 1;
      error.column = dsl.Mark().column + 1;
    }
    return false;
  }
  if (how == "sexp")
    return true;
  std::set<int> read;
  for (const char *block : kClewProgramBlocks) {
    const YAML::Node b = root[block];
    if (!b)
      continue;
    std::vector<YAML::Node> texts;
    if (b.IsScalar()) {
      texts.push_back(b);
    } else if (b.IsMap()) {
      for (const auto &kv : b)
        if (kv.second.IsScalar())
          texts.push_back(kv.second);
    } else if (b.IsSequence()) {
      for (const auto &c : b)
        if (c.IsScalar())
          texts.push_back(c);
    }
    for (const YAML::Node &t : texts) {
      // A text tagged !clew was read above; an alias of a text read here is not read again.
      if (t.Tag() == "!clew")
        continue;
      if (const YAML::Mark m = t.Mark(); !m.is_null() && !read.insert(m.pos).second)
        continue;
      if (!read_clew_field(ctx, t, file, error))
        return false;
    }
  }
  bool ok = true;
  const auto read_one = [&](YAML::Node t) {
    if (!ok || t.Tag() == "!clew") // a text tagged !clew was read above
      return;
    if (const YAML::Mark m = t.Mark(); !m.is_null() && !read.insert(m.pos).second)
      return;
    ok = read_clew_field(ctx, t, file, error);
  };
  for_each_clew_handler(root, read_one);
  for_each_clew_test_field(root, read_one);
  return ok;
}

// §6.7 refuse `n`, the first widget (or with `scene`, scene node) past the nesting limit: the parse
// stops, and the load fails with an error at `n`, which counts the include:s and load:s (a scene
// node's use:s) on the way down and names each that goes into another file.
CVC_ARI_NOINLINE void refuse_nesting(Ctx &ctx, const YAML::Node &n, bool scene = false) {
  Nesting &nest = *ctx.nesting;
  nest.path.push_back({&n, &ctx});
  const Place deepest = place_of(nest.path, nest.path.size() - 1);
  std::size_t includes = 0, loads = 0, uses = 0;
  std::string way;
  for (std::size_t k = 0; scene && k + 1 < nest.path.size(); ++k)
    if (nest.path[k].node->IsMap() && has(*nest.path[k].node, "use"))
      ++uses;
  for (std::size_t k = 0; !scene && k + 1 < nest.path.size(); ++k) {
    const YAML::Node &e = *nest.path[k].node;
    const bool include = e.IsMap() && has(e, "include"), load = e.IsMap() && has(e, "load");
    if (!include && !load)
      continue;
    ++(include ? includes : loads);
    const Place site = place_of(nest.path, k);
    std::string into = nest.path[k + 1].ctx->source; // a fragment's file
    if (include) {
      const Ctx &c = *nest.path[k].ctx;
      const auto file = c.unit_sources.find(str(e, "include"));
      into = file != c.unit_sources.end() ? file->second : c.source;
    }
    if (into == site.source)
      continue;
    way += (way.empty() ? "" : ", ") + place_text(site) + " " + (include ? "include: " : "load: ") +
           str(e, include ? "include" : "load") + (include ? " (in " + into + ")" : "");
  }
  nest.path.pop_back();
  const std::string at = place_text(deepest);
  if (scene)
    nest.error = "ari: " + (at.empty() ? "" : at + ": ") + "a scene node nested deeper than " +
                 std::to_string(nest.limit) +
                 " levels, the most a document may (each scene node and use: a level; "
                 "docs/ARIADNE.md §6.7), with " +
                 std::to_string(uses) + " use: on the way";
  else
    nest.error = "ari: " + (at.empty() ? "" : at + ": ") + "a widget nested deeper than " +
                 std::to_string(nest.limit) +
                 " levels, the most a document may (each widget, include: and load: a level; "
                 "docs/ARIADNE.md §6.7), with " +
                 std::to_string(includes) + " include: and " + std::to_string(loads) +
                 " load: on the way" + (way.empty() ? "" : ", by way of " + way);
  nest.source = deepest.source;
  nest.line = deepest.mark.is_null() ? 0 : deepest.mark.line + 1;
  nest.column = deepest.mark.is_null() ? 0 : deepest.mark.column + 1;
  nest.refused = true;
}

// One widget, built in `w`, then the keys any widget takes. A level of the document (§6.7): past
// the limit it is refused, and the parse stops.
void parse_widget(Ctx &ctx, const YAML::Node &n, Widget &w) {
  if (!ctx.nesting)
    ctx.nesting = std::make_shared<Nesting>();
  Nesting &nest = *ctx.nesting;
  if (nest.refused)
    return;
  if (nest.path.size() >= nest.limit) {
    refuse_nesting(ctx, n);
    return;
  }
  nest.path.push_back({&n, &ctx});
  struct Leave {
    std::vector<Nesting::Level> &path;
    ~Leave() { path.pop_back(); }
  } leave{nest.path};
  parse_widget_impl(ctx, n, w);
  if (ctx.cov) // ACV-4 the element; ACV-5 its predicates, and a site realizes its instance's root
    cov_widget(ctx, n, w);
  if (nest.refused)
    return;
  if (n.IsMap()) {
    common_keys(ctx, n, w);
    if (has(n, "context_menu"))
      widget_context_menu(ctx, n, w);
  }
  warn_nested_repeat(ctx, w);
}

// §12: merge a `units:` map (name -> raw widget template) into the unit table. Stored RAW so
// an include: can substitute its args before parsing, and so units may be defined in any order.
// `source` is the file they are in (an include:'s schema issues name it).
void merge_units(Ctx &ctx, const YAML::Node &unitsNode, bool warn_collision,
                 const std::string &source) {
  if (!unitsNode || !unitsNode.IsMap())
    return;
  for (const auto &kv : unitsNode) {
    if (!kv.first.IsScalar())
      continue;
    const std::string name = kv.first.Scalar();
    // §6.2 a document's own unit marked `fallback: true` stands in only where no import defines
    // the name (a component the host's library may not have yet). The key stays on the stored
    // template (an include drops it, instantiate_unit), so the template keeps its positions.
    const bool fallback = kv.second.IsMap() && flag(kv.second, "fallback", false);
    if (fallback && ctx.units.count(name))
      continue;
    if (warn_collision && ctx.units.count(name))
      ctx.warn("ari: import: unit '" + name + "' is defined by more than one library — last wins");
    ctx.units[name] = kv.second;
    ctx.unit_sources[name] = source;
  }
}

// §12/§13: process a document's `import:` (a URI or list of URIs) — each names another .ari
// library whose units merge into this document's table. Resolved through the shared
// uri_resolver (file:// built in; state://, http(s):// via a registered handler), relative to
// `base_dir`. Recurses into an imported library's OWN imports (based at its directory), and
// dedups/cycle-guards on the resolved canonical identity (a → b → a terminates).
// The `imported` canonical set stops cycles and exact repeats, but not a linear chain of DISTINCT
// fragments (a→b→c→…), which recurses one native C++ frame per link — a deep enough chain would
// overflow the stack. Bound the depth (and the aggregate library count) explicitly, mirroring the
// include: expansion guard's intent, and warn rather than crash.
constexpr int kMaxImportDepth = 32;
constexpr std::size_t kMaxImports = 4096;

// ---- §6.6 functions: ------------------------------------------------------------------------

namespace se = cvc::state_exec;

// The top-level forms of a functions: program, as their source text: split where the paren depth
// returns to 0, skipping strings ("...", with \ escapes) and ; comments. A top-level atom is a
// piece of its own (and is rejected as not a defun); unbalanced text ends as one last piece.
std::vector<std::string> split_forms(const std::string &text) {
  std::vector<std::string> out;
  int depth = 0;
  std::size_t start = std::string::npos;
  const auto space = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
  for (std::size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == ';') {
      while (i + 1 < text.size() && text[i + 1] != '\n')
        ++i;
    } else if (c == '"') {
      const std::size_t open = i;
      for (++i; i < text.size() && text[i] != '"'; ++i)
        if (text[i] == '\\')
          ++i;
      if (depth == 0)
        out.push_back(text.substr(open, i - open + 1));
    } else if (c == '(') {
      if (depth++ == 0)
        start = i;
    } else if (c == ')') {
      if (depth > 0 && --depth == 0) {
        out.push_back(text.substr(start, i - start + 1));
        start = std::string::npos;
      }
    } else if (depth == 0 && !space(c)) {
      const std::size_t open = i;
      while (i + 1 < text.size() && !space(text[i + 1]) && text[i + 1] != '(' &&
             text[i + 1] != ')' && text[i + 1] != ';' && text[i + 1] != '"')
        ++i;
      out.push_back(text.substr(open, i - open + 1));
    }
  }
  if (depth > 0 && start != std::string::npos)
    out.push_back(text.substr(start));
  return out;
}

// A form, on one line and at most 60 characters, for a warning.
std::string clip_form(const std::string &form) {
  std::string one;
  for (char c : form)
    if (!(std::isspace(static_cast<unsigned char>(c)) && (one.empty() || one.back() == ' ')))
      one += std::isspace(static_cast<unsigned char>(c)) ? ' ' : c;
  return one.size() > 60 ? one.substr(0, 57) + "..." : one;
}

// A functions: block's (defun name (params) body...) forms. Anything else is skipped with a
// warning; `where` prefixes the warnings ("" for the document's own, "import '...': " and so on).
std::vector<FunctionDef> parse_functions(Ctx &ctx, const YAML::Node &node,
                                         const std::string &where) {
  std::vector<FunctionDef> out;
  if (!node)
    return out;
  if (!node.IsScalar()) {
    ctx.warn("ari: " + where +
             "functions: must be a scalar state_exec program of (defun ...) forms — ignored");
    return out;
  }
  for (const std::string &form : split_forms(node.Scalar())) {
    std::vector<se::value_t> parsed;
    try {
      parsed = se::parse_all(form);
    } catch (const std::exception &e) {
      ctx.warn("ari: " + where + "functions: a form does not parse (" + e.what() +
               ") — skipped: " + clip_form(form));
      continue;
    }
    const auto *l = parsed.size() == 1 ? std::get_if<se::list_ptr>(&parsed[0].v) : nullptr;
    const bool shaped = l && *l && (*l)->size() >= 3;
    const auto *head = shaped ? std::get_if<se::symbol>(&(**l)[0].v) : nullptr;
    const auto *name = shaped ? std::get_if<se::symbol>(&(**l)[1].v) : nullptr;
    if (!head || head->name != "defun" || !name || !std::get_if<se::list_ptr>(&(**l)[2].v)) {
      ctx.warn("ari: " + where +
               "functions: holds only (defun name (params) body...) forms — skipped: " +
               clip_form(form));
      continue;
    }
    const auto same = std::find_if(out.begin(), out.end(),
                                   [&](const FunctionDef &f) { return f.name == name->name; });
    if (same != out.end()) {
      ctx.warn("ari: " + where + "functions: '" + name->name +
               "' is defined twice — the later one stands");
      out.erase(same);
    }
    out.push_back({name->name, form});
  }
  return out;
}

// Add `defs` to the scope's functions; one of the same name is replaced. `warn` says so for an
// import that replaces another import's; a scope's own definition replaces an imported one
// silently (the customization case), but replacing a granted one always warns.
void add_functions(Ctx &ctx, std::vector<FunctionDef> defs, bool warn, const std::string &where) {
  for (FunctionDef &d : defs) {
    const auto it = std::find_if(ctx.functions.begin(), ctx.functions.end(),
                                 [&](const FunctionDef &f) { return f.name == d.name; });
    if (it == ctx.functions.end()) {
      ctx.functions.push_back(std::move(d));
      continue;
    }
    if (ctx.granted.erase(d.name))
      ctx.warn("ari: " + where + "functions: '" + d.name +
               "' replaces the function of that name its mount granted");
    else if (warn)
      ctx.warn("ari: " + where + "functions: '" + d.name +
               "' is defined by two imports — the later one stands");
    *it = std::move(d);
  }
}

// A load: entry's functions: — the names it grants its module, out of the parent scope's own
// (ctx.functions): a list, one name, or "*" for every one. A granted function brings along the
// parent's functions it calls, transitively, so it works in the module; those are callable there
// too. Returned in the parent's definition order.
std::vector<FunctionDef> grant_functions(Ctx &ctx, const YAML::Node &grant,
                                         const std::string &uri) {
  if (!grant)
    return {};
  std::vector<std::string> names;
  if (grant.IsScalar() && grant.Scalar() == "*") {
    for (const FunctionDef &f : ctx.functions)
      names.push_back(f.name);
  } else if (grant.IsScalar()) {
    names.push_back(grant.Scalar());
  } else if (grant.IsSequence()) {
    for (const auto &g : grant)
      if (g.IsScalar())
        names.push_back(g.Scalar());
  } else {
    ctx.warn("ari: load '" + uri +
             "': functions: is a list of the document's function names, or \"*\" for all of "
             "them — ignored");
    return {};
  }
  const auto find = [&](const std::string &name) {
    return std::find_if(ctx.functions.begin(), ctx.functions.end(),
                        [&](const FunctionDef &f) { return f.name == name; });
  };
  std::set<std::string> take;
  std::vector<std::string> todo;
  for (const std::string &name : names) {
    if (find(name) == ctx.functions.end())
      ctx.warn("ari: load '" + uri + "': functions: grants '" + name +
               "', which this document's functions: do not define — skipped");
    else
      todo.push_back(name);
  }
  while (!todo.empty()) {
    const std::string name = std::move(todo.back());
    todo.pop_back();
    if (!take.insert(name).second)
      continue;
    for (const std::string &callee : free_heads(find(name)->source))
      if (find(callee) != ctx.functions.end() && !take.count(callee))
        todo.push_back(callee);
  }
  std::vector<FunctionDef> out;
  for (const FunctionDef &f : ctx.functions)
    if (take.count(f.name))
      out.push_back(f);
  return out;
}

// ACV-4: register the DSL scalars of `n`, written in `file` (no clone: its marks are its own).
void cov_file_scalars(doc_coverage &t, const YAML::Node &n, const std::string &file) {
  if (n.IsScalar()) {
    if (const YAML::Mark m = n.Mark(); !m.is_null() && is_dsl_text(n.Scalar()))
      t.dsl_scalar(file, static_cast<std::uint32_t>(m.line) + 1,
                   static_cast<std::uint32_t>(m.column) + 1, n.Scalar());
  } else if (n.IsMap()) {
    for (const auto &kv : n)
      cov_file_scalars(t, kv.second, file);
  } else if (n.IsSequence()) {
    for (const auto &c : n)
      cov_file_scalars(t, c, file);
  }
}

// ACV-5: whether a top-level block holds only settings, whose keys are config keys (PLAN 2.1,
// ACV-D6: covered once read): every block but those that hold widgets, scene nodes, data, imports,
// functions or programs, which are elements or DSL of their own.
bool cov_config_block(const std::string &key) {
  const char *const not_config[] = {
      "root",     "units",      "prototypes",  "scene",  "scenes",  "assets",
      "data",     "import",     "functions",   "tests",  "init",    "on_tick",
      "on_key",   "on_pointer", "on_signal",   "keys",   "menubar", "context_menu",
      "children", "customs",    "contributes", "mounts", "load",    "include"};
  return std::none_of(std::begin(not_config), std::end(not_config),
                      [&key](const char *k) { return key == k; });
}

// ACV-4: a document, a load: fragment or an import:ed library (`library`), written in `file`, as
// the loader reads it. Each top-level key is a block. Each form its functions: block splits into
// (split_forms, as parse_functions does) is a function. Its DSL scalars are registered where
// they are written, but for those of units: and prototypes: (registered as each is instantiated)
// and, in a library, those of all but its functions: (all an importer takes is its units and its
// functions).
void cov_document(Ctx &ctx, const YAML::Node &doc, const std::string &file, bool library) {
  doc_coverage &t = *ctx.cov->table;
  if (file.empty() || (!doc.IsMap() && !doc.IsSequence()))
    return;
  if (doc.IsSequence()) { // a document that is a list of widgets
    if (!library)
      cov_file_scalars(t, doc, file);
    return;
  }
  for (const auto &kv : doc) {
    if (const YAML::Mark m = kv.first.Mark(); !m.is_null())
      t.parsed(file, static_cast<std::uint32_t>(m.line) + 1,
               static_cast<std::uint32_t>(m.column) + 1, doc_element_kind::block);
    const std::string key = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
    if (kv.second.IsMap() && cov_config_block(key)) // ACV-5 its keys are config keys (ACV-D6)
      for (const auto &c : kv.second)
        if (const YAML::Mark m = c.first.Mark(); !m.is_null())
          t.parsed(file, static_cast<std::uint32_t>(m.line) + 1,
                   static_cast<std::uint32_t>(m.column) + 1, doc_element_kind::config);
    if (key == "units" || key == "prototypes" || (library && key != "functions"))
      continue;
    if (const YAML::Mark m = kv.second.Mark(); key == "functions" && kv.second.IsScalar()) {
      const std::string &text = kv.second.Scalar();
      std::size_t from = 0;
      for (const std::string &form : split_forms(text)) {
        const std::size_t at = text.find(form, from);
        if (at == std::string::npos)
          continue;
        from = at + form.size();
        if (form.front() == '(' && !m.is_null())
          t.function_form(file, static_cast<std::uint32_t>(m.line) + 1,
                          static_cast<std::uint32_t>(m.column) + 1, text, at, form);
      }
    }
    cov_file_scalars(t, kv.second, file);
  }
}

void process_imports(Ctx &ctx, const YAML::Node &doc, const std::string &base_dir, int depth = 0,
                     const std::string *file = nullptr) {
  if (!doc.IsMap())
    return;
  if (depth > kMaxImportDepth) {
    ctx.warn("ari: import chain exceeds the maximum depth (" + std::to_string(kMaxImportDepth) +
             ") — deeper imports skipped");
    return;
  }
  const YAML::Node imp = doc["import"];
  // Each entry is a URI, or {uri: URI, optional: true}: a library the host may not have (a newer
  // component), whose absence is no warning.
  std::vector<std::pair<std::string, bool>> uris;
  const auto entry = [&](const YAML::Node &p) {
    if (ctx.cov) // ACV-4 each entry is an element of the document (`file`) that has it
      cov_parsed(ctx, p, doc_element_kind::import, file);
    if (p.IsScalar())
      uris.emplace_back(p.Scalar(), false);
    else if (p.IsMap() && p["uri"] && p["uri"].IsScalar())
      uris.emplace_back(p["uri"].Scalar(), flag(p, "optional", false));
  };
  if (imp && imp.IsSequence())
    for (const auto &p : imp)
      entry(p);
  else if (imp)
    entry(imp);
  for (const auto &[uri, optional] : uris) {
    if (ctx.imported.size() >= kMaxImports) {
      ctx.warn("ari: import limit reached (" + std::to_string(kMaxImports) +
               " libraries) — remaining imports skipped");
      break;
    }
    const UriResult res = resolve_for(ctx, uri, base_dir);
    if (!res.ok) {
      if (!optional)
        ctx.warn("ari: import '" + uri + "' could not be resolved: " + res.error);
      continue;
    }
    note_source(ctx, res.canonical); // §12.5 watch this imported file for hot-reload
    if (!ctx.imported.insert(res.canonical).second)
      continue; // already imported (dedup) or on the stack (cycle) — skip
    YAML::Node sub;
    bool more = false;
    try {
      sub = first_document([&] { return YAML::LoadAll(res.content); },
                           [&] { return YAML::Load(res.content); }, more);
    } catch (const std::exception &e) {
      ctx.warn("ari: import '" + uri + "' parse error: " + yaml_error_text(e));
      continue;
    }
    // §13 a test-only library (its meta: says test_only, as cvc://testing/stubs.ari does) is
    // imported only into a test run, so a stub never stands in for a real host verb in an app; or
    // by a test-only library, which was itself imported only so (or is the document).
    const auto test_only = [](const YAML::Node &d) {
      const YAML::Node meta = d.IsMap() ? d["meta"] : YAML::Node();
      return meta && meta.IsMap() && flag(meta, "test_only");
    };
    if (test_only(sub) && !test_only(doc) && !(ctx.app && test_run(*ctx.app))) {
      ctx.warn("ari: import '" + uri +
               "' is a test-only library (meta: test_only), which only a test run (ari test, "
               "arigl test) imports: skipped");
      continue;
    }
    warn_more_documents(ctx, more, res.canonical);
    drop_repeated_keys(ctx, sub, res.canonical);
    if (ClewError clew; !read_clew_fields(ctx, sub, res.canonical, clew)) { // docs/CLEW.md
      ctx.warn("ari: import '" + uri + "': " + clew.text);
      continue;
    }
    // §14 a library is a document too: its structure is checked (its units as they are included).
    check_schema(ctx, sub, schema_root::document, res.canonical, "", sub, YAML::Mark::null_mark(),
                 "");
    if (ctx.cov)
      cov_document(ctx, sub, res.canonical, /*library=*/true);
    const std::string sub_base = std::filesystem::path(res.canonical).parent_path().string();
    process_imports(ctx, sub, sub_base, depth + 1,
                    &res.canonical); // the library's own imports, based at its dir
    merge_units(ctx, sub["units"], /*warn=*/true,
                res.canonical); // then its units (warns on a clash)
    if (sub.IsMap()) // and its functions (§6.6), import-vs-import warning like units
      add_functions(ctx, parse_functions(ctx, sub["functions"], "import '" + uri + "': "),
                    /*warn=*/true, "import '" + uri + "': ");
  }
}

// §12: collect this document's reusable units — imported libraries first (so local units may
// build on them), then the document's own `units:` last (a local unit silently overrides an
// imported one of the same name — the customization case).
void parse_units(Ctx &ctx, const YAML::Node &doc) {
  process_imports(ctx, doc, ctx.base_dir);
  if (doc.IsMap())
    merge_units(ctx, doc["units"], /*warn=*/false, ctx.source);
}

// §6.6: the document's (or fragment's) own functions:, after its imports' (own ones win).
void parse_own_functions(Ctx &ctx, const YAML::Node &doc, const std::string &where) {
  if (doc.IsMap())
    add_functions(ctx, parse_functions(ctx, doc["functions"], where), /*warn=*/false, where);
}

// §12: substitute `{name}` arg tokens in a scalar in a SINGLE pass — a substituted value is
// never re-scanned (no order-dependent double substitution), and an unknown `{x}` is left
// literal. (Distinct from repeat's runtime `{i}`: this is load-time, over named args.)
std::string substitute_tokens(const std::string &s,
                              const std::map<std::string, std::string> &args) {
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size();) {
    if (s[i] == '{') {
      const std::size_t close = s.find('}', i);
      if (close != std::string::npos) {
        const auto it = args.find(s.substr(i + 1, close - i - 1));
        if (it != args.end()) {
          out += it->second;
          i = close + 1;
          continue;
        }
      }
    }
    out += s[i++];
  }
  return out;
}

// Recursively substitute args into a (cloned) YAML node's SCALAR values. Mutating a cloned
// tree — rather than splicing into dumped text — avoids YAML re-quoting/escaping hazards (a
// value with a backslash or quote no longer breaks the re-parse) and touches each scalar once.
void substitute_node(YAML::Node node, const std::map<std::string, std::string> &args) {
  if (node.IsScalar()) {
    node = substitute_tokens(node.Scalar(), args);
  } else if (node.IsSequence()) {
    for (std::size_t i = 0; i < node.size(); ++i)
      substitute_node(node[i], args);
  } else if (node.IsMap()) {
    for (auto it = node.begin(); it != node.end(); ++it)
      substitute_node(it->second, args); // values only (keys are structural)
  }
}

// §6.1 slots: a unit marks where an include site's widgets go with a `- slot: NAME` item in any of
// its widget lists, and the include's `slots: {NAME: [widget, ...]}` puts those widgets there, in
// place of the item (a single widget map works too). A slot the include leaves empty is dropped.
// So a component takes whole widget lists (a card's media, its action row) where args take only
// strings. The include site's widgets are its own: args are not substituted into them.
void fill_slots(Ctx &ctx, YAML::Node node, const YAML::Node &slots, const std::string &unit) {
  if (node.IsMap()) {
    for (auto it = node.begin(); it != node.end(); ++it)
      fill_slots(ctx, it->second, slots, unit);
    return;
  }
  if (!node.IsSequence())
    return;
  bool any = false;
  for (const YAML::Node &item : node)
    any = any || (item.IsMap() && item["slot"] && item.size() == 1);
  if (!any) {
    for (std::size_t i = 0; i < node.size(); ++i)
      fill_slots(ctx, node[i], slots, unit);
    return;
  }
  YAML::Node out(YAML::NodeType::Sequence);
  for (const YAML::Node &item : node) {
    if (item.IsMap() && item["slot"] && item.size() == 1) {
      const std::string name = item["slot"].as<std::string>("");
      const YAML::Node given = slots && slots.IsMap() ? slots[name] : YAML::Node();
      if (given && given.IsSequence()) {
        for (const YAML::Node &g : given)
          out.push_back(cov_clone(ctx, g, ctx.source));
      } else if (given && given.IsMap()) {
        out.push_back(cov_clone(ctx, given, ctx.source));
      } else if (given && !given.IsNull()) {
        ctx.warn("ari: include " + unit + ": slots." + name + " must be a widget list — ignored");
      }
      continue;
    }
    YAML::Node copy = item;
    fill_slots(ctx, copy, slots, unit);
    out.push_back(copy);
  }
  node = out;
}

// A units: template `unit` (named `name`) made into a widget: a clone with its args substituted
// — the ones it declares, overridden by `site_args` — and `slots` filled.
YAML::Node instantiate_unit(Ctx &ctx, const YAML::Node &unit, const YAML::Node &site_args,
                            const YAML::Node &slots, const std::string &name) {
  // A unit may declare its parameters with defaults (`args: {node: volume}` beside its widget
  // keys), so a shipped component works with no include args and a document overrides only what
  // it needs. Include-site args win; a token with neither stays literal.
  std::map<std::string, std::string> args;
  const auto collect = [&args](const YAML::Node &a) {
    if (a && a.IsMap())
      for (const auto &kv : a)
        if (kv.first.IsScalar() && kv.second.IsScalar())
          args[kv.first.Scalar()] = kv.second.Scalar();
  };
  // A unit that is itself an include:/load: call keeps its args: as that call's arguments.
  const bool declares = unit.IsMap() && !unit["include"] && !unit["load"];
  if (declares)
    collect(unit["args"]);
  collect(site_args);
  YAML::Node inst = YAML::Clone(unit); // never mutate the stored template
  if (ctx.cov) { // ACV-4 the instance's nodes are the template's, in the unit's file
    const auto src = ctx.unit_sources.find(name);
    cov_cloned(ctx, inst, unit, src != ctx.unit_sources.end() ? src->second : ctx.source);
  }
  if (declares && inst["args"])
    inst.remove("args"); // the declaration, not a widget key
  if (inst.IsMap() && inst["fallback"])
    inst.remove("fallback"); // §6.2 merge_units' marker, not a widget key
  substitute_node(inst, args);
  fill_slots(ctx, inst, slots, name); // after args: the include site's widgets are its own
  if (ctx.cov)
    cov_scalars(ctx, inst);
  return inst;
}

// §12 the unit `include: <name>` names, as a widget to parse, into `inst`: a clone of its template
// with its `args:` substituted and its slots filled, checked against the schema. False (with a
// warning) when there is no such unit, or it is already being expanded.
CVC_ARI_NOINLINE bool instantiate_include(Ctx &ctx, const YAML::Node &n, const std::string &name,
                                          YAML::Node &inst) {
  const auto it = ctx.units.find(name);
  if (it == ctx.units.end()) {
    ctx.warn("ari: include: unknown unit '" + name + "' (no such units: entry)");
    return false;
  }
  // Refuse to re-enter a unit already on the expansion stack: this catches direct/indirect
  // recursion (a→b→a) AND a fan-out bomb (a unit including itself N times) — a depth cap alone
  // would let the expansion count explode exponentially before tripping.
  if (!ctx.expanding.insert(name).second) {
    ctx.warn("ari: include: recursive unit '" + name + "' — expansion refused");
    return false;
  }
  inst.reset(instantiate_unit(ctx, it->second, n["args"], n["slots"], name));
  // §14 the expansion is a widget: checked as one. A clone has no positions, so they are looked up
  // in the template (in the unit's own file); what that cannot place, at the include site.
  const auto src = ctx.unit_sources.find(name);
  check_schema(ctx, inst, schema_root::widget,
               src != ctx.unit_sources.end() ? src->second : ctx.source, "include " + name,
               it->second, n.Mark(), ctx.source);
  return true;
}

// §12/§3.0.3b geometry override at the include site: a window `include:` may carry its own
// pos/size/layout/frame to place and size the shared panel WITHOUT forking the unit — so a demo
// arranges reusable panels (e.g. tile stage_lighting / camera_controls / sim_transport) while the
// component stays layout-agnostic. Applied only when the instantiated root is a window/overlay
// (the panel case); each key overrides only if present, so an unspecified axis keeps the unit's.
CVC_ARI_NOINLINE void include_site_keys(Ctx &ctx, const YAML::Node &n, Widget &w) {
  if (w.kind == Kind::Window) {
    if (n["pos"])
      parse_pos(n, w);
    if (n["size"])
      w.size = parse_size(n["size"]);
    if (n["layout"])
      w.layout = parse_layout(n["layout"]);
    if (n["frame"])
      w.frame_border = parse_frame_border(n["frame"]);
    if (n["closable"])
      w.closable = flag(n, "closable", true);
    if (n["maximizable"])
      w.maximizable = flag(n, "maximizable", true);
    if (n["maximized"])
      w.start_maximized = start_maximized(ctx, n, w.label);
    if (n["resizable"])
      w.resizable = flag(n, "resizable", true);
    if (n["modal"]) // §5.32 a component's window opened as a dialog
      w.modal = flag(n, "modal", false);
    if (n["drag_anywhere"]) // §5.9
      w.drag_anywhere = flag(n, "drag_anywhere", false);
  }
}

// §12: expand `include: <unit>` — instantiate a units: template with its `args:` substituted, and
// parse it in place of the include: entry, a level below it (§6.7).
void expand_include(Ctx &ctx, const YAML::Node &n, Widget &w) {
  const std::string name = str(n, "include");
  const std::size_t noted = ctx.cov ? ctx.cov->clones.size() : 0;
  YAML::Node inst;
  if (!instantiate_include(ctx, n, name, inst))
    return; // an empty group
  parse_widget(ctx, inst, w);
  ctx.expanding.erase(name);
  if (ctx.cov) // ACV-4 the clone is parsed: its nodes are not looked up again
    ctx.cov->clones.resize(noted);
  include_site_keys(ctx, n, w);
}

// §12 load: mount depth cap — a fragment that loads a fragment that loads … this deep is
// almost certainly a mistake or an attack; refuse past it (the cycle guard handles a → b → a).
constexpr std::size_t kMaxMountDepth = 32;
// Document-wide cap on TOTAL mounts (depth × breadth) — a branching mount graph past this is
// pathological or hostile. Bounds the K^depth fan-out the per-chain depth cap cannot see.
constexpr int kMaxMounts = 256;

// A mount id must be a single, clean state-path segment (it becomes `includes.<id>`), so map
// anything that is not [A-Za-z0-9_] to '_' and never let it be empty or start with a digit.
std::string sanitize_mount_id(const std::string &raw) {
  std::string out;
  out.reserve(raw.size());
  for (std::size_t k = 0; k < raw.size(); ++k) {
    // A repeat's tokens stay, for its instances to fill in: `as: "{key}"` mounts each child of
    // a repeat: {children: key} at includes.<its name>, `as: "slot{i}"` at includes.slot<i>.
    bool token = false;
    for (const std::string_view t : {std::string_view("{i}"), std::string_view("{key}")})
      if (raw.compare(k, t.size(), t) == 0) {
        out += t;
        k += t.size() - 1;
        token = true;
        break;
      }
    if (token)
      continue;
    const char c = raw[k];
    out.push_back((std::isalnum(static_cast<unsigned char>(c)) || c == '_') ? c : '_');
  }
  if (out.empty())
    out = "mount";
  if (std::isdigit(static_cast<unsigned char>(out.front())))
    out.insert(out.begin(), '_');
  return out;
}

// Default a mount id from the resource. For a PATH-LIKE scheme (file/bare, http, https) it is the
// last path segment minus its filename extension ("file://panels/rf.ari" → "rf",
// "http://h/rf.ari" → "rf" — the codebase treats an http URL as an extensioned file). For an
// OPAQUE-IDENTITY scheme (state, and any custom one) the path is a dotted identity, not a
// filename, so the trailing ".x" is a real segment — keep it whole ("state://ui.libs.forms" →
// "ui.libs.forms", so ui.libs.forms and ui.libs.panels stay distinct). The caller sanitizes
// ('.' → '_'). A bare/empty tail falls back to "mount".
std::string default_mount_id(const std::string &uri) {
  std::string s = uri;
  bool strip_ext = true; // a bare/relative path is the file scheme (§13.1) → path-like
  if (const std::size_t scheme = s.find("://"); scheme != std::string::npos) {
    std::string sch = s.substr(0, scheme);
    std::transform(sch.begin(), sch.end(), sch.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    strip_ext = (sch == "file" || sch == "http" || sch == "https");
    s = s.substr(scheme + 3);
  }
  if (const std::size_t q = s.find('?'); q != std::string::npos)
    s = s.substr(0, q);
  if (const std::size_t slash = s.find_last_of('/'); slash != std::string::npos)
    s = s.substr(slash + 1);
  if (strip_ext) // a path-like scheme carries a filename extension to strip
    if (const std::size_t dot = s.find_last_of('.'); dot != std::string::npos && dot != 0)
      s = s.substr(0, dot);
  return s.empty() ? "mount" : s;
}

// §12 the fragment `load: <uri>` names, read: its URI, its canonical identity, and its YAML with
// the mount's `args:` substituted, checked against the schema. False (with a warning) when it is
// not mounted: no URI, not resolved, a cycle, past the depth or count caps, or YAML that does not
// parse. A caller that asks (load_mount, through expand_load) is told in `outcome` why, where the
// bytes came from and whether the fragment has a scene, and a fragment whose min_libcvc this build
// is older than is not mounted.
CVC_ARI_NOINLINE bool read_fragment(Ctx &ctx, const YAML::Node &n, std::string &uri,
                                    std::string &canonical, YAML::Node &frag,
                                    LoadOutcome *outcome) {
  // A failure warns, as it always has, and tells a caller that asks why (load_mount).
  const auto fail = [&](const std::string &why) {
    ctx.warn(why);
    if (outcome)
      outcome->error = why;
    return false;
  };
  uri = str(n, "load");
  if (uri.empty())
    return fail("ari: load: entry has no URI");
  const UriResult res = resolve_for(ctx, uri, ctx.base_dir);
  if (!res.ok)
    return fail("ari: load '" + uri + "' could not be resolved: " + res.error);
  if (outcome)
    outcome->canonical = res.canonical;
  note_source(ctx, res.canonical); // §12.5 watch this mounted fragment for hot-reload
  if (ctx.mounting.count(res.canonical))
    return fail("ari: load: mount cycle on '" + res.canonical + "' — refused");
  if (ctx.mounting.size() >= kMaxMountDepth)
    return fail("ari: load: mount chain exceeds the maximum depth (" +
                std::to_string(kMaxMountDepth) + ") — refused");
  // Aggregate (document-wide) mount cap: the depth guard alone lets a BRANCHING mount graph fan
  // out K^depth (the cycle guard only blocks re-mounting an ancestor, not sibling reuse). Count
  // total mounts on a shared counter and refuse past the cap — the load: analogue of kMaxImports.
  if (!ctx.mount_count)
    ctx.mount_count = std::make_shared<int>(0);
  if (*ctx.mount_count >= kMaxMounts)
    return fail("ari: load: mount limit reached (" + std::to_string(kMaxMounts) +
                " fragments) — refused");
  ++*ctx.mount_count;
  bool more = false;
  try {
    frag = first_document([&] { return YAML::LoadAll(res.content); },
                          [&] { return YAML::Load(res.content); }, more);
  } catch (const std::exception &e) {
    return fail("ari: load '" + uri + "' parse error: " + yaml_error_text(e));
  }
  // Every fragment keeps the min_libcvc gate a top-level document has (§3.1a), before anything
  // else is read: a static load: is an empty group, a mounts: entry is refused.
  const Meta m = frag.IsMap() ? parse_meta(frag["meta"]) : Meta{};
  if (!m.min_libcvc.empty() && !version_at_least(libcvc_version(), m.min_libcvc))
    return fail("ari: load '" + uri + "' requires libcvc >= " + m.min_libcvc +
                " but this build is " + libcvc_version());
  if (std::string refused = schema_version_refusal(m, "load '" + uri + "'"); !refused.empty())
    return fail(refused);
  // ARIADNE_SHELL.md 4.12 (SH12) a python: block runs CPython in a scripting host: a sandboxed
  // document's refuses the mount, on every host, before anything of it is read further.
  if (ctx.sandbox && frag.IsMap() && frag["python"])
    return fail("ari: load '" + uri + "': its python: block runs native code, which a sandboxed " +
                "document (" + ctx.sandbox->principal + ") may not (ARIADNE_SHELL.md 4.12)");
  warn_more_documents(ctx, more, res.canonical);
  drop_repeated_keys(ctx, frag, res.canonical);
  if (outcome && frag.IsMap() && (frag["scene"] || frag["scenes"]))
    outcome->has_scene = true;
  // Args substitute into the cloned fragment before parse (same single-pass rule as include:).
  std::map<std::string, std::string> args;
  const YAML::Node a = n["args"];
  if (a && a.IsMap())
    for (const auto &kv : a)
      if (kv.first.IsScalar() && kv.second.IsScalar())
        args[kv.first.Scalar()] = kv.second.Scalar();
  substitute_node(frag, args);
  // docs/CLEW.md its clew fields, as its args made them.
  if (ClewError clew; !read_clew_fields(ctx, frag, res.canonical, clew))
    return fail("ari: load '" + uri + "': " + clew.text);
  // §14 a fragment is a document: its structure is checked, as its args made it.
  check_schema(ctx, frag, schema_root::document, res.canonical, "", frag, YAML::Mark::null_mark(),
               "");
  canonical = res.canonical;
  return true;
}

// A scalar, or a list of scalars, as strings (anything else: none).
std::vector<std::string> scalar_list(const YAML::Node &v) {
  std::vector<std::string> out;
  if (v && v.IsScalar())
    out.push_back(v.Scalar());
  else if (v && v.IsSequence())
    for (const YAML::Node &x : v)
      if (x.IsScalar())
        out.push_back(x.Scalar());
  return out;
}

// ARIADNE_SHELL.md 4.5 a load: site's or a mounts: slot's `grants:` and `deny:` (in `n`): what it
// grants a mount, before that is bounded by what the granting document holds. No grants: the
// defaults; `grants: []` (or `grants:` alone) nothing. On a mounts: slot (`slot`), the map form
// `grants: { grant: [...], ask: [...] }` also names the tokens put to the user when an application
// asks for them (grant: absent: the defaults are granted).
GrantSet parse_grants(Ctx &ctx, const YAML::Node &n, const std::string &where, bool slot) {
  GrantSet g = default_grant_set();
  // A list of grant items into `b`: a token, or a token with what it covers.
  const auto add_items = [&](GrantBuilder &b, const YAML::Node &list, const char *key) {
    for (const YAML::Node &e : list) {
      std::string why;
      if (e.IsScalar()) {
        why = b.add(e.Scalar());
      } else if (e.IsMap() && e.size() == 1) {
        for (const auto &kv : e) {
          const std::vector<std::string> covers = scalar_list(kv.second);
          why = kv.first.IsScalar() ? b.add(kv.first.Scalar(), &covers)
                                    : std::string("an item's token is a name");
        }
      } else {
        why = "an item is a token, or {delegate.signals: [...]}, {net.origin: [...]} or "
              "{access.settings: [...]}";
      }
      if (!why.empty())
        ctx.warn("ari: " + where + key + why + " — ignored");
    }
  };
  if (const YAML::Node gr = n["grants"]) {
    if (gr.IsSequence() || gr.IsNull()) {
      GrantBuilder b;
      add_items(b, gr, "grants: ");
      g = b.take();
    } else if (gr.IsMap()) {
      GrantBuilder b;
      for (const auto &kv : gr)
        if (!kv.first.IsScalar() || (kv.first.Scalar() != "grant" && kv.first.Scalar() != "ask"))
          ctx.warn("ari: " + where + "grants: has no key '" +
                   (kv.first.IsScalar() ? kv.first.Scalar() : std::string("?")) +
                   "' (it takes grant: and ask:) — ignored");
      if (const YAML::Node give = gr["grant"]; !give) {
        for (const std::string &t : default_grants())
          b.add(t);
      } else if (give.IsSequence() || give.IsNull()) {
        add_items(b, give, "grants: grant: ");
      } else {
        ctx.warn("ari: " + where + "grants: grant: is a list of grant tokens — nothing granted");
      }
      if (const YAML::Node ask = gr["ask"]; ask && !slot) {
        ctx.warn("ari: " + where +
                 "grants: ask: puts tokens to the user, which only a mounts: slot does — those "
                 "tokens are not granted");
      } else if (ask && !ask.IsSequence()) {
        ctx.warn("ari: " + where + "grants: ask: is a list of grant tokens — ignored");
      } else if (ask) {
        for (const YAML::Node &e : ask) {
          const std::string why =
              e.IsScalar() ? b.ask(e.Scalar()) : std::string("an asked item is a token");
          if (!why.empty())
            ctx.warn("ari: " + where + "grants: ask: " + why + " — ignored");
        }
      }
      g = b.take();
    } else {
      ctx.warn("ari: " + where +
               "grants: is a list of grant tokens — ignored, so the defaults are "
               "granted");
    }
  }
  if (const YAML::Node d = n["deny"]) {
    const std::vector<std::string> deny = scalar_list(d);
    for (const std::string &t : deny)
      if (!is_grant_token(t))
        ctx.warn("ari: " + where + "deny: '" + t + "' is not a grant token — ignored");
    g = deny_tokens(std::move(g), deny);
  }
  return g;
}

// The warning for a fragment's `what` (on_key:, keys:, ...) that it does not hold `token` for.
std::string not_held(const std::string &uri, const std::string &what, const std::string &token) {
  return "ari: load '" + uri + "': the fragment's " + what + " is ignored — it does not hold " +
         token + " (list it in requires:, and grant it where it is loaded: grants: [" + token +
         "])";
}

// ARIADNE_SHELL.md 4.6 a mount's command line: the site's argv: (or a mounts: entry's,
// ctx.site_argv) parsed by the fragment's own args: block, as a top-level document's is. "" with
// `out` set (left null when it has neither an args: block nor an argv), else why the mount is
// refused: its args: block is malformed, or the argv does not match it (with its usage).
std::string mount_command_line(Ctx &ctx, const YAML::Node &n, const std::string &uri,
                               const YAML::Node &frag,
                               std::shared_ptr<const MountCommandLine> &out) {
  auto cl = std::make_shared<MountCommandLine>();
  if (ctx.site_argv) {
    cl->has_argv = true;
    cl->argv = *ctx.site_argv;
  } else if (const YAML::Node a = n["argv"]) {
    cl->has_argv = true;
    if (!a.IsSequence() && !a.IsNull())
      ctx.warn("ari: load '" + uri + "': argv: is a list of strings ([--room, lobby])");
    cl->argv = scalar_list(a);
  }
  if (frag.IsMap() && frag["args"]) {
    cl->has_args_block = true;
    std::string err;
    cl->args = parse_args(ctx, frag["args"], err);
    if (!err.empty())
      return err;
    cl->parsed = parse_document_args(cl->args, cl->argv);
    if (cl->parsed.help || !cl->parsed.errors.empty()) {
      std::string what;
      for (const std::string &e : cl->parsed.errors)
        what += (what.empty() ? "" : "; ") + e;
      const Meta meta = frag["meta"] ? parse_meta(frag["meta"]) : Meta{};
      const std::string usage = format_document_usage(
          uri, !meta.description.empty() ? meta.description : meta.name, cl->args);
      return (cl->parsed.help ? std::string("its argv asks for its usage (--help)")
                              : "its argv does not match its args: " + what) +
             "\n" + usage;
    }
  }
  if (cl->has_args_block || cl->has_argv)
    out = std::move(cl);
  return {};
}

// §12 the ISOLATED sub-context fragment `frag` (at `canonical`) parses in, `sub`.
CVC_ARI_NOINLINE void open_mount(Ctx &ctx, const YAML::Node &n, const std::string &uri,
                                 const std::string &canonical, const YAML::Node &frag, Ctx &sub) {
  // Parse the fragment in an ISOLATED sub-context: fresh units (module boundary), based at the
  // fragment's own directory, carrying the mount stack (with this URI pushed) + the shared mount
  // counter for the cycle/depth/aggregate guards. Its warnings bubble up to the host document.
  sub.app = ctx.app;
  sub.base_dir = std::filesystem::path(canonical).parent_path().string();
  sub.mounting = ctx.mounting;
  sub.mounting.insert(canonical);
  sub.mount_count = ctx.mount_count;
  sub.nesting = ctx.nesting; // §6.7 its widgets go on below the load: entry
  sub.sources = ctx.sources; // §12.5 the fragment's own imports/mounts feed the same watch list
  sub.source_stamps = ctx.source_stamps;
  sub.source = canonical; // §14 its include:s' issues name it, and add to the one list
  sub.schema_issues = ctx.schema_issues;
  sub.sandbox = ctx.sandbox; // ARIADNE_SHELL.md 4.12 what it loads runs as it does
  sub.cov = ctx.cov;         // ACV-4 the fragment is read, in its own file
  if (sub.cov)
    cov_document(sub, frag, canonical, /*library=*/false);
  // ARIADNE_SHELL.md 4.5 what it holds, before its own load:s are parsed (they grant out of it):
  // what the site grants (a mounts: entry's, or its own grants: and deny:), bounded by what this
  // document holds, of what its requires: asks for.
  const std::string where = "load '" + uri + "': ";
  const GrantSet granted = bound_grants(
      ctx.site_grants ? *ctx.site_grants : parse_grants(ctx, n, where, false), ctx.held.get());
  if (frag.IsMap())
    sub.asks = parse_requires(ctx, frag["requires"], where);
  sub.held = std::make_shared<const MountGrants>(hold_grants(granted, sub.asks));
  // §6.6: the functions the mount grants come first, then the module's imports' and its own.
  sub.functions = grant_functions(ctx, n["functions"], uri);
  for (const FunctionDef &f : sub.functions)
    sub.granted.insert(f.name);
  parse_units(sub, frag); // the fragment's OWN import:/units:
  parse_own_functions(sub, frag, "load '" + uri + "': ");
}

// §12 the mount, `w`, around its parsed fragment (its child): its id, scope and name, the scripts
// and requirements the fragment carries for the Runtime, the holes and channels the mount grants,
// and the needs the fragment declares. The fragment's warnings go to the host document's.
// docs/roadmap/ARIADNE_CANVAS.md 5.2 a mounted fragment's main_window: that says show: canvas: read
// (MountScene::main_window), as what the main view shows while its application is in front.
bool mounted_main_canvas(const YAML::Node &frag) {
  const YAML::Node mw = frag.IsMap() ? frag["main_window"] : YAML::Node();
  return mw && mw.IsMap() && mw["show"] && mw["show"].IsScalar() && mw["show"].Scalar() == "canvas";
}

CVC_ARI_NOINLINE void finish_mount(Ctx &ctx, const YAML::Node &n, const std::string &uri,
                                   const YAML::Node &frag, Ctx &sub, Widget &w) {
  for (const std::string &m : sub.warnings)
    ctx.warn(m);
  // Mount id: explicit `as:`, else derived from the resource; sanitized, and disambiguated
  // against sibling mounts at this level so two fragments never collide onto one sub-prefix.
  // Reserved only NOW — after the fragment has actually loaded+parsed — so a mount that failed
  // above never burns an id (which would spuriously bump a later valid sibling to <id>_2).
  std::string as = sanitize_mount_id(has(n, "as") ? str(n, "as") : default_mount_id(uri));
  // Its tokens are a repeat's to fill in: `{key}` a repeat: {children: ...}'s, `{i}` any repeat's.
  {
    const YAML::Node rep = n["repeat"];
    const bool keyed = rep && rep.IsMap(), counted = rep && rep.IsScalar();
    for (const auto &[tok, ok] :
         {std::pair<std::string_view, bool>{"{key}", keyed}, {"{i}", keyed || counted}})
      if (as.find(tok) != std::string::npos && !ok) {
        ctx.warn("ari: load '" + uri + "': as: '" + as + "' has " + std::string(tok) +
                 (tok == "{key}" ? ", which only a repeat: {children: key} fills in"
                                 : ", which only a repeat: fills in") +
                 " — taken literally");
        const std::string lit = "_" + std::string(tok.substr(1, tok.size() - 2)) + "_";
        for (std::size_t at; (at = as.find(tok)) != std::string::npos;)
          as.replace(at, tok.size(), lit);
      }
  }
  if (!ctx.mount_ids.insert(as).second) {
    std::string uniq;
    for (int i = 2; uniq.empty(); ++i) {
      const std::string cand = as + "_" + std::to_string(i);
      if (ctx.mount_ids.insert(cand).second)
        uniq = cand;
    }
    ctx.warn("ari: load: duplicate mount id '" + as + "' — using '" + uniq + "'");
    as = uniq;
  }
  w.scope = "includes." + as;
  // §5.25 its name as an application (its menubar's menu in the outer bar): its meta.name, else
  // the mount id.
  w.app_name = as;
  if (frag.IsMap() && frag["meta"] && frag["meta"].IsMap() && frag["meta"]["name"] &&
      frag["meta"]["name"].IsScalar() && !frag["meta"]["name"].Scalar().empty())
    w.app_name = frag["meta"]["name"].Scalar();
  // ... and the mount's own name for it, worked out each frame in the loader's scope (a key or an
  // expression; `{i}` its instance under repeat:), which names it when not empty.
  if (has(n, "name"))
    w.app_name_bind = str(n, "name");
  // ARIADNE_SHELL.md 4.9 (SH19) how its application's menu shows in its parent's
  if (has(n, "menu")) {
    w.mount_menu = str(n, "menu");
    if (w.mount_menu == "submenu")
      w.mount_menu.clear();
    else if (w.mount_menu != "inline" && w.mount_menu != "none") {
      ctx.warn("ari: load '" + uri + "': menu: '" + w.mount_menu +
               "' is submenu, inline or none; submenu is used");
      w.mount_menu.clear();
    }
  }
  w.functions = make_function_scope(std::move(sub.functions)); // only these, even if none
  w.base_dir = sub.base_dir; // its programs' relative URIs resolve where its data: block's do
  // §12: carry the fragment's own init: so the Runtime can run it once at the sub-prefix (the
  // loader is state-free; it captures the script, the Runtime executes it). A non-scalar init: is
  // a malformed script — warn (matching the top-level document path), never silently drop it.
  if (frag.IsMap() && frag["init"]) {
    if (frag["init"].IsScalar())
      w.init_script = frag["init"].Scalar();
    else
      ctx.warn("ari: load '" + uri +
               "': the fragment's init: must be a scalar state_exec script string — ignored");
  }
  // Its state: too (§5.3), written at the sub-prefix just before that init: runs.
  if (frag.IsMap())
    w.state_seeds = parse_state(ctx, frag["state"], "load '" + uri + "': ");
  // Its on_tick: too, which the Runtime runs as the mount's own tick resident. The document-level
  // input lanes stay the document's: a module reacts to its own widgets, and the parent passes on
  // what else it needs through a link: hole (docs/ARIADNE.md §6.3).
  if (frag.IsMap() && frag["on_tick"]) {
    if (frag["on_tick"].IsScalar())
      w.tick_script = frag["on_tick"].Scalar();
    else
      ctx.warn("ari: load '" + uri +
               "': the fragment's on_tick: must be a scalar state_exec script string — ignored");
  }
  // ARIADNE.md §9.8.3 its relay: block (transfix/libcvc#1683): a mounts: entry's is carried for the
  // host, which joins it as the application opens (relay_session.h's pool). A load: module is part
  // of its document, which holds the relay: block.
  if (frag.IsMap() && frag["relay"]) {
    if (ctx.site_is_app)
      w.relay = std::make_shared<const Value>(to_value(frag["relay"]));
    else
      ctx.warn("ari: load '" + uri +
               "': the fragment's relay: block is joined only when it opens as an application (a "
               "mounts: entry); as a load: module it is ignored");
  }
  // §7.6 and its requires: (parsed as it opened, open_mount), which AppRuntime checks against the
  // host like the document's, its grant tokens against what it was granted.
  w.requirements = sub.asks;
  // ARIADNE_SHELL.md 4.5, 4.6 its input and signals: kept when it holds the token for them (it
  // asked, and was granted it), else ignored with a warning, as a module's always were.
  auto grants = std::make_shared<MountGrants>(sub.held ? *sub.held : MountGrants{});
  struct Lane {
    const char *key;
    const char *token;
    std::string MountGrants::*script;
  };
  for (const Lane &lane : {Lane{"on_key", "delegate.keys", &MountGrants::on_key},
                           Lane{"on_pointer", "delegate.pointer", &MountGrants::on_pointer},
                           Lane{"on_signal", "delegate.signals", &MountGrants::on_signal}}) {
    const YAML::Node v = frag.IsMap() ? frag[lane.key] : YAML::Node();
    if (!v)
      continue;
    if (!v.IsScalar())
      ctx.warn("ari: load '" + uri + "': the fragment's " + lane.key +
               ": must be a scalar state_exec script string — ignored");
    else if (grants->holds(lane.token))
      (*grants).*lane.script = v.Scalar();
    else
      ctx.warn(not_held(uri, std::string(lane.key) + ":", lane.token));
  }
  if (frag.IsMap() && frag["keys"]) {
    grants->declared_keys = parse_keys(ctx, frag["keys"]);
    if (grants->holds("delegate.keys"))
      grants->keys = grants->declared_keys;
    else
      ctx.warn(not_held(uri, "keys:", "delegate.keys"));
  }
  w.grants = std::move(grants);
  // ARIADNE_SHELL.md 4.14 the main window is the outermost document's too: a module changes what
  // it shows only by taking it over (app-request-view). Its settings pages are its own, shown in
  // the Settings window of the document that loads it while it runs. A main_window: that shows a
  // canvas is read (ARIADNE_CANVAS.md 5.2): what the main view shows while it is in front.
  for (const char *k : {"main_window", "front"})
    if (frag.IsMap() && frag[k] && !(std::string(k) == "main_window" && mounted_main_canvas(frag)))
      ctx.warn("ari: load '" + uri + "': the fragment's " + k +
               ": is ignored — the main window is the outermost document's");
  // ARIADNE_THEMES.md 4.1 (Q11) so is the look: the shell's, never a module's.
  if (frag.IsMap() && frag["appearance"])
    ctx.warn("ari: load '" + uri +
             "': the fragment's appearance: is ignored — the look is the outermost document's");
  // 4.13 (SH16) what is kept across runs is the outermost document's to say, and its
  // applications': a mounts: entry's saved: keys are kept with its record, under its principal
  // and its document (transfix/libcvc#2030). A load: module's keys are its document's.
  if (frag.IsMap() && frag["saved"]) {
    if (ctx.site_is_app) {
      std::vector<std::string> keys = parse_saved(ctx, frag["saved"], "load '" + uri + "': ");
      if (!keys.empty())
        w.saved = std::make_shared<const std::vector<std::string>>(std::move(keys));
    } else {
      ctx.warn("ari: load '" + uri +
               "': the fragment's saved: is ignored — a load: module's keys are its document's "
               "to keep; it keeps its own only when it opens as an application (a mounts: entry)");
    }
  }
  // ... what else it adds to the document that loads it (4.7: items for its menus and right-click
  // menus), and the settings it shares with the documents it loads in turn (4.8; a fragment has no
  // main window to guard).
  if (frag.IsMap() && (frag["contributes"] || frag["shares"])) {
    const std::size_t seen = sub.warnings.size();
    w.contributes = parse_contributes(sub, frag["contributes"], "load '" + uri + "': ");
    w.shares = parse_shares(sub, frag["shares"], YAML::Node(), "load '" + uri + "': ");
    for (std::size_t i = seen; i < sub.warnings.size(); ++i)
      ctx.warn(sub.warnings[i]);
  }
  // §5.30 the main view is the outermost document's: a module's top-level context_menu: has
  // nothing to open over (its windows, groups and viewports keep theirs).
  if (frag.IsMap() && frag["context_menu"])
    ctx.warn("ari: load '" + uri +
             "': the fragment's top-level context_menu: is ignored — the main view is the "
             "outermost document's; put the menu on one of its windows or groups");
  // §12 link: parent-scope holes — each entry becomes a transparent link node the Runtime plants
  // inside the mount's sub-prefix (created there, not here — the loader is state-free). Value form
  // `name: target` (rw); map form `name: { to: target, mode: ro|rw }` (no mode: ro).
  if (const YAML::Node lk = n["link"]; lk && lk.IsMap()) {
    for (const auto &kv : lk) {
      if (!kv.first.IsScalar())
        continue;
      LinkHole h;
      h.name = kv.first.Scalar();
      if (const YAML::Node v = kv.second; v.IsScalar()) {
        h.target = v.Scalar(); // scalar form defaults rw
      } else if (v.IsMap()) {
        h.target = str(v, "to");
        // Fail CLOSED: only the exact token "rw" (case-insensitive) is writable; a missing /
        // mistyped mode is treated as read-only, and an unrecognized one warns — a security
        // field must never fail open (a typo silently granting write).
        std::string mode = str(v, "mode", "ro");
        std::transform(mode.begin(), mode.end(), mode.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        h.writable = (mode == "rw");
        if (mode != "rw" && mode != "ro")
          ctx.warn("ari: load '" + uri + "': link '" + h.name + "' has unknown mode '" + mode +
                   "' — treated as read-only");
      }
      if (h.name.empty() || h.target.empty()) {
        ctx.warn("ari: load '" + uri + "': link '" + h.name + "' needs a target — skipped");
        continue;
      }
      // A hole name must stay INSIDE the mount's chroot: a leading '/' would make resolve_bind
      // plant it at the app root (escaping the sandbox), so reject it. (Dotted names are fine —
      // they nest within the sub-prefix.)
      if (h.name[0] == '/') {
        ctx.warn("ari: load '" + uri + "': link name '" + h.name +
                 "' must not start with '/' (it would escape the mount) — skipped");
        continue;
      }
      // ARIADNE_SHELL.md 4.12 a sandboxed document grants what it loads only its own keys: a
      // target at the app root (the shell's) would hand them the shell's.
      if (h.target[0] == '/' && ctx.sandbox) {
        ctx.warn("ari: load '" + uri + "': link '" + h.name + "': " +
                 sandbox_root_refusal(ctx.sandbox->principal, h.target, "link") + " — skipped");
        continue;
      }
      // ARIADNE_SHELL.md 4.6 a module with a command line of its own (an args: block, or an argv:
      // passed) has its argv and args published where a hole of that name would go.
      const std::string head = h.name.substr(0, h.name.find('.'));
      if (w.command_line && (head == "args" || head == "argv")) {
        ctx.warn("ari: load '" + uri + "': link '" + h.name +
                 "' is skipped — the module has a command line of its own (its args: block, or "
                 "the argv: passed it), published at its own " +
                 head);
        continue;
      }
      w.links.push_back(std::move(h));
    }
  }
  // §12 channels: grant — the messaging analogue of link:. Each entry grants the mounted child a
  // channel its parent exposes; it LOWERS into a transparent-link hole under the reserved
  // `channels.` subtree, so wire_holes plants it and intrinsics.cpp's resolve_channel follows it (a
  // granted channel resolves to the parent's key). Value form `local: parent` (rw); map form
  // `local: { to: parent, mode: ro|rw }`. Fail-closed on mode, like link: (no mode: ro).
  if (const YAML::Node ch = n["channels"]; ch && ch.IsMap()) {
    for (const auto &kv : ch) {
      if (!kv.first.IsScalar())
        continue;
      const std::string local = kv.first.Scalar();
      std::string target;
      bool writable = true;
      if (const YAML::Node v = kv.second; v.IsScalar()) {
        target = v.Scalar();
      } else if (v.IsMap()) {
        target = str(v, "to");
        std::string mode = str(v, "mode", "ro");
        std::transform(mode.begin(), mode.end(), mode.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        writable = (mode == "rw");
        if (mode != "rw" && mode != "ro")
          ctx.warn("ari: load '" + uri + "': channel grant '" + local + "' has unknown mode '" +
                   mode + "' — treated as read-only");
      }
      if (local.empty() || target.empty()) {
        ctx.warn("ari: load '" + uri + "': channel grant '" + local + "' needs a target — skipped");
        continue;
      }
      if (local[0] == '/') {
        ctx.warn("ari: load '" + uri + "': channel grant name '" + local +
                 "' must not start with '/' (it would escape the mount) — skipped");
        continue;
      }
      LinkHole h;
      h.name = "channels." + local;    // planted inside the mount's own channels. subtree
      h.target = "channels." + target; // resolved against the PARENT scope by wire_holes
      h.writable = writable;
      w.links.push_back(std::move(h));
    }
  }
  // §12 needs: the fragment can DECLARE the hole names it expects the mount to grant (a scalar or
  // list) — the parent-scope analogue of §7.6 requires:. A declared need the mount did not wire is
  // surfaced as a warning (fail-safe: the module still renders, but its ungranted name reads its
  // own sandboxed local node), so a module documents and self-checks its imports.
  if (frag.IsMap()) {
    if (const YAML::Node needs = frag["needs"]) {
      std::vector<std::string> need_names;
      if (needs.IsScalar())
        need_names.push_back(needs.Scalar());
      else if (needs.IsSequence())
        for (const auto &nn : needs)
          if (nn.IsScalar())
            need_names.push_back(nn.Scalar());
      for (const std::string &nm : need_names) {
        const bool granted = std::any_of(w.links.begin(), w.links.end(),
                                         [&](const LinkHole &h) { return h.name == nm; });
        if (!granted)
          ctx.warn("ari: load '" + uri + "': fragment needs link '" + nm +
                   "' but the mount granted none — the module will see its own local node");
      }
    }
  }
}

// docs/roadmap/ARIADNE_SHELL.md 4.2: `mounts: <state key>` — one isolated mount per child of the
// key, which the Runtime loads when the child appears (load_mount, through its host's loader) and
// frees when it goes. The loader reads only the slot: `allow:` and `catalog:`, each a URI prefix,
// a list of them, or `{ bind: <key> }`, and the document's directory, against which the entries'
// relative URIs resolve. Built in `w`, as a widget is.
void parse_mounts(Ctx &ctx, const YAML::Node &n, Widget &w) {
  w.kind = Kind::Mounts;
  w.bind = str(n, "mounts");
  if (w.bind.empty() || w.bind.front() == '(') { // a key, not an expression
    ctx.warn("ari: mounts: needs a state key (mounts: shell.apps) — nothing is mounted");
    w.bind.clear();
  }
  const auto uris = [&](const char *key, std::vector<std::string> &list, std::string &bind) {
    const YAML::Node v = n[key];
    if (!v)
      return;
    if (v.IsScalar()) {
      list.push_back(v.Scalar());
    } else if (v.IsSequence()) {
      for (const YAML::Node &e : v)
        if (e.IsScalar())
          list.push_back(e.Scalar());
    } else if (v.IsMap() && v["bind"] && v["bind"].IsScalar()) {
      bind = v["bind"].Scalar();
    } else {
      ctx.warn(std::string("ari: mounts: ") + key +
               ": is a URI prefix, a list of them or { bind: <key> } — ignored");
    }
  };
  auto spec = std::make_shared<MountsSpec>();
  uris("allow", spec->allow, spec->allow_bind);
  uris("catalog", spec->catalog, spec->catalog_bind);
  // in_background: run | hold, or { bind: <key> } (ARIADNE_SHELL.md 4.4): its applications'
  // worlds while their scenes are drawn nowhere, where an entry's own background says nothing.
  // (background: is every widget's backdrop.)
  if (const YAML::Node bg = n["in_background"]) {
    if (bg.IsScalar() && (bg.Scalar() == "run" || bg.Scalar() == "hold"))
      spec->background = bg.Scalar();
    else if (bg.IsMap() && bg["bind"] && bg["bind"].IsScalar())
      spec->background_bind = bg["bind"].Scalar();
    else
      ctx.warn("ari: mounts: in_background: is run, hold or { bind: <key> } — they run");
  }
  // opening: { bind: <key>, open: any | catalog, ask: bool, refuse_unsigned: bool }
  // (ARIADNE_SHELL.md 4.12, 4.13, SH14): how a document from a file or the network opens here.
  if (const YAML::Node op = n["opening"]) {
    auto o = std::make_shared<OpeningSpec>();
    if (!op.IsMap()) {
      ctx.warn("ari: mounts: opening: is a map ({ bind: <key>, open, ask, refuse_unsigned }) — "
               "documents open with the defaults");
    } else {
      for (const auto &kv : op) {
        const std::string key = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
        if (key.rfind("x-", 0) == 0)
          continue; // an extension key: the schema allows it
        const YAML::Node v = kv.second;
        const auto flag = [&](bool &out) {
          if (!v.IsScalar() || (v.Scalar() != "true" && v.Scalar() != "false" &&
                                v.Scalar() != "1" && v.Scalar() != "0"))
            ctx.warn("ari: mounts: opening: " + key + ": is true or false — it is off");
          else
            out = v.Scalar() == "true" || v.Scalar() == "1";
        };
        if (key == "bind" && v.IsScalar() && !v.Scalar().empty() && v.Scalar().front() != '(')
          o->bind = v.Scalar();
        else if (key == "open" && v.IsScalar() && (v.Scalar() == "any" || v.Scalar() == "catalog"))
          o->open = v.Scalar();
        else if (key == "ask")
          flag(o->ask);
        else if (key == "refuse_unsigned")
          flag(o->refuse_unsigned);
        else if (key == "bind" || key == "open")
          ctx.warn("ari: mounts: opening: " + key +
                   (key == "bind" ? ": is a state key" : ": is any or catalog") + " — ignored");
        else
          ctx.warn("ari: mounts: opening: '" + key +
                   "' is not one of bind, open, ask, refuse_unsigned — ignored");
      }
    }
    spec->opening = std::move(o);
  }
  // processes: { bind: <key>, own: bool | confined, refuse_unconfined: bool, max: int }
  // (ARIADNE_SHELL_SH17.md 4.2, SH17a; SH17e-6): whether a top-level document from a file or the
  // network runs in a process of its own, whether one that would run not isolated is refused, and
  // how many may.
  if (const YAML::Node pr = n["processes"]) {
    auto p = std::make_shared<ProcessesSpec>();
    if (!pr.IsMap()) {
      ctx.warn("ari: mounts: processes: is a map ({ bind: <key>, own, refuse_unconfined, max }) — "
               "documents run in this process");
    } else {
      for (const auto &kv : pr) {
        const std::string key = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
        if (key.rfind("x-", 0) == 0)
          continue; // an extension key: the schema allows it
        const YAML::Node v = kv.second;
        if (key == "bind" && v.IsScalar() && !v.Scalar().empty() && v.Scalar().front() != '(') {
          p->bind = v.Scalar();
        } else if (key == "own" && v.IsScalar() &&
                   (v.Scalar() == "true" || v.Scalar() == "false" || v.Scalar() == "1" ||
                    v.Scalar() == "0" || v.Scalar() == "confined")) {
          p->own = v.Scalar() == "confined"                    ? ProcessesSpec::Own::confined
                   : v.Scalar() == "true" || v.Scalar() == "1" ? ProcessesSpec::Own::on
                                                               : ProcessesSpec::Own::off;
        } else if (key == "refuse_unconfined" && v.IsScalar() &&
                   (v.Scalar() == "true" || v.Scalar() == "false" || v.Scalar() == "1" ||
                    v.Scalar() == "0")) {
          p->refuse_unconfined = v.Scalar() == "true" || v.Scalar() == "1";
        } else if (key == "max" && v.IsScalar()) {
          try {
            p->max = std::clamp(std::stoi(v.Scalar()), 0, 127);
          } catch (const std::exception &) {
            ctx.warn("ari: mounts: processes: max: is a whole number — 16");
          }
        } else if (key == "bind" || key == "own" || key == "refuse_unconfined") {
          ctx.warn("ari: mounts: processes: " + key +
                   (key == "bind"  ? ": is a state key"
                    : key == "own" ? ": is true, false or confined"
                                   : ": is true or false") +
                   " — ignored");
        } else {
          ctx.warn("ari: mounts: processes: '" + key +
                   "' is not one of bind, own, refuse_unconfined, max — ignored");
        }
      }
    }
    spec->processes = std::move(p);
  }
  spec->base = ctx.base_dir;
  // ARIADNE_SHELL.md 4.5 the most any of its applications may get (the defaults without grants:),
  // bounded by what this document holds when the Runtime opens one.
  spec->grants = std::make_shared<const GrantSet>(parse_grants(ctx, n, "mounts: ", true));
  w.mounts = std::move(spec);
}

// ARIADNE_SHELL.md 4.6 a fragment's datasets whose uri: is { arg: <name> }: the argument of its
// own command line (`cl`, null when it has neither an args: block nor an argv), as the outermost
// document's is its own. A relative path resolves where it was written: a value the argv passes in
// the directory of the document that passes it (ctx's, as that document's own data: does), its
// args: block's default in the fragment's own. Not declared, or not given and no default: left
// out, with a warning.
void resolve_mount_arg_data(Ctx &ctx, const std::string &uri, const MountCommandLine *cl,
                            std::vector<DataSpec> &data) {
  const bool declared = cl && cl->has_args_block;
  std::optional<DocumentArgs> passed; // what the argv gave, without the defaults
  for (auto d = data.begin(); d != data.end();) {
    if (d->uri_arg.empty()) {
      ++d;
      continue;
    }
    std::string value;
    if (declared)
      for (const auto &[name, v] : cl->parsed.values)
        if (name == d->uri_arg)
          value = v;
    if (value.empty()) {
      const bool known =
          declared && std::any_of(cl->args.begin(), cl->args.end(),
                                  [&](const ArgSpec &a) { return a.name == d->uri_arg; });
      ctx.warn("ari: load '" + uri + "': data." + d->name + ": its uri is the argument '" +
               d->uri_arg + "', which " +
               (known      ? "was not given"
                : declared ? "its args: block does not declare"
                           : "no args: block declares") +
               " — not loaded");
      d = data.erase(d);
      continue;
    }
    if (!passed) {
      std::vector<ArgSpec> bare = cl->args;
      for (ArgSpec &a : bare)
        a.has_default = false;
      passed = parse_document_args(bare, cl->argv);
    }
    for (const auto &[name, v] : passed->values)
      if (name == d->uri_arg)
        d->base = ctx.base_dir;
    d->uri = std::move(value);
    ++d;
  }
}

// ARIADNE_SHELL.md 4.3 what fragment `frag` carries besides its widgets, parsed in its own context
// `sub`: its scene:, scenes:, data: and assets:, its main_window: when it shows a canvas, and the
// load: node's view: and in_background: (its keys: are its grants', finish_mount). Null when the
// fragment has none of them.
CVC_ARI_NOINLINE std::shared_ptr<MountScene> parse_mount_scene(Ctx &ctx, const YAML::Node &n,
                                                               const std::string &uri,
                                                               const YAML::Node &frag, Ctx &sub,
                                                               const MountCommandLine *cl) {
  auto ms = std::make_shared<MountScene>();
  if (frag.IsMap())
    parse_scene_blocks(sub, frag, ms->scene, ms->scenes, ms->data);
  // Its world: block, as a document's own is kept (register_world_block): for its scene's vehicles.
  if (frag.IsMap() && frag["world"] && ctx.app && find_ari_block(*ctx.app, "world")) {
    ms->world = to_value(frag["world"]);
    ms->has_world = true;
  }
  ms->dir = sub.base_dir;
  resolve_mount_arg_data(ctx, uri, cl, ms->data);
  if (const YAML::Node v = n["view"]) {
    // ARIADNE_SHELL.md 4.4: its window, or the main view, which the Runtime gives it once, as the
    // document's front: application (SH6).
    const std::string view = v.IsScalar() ? v.Scalar() : std::string();
    if (view == "window" || view == "main")
      ms->view = view;
    else
      ctx.warn("ari: load '" + uri + "': view: '" + view + "' is window or main — in a window");
  }
  if (const YAML::Node bg = n["in_background"]) {
    const std::string b = bg.IsScalar() ? bg.Scalar() : std::string();
    if (b == "run" || b == "hold")
      ms->background = b;
    else
      ctx.warn("ari: load '" + uri + "': in_background: is run or hold — it runs");
  }
  // ARIADNE_CANVAS.md 5.2 its main canvas, in its own context (its bind: and its canvas's are its
  // own keys).
  if (mounted_main_canvas(frag))
    ms->main_window = parse_main_window(sub, frag["main_window"]);
  if (!ms->has_scene() && ms->data.empty() && !ms->main_window)
    return nullptr;
  return ms;
}

// ARIADNE_SHELL.md 4.4 the window a mount's scene is drawn in (its scene window), in the mount's
// own tree: titled by the application's name, with a viewport that is the scene's own renderer
// drawing into the window's texture. Shown once the host has realized the scene, which writes
// <sub-prefix>.ariadne.scene; a host that draws no scene never shows it.
Widget scene_window(const std::string &title) {
  Widget vp;
  vp.kind = Kind::Custom;
  vp.custom_type = "viewport";
  vp.props.kind = Value::Kind::Map;
  for (const char *k : {"scene_window", "fill"}) {
    Value::Entry e;
    e.first = k;
    e.second.scalar = "true";
    vp.props.entries.push_back(std::move(e));
  }
  // 4.7 the shell's `scene` right-click menu: what the application adds to it with contributes:
  // context_menus: scene (opened only when something is in it).
  vp.context_menu = true;
  vp.context_menu_id = "scene";
  Widget win;
  win.kind = Kind::Window;
  win.id = kSceneWindowId;
  win.label = title;
  win.visible_when = "(= (state-get \"ariadne.scene\") \"1\")";
  win.size.w = {Unit::Px, 480.0f};
  win.size.h = {Unit::Px, 360.0f};
  win.children.push_back(std::move(vp));
  return win;
}

// docs/ARIADNE.md §13 a test suite: a file whose top-level target: names the document it tests. It
// loads, in a test run only, as that document run as itself, with the suite's import: libraries and
// functions: after the document's (so the suite's replace the document's, and a host verb, of the
// same name) and its tests: after the document's own. Its own dsl: says how its texts are written.
struct Suite {
  YAML::Node doc;     // the suite, its clew texts read as s-expressions
  std::string path;   // its file ("" for one given as a string)
  std::string dir;    // its directory: its target: and its imports resolve against it
  std::string target; // its target:, as written
  bool more = false;  // its file holds more than one YAML document (§2.1)
  // Mounted, who the suite's own imports are read as: its own principal, which its target's may
  // not be (read_suite_target).
  std::shared_ptr<const ScopePrincipal> sandbox;
};

bool is_suite(const YAML::Node &doc) { return doc.IsMap() && doc["target"]; }

// A suite's target:, or "" when it is not a non-empty text.
std::string suite_target(const YAML::Node &doc) {
  const YAML::Node t = doc["target"];
  return t && t.IsScalar() ? t.Scalar() : std::string();
}

// A suite's imports, resolved against its own directory, then its own functions:, into its
// target's scope (the document's, or under ari test --mounted the mount's).
void add_suite_functions(Ctx &ctx, const Suite &s) {
  process_imports(ctx, s.doc, s.dir, 0, &s.path);
  parse_own_functions(ctx, s.doc, "the test suite's ");
}

// After its target's tests (`tests`, written in the file `document`), the suite's, each marked with
// the file it is written in. A suite's test with the name of one of its target's warns and is left
// out: a test run names a test by its name alone.
void add_suite_tests(Ctx &ctx, const Suite &s, const std::string &document,
                     std::vector<TestSpec> &tests, std::map<std::string, InputScript> &inputs) {
  for (TestSpec &t : tests)
    t.source = document;
  std::vector<TestSpec> own;
  std::map<std::string, InputScript> own_inputs;
  parse_tests(ctx, s.doc["tests"], own, own_inputs, "the test suite's ");
  for (TestSpec &t : own) {
    if (std::any_of(tests.begin(), tests.end(),
                    [&](const TestSpec &d) { return d.name == t.name; })) {
      ctx.warn("ari: the test suite's tests: '" + t.name +
               "' has the name of one of its target's tests — ignored (rename one)");
      continue;
    }
    if (const auto in = own_inputs.find(t.name); in != own_inputs.end())
      inputs[t.name] = std::move(in->second);
    t.source = s.path;
    tests.push_back(std::move(t));
  }
}

// expand_load's suite, in `frag` (read by read_fragment from `canonical`, for the site `n` of
// `uri`): mounted only as ari test --mounted mounts it, a mounts: entry in a test run (`outcome`
// set). Its target: is read as a fragment itself, into `canonical` and `frag`, and the suite is
// kept in `suite`. False, having warned and said why, when it is not mounted.
CVC_ARI_NOINLINE bool read_suite_target(Ctx &ctx, const YAML::Node &n, const std::string &uri,
                                        std::string &canonical, YAML::Node &frag,
                                        LoadOutcome *outcome, std::unique_ptr<Suite> &suite) {
  const auto refuse = [&](const std::string &why) {
    ctx.warn(why);
    if (outcome)
      outcome->error = why;
    return false;
  };
  if (!outcome || !(ctx.app && test_run(*ctx.app)))
    return refuse(
        "ari: load '" + uri +
        "' is a test suite (target:), which only ari test --mounted mounts — not mounted");
  suite = std::make_unique<Suite>();
  suite->doc = frag;
  suite->path = canonical;
  suite->dir = std::filesystem::path(canonical).parent_path().string();
  suite->target = suite_target(frag);
  if (suite->target.empty())
    return refuse("ari: load '" + uri +
                  "': target: names the document the test suite tests, a path or a URI — not "
                  "mounted");
  // ARIADNE_SHELL.md 4.12 the suite's own imports read as the suite. A suite from a file runs its
  // target as the target would run mounted itself, as its own directory's principal, when the
  // document that mounts the suite may read it; where the caller does not say who that is, the
  // target is one the suite's principal may read.
  suite->sandbox = ctx.sandbox;
  if (ctx.sandbox && ctx.mount_parent && ctx.sandbox->principal.rfind("file:", 0) == 0) {
    const ScopePrincipal &up = *ctx.mount_parent;
    if (!up.local())
      if (const std::string why = sandbox_uri_refusal(up, suite->target, suite->dir); !why.empty())
        return refuse("ari: load '" + uri + "': its target '" + suite->target +
                      "' could not be resolved: " + why);
    if (const UriResult at = resolve(*ctx.app, suite->target, suite->dir);
        at.ok && !at.canonical.empty() && at.canonical.find("://") == std::string::npos) {
      auto who = std::make_shared<ScopePrincipal>(*ctx.sandbox);
      who->principal = "file:" + std::filesystem::path(at.canonical).parent_path().generic_string();
      who->files_root.clear();
      ctx.sandbox = std::move(who);
    }
  }
  YAML::Node site = YAML::Clone(n); // the same site, for its target, resolved where the suite is
  site["load"] = suite->target;
  const std::string base = ctx.base_dir;
  ctx.base_dir = suite->dir;
  std::string target_uri;
  // Into a node of its own: an assignment to `frag` would write through to the node the suite's
  // copy shares with it (yaml-cpp's Node = sets what the node refers to), so `frag` is rebound.
  YAML::Node target;
  const bool read = read_fragment(ctx, site, target_uri, canonical, target, outcome);
  ctx.base_dir = base;
  if (!read)
    return false;
  if (is_suite(target))
    return refuse("ari: load '" + uri + "': its target, " + canonical +
                  ", is a test suite too — not mounted");
  frag.reset(target);
  return true;
}

// §12: mount a `load: <uri>` fragment — resolve + parse another .ari as an ISOLATED module, in `w`:
// a group that carries `scope = includes.<as>` (§12.1), so the fragment's binds, reactive
// predicates, and init: resolve under that sub-prefix, with the fragment's own tree its child; the
// mount widget's OWN reactive fields (from this load: block, applied by parse_widget) stay in the
// parent scope. `args:` substitute before parse like include:. The fragment parses in a FRESH
// sub-Ctx (its units are its own, not the host's), based at its own directory so ITS relative
// imports/loads resolve there. A resolved-URI cycle guard + depth cap stop recursion. Its widgets
// are a level below the load: entry (§6.7).
void expand_load(Ctx &ctx, const YAML::Node &n, Widget &w, LoadOutcome *outcome) {
  std::string uri, canonical;
  YAML::Node frag;
  if (!read_fragment(ctx, n, uri, canonical, frag, outcome))
    return; // an empty group
  // docs/ARIADNE.md §13 a test suite opens, under ari test --mounted, as its target
  std::unique_ptr<Suite> suite;
  if (is_suite(frag) && !read_suite_target(ctx, n, uri, canonical, frag, outcome, suite))
    return; // an empty group
  // ARIADNE_SHELL.md 4.6 its command line, checked before anything of it is built: a bad one
  // refuses the mount (a load:'s is left out, with a warning that carries its usage).
  std::shared_ptr<const MountCommandLine> command_line;
  if (const std::string why = mount_command_line(ctx, n, uri, frag, command_line); !why.empty()) {
    if (outcome)
      outcome->error = why;
    else
      ctx.warn("ari: load '" + uri + "' is not mounted: " + why);
    return; // an empty group
  }
  Ctx sub;
  open_mount(ctx, n, uri, canonical, frag, sub);
  if (suite) { // its imports and functions after its target's, in the mount's scope
    if (sub.cov)
      cov_document(sub, suite->doc, suite->path, /*library=*/false);
    const std::shared_ptr<const ScopePrincipal> as_target = sub.sandbox;
    sub.sandbox = suite->sandbox; // its imports read as the suite
    add_suite_functions(sub, *suite);
    sub.sandbox = as_target;
  }
  w.children.emplace_back();
  parse_document(sub, frag, w.children.back());
  w.command_line = std::move(command_line);
  // ARIADNE_SHELL.md 4.3 its scene and datasets, in its own context (its warnings go up with the
  // rest in finish_mount), and a window for its scene once the mount has its name. Its keys: are
  // its grants' (4.6, finish_mount), bound when it holds delegate.keys.
  std::shared_ptr<MountScene> ms = parse_mount_scene(ctx, n, uri, frag, sub, w.command_line.get());
  finish_mount(ctx, n, uri, frag, sub, w);
  if (ms) {
    ms->scene_optional =
        std::any_of(w.requirements.begin(), w.requirements.end(),
                    [](const HostRequirement &r) { return r.name == "gl.scene" && r.optional; });
    if (ms->scene.any())
      w.children.back().children.push_back(scene_window(w.app_name));
    w.mount_scene = std::move(ms);
  }
  if (outcome && frag.IsMap()) // `ari test --mounted` runs them in the mount's scope
    parse_tests(ctx, frag["tests"], outcome->tests, outcome->test_inputs);
  if (outcome && suite) // ... and a suite's after its target's
    add_suite_tests(ctx, *suite, canonical, outcome->tests, outcome->test_inputs);
}

// A document's settings that are widgets in its group, after its own widgets: the Windows menu's,
// the tray clock's and the tray bell's.
CVC_ARI_NOINLINE void document_settings(const YAML::Node &doc, std::vector<Widget> &roots) {
  // ARIADNE_SHELL.md 4.9 (SH19) `app_menus:` where the applications' menus go: the bar, none, or
  // a menu of that title.
  if (const YAML::Node am = doc["app_menus"]; am.IsDefined() && am.IsScalar())
    roots.push_back(app_menus_setting(am.Scalar()));
  // §5.9: `windows_menu: false` turns the built-in Windows menu off; a string renames it.
  const YAML::Node wm = doc["windows_menu"];
  if (wm.IsDefined() && wm.IsScalar())
    roots.push_back(windows_menu_setting(wm.Scalar()));
  // §5.22: `clock: true|false` shows the tray's clock or not, whatever the host's default.
  if (doc["clock"].IsDefined())
    roots.push_back(tray_clock(flag(doc, "clock")));
  // §5.24: `notifications: true|false` shows the tray's bell or not, whatever the host's default;
  // `always` shows it with an empty feed too.
  if (doc["notifications"].IsDefined()) {
    const YAML::Node nv = doc["notifications"];
    if (nv.IsScalar() && nv.Scalar() == "always") {
      Widget bell = tray_bell(true);
      bell.bell_always = true;
      roots.push_back(std::move(bell));
    } else {
      roots.push_back(tray_bell(flag(doc, "notifications")));
    }
  }
}

// A document's (or a fragment's) widgets, in `w`, its group: its menubar, windows, overlays and
// root widgets, then its settings that are widgets.
void parse_document(Ctx &ctx, const YAML::Node &doc, Widget &w) {
  if (doc.IsSequence()) {
    parse_seq(ctx, doc, w.children);
    return;
  }
  if (!doc.IsMap()) {
    ctx.warn("ari: document root is neither a map nor a sequence — nothing to load");
    return;
  }
  if (doc["menubar"].IsDefined()) {
    w.children.emplace_back();
    Widget &mb = w.children.back(); // not used once w.children grows again
    mb.kind = Kind::Menubar;
    parse_seq(ctx, doc["menubar"], mb.children);
    mb.collapse = menu_collapse_setting(ctx, doc["menu_collapse"]); // §5.23
  }
  for (const char *k : {"windows", "overlays"})
    parse_seq(ctx, doc[k], w.children);
  // children: stands for root:; a document with both reads root: (§8.4).
  if (doc["root"].IsDefined() && doc["children"].IsDefined())
    ctx.warn("ari: the document has both root: and children:, which mean the same — "
             "children: is ignored");
  parse_seq(ctx, doc["root"].IsDefined() ? doc["root"] : doc["children"], w.children);
  document_settings(doc, w.children);
}

// `key`'s three (two) numbers into out; anything else leaves out as it was (numbers_into).
void vec3(const YAML::Node &n, const char *key, float out[3]) { numbers_into(n[key], 3, out); }

void vec2(const YAML::Node &n, const char *key, float out[2]) { numbers_into(n[key], 2, out); }

// Convert a YAML subtree into the backend-neutral Value tree (§ extensibility), so a
// custom node's props / a custom block's content can be read without yaml-cpp. Keys
// that are not scalars are skipped (YAML keys are scalars in practice). Never throws.
Value to_value(const YAML::Node &n) {
  Value v;
  if (n.IsSequence()) {
    v.kind = Value::Kind::Sequence;
    for (const YAML::Node &c : n)
      v.items.push_back(to_value(c));
  } else if (n.IsMap()) {
    v.kind = Value::Kind::Map;
    for (const auto &kv : n) {
      if (!kv.first.IsScalar())
        continue;
      v.entries.emplace_back(kv.first.Scalar(), to_value(kv.second));
    }
  } else if (n.IsScalar()) {
    v.kind = Value::Kind::Scalar;
    v.scalar = n.Scalar();
  }
  return v; // a null/undefined node stays a default (empty scalar)
}

// The scene-node keys the built-in parser consumes; everything else on a node flows
// into SceneNode::props for a custom node type to read.
bool known_scene_node_key(const std::string &k) {
  return k == "node" || k == "id" || k == "type" || k == "source" || k == "material" ||
         k == "transform" || k == "fit" || k == "visible" || k == "volren" || k == "volslice" ||
         k == "volume" || k == "shader" || k == "clip" || k == "body" || k == "children" ||
         k == "casts_shadow" || k == "tags" || k == "repeat" || k == "on_pick" || k == "use" ||
         k == "args";
}

// A node's subtree has a repeat: below its root.
bool scene_descendant_repeats(const SceneNode &n) {
  for (const SceneNode &c : n.children)
    if (!c.repeat.empty() || scene_descendant_repeats(c))
      return true;
  return false;
}

// A repeat: node's copies come and go while the scene runs, and the scene's physics world and its
// worlds are built once, from the nodes the document declares: so a copy has no body and belongs
// to no world. Drop them from the template's subtree, saying so.
void drop_repeat_bodies(Ctx &ctx, SceneNode &n, const std::string &tmpl) {
  if (n.body.present || !n.world.empty())
    ctx.warn("ari: scene node '" + n.id + "': body: and world: are not supported under the " +
             "repeat: node '" + tmpl + "'; its copies have neither");
  n.body = SceneBody{};
  n.world.clear();
  for (SceneNode &c : n.children)
    drop_repeat_bodies(ctx, c, tmpl);
}

// A node with repeat: (§5.4). Each copy needs a name of its own: an id without the `{i}` token
// gets `_{i}`, so `node: disc` draws disc_0, disc_1, ...
void check_scene_repeat(Ctx &ctx, SceneNode &sn) {
  const SceneRepeatCount c = scene_repeat_count(sn.repeat);
  double asked = 0.0;
  try {
    asked = std::stod(sn.repeat);
  } catch (const std::exception &) {
  }
  if (c.kind == SceneRepeatCount::Kind::literal && asked > kSceneRepeatMax)
    ctx.warn("ari: scene node '" + sn.id + "': repeat: " + sn.repeat + " is clamped to " +
             std::to_string(kSceneRepeatMax) + " copies");
  if (sn.id.find("{i}") == std::string::npos)
    sn.id += "_{i}";
  drop_repeat_bodies(ctx, sn, sn.id);
  // Single-level, as a widget's: the inner repeat numbers its own copies and cannot see the outer
  // index.
  if (scene_descendant_repeats(sn))
    ctx.warn("ari: scene node '" + sn.id + "': nested 'repeat' is not supported (a single " +
             "{i} index) — the inner repeat cannot see the outer index");
}

std::string lowered(std::string s) {
  std::transform(s.begin(), s.end(), s.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return s;
}

// Three numbers into out[3]; a missing or short list, or a non-number, leaves the defaults.
void triple_into(const YAML::Node &v, double out[3]) {
  if (!v || !v.IsSequence() || v.size() < 3)
    return;
  for (std::size_t i = 0; i < 3; ++i)
    try {
      out[i] = v[i].as<double>();
    } catch (const std::exception &) {
    }
}

// body: dynamic | kinematic | static (the motion alone), or { motion, shape, mass, density,
// material, velocity, angular_velocity, linear_damping, angular_damping }: the node's rigid body in
// the scene's physics world (SceneBody). Values are lower-cased; the realizer checks them.
SceneBody parse_scene_body(const YAML::Node &b) {
  SceneBody body;
  if (!b)
    return body;
  body.present = true;
  if (b.IsScalar()) {
    body.motion = lowered(b.Scalar());
    return body;
  }
  if (!b.IsMap())
    return body;
  body.motion = lowered(str(b, "motion"));
  body.shape = lowered(str(b, "shape", body.shape));
  body.mass = num(b, "mass", body.mass);
  body.density = num(b, "density", body.density);
  body.material = str(b, "material");
  triple_into(b["velocity"], body.velocity);
  triple_into(b["angular_velocity"], body.angular_velocity);
  if (b["linear_damping"]) {
    body.has_linear_damping = true;
    body.linear_damping = num(b, "linear_damping", body.linear_damping);
  }
  if (b["angular_damping"]) {
    body.has_angular_damping = true;
    body.angular_damping = num(b, "angular_damping", body.angular_damping);
  }
  return body;
}

// physics: { gravity: [x, y, z], fixed_dt, backend: auto|jolt|null, materials: { <name>: {
// friction, restitution } } } — the scene's physics world (ScenePhysics). `physics: {}` (or
// `physics: true`) takes the defaults; `physics: false` declares none. A scalar is a flag (no,
// off, n and 0 declare none too).
ScenePhysics parse_scene_physics(const YAML::Node &p) {
  ScenePhysics ph;
  if (!p)
    return ph;
  if (p.IsScalar()) {
    ph.present = flag_scalar(p, true);
    return ph;
  }
  ph.present = true;
  if (!p.IsMap())
    return ph;
  triple_into(p["gravity"], ph.gravity);
  ph.fixed_dt = num(p, "fixed_dt", ph.fixed_dt);
  // `backend: null` is YAML's null literal, not a missing key: it means the null backend, as
  // does `none`.
  const YAML::Node be = p["backend"];
  if (be && be.IsNull())
    ph.backend = "null";
  else
    ph.backend = lowered(str(p, "backend", ph.backend));
  if (ph.backend == "none")
    ph.backend = "null";
  if (const YAML::Node mats = p["materials"]; mats && mats.IsMap())
    for (const auto &kv : mats) {
      if (!kv.first.IsScalar())
        continue;
      ScenePhysicsMaterial m;
      m.name = kv.first.Scalar();
      if (kv.second.IsMap()) {
        m.friction = num(kv.second, "friction", m.friction);
        m.restitution = num(kv.second, "restitution", m.restitution);
      }
      ph.materials.push_back(m);
    }
  return ph;
}

// The scene's `world:` block (SceneWorldSpec): which of the nodes' worlds is on at the start, and
// the navigator's grid of the world on. `world: <name>` alone names the world on.
SceneWorldSpec parse_scene_world(const YAML::Node &w) {
  SceneWorldSpec spec;
  if (!w)
    return spec;
  spec.present = true;
  if (w.IsScalar()) {
    spec.source = w.Scalar();
    return spec;
  }
  if (!w.IsMap())
    return spec;
  spec.source = str(w, "source");
  spec.cell = num(w, "cell", spec.cell);
  spec.half = num(w, "half", spec.half);
  spec.thread = flag(w, "thread", spec.thread);
  return spec;
}

// Each node of one of the scene's worlds (`world: <name>`) is drawn only while its world is on: a
// node that binds no `visible:` of its own follows <prefix>.scene.world.on.<id>, which the world
// runtime writes, and starts as its world does (the scene's `world: { source }`, else the first
// node's world).
void bind_world_visibility(Scene &sc) {
  std::string first;
  const std::function<void(const std::vector<SceneNode> &)> find =
      [&](const std::vector<SceneNode> &nodes) {
        for (const SceneNode &n : nodes) {
          if (first.empty() && !n.world.empty())
            first = n.world;
          find(n.children);
        }
      };
  find(sc.nodes);
  if (first.empty())
    return;
  const std::string on = sc.world.source.empty() ? first : sc.world.source;
  const std::function<void(std::vector<SceneNode> &)> bind = [&](std::vector<SceneNode> &nodes) {
    for (SceneNode &n : nodes) {
      if (!n.world.empty() && n.visible_bind.empty()) {
        n.visible_bind = "scene.world.on." + n.id;
        n.visible_default = n.visible_default && n.world == on;
      }
      bind(n.children);
    }
  };
  bind(sc.nodes);
}

// --- the scene transfer_function: model form (§10.1) ------------------------------------------

bool tf_number(const YAML::Node &v, double &out) {
  if (!v || !v.IsScalar())
    return false;
  try {
    out = v.as<double>();
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

// Three numbers r, g, b at v[first..first+2].
bool tf_rgb(const YAML::Node &v, float out[3], std::size_t first = 0) {
  if (!v || !v.IsSequence() || v.size() < first + 3)
    return false;
  double c[3];
  for (std::size_t i = 0; i < 3; ++i)
    if (!tf_number(v[first + i], c[i]))
      return false;
  for (int i = 0; i < 3; ++i)
    out[i] = static_cast<float>(c[i]);
  return true;
}

// [at, r, g, b] or {at: t, rgb: [r, g, b]}.
bool tf_color_node(const YAML::Node &v, cvc::tf::color_node &out) {
  float rgb[3];
  if (v.IsSequence()) {
    if (!tf_number(v[0], out.at) || !tf_rgb(v, rgb, 1))
      return false;
  } else if (v.IsMap()) {
    if (!tf_number(v["at"], out.at) || !tf_rgb(v["rgb"], rgb))
      return false;
  } else {
    return false;
  }
  out.r = rgb[0];
  out.g = rgb[1];
  out.b = rgb[2];
  return true;
}

// [at, a] or {at: t, a: a}.
bool tf_alpha_node(const YAML::Node &v, cvc::tf::alpha_node &out) {
  double a = 0.0;
  if (v.IsSequence() && v.size() >= 2) {
    if (!tf_number(v[0], out.at) || !tf_number(v[1], a))
      return false;
  } else if (v.IsMap()) {
    if (!tf_number(v["at"], out.at) || !tf_number(v["a"], a))
      return false;
  } else {
    return false;
  }
  out.a = static_cast<float>(a);
  return true;
}

// {id, at, rgb, opacity}, or a bare number (just the position).
bool tf_isocontour(const YAML::Node &v, cvc::tf::isocontour &out) {
  if (v.IsScalar())
    return tf_number(v, out.at);
  if (!v.IsMap() || !tf_number(v["at"], out.at))
    return false;
  out.id = str(v, "id");
  float rgb[3];
  if (v["rgb"]) {
    if (!tf_rgb(v["rgb"], rgb))
      return false;
    out.has_rgb = true;
    out.r = rgb[0];
    out.g = rgb[1];
    out.b = rgb[2];
  }
  double o = 1.0;
  if (v["opacity"]) {
    if (!tf_number(v["opacity"], o))
      return false;
    out.has_opacity = true;
    out.opacity = static_cast<float>(o);
  }
  return true;
}

// A transfer function (§9): points [{value, color:[r,g,b,a]}], optional window and
// auto_domain. Shared by volren + volslice (one TF vocabulary across renderers).
//
// The §10.1 model form (domain, opacity_cubed, resolution, preset, vinay, color, alpha,
// isocontours) sets has_model + a normalized model: `preset`, then the `vinay` file (resolved
// against the document's directory and watched for hot-reload), give the starting point, and each
// list given replaces that list. Positions are normalized [0,1]; an out-of-range one is almost
// always a data value written where `at` belongs, so it is reported rather than silently dropped.
// `where` names the node in the warnings.
SceneTransferFunction parse_scene_tf(Ctx &ctx, const YAML::Node &t, const std::string &where) {
  SceneTransferFunction tf;
  if (!t || t.IsNull())
    return tf;
  const std::string pfx = "ari: scene node '" + where + "': transfer_function: ";
  if (!t.IsMap()) {
    ctx.warn(pfx + "must be a map — ignored");
    return tf;
  }
  static const char *const kLegacyKeys[] = {"points", "window", "auto_domain"};
  static const char *const kModelKeys[] = {"domain", "opacity_cubed", "resolution",
                                           "preset", "vinay",         "color",
                                           "alpha",  "isocontours",   "dims"};
  for (const auto &kv : t) {
    if (!kv.first.IsScalar())
      continue;
    const std::string key = kv.first.Scalar();
    bool known = false;
    for (const char *k : kLegacyKeys)
      known = known || key == k;
    for (const char *k : kModelKeys)
      if (key == k)
        known = tf.has_model = true;
    if (!known)
      ctx.warn(pfx + "unknown key '" + key +
               "' (ignored; expected domain, opacity_cubed, resolution, preset, vinay, color, "
               "alpha, isocontours, or the legacy points, window, auto_domain)");
  }
  tf.auto_domain = flag(t, "auto_domain", true);
  if (double win[2] = {}; numbers_into(t["window"], 2, win)) {
    tf.has_window = true;
    tf.auto_domain = false; // an explicit window fixes the domain
    tf.window_min = win[0];
    tf.window_max = win[1];
  }
  const YAML::Node pts = t["points"];
  if (pts && pts.IsSequence())
    for (const YAML::Node &p : pts) {
      SceneTFPoint tp;
      tp.value = num(p, "value", 0.0);
      const YAML::Node c = p["color"];
      if (c && c.IsSequence())
        numbers_into(c, std::min<std::size_t>(4, c.size()), tp.color);
      tf.points.push_back(tp);
    }
  if (!tf.has_model)
    return tf;

  if (!tf.points.empty())
    ctx.warn(pfx + "the legacy points: are ignored beside the model keys (color/alpha/...)");
  cvc::tf::model m = cvc::tf::model::default_model();
  if (const YAML::Node p = t["preset"]) {
    const std::string name = p.IsScalar() ? p.Scalar() : std::string();
    const std::vector<std::string> &names = cvc::tf::model::preset_names();
    if (std::find(names.begin(), names.end(), name) != names.end())
      m = cvc::tf::model::preset(name);
    else
      ctx.warn(pfx + "unknown preset '" + name + "' (using the default)");
  }
  if (const YAML::Node v = t["vinay"]) {
    const std::string uri = v.IsScalar() ? v.Scalar() : std::string();
    const UriResult res = uri.empty() ? UriResult{} : resolve_for(ctx, uri, ctx.base_dir);
    if (uri.empty()) {
      ctx.warn(pfx + "vinay: must be a URI");
    } else if (!res.ok) {
      ctx.warn(pfx + "vinay '" + uri + "' could not be resolved: " + res.error);
    } else {
      note_source(ctx, res.canonical); // §12.5 hot-reload follows the colour table file too
      try {
        std::vector<std::string> vw;
        const cvc::tf::model vm = cvc::tf::read_vinay_string(res.content, &vw);
        for (const std::string &w : vw)
          ctx.warn(pfx + "vinay '" + uri + "': " + w);
        // The file holds nodes only: the preset's domain and flags stay.
        m.color = vm.color;
        m.alpha = vm.alpha;
        m.isocontours = vm.isocontours;
      } catch (const std::exception &e) {
        ctx.warn(pfx + "vinay '" + uri + "': " + e.what());
      }
    }
  }
  const auto out_of_range = [](double at) { return !(at >= 0.0 && at <= 1.0); };
  if (const YAML::Node c = t["color"]) {
    std::vector<cvc::tf::color_node> nodes;
    if (c.IsSequence())
      for (const YAML::Node &e : c) {
        cvc::tf::color_node cn;
        if (!tf_color_node(e, cn))
          ctx.warn(pfx + "a color: node is not [at, r, g, b] or {at, rgb: [r, g, b]} — skipped");
        else if (out_of_range(cn.at))
          ctx.warn(pfx + "color: node at " + std::to_string(cn.at) +
                   " lies outside the normalized [0, 1] axis — dropped");
        else
          nodes.push_back(cn);
      }
    if (nodes.empty())
      ctx.warn(pfx + "color: has no usable node (kept the starting colours)");
    else
      m.color = std::move(nodes);
  }
  if (const YAML::Node a = t["alpha"]) {
    std::vector<cvc::tf::alpha_node> nodes;
    if (a.IsSequence())
      for (const YAML::Node &e : a) {
        cvc::tf::alpha_node an;
        if (!tf_alpha_node(e, an))
          ctx.warn(pfx + "an alpha: node is not [at, a] or {at, a} — skipped");
        else if (out_of_range(an.at))
          ctx.warn(pfx + "alpha: node at " + std::to_string(an.at) +
                   " lies outside the normalized [0, 1] axis — dropped");
        else
          nodes.push_back(an);
      }
    if (nodes.empty())
      ctx.warn(pfx + "alpha: has no usable node (kept the starting opacities)");
    else
      m.alpha = std::move(nodes);
  }
  if (const YAML::Node is = t["isocontours"]) {
    // An empty list is meaningful here (no isocontours), unlike colour / alpha.
    std::vector<cvc::tf::isocontour> isos;
    if (is.IsSequence())
      for (const YAML::Node &e : is) {
        cvc::tf::isocontour ic;
        if (!tf_isocontour(e, ic)) {
          ctx.warn(pfx + "an isocontour is not a number or {id, at, rgb, opacity} — skipped");
          continue;
        }
        if (out_of_range(ic.at))
          ctx.warn(pfx + "isocontour at " + std::to_string(ic.at) +
                   " lies outside the normalized [0, 1] axis — clamped");
        isos.push_back(ic);
      }
    else
      ctx.warn(pfx + "isocontours: must be a list");
    m.isocontours = std::move(isos);
  }
  if (const YAML::Node d = t["domain"]) {
    double lo = 0.0, hi = 0.0;
    if (d.IsScalar() && lowered(d.Scalar()) == "auto") {
      m.domain.automatic = true;
    } else if ((d.IsSequence() && d.size() == 2 && tf_number(d[0], lo) && tf_number(d[1], hi)) ||
               (d.IsMap() && tf_number(d["min"], lo) && tf_number(d["max"], hi))) {
      if (hi > lo) {
        m.domain.automatic = false;
        m.domain.min = lo;
        m.domain.max = hi;
      } else {
        ctx.warn(pfx + "domain: max must exceed min (using auto)");
        m.domain.automatic = true;
      }
    } else {
      ctx.warn(pfx + "domain: must be auto or [min, max] (using auto)");
    }
  } else if (tf.has_window && tf.window_max > tf.window_min) {
    // The legacy window is a domain statement too: honour it beside the model keys.
    m.domain.automatic = false;
    m.domain.min = tf.window_min;
    m.domain.max = tf.window_max;
  }
  if (t["opacity_cubed"])
    m.opacity_cubed = flag(t, "opacity_cubed", m.opacity_cubed);
  if (const YAML::Node r = t["resolution"]) {
    double res = 0.0;
    if (tf_number(r, res) && res >= 2.0 && res <= 65536.0)
      m.resolution = static_cast<int>(res);
    else
      ctx.warn(pfx + "resolution: must be a table size in [2, 65536] (kept " +
               std::to_string(m.resolution) + ")");
  }
  if (const YAML::Node dm = t["dims"]) {
    double dims = 0.0;
    if (!tf_number(dm, dims) || dims != 1.0)
      ctx.warn(pfx + "dims: only 1D transfer functions are supported (dims: 1)");
  }
  m.normalize();
  tf.model = std::move(m);
  return tf;
}

// A scene node (§9.3), recursive over children.
// A shader surface (§9): `shader: <preset>` (a scalar shorthand) OR a map with an optional
// `preset`, a `disable_coord_shift` flag, and `vertex`/`fragment` lists of {at, code} GLSL splices.
SceneShader parse_scene_shader(const YAML::Node &s) {
  SceneShader sh;
  if (!s)
    return sh;
  sh.present = true;
  if (s.IsScalar()) { // `shader: terrain_bump` — name a preset
    sh.preset = s.Scalar();
    return sh;
  }
  if (!s.IsMap())
    return sh;
  if (s["preset"])
    sh.preset = str(s, "preset");
  sh.disable_coord_shift = flag(s, "disable_coord_shift", false);
  const auto stages = [](const YAML::Node &seq, std::vector<SceneShaderStage> &out) {
    if (seq && seq.IsSequence())
      for (const YAML::Node &st : seq) {
        if (!st.IsMap())
          continue;
        SceneShaderStage stage;
        stage.at = str(st, "at");
        stage.code = str(st, "code");
        if (!stage.at.empty())
          out.push_back(stage);
      }
  };
  stages(s["vertex"], sh.vertex);
  stages(s["fragment"], sh.fragment);
  return sh;
}

// Clip planes (§9): `clip: { box, planes: [{origin, normal, offset}], children }`, every coordinate
// in the node's own frame. A non-numeric value leaves that field at its default (the realizer warns
// about what is left unusable: a zero normal, an inverted box).
SceneClip parse_scene_clip(const YAML::Node &c) {
  SceneClip clip;
  if (!c || !c.IsMap())
    return clip;
  clip.present = true;
  const auto dbl = [](const YAML::Node &v, double &out) {
    if (v && v.IsScalar())
      try {
        out = v.as<double>();
        return true;
      } catch (const std::exception &) {
      }
    return false;
  };
  const auto triple = [&](const YAML::Node &v, double out[3]) {
    if (v && v.IsSequence() && v.size() >= 3)
      for (std::size_t i = 0; i < 3; ++i)
        dbl(v[i], out[i]);
  };
  const YAML::Node box = c["box"];
  if (box && box.IsSequence() && box.size() >= 6) {
    clip.has_box = true;
    for (std::size_t i = 0; i < 6; ++i)
      dbl(box[i], clip.box[i]);
  } else if (box && box.IsMap() && box["min"] && box["max"]) {
    clip.has_box = true;
    triple(box["min"], clip.box);
    triple(box["max"], clip.box + 3);
  }
  const YAML::Node planes = c["planes"];
  if (planes && planes.IsSequence())
    for (const YAML::Node &p : planes) {
      if (!p.IsMap())
        continue;
      SceneClipPlane cp;
      triple(p["origin"], cp.origin);
      triple(p["normal"], cp.normal);
      const YAML::Node off = p["offset"];
      if (off && off.IsMap()) { // { bind: <path>, default: <d> }
        cp.offset_bind = str(off, "bind");
        cp.offset = num(off, "default", 0.0);
      } else if (off && off.IsScalar() && !dbl(off, cp.offset)) {
        cp.offset_bind = off.Scalar(); // not a number: a state path
      }
      clip.planes.push_back(cp);
    }
  clip.children = flag(c, "children", false);
  return clip;
}

// A scalar anywhere under `n` holds a {name} token: a value each instance may fill in differently
// (a prototype's args, a repeat's {i}).
bool has_brace_token(const YAML::Node &n) {
  if (n.IsScalar()) {
    const std::string &s = n.Scalar();
    for (std::size_t i = s.find('{'); i != std::string::npos; i = s.find('{', i + 1)) {
      const std::size_t close = s.find('}', i);
      if (close == std::string::npos)
        return false;
      const std::string name = s.substr(i + 1, close - i - 1);
      if (!name.empty() && std::all_of(name.begin(), name.end(),
                                       [](unsigned char c) { return std::isalnum(c) || c == '_'; }))
        return true;
    }
    return false;
  }
  if (n.IsSequence()) {
    for (const YAML::Node &e : n)
      if (has_brace_token(e))
        return true;
  } else if (n.IsMap()) {
    for (const auto &kv : n)
      if (has_brace_token(kv.second))
        return true;
  }
  return false;
}

// A prototype's part whose mesh its instances share: a geometry node with no body: or world:
// (physics reads a primitive's shape off its source) whose source is a file, a URI or a primitive
// with no {name} token in it or its fit:.
bool shares_proto_mesh(const YAML::Node &part) {
  if (!part.IsMap() || str(part, "type", "geometry") != "geometry" || part["body"] || part["world"])
    return false;
  const YAML::Node src = part["source"];
  if (!src || has_brace_token(src) || (part["fit"] && has_brace_token(part["fit"])))
    return false;
  if (src.IsScalar())
    return true;
  return src.IsMap() && !src["asset"] && !src["data"] && !src["heightfield"] && !src["sdf"] &&
         (src["file"] || src["uri"] || src["box"] || src["sphere"] || src["plane"]);
}

// Point an instance's mesh parts at hidden assets, one per part of the prototype (`id`, the part's
// path in it), so every instance's part is read and fitted once and drawn from one set of VTK
// arrays (assets:, GeometryNode::shareArraysFrom). `part` is the prototype's own, `inst` the
// instance's copy; the instance's children begin with the prototype's, in order. `own_mesh`: the
// use site gave the instance's root a source: or fit: of its own.
void share_proto_meshes(Ctx &ctx, const YAML::Node &part, YAML::Node inst, const std::string &id,
                        bool own_mesh) {
  if (!own_mesh && shares_proto_mesh(part)) {
    const bool known = std::any_of(ctx.proto_assets.begin(), ctx.proto_assets.end(),
                                   [&id](const auto &a) { return a.first == id; });
    if (!known) {
      YAML::Node asset;
      asset["source"] = YAML::Clone(part["source"]);
      if (part["fit"])
        asset["fit"] = YAML::Clone(part["fit"]);
      ctx.proto_assets.emplace_back(id, asset);
    }
    YAML::Node src;
    src["asset"] = id;
    inst["source"] = src;
  }
  const YAML::Node pc = part["children"];
  YAML::Node ic = inst["children"];
  if (pc && pc.IsSequence() && ic && ic.IsSequence())
    for (std::size_t k = 0; k < pc.size() && k < ic.size(); ++k)
      share_proto_meshes(ctx, pc[k], ic[k], id + "/" + std::to_string(k), false);
}

// §14 a use:'s expansion of prototype `name` (`inst`: the prototype, its args filled in, before
// the using node's keys go over it, which the document's own check has seen where they are written)
// is a node: checked as one, once for each set of args. With the using node's type: when it gives
// one, as the expansion takes it. A clone has no positions, so they are looked up in the prototype
// (`proto`); what that cannot place, at the use: site.
CVC_ARI_NOINLINE void check_use(Ctx &ctx, const YAML::Node &n, const std::string &name,
                                const std::map<std::string, std::string> &args,
                                const YAML::Node &inst, const YAML::Node &proto) {
  if (!ctx.schema_issues)
    return;
  std::string checked = name;
  for (const auto &kv : args)
    checked += "\n" + kv.first + "=" + kv.second;
  if (const YAML::Node type = n["type"]; type && type.IsScalar())
    checked += "\ntype:" + type.Scalar();
  if (!ctx.checked_uses.insert(checked).second)
    return;
  // reset() binds `node`: assigning one YAML::Node to another would overwrite the expansion.
  YAML::Node node;
  node.reset(inst);
  if (const YAML::Node type = n["type"]; type && type.IsScalar()) {
    node.reset(YAML::Clone(inst));
    node["type"] = type.Scalar();
  }
  check_schema(ctx, node, schema_root::node, ctx.source, "use " + name, proto, n.Mark(),
               ctx.source);
}

// A node's `use: <prototype>`, as the node it stands for: the prototype's, its {name} args filled
// in (its own args: as defaults, then the node's args:), with the node's keys over it. Each key the
// node has replaces the prototype's, but for material:, which merges key by key, and children:,
// which come after the prototype's. False, with a warning, for a name no prototype has or one
// already being expanded (a cycle); `name` is left on the expansion stack for the caller to take
// off after it has parsed `out`. Not inlined into parse_scene_node, which goes down the tree.
CVC_ARI_NOINLINE bool expand_use(Ctx &ctx, const YAML::Node &n, YAML::Node &out,
                                 std::string &name) {
  name = str(n, "use");
  const std::string at =
      "ari: scene node '" + str(n, "node", str(n, "id")) + "': use: '" + name + "'";
  const auto it = ctx.prototypes.find(name);
  if (it == ctx.prototypes.end()) {
    ctx.warn(at + " names no prototype (no such prototypes: entry)");
    return false;
  }
  if (!ctx.using_protos.insert(name).second) {
    ctx.warn(at + " is within itself — not expanded");
    return false;
  }
  std::map<std::string, std::string> args;
  const auto collect = [&args](const YAML::Node &a) {
    if (a && a.IsMap())
      for (const auto &kv : a)
        if (kv.first.IsScalar() && kv.second.IsScalar())
          args[kv.first.Scalar()] = kv.second.Scalar();
  };
  collect(it->second["args"]);
  collect(n["args"]);
  YAML::Node inst = cov_clone(ctx, it->second, ctx.source);
  if (inst["args"])
    inst.remove("args"); // the declaration, not a node key
  substitute_node(inst, args);
  check_use(ctx, n, name, args, inst, it->second);
  share_proto_meshes(ctx, it->second, inst, "prototype:" + name, n["source"] || n["fit"]);
  if (n["node"] || n["id"]) { // the instance's own id, whichever spelling either side used
    inst.remove("node");
    inst.remove("id");
  } else if (!inst["node"] && !inst["id"]) {
    inst["node"] = name;
  }
  for (const auto &kv : n) {
    if (!kv.first.IsScalar())
      continue;
    const std::string key = kv.first.Scalar();
    if (key == "use" || key == "args")
      continue;
    YAML::Node mine = inst[key];
    if (key == "material" && kv.second.IsMap() && mine && mine.IsMap()) {
      for (const auto &m : kv.second)
        mine[m.first.Scalar()] = cov_clone(ctx, m.second, ctx.source);
    } else if (key == "children" && kv.second.IsSequence() && mine && mine.IsSequence()) {
      for (const YAML::Node &c : kv.second)
        mine.push_back(cov_clone(ctx, c, ctx.source));
    } else {
      inst[key] = cov_clone(ctx, kv.second, ctx.source);
    }
  }
  if (ctx.cov) // ACV-4 its DSL, at the prototype's (or the using node's) scalars
    cov_scalars(ctx, inst);
  out = inst;
  return true;
}

// A scalar read as a number: false (and `out` untouched) when it is not one.
bool scalar_num(const YAML::Node &v, double &out) {
  if (!v || !v.IsScalar())
    return false;
  try {
    out = v.as<double>();
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

// A number 0..1 under `key`: `dflt` when unset or not a finite number, clamped otherwise, with a
// warning naming `what` either way it is not used as written.
float unit_num(Ctx &ctx, const YAML::Node &n, const char *key, float dflt,
               const std::string &what) {
  const YAML::Node v = n[key];
  if (!v)
    return dflt;
  double d = 0.0;
  if (!scalar_num(v, d) || !std::isfinite(d)) {
    ctx.warn("ari: " + what + " is a number 0..1 — " + std::to_string(dflt) + " used");
    return dflt;
  }
  if (d < 0.0 || d > 1.0)
    ctx.warn("ari: " + what + " is 0..1, not " + v.Scalar() + " — clamped");
  return static_cast<float>(std::clamp(d, 0.0, 1.0));
}

// A colour [r, g, b], each 0..1, into `out`; left as it is (with a warning) unless it is three
// finite numbers, and clamped to 0..1.
void unit_rgb(Ctx &ctx, const YAML::Node &v, float out[3], const std::string &what) {
  double c[3];
  bool ok = v && v.IsSequence() && v.size() == 3;
  for (int i = 0; ok && i < 3; ++i)
    ok = scalar_num(v[i], c[i]) && std::isfinite(c[i]);
  if (!ok) {
    ctx.warn("ari: " + what + " is a colour [r, g, b], each 0..1 — not used");
    return;
  }
  bool clamped = false;
  for (int i = 0; i < 3; ++i) {
    clamped = clamped || c[i] < 0.0 || c[i] > 1.0;
    out[i] = static_cast<float>(std::clamp(c[i], 0.0, 1.0));
  }
  if (clamped)
    ctx.warn("ari: " + what + " has a channel outside 0..1 — clamped");
}

// A scene node's own keys, into `sn`: all but its children: and repeat: (parse_scene_node). Never
// on the way down a scene tree, so its locals, most of a scene level's, are not on the stack a
// level (§6.7).
CVC_ARI_NOINLINE void scene_node_keys(Ctx &ctx, const YAML::Node &n, SceneNode &sn) {
  sn.id = str(n, "node", str(n, "id"));
  sn.type = str(n, "type", "geometry");
  sn.world = str(n, "world");
  // §13.4: a node's source is a URI (file/state/http/…) resolved through the shared resolver.
  // Accept `source: <uri>` (scalar), `source: { uri: <uri> }`, or the legacy `{ file: <path> }`.
  const YAML::Node src = n["source"];
  if (src) {
    if (src.IsScalar()) {
      sn.source_file = src.Scalar();
    } else if (src.IsMap()) {
      // A procedural primitive (no asset) takes precedence over a file: source: { plane: { size } }
      // (or the shorthand source: { plane: <size> }). Otherwise a URI/file.
      if (const YAML::Node asset = src["asset"]; asset && asset.IsScalar()) {
        sn.source_asset = asset.Scalar(); // a document asset (assets:), loaded once
      } else if (const YAML::Node plane = src["plane"]) {
        sn.source_primitive = "plane";
        if (plane.IsMap())
          sn.plane_size = static_cast<float>(num(plane, "size", sn.plane_size));
        else if (double d = 0.0; number_into(plane, d))
          sn.plane_size = static_cast<float>(d);
      } else if (const YAML::Node box = src["box"]) {
        // source: { box: { size: [x, y, z] } } or { box: <edge> } — a box centred on the origin.
        sn.source_primitive = "box";
        const YAML::Node size = box.IsMap() ? box["size"] : box;
        if (size && size.IsSequence()) {
          numbers_into(size, 3, sn.box_size);
        } else if (double d = 0.0; number_into(size, d)) {
          sn.box_size[0] = sn.box_size[1] = sn.box_size[2] = static_cast<float>(d);
        }
      } else if (const YAML::Node sphere = src["sphere"]) {
        // source: { sphere: { radius } } or { sphere: <radius> } — a sphere about the origin.
        sn.source_primitive = "sphere";
        if (sphere.IsMap())
          sn.sphere_radius = static_cast<float>(num(sphere, "radius", sn.sphere_radius));
        else if (double d = 0.0; number_into(sphere, d))
          sn.sphere_radius = static_cast<float>(d);
      } else if (const YAML::Node sdf = src["sdf"]) {
        // source: { sdf: { mesh: <uri>, dim: N, algorithm: v1|v2|igl } } — a volren/volslice
        // volume computed as the signed distance field of a mesh (no pre-baked volume asset).
        sn.source_sdf_mesh = str(sdf, "mesh", str(sdf, "file"));
        sn.sdf_dim = static_cast<int>(num(sdf, "dim", sn.sdf_dim));
        sn.sdf_algorithm = str(sdf, "algorithm", sn.sdf_algorithm);
        std::transform(sn.sdf_algorithm.begin(), sn.sdf_algorithm.end(), sn.sdf_algorithm.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
      } else if (const YAML::Node hf = src["heightfield"] ? src["heightfield"] : src["terrain"];
                 hf && hf.IsMap()) {
        // source: { heightfield: { size, resolution, layers: [...], colors: [...] } } — a
        // procedural displaced grid mesh (the reusable terrain primitive; no asset). With a
        // generator (or as source: { terrain: {...} }), a cvc::world terrain generator's ground.
        sn.has_heightfield = true;
        if (!src["heightfield"]) { // terrain: a generated world's ground, at its scale
          sn.heightfield.generator = "fbm";
          sn.heightfield.size = 1200.0f;
        }
        sn.heightfield.generator = str(hf, "generator", sn.heightfield.generator);
        sn.heightfield.file = str(hf, "file", sn.heightfield.file);
        sn.heightfield.seed = num(hf, "seed", sn.heightfield.seed);
        sn.heightfield.amp = num(hf, "amp", sn.heightfield.amp);
        sn.heightfield.water_level = num(hf, "water_level", sn.heightfield.water_level);
        sn.heightfield.preset = str(hf, "preset", sn.heightfield.preset);
        sn.heightfield.size = static_cast<float>(num(hf, "size", sn.heightfield.size));
        if (!sn.heightfield.generator.empty() && !hf["resolution"]) // one vertex per 5 m
          sn.heightfield.resolution =
              std::max(2, std::min(2049, int(std::lround(sn.heightfield.size / 5.0)) + 1));
        sn.heightfield.resolution =
            static_cast<int>(num(hf, "resolution", sn.heightfield.resolution));
        if (const YAML::Node layers = hf["layers"]; layers && layers.IsSequence())
          for (const YAML::Node &l : layers) {
            SceneHeightLayer hl;
            hl.kind = str(l, "kind", str(l, "type", ""));
            hl.amplitude = static_cast<float>(num(l, "amplitude", hl.amplitude));
            hl.radius = static_cast<float>(num(l, "radius", hl.radius));
            hl.wavelength = static_cast<float>(num(l, "wavelength", hl.wavelength));
            vec2(l, "direction", hl.direction);
            hl.phase = static_cast<float>(num(l, "phase", hl.phase));
            sn.heightfield.layers.push_back(hl);
          }
        if (const YAML::Node colors = hf["colors"]; colors && colors.IsSequence())
          for (const YAML::Node &c : colors) {
            SceneHeightColorBand band;
            band.max_height =
                static_cast<float>(num(c, "max_height", num(c, "below", band.max_height)));
            numbers_into(c["color"], 3, band.color);
            sn.heightfield.colors.push_back(band);
          }
      } else if (src["data"]) {
        // source: { data: <name>, item: <output> } — a dataset the document's data: block names.
        sn.source_data = str(src, "data");
        sn.source_item = str(src, "item");
        if (sn.source_data.empty())
          ctx.warn("ari: scene node '" + sn.id + "': source: { data: } names no dataset");
      } else {
        sn.source_file = str(src, "uri", str(src, "file"));
      }
    }
  }
  const YAML::Node mat = n["material"];
  if (mat && mat.IsMap()) {
    sn.has_material = true;
    numbers_into(mat["color"], 3, sn.color);
    sn.ambient = static_cast<float>(num(mat, "ambient", sn.ambient));
    sn.diffuse = static_cast<float>(num(mat, "diffuse", sn.diffuse));
    sn.use_single_color = flag(mat, "single_color", true);
    if (mat["specular"] || mat["specular_power"]) {
      sn.has_specular = true;
      sn.specular = static_cast<float>(num(mat, "specular", sn.specular));
      sn.specular_power = static_cast<float>(num(mat, "specular_power", sn.specular_power));
    }
    if (const YAML::Node pbr = mat["pbr"]) {
      // material: { pbr: true | { metallic, roughness, emissive, coat } } — physically based
      const std::string at = "scene node '" + sn.id + "': material.pbr";
      if (pbr.IsMap()) {
        sn.has_pbr = true;
        sn.pbr_metallic = unit_num(ctx, pbr, "metallic", sn.pbr_metallic, at + ".metallic");
        sn.pbr_roughness = unit_num(ctx, pbr, "roughness", sn.pbr_roughness, at + ".roughness");
        if (const YAML::Node e = pbr["emissive"])
          unit_rgb(ctx, e, sn.pbr_emissive, at + ".emissive");
        if (const YAML::Node c = pbr["coat"]) { // coat: <strength> | { strength, roughness }
          if (c.IsMap()) {
            sn.pbr_coat = unit_num(ctx, c, "strength", 1.0f, at + ".coat.strength");
            sn.pbr_coat_roughness =
                unit_num(ctx, c, "roughness", sn.pbr_coat_roughness, at + ".coat.roughness");
          } else {
            sn.pbr_coat = unit_num(ctx, pbr, "coat", sn.pbr_coat, at + ".coat");
          }
        }
      } else if (pbr.IsScalar()) {
        sn.has_pbr = flag(mat, "pbr", false);
      } else {
        ctx.warn("ari: " + at + " is true, false or { metallic, roughness, emissive, coat }");
      }
      if (sn.has_pbr &&
          (mat["ambient"] || mat["diffuse"] || mat["specular"] || mat["specular_power"]))
        ctx.warn("ari: " + at +
                 " shades it physically: ambient, diffuse, specular and "
                 "specular_power are Phong keys, not used");
    }
    if (const YAML::Node tex = mat["texture"]) {
      // material: { texture: <uri> } or { texture: { uri|file: <uri> } }, or a live one,
      // { texture: { stream: <token or mirror path> } } (§5.4)
      if (tex.IsScalar()) {
        sn.material_texture = tex.Scalar();
      } else if (tex.IsMap()) {
        sn.material_texture_stream = str(tex, "stream");
        if (sn.material_texture_stream.empty())
          sn.material_texture = str(tex, "uri", str(tex, "file"));
        else if (tex["uri"] || tex["file"])
          ctx.warn("ari: scene node '" + sn.id +
                   "': material.texture has a stream: and a file; the stream is drawn");
      }
    }
    if (const YAML::Node uv = mat["uv"]; uv && uv.IsMap()) {
      // material: { uv: { rotate, flip_u, flip_v, scale, offset } } — the texture's orientation
      sn.has_uv_transform = true;
      const int rot = static_cast<int>(num(uv, "rotate", 0.0));
      sn.uv_rotate = ((rot % 360) + 360) % 360;
      if (sn.uv_rotate % 90 != 0) {
        ctx.warn("ari: scene node '" + sn.id + "': material.uv.rotate is 0, 90, 180 or 270, not " +
                 std::to_string(rot) + " — not rotated");
        sn.uv_rotate = 0;
      }
      sn.uv_flip_u = flag(uv, "flip_u", false);
      sn.uv_flip_v = flag(uv, "flip_v", false);
      for (const char *key : {"scale", "offset"}) {
        float *out = std::string(key) == "scale" ? sn.uv_scale : sn.uv_offset;
        const YAML::Node v = uv[key];
        if (v && v.IsSequence())
          numbers_into(v, 2, out);
        else if (double d = 0.0; number_into(v, d))
          out[0] = out[1] = static_cast<float>(d);
      }
    }
    sn.material_opaque = flag(mat, "opaque", false);
    if (const YAML::Node op = mat["opacity"]) {
      // material: { opacity: <0..1> }, a state path to follow, or { bind: <path>, default: <0..1> }
      const YAML::Node lit = op.IsMap() ? op["default"] : op;
      bool literal = false;
      if (lit && lit.IsScalar()) {
        try {
          const double a = lit.as<double>();
          literal = true;
          if (!std::isfinite(a) || a < 0.0 || a > 1.0)
            ctx.warn("ari: scene node '" + sn.id + "': material.opacity is 0..1, not " +
                     lit.Scalar() + (std::isfinite(a) ? " — clamped" : " — 1 used"));
          sn.opacity = std::isfinite(a) ? static_cast<float>(std::clamp(a, 0.0, 1.0)) : 1.0f;
        } catch (const std::exception &) {
        }
      }
      if (op.IsMap())
        sn.opacity_bind = str(op, "bind");
      else if (op.IsScalar() && !literal)
        sn.opacity_bind = op.Scalar(); // a state path
      sn.has_opacity = literal || !sn.opacity_bind.empty();
      if (!sn.has_opacity)
        ctx.warn("ari: scene node '" + sn.id +
                 "': material.opacity is a number 0..1, a state path or { bind, default }");
    }
  }
  if (n["casts_shadow"]) {
    sn.has_casts_shadow = true;
    sn.casts_shadow = flag(n, "casts_shadow", true);
  }
  if (const YAML::Node fr = n["frame"]; fr && fr.IsScalar()) {
    // frame: true | first | always (false / none: the camera is left alone)
    const std::string v = fr.Scalar();
    if (v == "always" || v == "first")
      sn.frame = v;
    else if (flag(n, "frame", false))
      sn.frame = "first";
    else if (v != "none" && v != "false" && v != "no" && v != "off")
      ctx.warn("ari: scene node '" + sn.id + "': frame: is true, first, always or none, not '" + v +
               "'");
    if (!sn.frame.empty() && sn.source_data.empty())
      ctx.warn("ari: scene node '" + sn.id +
               "': frame: frames a source: { data } node's dataset; this node has none");
  }
  // tags: [a, b] or tags: a
  if (const YAML::Node tags = n["tags"]) {
    if (tags.IsScalar())
      sn.tags.push_back(tags.Scalar());
    else if (tags.IsSequence())
      for (const auto &t : tags)
        if (t.IsScalar() && !t.Scalar().empty())
          sn.tags.push_back(t.Scalar());
  }
  const YAML::Node tf = n["transform"];
  if (tf && tf.IsMap()) {
    sn.has_transform = true;
    vec3(tf, "position", sn.position);
    vec3(tf, "rotation", sn.rotation);
    const YAML::Node sc = tf["scale"];
    if (sc && sc.IsSequence())
      numbers_into(sc, 3, sn.scale);
    else if (double s = 0.0; number_into(sc, s))
      sn.scale[0] = sn.scale[1] = sn.scale[2] = static_cast<float>(s); // scalar → uniform scale
  }
  const YAML::Node fit = n["fit"];
  if (fit && fit.IsMap()) {
    sn.has_fit = true;
    sn.fit_height = static_cast<float>(num(fit, "height", sn.fit_height));
    sn.fit_up = lowered(str(fit, "up", "z")); // the dataset's up axis: x | y | z
    sn.fit_up_y = sn.fit_up == "y";           // up: y -> rotate a Y-up mesh to Z-up first
    sn.fit_flip = flag(fit, "flip", false);   // then turn it upside down
  }
  const YAML::Node vis = n["visible"];
  if (vis) {
    if (vis.IsMap()) {
      // Map form: bind AND a start default together, so a bound node can default
      // hidden even when no widget owns the key: visible: { bind: p, default: false }
      sn.visible_bind = str(vis, "bind");
      if (vis["default"])
        sn.visible_default = flag(vis, "default", true);
    } else if (vis.IsScalar()) {
      const std::string v = vis.Scalar();
      if (v == "true" || v == "false")
        sn.visible_default = (v == "true"); // literal only (bind stays empty)
      else
        sn.visible_bind = v; // a state path (or, later, an expression); default true
    }
  }
  sn.on_pick = str(n, "on_pick"); // a program, or a bare name for a host handler
  const YAML::Node vr = n["volren"];
  if (vr && vr.IsMap()) {
    sn.has_volren = true;
    sn.volren.shaded = flag(vr, "shaded", true);
    sn.volren.unshaded = flag(vr, "unshaded", false);
    sn.volren.distance_field = flag(vr, "distance_field", false);
    sn.volren.steps = static_cast<int>(num(vr, "steps", 512));
    sn.volren.ambient = static_cast<float>(num(vr, "ambient", 0.0));
    sn.volren.resolution_scale = static_cast<float>(num(vr, "resolution_scale", 0.5));
    sn.volren.backend = str(vr, "backend", "cpu");
    const YAML::Node vsh = vr["shadows"];
    if (vsh && vsh.IsMap()) {
      sn.volren.shadows = flag(vsh, "enabled", true);
      sn.volren.shadow_strength = static_cast<float>(num(vsh, "strength", -1.0));
    } else {
      sn.volren.shadows = flag(vr, "shadows", false);
    }
    sn.volren.tf = parse_scene_tf(ctx, vr["transfer_function"], sn.id);
    const YAML::Node iso = vr["isosurfaces"];
    if (iso && iso.IsSequence())
      for (const YAML::Node &s : iso) {
        SceneIsosurface si;
        si.value = num(s, "value", 0.0);
        si.opacity = static_cast<float>(num(s, "opacity", 1.0));
        numbers_into(s["color"], 3, si.color);
        si.shininess = static_cast<float>(num(s, "shininess", 10.0));
        sn.volren.isosurfaces.push_back(si);
      }
    const YAML::Node lts = vr["lights"];
    if (lts && lts.IsSequence())
      for (const YAML::Node &l : lts) {
        SceneVolRenLight vl;
        vec3(l, "color", vl.color);
        vec3(l, "direction", vl.direction);
        sn.volren.lights.push_back(vl);
      }
  }
  const YAML::Node vsl = n["volslice"];
  if (vsl && vsl.IsMap()) {
    sn.has_volslice = true;
    sn.volslice.quality = static_cast<float>(num(vsl, "quality", 0.5));
    sn.volslice.max_planes = static_cast<int>(num(vsl, "max_planes", 1000));
    sn.volslice.near_plane = static_cast<float>(num(vsl, "near_plane", 0.0));
    sn.volslice.nearest_filter = (str(vsl, "filter", "linear") == "nearest");
    sn.volslice.opacity_correction = flag(vsl, "opacity_correction", false);
    sn.volslice.tf = parse_scene_tf(ctx, vsl["transfer_function"], sn.id);
  }
  const YAML::Node vol = n["volume"];
  if (vol && vol.IsMap()) {
    sn.has_volume = true;
    if (vol["shaded"]) {
      sn.volume.has_shaded = true;
      sn.volume.shaded = flag(vol, "shaded", true);
    }
    sn.volume.tf = parse_scene_tf(ctx, vol["transfer_function"], sn.id);
  }
  if (const YAML::Node sh = n["shader"])
    sn.shader = parse_scene_shader(sh);
  sn.clip = parse_scene_clip(n["clip"]);
  sn.body = parse_scene_body(n["body"]);
  // Capture every key the built-ins did NOT consume into props (a neutral Map), so a
  // custom node type registered on the cvcGL side reads its own config from there. A source the
  // built-ins have no field for, `{ state: <key> }`, `{ stream: <token> }` or `{ node: <id> }`,
  // goes there too, as written: it is a custom type's own to read (a ribbon's points, a
  // contour_lab's contours from another node).
  const bool own_source = src && src.IsMap() && (src["state"] || src["stream"] || src["node"]);
  sn.props.kind = Value::Kind::Map;
  if (n.IsMap())
    for (const auto &kv : n) {
      if (!kv.first.IsScalar())
        continue;
      const std::string key = kv.first.Scalar();
      if (!known_scene_node_key(key) || (own_source && key == "source"))
        sn.props.entries.emplace_back(key, to_value(kv.second));
    }
}

// A scene node's repeat:, once its children are parsed (check_scene_repeat reads them).
CVC_ARI_NOINLINE void scene_node_repeat(Ctx &ctx, const YAML::Node &n, SceneNode &sn) {
  if (const YAML::Node rep = n["repeat"]) {
    if (rep.IsScalar())
      sn.repeat = rep.Scalar(); // §5.4: a count, a state key or an expression
    else
      ctx.warn("ari: scene node '" + sn.id +
               "': repeat: is a count, a state key or an expression; ignored");
  }
  if (!sn.repeat.empty())
    check_scene_repeat(ctx, sn);
}

void parse_scene_node(Ctx &ctx, const YAML::Node &n, SceneNode &sn); // below

// A rung's nodes may have no physics: the scene's world is built once, from the nodes the document
// declares, and a rung's nodes come and go.
void drop_lod_rung_bodies(Ctx &ctx, SceneNode &n) {
  if (n.body.present || !n.world.empty()) {
    ctx.warn("ari: scene node '" + n.id +
             "': body: and world: are not supported in a lod: rung; it has neither");
    n.body = SceneBody{};
    n.world.clear();
  }
  for (SceneNode &c : n.children)
    drop_lod_rung_bodies(ctx, c);
}

// lod: { rungs: [ { error_m, nodes: [...] } ...], bounds: [...] } on a built-in node (§5.4, Level
// of detail): its rungs' nodes go into its children, each marked with its rung
// (SceneNode::lod_rung). A custom type's lod: (entity_layer's, swarm_layer's) is its own, and stays
// in its props.
CVC_ARI_NOINLINE void scene_node_lod_rungs(Ctx &ctx, const YAML::Node &n, SceneNode &sn) {
  const YAML::Node lod = n["lod"];
  if (!lod || !lod.IsMap() || !lod["rungs"] || (sn.type != "geometry" && sn.type != "group"))
    return;
  const YAML::Node rungs = lod["rungs"];
  if (!rungs.IsSequence() || rungs.size() < 2) {
    ctx.warn("ari: scene node '" + sn.id + "': lod: rungs: is a list of two or more; ignored");
    return;
  }
  double last = 0.0;
  for (std::size_t k = 0; k < rungs.size(); ++k) {
    const YAML::Node r = rungs[k];
    double e = r.IsMap() ? num(r, "error_m", 0.0) : 0.0;
    if (!(e >= last)) { // a ladder coarsens rung by rung (and NaN is not an error)
      ctx.warn("ari: scene node '" + sn.id + "': lod: rung " + std::to_string(k) +
               "'s error_m is below the rung before it's; it is that one's");
      e = last;
    }
    last = e;
    sn.lod_errors.push_back(e);
    const YAML::Node nodes = r.IsMap() ? r["nodes"] : YAML::Node();
    if (nodes && nodes.IsSequence())
      for (const YAML::Node &c : nodes) {
        sn.children.emplace_back();
        parse_scene_node(ctx, c, sn.children.back());
        sn.children.back().lod_rung = static_cast<int>(k);
        drop_lod_rung_bodies(ctx, sn.children.back());
      }
  }
  if (const YAML::Node b = lod["bounds"]; b && b.IsSequence() && b.size() == 6) {
    for (std::size_t i = 0; i < 6; ++i)
      sn.lod_bounds[i] = b[i].as<double>(0.0);
    sn.lod_has_bounds = true;
  }
}

// One scene node, built in `sn`: its keys, then its children, each a level below it. A level of
// the document (§6.7), and so is a use: (the prototype's node goes on a level below it): past the
// limit it is refused, and the parse stops. Its frame holds only what it needs on the way down.
void parse_scene_node(Ctx &ctx, const YAML::Node &n, SceneNode &sn) {
  if (!ctx.nesting)
    ctx.nesting = std::make_shared<Nesting>();
  Nesting &nest = *ctx.nesting;
  if (nest.refused)
    return;
  if (nest.path.size() >= nest.limit) {
    refuse_nesting(ctx, n, /*scene=*/true);
    return;
  }
  nest.path.push_back({&n, &ctx});
  struct Leave {
    std::vector<Nesting::Level> &path;
    ~Leave() { path.pop_back(); }
  } leave{nest.path};
  if (ctx.cov) // ACV-4 the element; ACV-5 a use: site realizes its prototype's node
    sn.origin = cov_parsed(
        ctx, n, n.IsMap() && n["use"] ? doc_element_kind::use : doc_element_kind::scene_node);
  if (n.IsMap() && n["use"]) { // a prototype's instance: parsed as the node it stands for
    const std::size_t noted = ctx.cov ? ctx.cov->clones.size() : 0;
    const std::uint32_t site = sn.origin;
    YAML::Node inst;
    std::string name;
    if (expand_use(ctx, n, inst, name)) {
      parse_scene_node(ctx, inst, sn);
      ctx.using_protos.erase(name);
      if (ctx.cov) { // the clone is parsed: its nodes are not looked up again
        ctx.cov->clones.resize(noted);
        if (site != 0 && sn.origin != 0 && sn.origin != site)
          ctx.cov->table->realizes(site, sn.origin);
        if (site != 0)
          sn.origin = site;
      }
      return;
    }
  }
  scene_node_keys(ctx, n, sn);
  const YAML::Node kids = n["children"];
  if (kids && kids.IsSequence()) {
    sn.children.reserve(kids.size());
    for (const YAML::Node &c : kids) {
      sn.children.emplace_back();
      parse_scene_node(ctx, c, sn.children.back());
    }
  }
  if (nest.refused)
    return;
  scene_node_lod_rungs(ctx, n, sn);
  if (nest.refused)
    return;
  scene_node_repeat(ctx, n, sn);
}

SceneNode parse_scene_node(Ctx &ctx, const YAML::Node &n) {
  SceneNode sn;
  parse_scene_node(ctx, n, sn);
  return sn;
}

SceneLight parse_scene_light(const YAML::Node &n) {
  SceneLight sl;
  sl.id = str(n, "light", str(n, "id"));
  sl.rig = str(n, "rig");
  sl.kind = str(n, "kind", "directional");
  vec3(n, "pos", sl.pos);
  vec3(n, "target", sl.target);
  vec3(n, "color", sl.color);
  sl.cone = static_cast<float>(num(n, "cone", sl.cone));
  sl.azimuth = static_cast<float>(num(n, "azimuth", sl.azimuth));
  sl.elevation = static_cast<float>(num(n, "elevation", sl.elevation));
  sl.intensity = static_cast<float>(num(n, "intensity", sl.intensity));
  // rig: TUNING — only meaningful when `rig` is set; each block gates its StageLighting setter.
  if (const YAML::Node stage = n["stage"]; stage && stage.IsMap()) {
    sl.has_stage = true;
    vec3(stage, "center", sl.stage_center);
    sl.stage_radius = static_cast<float>(num(stage, "radius", sl.stage_radius));
  }
  if (n["sun"]) { // sun: true: the key is the sun (directional), not a spot on the stage
    sl.has_sun = true;
    sl.sun = flag(n, "sun");
  }
  if (const YAML::Node key = n["key"]; key && key.IsMap()) {
    sl.has_key = true;
    sl.key_intensity = static_cast<float>(num(key, "intensity", sl.key_intensity));
    sl.key_azimuth = static_cast<float>(num(key, "azimuth", sl.key_azimuth));
    sl.key_elevation = static_cast<float>(num(key, "elevation", sl.key_elevation));
    sl.key_cone = static_cast<float>(num(key, "cone", sl.key_cone));
  }
  if (n["fill"]) {
    sl.has_fill = true;
    sl.fill = static_cast<float>(num(n, "fill", sl.fill));
  }
  if (n["back"]) {
    sl.has_back = true;
    sl.back = static_cast<float>(num(n, "back", sl.back));
  }
  if (n["warmth"]) {
    sl.has_warmth = true;
    sl.warmth = static_cast<float>(num(n, "warmth", sl.warmth));
  }
  if (n["environment"]) {
    sl.has_environment = true;
    sl.environment = static_cast<float>(num(n, "environment", sl.environment));
  }
  if (n["ambient"]) { // the rig's fill-ambient (a non-rig light has no ambient of its own)
    sl.has_rig_ambient = true;
    sl.rig_ambient = static_cast<float>(num(n, "ambient", sl.rig_ambient));
  }
  if (const YAML::Node wash = n["wash"]) { // wash: <intensity> | { intensity, count, height }
    sl.has_wash = true;
    if (wash.IsMap()) {
      sl.wash = static_cast<float>(num(wash, "intensity", sl.wash));
      sl.wash_count = static_cast<int>(num(wash, "count", sl.wash_count));
      sl.wash_height = static_cast<float>(num(wash, "height", sl.wash_height));
    } else {
      sl.wash = static_cast<float>(num(n, "wash", sl.wash));
    }
  }
  return sl;
}

// Every node (children included) records the document's directory, SceneNode::base_dir, and who a
// sandboxed document runs as, SceneNode::sandbox (ARIADNE_SHELL.md 4.12).
void stamp_base_dir(SceneNode &n, const std::string &dir,
                    const std::shared_ptr<const ScopePrincipal> &sandbox) {
  n.base_dir = dir;
  n.sandbox = sandbox;
  for (SceneNode &c : n.children)
    stamp_base_dir(c, dir, sandbox);
}
void stamp_base_dir(std::vector<SceneNode> &nodes, const std::string &dir,
                    const std::shared_ptr<const ScopePrincipal> &sandbox) {
  for (SceneNode &n : nodes)
    stamp_base_dir(n, dir, sandbox);
}

// A YAML scalar as a finite number: false (and `out` untouched) otherwise.
bool finite_num(const YAML::Node &v, double &out) {
  if (!v || !v.IsScalar())
    return false;
  try {
    const double d = v.as<double>();
    if (!std::isfinite(d))
      return false;
    out = d;
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

// One keyframe's value: a number, or a list of numbers.
bool keyframe_value(const YAML::Node &v, std::vector<double> &out) {
  out.clear();
  double d = 0.0;
  if (finite_num(v, d)) {
    out.push_back(d);
    return true;
  }
  if (!v.IsSequence() || v.size() == 0)
    return false;
  for (const YAML::Node &e : v) {
    if (!finite_num(e, d))
      return false;
    out.push_back(d);
  }
  return true;
}

// scene: animations: [{ animation: <id>, loop, autoplay, speed, duration, tracks: [{ node, key |
// state, interpolation, keys: [[t, value], ...] }] }] (scene_animation.h). A track that names
// neither or both of node: and state:, a node key no track can move, or keyframes of mixed width is
// left out with a warning; keyframes are put in time order.
std::vector<SceneAnimation> parse_scene_animations(Ctx &ctx, const YAML::Node &list) {
  std::vector<SceneAnimation> out;
  if (!list.IsSequence()) {
    ctx.warn("ari: scene animations: must be a list of { animation: <id>, tracks } — ignored");
    return out;
  }
  for (const YAML::Node &a : list) {
    if (!a.IsMap())
      continue;
    SceneAnimation an;
    an.id = str(a, "animation", str(a, "id"));
    if (an.id.empty() || an.id.find_first_of(". /") != std::string::npos) {
      ctx.warn("ari: scene animation '" + an.id +
               "': its animation: name is a key segment (no '.', '/' or space) — ignored");
      continue;
    }
    const std::string at = "ari: scene animation '" + an.id + "'";
    if (const YAML::Node lp = a["loop"]) {
      if (lp.IsScalar() && lp.Scalar() == "pingpong")
        an.loop = SceneAnimation::loop_mode::pingpong;
      else if (flag(a, "loop", false) == flag(a, "loop", true)) // a boolean spelling
        an.loop =
            flag(a, "loop") ? SceneAnimation::loop_mode::loop : SceneAnimation::loop_mode::once;
      else
        ctx.warn(at + ": loop: is true, false or pingpong — once");
    }
    an.autoplay = flag(a, "autoplay", true);
    if (a["speed"] && !finite_num(a["speed"], an.speed))
      ctx.warn(at + ": speed: is a number — 1");
    if (a["duration"] && (!finite_num(a["duration"], an.duration) || an.duration < 0.0)) {
      ctx.warn(at + ": duration: is a number of seconds, 0 or more — its last keyframe's time");
      an.duration = 0.0;
    }
    const YAML::Node tracks = a["tracks"];
    for (std::size_t ti = 0; tracks && tracks.IsSequence() && ti < tracks.size(); ++ti) {
      const YAML::Node tn = tracks[ti];
      if (!tn.IsMap())
        continue;
      SceneAnimationTrack tr;
      tr.node = str(tn, "node");
      tr.state = str(tn, "state");
      tr.key = str(tn, "key");
      tr.clip = str(tn, "clip");
      const std::string tat = at + " track " + std::to_string(ti);
      if (tr.node.empty() == tr.state.empty()) {
        ctx.warn(tat +
                 ": names a node: (with a key: or a clip:) or a state:, one of them — left out");
        continue;
      }
      if (!tr.clip.empty()) { // the node's model's own clip: no key, no keyframes
        if (tr.node.empty()) {
          ctx.warn(tat + ": a clip: plays a node's model's clip, and names no node: — left out");
          continue;
        }
        if (!tr.state.empty() || tn["key"] || tn["keys"])
          ctx.warn(tat + ": a clip: track plays the node's model's clip: its key:, keys: and " +
                   "state: are not used");
        tr.state.clear();
        tr.key.clear();
        an.tracks.push_back(std::move(tr));
        continue;
      }
      const int width = tr.node.empty() ? 0 : node_key_width(tr.key);
      if (!tr.node.empty() && width == 0) {
        ctx.warn(tat + ": a node's key: is position, rotation, scale, color, opacity or visible, " +
                 "not '" + tr.key + "' — left out");
        continue;
      }
      const std::string ip = str(tn, "interpolation", "linear");
      if (ip == "step")
        tr.interpolation = SceneAnimationTrack::interp::step;
      else if (ip == "smooth")
        tr.interpolation = SceneAnimationTrack::interp::smooth;
      else if (ip != "linear")
        ctx.warn(tat + ": interpolation: is linear, step or smooth — linear");
      std::vector<std::pair<double, std::vector<double>>> keys;
      bool ok = true;
      const YAML::Node kn = tn["keys"];
      for (std::size_t k = 0; kn && kn.IsSequence() && k < kn.size() && ok; ++k) {
        const YAML::Node pair = kn[k];
        double time = 0.0;
        std::vector<double> value;
        ok = pair.IsSequence() && pair.size() == 2 && finite_num(pair[0], time) && time >= 0.0 &&
             keyframe_value(pair[1], value) &&
             (width ? static_cast<int>(value.size()) == width
                    : keys.empty() || value.size() == keys.front().second.size());
        if (ok)
          keys.emplace_back(time, std::move(value));
      }
      if (!ok || keys.empty()) {
        ctx.warn(tat + ": keys: is a list of [seconds, value] with the value " +
                 (width ? std::to_string(width) + " number(s) wide" : std::string("one width")) +
                 " — left out");
        continue;
      }
      std::stable_sort(keys.begin(), keys.end(),
                       [](const auto &x, const auto &y) { return x.first < y.first; });
      for (auto &[time, value] : keys) {
        tr.times.push_back(time);
        tr.values.push_back(std::move(value));
      }
      an.tracks.push_back(std::move(tr));
    }
    if (an.tracks.empty())
      ctx.warn(at + ": has no track that moves anything");
    out.push_back(std::move(an));
  }
  return out;
}

Scene parse_scene(Ctx &ctx, const YAML::Node &s) {
  Scene sc;
  if (!s || !s.IsMap())
    return sc;
  const YAML::Node nodes = s["nodes"];
  if (nodes && nodes.IsSequence())
    for (const YAML::Node &n : nodes)
      sc.nodes.push_back(parse_scene_node(ctx, n));
  if (const YAML::Node el = s["entity_labels"])
    sc.entity_labels = to_value(el);
  const YAML::Node lights = s["lights"];
  if (lights && lights.IsSequence())
    for (const YAML::Node &l : lights)
      sc.lights.push_back(parse_scene_light(l));
  // main_view: { show: [tags], hide: [tags] }
  if (const YAML::Node mv = s["main_view"]; mv && mv.IsMap()) {
    sc.has_main_view = true;
    auto tags = [](const YAML::Node &t, std::vector<std::string> &out) {
      if (t && t.IsScalar())
        out.push_back(t.Scalar());
      else if (t && t.IsSequence())
        for (const auto &e : t)
          if (e.IsScalar())
            out.push_back(e.Scalar());
    };
    tags(mv["show"], sc.main_show);
    tags(mv["hide"], sc.main_hide);
  }
  // cameras: [{ camera: <id>, mode, azimuth, elevation, zoom, track }]
  const YAML::Node cameras = s["cameras"];
  if (cameras && cameras.IsSequence())
    for (const YAML::Node &c : cameras) {
      if (!c.IsMap())
        continue;
      SceneCamera cam;
      cam.id = str(c, "camera", str(c, "id"));
      if (cam.id.empty())
        continue;
      cam.mode = str(c, "mode", "orbit");
      cam.track = str(c, "track");
      cam.has_azimuth = static_cast<bool>(c["azimuth"]);
      cam.azimuth = num(c, "azimuth", 0.0);
      cam.has_elevation = static_cast<bool>(c["elevation"]);
      cam.elevation = num(c, "elevation", 0.0);
      cam.zoom = num(c, "zoom", 1.0);
      read_scene_camera_viewpoint(to_value(c), cam); // position, target, up, fov, near, far, ...
      sc.cameras.push_back(cam);
    }
  const YAML::Node sh = s["shadows"];
  if (sh && sh.IsMap()) {
    sc.has_shadows = true;
    sc.shadows_enabled = flag(sh, "enabled");
    if (sh["resolution"]) {
      sc.has_shadow_resolution = true;
      sc.shadow_resolution = static_cast<int>(num(sh, "resolution", sc.shadow_resolution));
    }
    if (sh["update_interval"]) {
      sc.has_shadow_interval = true;
      sc.shadow_interval = static_cast<int>(num(sh, "update_interval", sc.shadow_interval));
    }
    if (sh["softness"]) {
      sc.has_shadow_softness = true;
      sc.shadow_softness = num(sh, "softness", sc.shadow_softness);
    }
    if (const YAML::Node fo = sh["focus"]) {
      SceneShadowFocus &f = sc.shadow_focus;
      if (fo.IsScalar() && fo.Scalar() == "camera") {
        f.present = f.follow_camera = true;
      } else if (fo.IsMap()) {
        f.present = true;
        f.follow_camera = str(fo, "follow") == "camera";
        numbers_into(fo["center"], 3, f.center);
        f.radius = num(fo, "radius", f.radius);
        f.min_radius = num(fo, "min_radius", f.min_radius);
        f.max_radius = num(fo, "max_radius", f.max_radius);
        f.per_distance = num(fo, "per_distance", f.per_distance);
        f.lead = num(fo, "lead", f.lead);
        f.lift = num(fo, "lift", f.lift);
        f.ground = str(fo, "ground");
      }
    }
  }
  if (const YAML::Node an = s["animations"]) // keyframed tracks over the scene clock
    sc.animations = parse_scene_animations(ctx, an);
  if (s["chrome"]) { // scene-level: the diagnostic grid/axis/bounding-box chrome
    sc.has_chrome = true;
    sc.chrome_visible = flag(s, "chrome", true);
  }
  if (const YAML::Node bg = s["background"]) {
    // background: [r,g,b] (solid) OR { top: [r,g,b], bottom: [r,g,b] } (vertical gradient).
    sc.has_background = true;
    if (bg.IsSequence() && bg.size() >= 3) {
      if (numbers_into(bg, 3, sc.background_top))
        std::copy(sc.background_top, sc.background_top + 3, sc.background_bottom);
      sc.background_gradient = false;
    } else if (bg.IsMap()) {
      sc.background_gradient = true;
      numbers_into(bg["top"], 3, sc.background_top);
      numbers_into(bg["bottom"], 3, sc.background_bottom);
    }
  }
  if (const YAML::Node env = s["environment"]) {
    // environment: { sky, horizon, ground } | false | none — what lights pbr: nodes from all round
    sc.has_environment = true;
    if (env.IsMap()) {
      if (const YAML::Node c = env["sky"])
        unit_rgb(ctx, c, sc.environment_sky, "scene environment.sky");
      if (const YAML::Node c = env["horizon"])
        unit_rgb(ctx, c, sc.environment_horizon, "scene environment.horizon");
      if (const YAML::Node c = env["ground"])
        unit_rgb(ctx, c, sc.environment_ground, "scene environment.ground");
    } else if (env.IsScalar() && env.Scalar() == "none") {
      sc.environment_off = true;
    } else if (env.IsScalar() && flag(s, "environment", true) == flag(s, "environment", false)) {
      sc.environment_off = !flag(s, "environment"); // true: the default environment
    } else {
      ctx.warn("ari: scene environment is { sky, horizon, ground }, false or none");
      sc.has_environment = false;
    }
  }
  if (const YAML::Node ck = s["clock"]; ck && ck.IsMap()) {
    // clock: { scale, paused, speed_key, paused_key, time_key, tick_key, hz, max_lag } — the
    // scene's simulation clock (SceneClock). All fields optional: a bare `clock: {}` wires to
    // sim_transport.ari with the defaults. An explicit empty string for a *_key disables that lane
    // (no steer / no publish).
    sc.clock.present = true;
    sc.clock.scale = num(ck, "scale", sc.clock.scale);
    sc.clock.paused = flag(ck, "paused", sc.clock.paused);
    if (ck["speed_key"])
      sc.clock.speed_key = str(ck, "speed_key");
    if (ck["paused_key"])
      sc.clock.paused_key = str(ck, "paused_key");
    if (ck["time_key"])
      sc.clock.time_key = str(ck, "time_key");
    if (ck["tick_key"])
      sc.clock.tick_key = str(ck, "tick_key");
    if (ck["hz"]) { // the world's rate (ARIADNE_WORLDS.md section 18.9)
      const double hz = num(ck, "hz", 0.0);
      if (cvc::sim_rate_valid(hz))
        sc.clock.hz = hz;
      else
        ctx.warn("ari: scene: clock: hz must be a whole number from " +
                 std::to_string(static_cast<int>(cvc::kSimRateMin)) + " to " +
                 std::to_string(static_cast<int>(cvc::kSimRateMax)) + "; the world runs at " +
                 std::to_string(static_cast<int>(cvc::kSimRateDefault)) + " Hz");
    }
    if (ck["max_lag"]) { // how far the world may fall behind its clock (SceneClock::max_lag)
      const double lag = num(ck, "max_lag", 0.0);
      if (cvc::sim_catchup_valid(lag))
        sc.clock.max_lag = lag;
      else
        ctx.warn("ari: scene: clock: max_lag must be seconds, more than 0 and at most " +
                 std::to_string(static_cast<int>(cvc::kSimCatchupMax)) +
                 "; the clock keeps the catch-up its host gave it");
    }
  }
  sc.physics = parse_scene_physics(s["physics"]);
  sc.world = parse_scene_world(s["world"]);
  if (const YAML::Node wn = s["wind"]; wn && wn.IsMap()) {
    // wind: { speed, dir, gustiness, base } — the scene's one wind (scene_wind.h).
    sc.wind.present = true;
    sc.wind.speed = std::max(0.0, num(wn, "speed", sc.wind.speed));
    sc.wind.dir = num(wn, "dir", sc.wind.dir);
    sc.wind.gustiness = std::max(0.0, num(wn, "gustiness", sc.wind.gustiness));
    sc.wind.base = num(wn, "base", sc.wind.base);
  }
  bind_world_visibility(sc);
  return sc;
}

// §14.1 why a document (or fragment) written to schema version `meta.schema` is refused, or ""
// when this build has that version (kAriSchemaVersion; none written is 1). `what` names it.
std::string schema_version_refusal(const Meta &meta, const std::string &what) {
  if (meta.schema.empty())
    return std::string();
  try { // the number as written (1, 1.0), as the schema check compares it
    std::size_t pos = 0;
    if (std::stod(meta.schema, &pos) == kAriSchemaVersion && pos == meta.schema.size())
      return std::string();
  } catch (...) {
  }
  return "ari: " + what + " is written to .ari schema version " + meta.schema +
         " but this build has version " + std::to_string(kAriSchemaVersion) +
         " (docs/ARIADNE.md §14.1)";
}

Meta parse_meta(const YAML::Node &m) {
  Meta meta;
  if (!m || !m.IsMap())
    return meta;
  meta.name = str(m, "name");
  meta.author = str(m, "author");
  meta.description = str(m, "description");
  meta.version = str(m, "version");
  meta.min_libcvc = str(m, "min_libcvc");
  meta.schema = str(m, "schema");
  // ARIADNE_SHELL.md 4.9 its icons, at several sizes: {src, size} each (a bare string: a src).
  if (const YAML::Node icons = m["icons"]; icons && icons.IsSequence())
    for (const YAML::Node &i : icons) {
      AppIcon icon;
      if (i.IsScalar()) {
        icon.src = i.Scalar();
      } else if (i.IsMap()) {
        icon.src = str(i, "src");
        icon.size = static_cast<int>(num(i, "size", 0.0));
      }
      if (!icon.src.empty())
        meta.icons.push_back(std::move(icon));
    }
  return meta;
}

// Parse the `customs:` block (§ extensibility): the custom types the document uses.
// Each entry names exactly one of widget:/node:/block: with an optional `required:`
// flag (default false — a missing one warns; `required: true` fails the load).
// §12 channel scoping: parse the top-level `channels:` declaration — a SEQUENCE of channel names,
// each a bare scalar (`- nav.done`) or a map (`- channel: nav.done`, with `shared:`/`global:`
// flags). Purely declarative (documentation + the globals allowlist + the enforcement input); a
// duplicate name warns and is dropped. Mirrors parse_customs.
std::vector<ChannelDecl> parse_channels(Ctx &ctx, const YAML::Node &c) {
  std::vector<ChannelDecl> out;
  if (!c || !c.IsSequence())
    return out;
  for (const YAML::Node &e : c) {
    ChannelDecl d;
    if (e.IsScalar()) {
      d.name = e.Scalar(); // bare "- nav.done" shorthand
    } else if (e.IsMap()) {
      d.name = str(e, "channel");
      d.shared = flag(e, "shared", false);
      d.global = flag(e, "global", false);
    } else {
      continue;
    }
    if (d.name.empty()) {
      ctx.warn("ari: channels entry declares a channel with no name — ignored");
      continue;
    }
    // IO-1 (docs/roadmap/ARIADNE_STDIO.md 5.3): capacity: and full:. A bad value warns, and the
    // entry's whole policy is left out (a good half alone would be a policy the author didn't
    // write); the channel is still declared, with none.
    if (e.IsMap()) {
      bool bad = false;
      if (const YAML::Node cap = e["capacity"]; cap && cap.IsScalar()) {
        std::size_t n = 0;
        bool bytes = false;
        std::string why;
        if (cvc::state_exec::parse_channel_capacity(cap.Scalar(), n, bytes, why)) {
          d.capacity = n;
          d.capacity_bytes = bytes;
        } else {
          ctx.warn("ari: channels: '" + d.name + "' capacity '" + cap.Scalar() + "' " + why +
                   " — the channel's capacity and full are ignored");
          bad = true;
        }
      } else if (cap) {
        ctx.warn("ari: channels: '" + d.name +
                 "' capacity is not a number — the channel's capacity and full are ignored");
        bad = true;
      }
      if (const YAML::Node full = e["full"]; full && full.IsScalar()) {
        if (cvc::state_exec::parse_channel_full(full.Scalar())) {
          d.full = full.Scalar();
        } else {
          ctx.warn("ari: channels: '" + d.name + "' full '" + full.Scalar() +
                   "' is not one of drop, refuse, wait — the channel's capacity and full are "
                   "ignored");
          bad = true;
        }
      } else if (full) {
        ctx.warn("ari: channels: '" + d.name +
                 "' full is not drop, refuse or wait — the channel's capacity and full are "
                 "ignored");
        bad = true;
      }
      if (bad) {
        d.capacity = 0;
        d.capacity_bytes = false;
        d.full.clear();
      }
      // IO-1b (ARIADNE_STDIO.md 5.5.1): tee:, the channels that each get a copy of every message
      // this one takes. A bad tee warns and is ignored whole; a name given twice is kept once.
      if (const YAML::Node tee = e["tee"]) {
        const std::string self = d.global ? "/" + d.name : d.name;
        std::vector<std::string> names;
        std::string why;
        if (!tee.IsSequence())
          why = "is not a list of channels";
        else if (tee.size() > cvc::state_exec::kMaxChannelCopies)
          why =
              "names more than " + std::to_string(cvc::state_exec::kMaxChannelCopies) + " channels";
        for (std::size_t i = 0; why.empty() && tee.IsSequence() && i < tee.size(); ++i) {
          const YAML::Node t = tee[i];
          const std::string n = t.IsScalar() ? t.Scalar() : std::string();
          if (n.empty())
            why = "names a channel that is empty or not text";
          else if (n.find('#') != std::string::npos)
            why = "names '" + n + "', a runtime channel no program sends on";
          else if (n == self)
            why = "names the channel itself";
          else if (std::find(names.begin(), names.end(), n) != names.end())
            ctx.warn("ari: channels: '" + d.name + "' tee names '" + n + "' twice — kept once");
          else
            names.push_back(n);
        }
        if (!why.empty()) {
          ctx.warn("ari: channels: '" + d.name + "' tee " + why + " — ignored");
          names.clear();
        }
        d.tee = std::move(names);
      }
    }
    if (std::any_of(out.begin(), out.end(),
                    [&](const ChannelDecl &x) { return x.name == d.name; })) {
      ctx.warn("ari: channels declares '" + d.name + "' more than once — later entry ignored");
      continue;
    }
    out.push_back(std::move(d));
  }
  return out;
}

// docs/CLEW.md the wait: steps of `script`, parsed from `steps`, whose expression read_clew_fields
// read from clew: each is named in a report by its clew, as it is written (InputStep::text), not by
// the s-expressions it reads as.
void name_steps_as_written(const Ctx &ctx, const YAML::Node &steps, InputScript &script) {
  const auto written = [&ctx](const YAML::Node &n) -> const std::string * {
    for (const auto &[node, text] : ctx.clew_test_code)
      if (node.is(n))
        return &text;
    return nullptr;
  };
  std::size_t i = 0;
  for (const YAML::Node &step : steps) {
    if (i >= script.steps.size())
      break;
    InputStep &s = script.steps[i++]; // parse_step makes one InputStep of each step
    if (s.kind != InputStep::Kind::Wait)
      continue;
    const YAML::Node v = step.begin()->second;
    const YAML::Node expr = v.IsMap() ? v["until"] : v;
    const std::string *clew = expr ? written(expr) : nullptr;
    if (!clew)
      continue;
    YAML::Node as_written = YAML::Clone(step);
    YAML::Node text = v.IsMap() ? as_written["wait"]["until"] : as_written["wait"];
    text = *clew;
    text.SetTag(""); // a !clew tag would be written !<!clew>
    s.text = input_step_text(as_written);
  }
}

// §13 a document's `tests:` block: a map of name -> program that `ari test` runs (the loader only
// captures them), into `out`. A test is a program, or {run: program, max_steps: N}, N the step
// cap it runs under in place of the run's (0: none), or a list of input steps: a scripted input
// (input_script.h), whose program is empty in `out` and whose script goes to `inputs`. `tests:`
// alone holds none. `where` starts each warning's text ("the test suite's " for a suite's).
void parse_tests(Ctx &ctx, const YAML::Node &t, std::vector<TestSpec> &out,
                 std::map<std::string, InputScript> &inputs, const std::string &where) {
  if (!t || t.IsNull())
    return;
  const std::string at = "ari: " + where + "tests: ";
  if (!t.IsMap()) {
    ctx.warn(at + "must be a MAP of test name -> state_exec program — ignored");
    return;
  }
  for (const auto &kv : t) {
    TestSpec spec;
    spec.name = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
    const YAML::Node &v = kv.second;
    if (!spec.name.empty() && v.IsSequence()) {
      InputScript script;
      std::string error;
      if (!parse_input_script(v, script, error)) {
        ctx.warn(at + "'" + spec.name + "' " + error + " — ignored");
        continue;
      }
      if (!ctx.clew_test_code.empty())
        name_steps_as_written(ctx, v, script);
      inputs[spec.name] = std::move(script); // its program stays empty: the script plays instead
      out.push_back(std::move(spec));
      continue;
    }
    if (v.IsScalar()) {
      spec.program = v.Scalar();
    } else if (v.IsMap()) {
      for (const auto &e : v) {
        const std::string key = e.first.IsScalar() ? e.first.Scalar() : std::string();
        if (key == "run" && e.second.IsScalar()) {
          spec.program = e.second.Scalar();
        } else if (key == "max_steps") {
          const std::string n = e.second.IsScalar() ? e.second.Scalar() : std::string();
          std::uint64_t steps = 0;
          const auto [end, ec] = std::from_chars(n.data(), n.data() + n.size(), steps);
          if (n.empty() || ec != std::errc() || end != n.data() + n.size())
            ctx.warn(at + "'" + spec.name + "': max_steps: is a whole number of steps, 0 " +
                     "for no cap, not '" + n + "' — the run's cap");
          else
            spec.max_steps = steps;
        } else if (key != "run") {
          ctx.warn(at + "'" + spec.name + "': '" + key +
                   "' is not one of run, max_steps — ignored");
        }
      }
    }
    if (spec.name.empty() || spec.program.empty())
      ctx.warn(at + "'" + spec.name +
               "' must be a non-empty state_exec program, or a map whose run: is one, or a list "
               "of input steps — ignored");
    else
      out.push_back(std::move(spec));
  }
}

// The document's `args:` block (doc_args.h): a MAP of name -> {type:, default:, help:, required:,
// positional:}, or name -> a bare type. A malformed spec is the author's error, so it fails the
// load (`error` set) rather than letting the document run on arguments nobody could pass.
std::vector<ArgSpec> parse_args(Ctx &ctx, const YAML::Node &a, std::string &error) {
  std::vector<ArgSpec> out;
  if (!a.IsMap()) {
    error = "ari: args: must be a map of name -> {type:, default:, help:, required:, positional:}";
    return out;
  }
  for (const auto &kv : a) {
    ArgSpec spec;
    spec.name = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
    if (std::string why = check_arg_name(spec.name, out); !why.empty()) {
      error = "ari: args: " + why;
      return out;
    }
    const YAML::Node &e = kv.second;
    std::string type = "string";
    if (e.IsScalar()) {
      type = e.Scalar(); // `verbose: bool` shorthand
    } else if (e.IsMap()) {
      for (const auto &f : e) {
        const std::string k = f.first.IsScalar() ? f.first.Scalar() : std::string();
        if (k != "type" && k != "default" && k != "help" && k != "required" && k != "positional")
          ctx.warn("ari: args." + spec.name + ": unknown key '" + k + "' — ignored");
      }
      type = str(e, "type", "string");
      spec.help = str(e, "help");
      spec.required = flag(e, "required", false);
      spec.positional = flag(e, "positional", false);
      if (const YAML::Node d = e["default"]) {
        if (!d.IsScalar()) {
          error = "ari: args." + spec.name + ": default must be a scalar";
          return out;
        }
        spec.has_default = true;
        spec.default_value = d.Scalar();
      }
    } else if (!e.IsNull()) {
      error = "ari: args." + spec.name + ": must be a type name or a map";
      return out;
    }
    if (!arg_type_named(type, spec.type)) {
      error =
          "ari: args." + spec.name + ": unknown type '" + type + "' (string, bool, int or float)";
      return out;
    }
    std::string note;
    const std::string why = check_arg_rules(spec, out, note);
    if (!note.empty())
      ctx.warn("ari: args." + spec.name + ": " + note);
    if (!why.empty()) {
      error = "ari: args." + spec.name + ": " + why;
      return out;
    }
    out.push_back(std::move(spec));
  }
  return out;
}

// §12 lint policy: parse the doc-level `lint:` MAP. `channels: strict|warn|off` sets how an
// undeclared channel reference is treated (default strict); `quiet: true` suppresses the relaxed-
// enforcement notice. Unknown keys/values warn and fall back to the default (fail-safe).
LintConfig parse_lint(Ctx &ctx, const YAML::Node &l) {
  LintConfig cfg;
  if (!l || !l.IsMap())
    return cfg;
  if (const YAML::Node ch = l["channels"]; ch && ch.IsScalar()) {
    std::string m = ch.Scalar();
    std::transform(m.begin(), m.end(), m.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (m == "strict")
      cfg.channels = LintConfig::Mode::Strict;
    else if (m == "warn")
      cfg.channels = LintConfig::Mode::Warn;
    else if (m == "off" || m == "none" || m == "false")
      cfg.channels = LintConfig::Mode::Off;
    else
      ctx.warn("ari: lint.channels '" + m +
               "' unknown — using 'strict' (expected strict|warn|off)");
  }
  cfg.quiet = flag(l, "quiet", false);
  return cfg;
}

namespace {
// One level of a `state:` block into `out`: `at` is the path so far (empty at the top).
void collect_state(Ctx &ctx, const YAML::Node &n, const std::string &at, const std::string &where,
                   StateSeeds &out, std::set<std::string> &seen) {
  for (const auto &kv : n) {
    if (!kv.first.IsScalar() || kv.first.Scalar().empty()) {
      ctx.warn("ari: " + where + "state:" + (at.empty() ? "" : " '" + at + "'") +
               ": a key that is not a name — left out");
      continue;
    }
    std::string key = kv.first.Scalar();
    // A leading '/' is the app root (§7.1), so only a top-level key may start with one; and no
    // segment may be empty (a.b..c, a trailing dot).
    const std::string seg = key[0] == '/' ? key.substr(1) : key;
    if ((key[0] == '/' && !at.empty()) || seg.empty() || seg.front() == '.' || seg.front() == '/' ||
        seg.back() == '.' || seg.find("..") != std::string::npos) {
      ctx.warn("ari: " + where + "state: '" + (at.empty() ? key : at + "." + key) +
               "' is not a state path — left out");
      continue;
    }
    // ARIADNE_SHELL.md 4.12 a sandboxed document writes nothing at the app root (the shell's keys).
    // Its own action caps, asked for as /ariadne.limits.action_max_* (each one key), are kept in
    // its own scope, where a mounted document's are read (ARIADNE_SPEC.md 7.5).
    if (key[0] == '/' && ctx.sandbox) {
      if (key == "/ariadne.limits.action_max_steps" || key == "/ariadne.limits.action_max_time" ||
          key == "/ariadne.limits.action_max_memory") {
        key = seg;
      } else {
        ctx.warn("ari: " + where + "state: " +
                 sandbox_root_refusal(ctx.sandbox->principal, key, "write") + " — left out");
        continue;
      }
    }
    const std::string path = at.empty() ? key : at + "." + key;
    const YAML::Node &v = kv.second;
    std::string text;
    if (v.IsMap()) {
      collect_state(ctx, v, path, where, out, seen);
      continue;
    }
    if (v.IsScalar()) {
      text = v.Scalar();
    } else if (v.IsSequence()) { // a list of scalars, joined as a position key is: 1,2,3
      bool ok = true, first = true;
      for (const YAML::Node &e : v) {
        if (!e.IsScalar()) {
          ok = false;
          break;
        }
        text += (first ? "" : ",") + e.Scalar();
        first = false;
      }
      if (!ok) {
        ctx.warn("ari: " + where + "state: '" + path +
                 "': a list's items are scalars (a list is written joined by commas) — left out");
        continue;
      }
    } // else null (`key:` with nothing after it): written as ""
    if (!seen.insert(path).second)
      ctx.warn("ari: " + where + "state: '" + path + "' is given twice — the later value is used");
    out.emplace_back(path, std::move(text));
  }
}
} // namespace

// A document's or a mounts: entry's `saved:` (ARIADNE_SHELL.md 4.13, transfix/libcvc#2030): a state
// key or a list of them, relative to its scope, each a plain path (saved_key_ok), each once. Any
// other entry warns and is left out. `where` starts each warning, as for state:.
std::vector<std::string> parse_saved(Ctx &ctx, const YAML::Node &n, const std::string &where) {
  std::vector<std::string> out;
  std::vector<YAML::Node> keys;
  if (n.IsSequence())
    for (const YAML::Node &k : n)
      keys.push_back(k);
  else if (!n.IsNull())
    keys.push_back(n);
  for (const YAML::Node &k : keys) {
    const std::string key = k.IsScalar() ? k.Scalar() : std::string();
    if (!saved_key_ok(key))
      ctx.warn("ari: " + where + "saved: '" + (k.IsScalar() ? key : std::string("(not a key)")) +
               "' is not a state key under the document (saved: [shell.settings]) — ignored");
    else if (std::find(out.begin(), out.end(), key) == out.end())
      out.push_back(key);
  }
  return out;
}

// A document's or a module's `state:` (§5.3): a map of state paths to the literal values the host
// writes before init: runs. A map's keys are path segments (one may hold dots), a top-level key
// may start with '/' for the app root, a scalar is written as it is spelled, a list of scalars
// joined by commas, and nothing as "". `where` starts each warning, as for requires:.
StateSeeds parse_state(Ctx &ctx, const YAML::Node &n, const std::string &where) {
  StateSeeds out;
  if (!n || n.IsNull())
    return out;
  if (!n.IsMap()) {
    ctx.warn("ari: " + where + "state: is a map of state keys to their values — ignored");
    return out;
  }
  std::set<std::string> seen;
  collect_state(ctx, n, "", where, out, seen);
  return out;
}

// A document's or a module's `requires:` (§7.6): a sequence of names, or {name, optional} maps.
// The loader only parses it; AppRuntime::load checks it against the host. `where` starts each
// warning ("load 'x.ari': " for a module's).
std::vector<HostRequirement> parse_requires(Ctx &ctx, const YAML::Node &n,
                                            const std::string &where) {
  std::vector<HostRequirement> out;
  if (!n)
    return out;
  if (!n.IsSequence()) {
    ctx.warn("ari: " + where +
             "requires: must be a SEQUENCE of names or {name, optional} entries — it is not, "
             "so nothing it lists is checked");
    return out;
  }
  for (const YAML::Node &e : n) {
    HostRequirement req;
    if (e.IsScalar()) {
      req.name = e.Scalar();
    } else if (e.IsMap()) {
      req.name = str(e, "name");
      req.optional = flag(e, "optional", false);
      // ARIADNE_SHELL.md 4.12 {name: net.origin, origins: [...]}: the origins it asks to reach.
      if (const YAML::Node o = e["origins"]) {
        if (req.name != "net.origin")
          ctx.warn("ari: " + where + "requires: '" + req.name +
                   "' takes no origins: (only net.origin does) — they are ignored");
        else if (o.IsScalar())
          req.origins.push_back(o.Scalar());
        else if (o.IsSequence())
          for (const YAML::Node &x : o)
            if (x.IsScalar())
              req.origins.push_back(x.Scalar());
        for (const std::string &x : req.origins) {
          std::string bad;
          if (policy_origin(x, &bad).empty())
            ctx.warn("ari: " + where + "requires: net.origin: " + bad +
                     " — it cannot be granted (write https://host[:port])");
        }
      }
      // ARIADNE_STDIO.md 5.10 {name: proc.run, programs: [...]}: the programs, or the host's lines
      // as written, it asks to run.
      if (const YAML::Node pg = e["programs"]) {
        if (req.name != "proc.run")
          ctx.warn("ari: " + where + "requires: '" + req.name +
                   "' takes no programs: (only proc.run does) — they are ignored");
        else if (pg.IsScalar())
          req.programs.push_back(pg.Scalar());
        else if (pg.IsSequence())
          for (const YAML::Node &x : pg)
            if (x.IsScalar())
              req.programs.push_back(x.Scalar());
        for (const std::string &x : req.programs)
          if (proc_entry(x).empty())
            ctx.warn("ari: " + where +
                     "requires: proc.run: an empty program — it cannot be granted");
      }
    }
    if (req.name.empty()) {
      ctx.warn("ari: " + where + "requires: entry with no name — ignored");
      continue;
    }
    out.push_back(std::move(req));
  }
  return out;
}

std::vector<CustomRequirement> parse_customs(Ctx &ctx, const YAML::Node &c) {
  std::vector<CustomRequirement> out;
  if (!c || !c.IsSequence())
    return out;
  for (const YAML::Node &e : c) {
    if (!e.IsMap())
      continue;
    const int kinds = static_cast<int>(has(e, "widget")) + static_cast<int>(has(e, "node")) +
                      static_cast<int>(has(e, "block"));
    if (kinds == 0)
      continue; // no widget:/node:/block: key — not a custom declaration
    if (kinds > 1) {
      ctx.warn("ari: customs entry names more than one of widget:/node:/block: — ignored "
               "(declare one custom per entry)");
      continue;
    }
    CustomRequirement req;
    if (has(e, "widget")) {
      req.kind = CustomRequirement::Kind::Widget;
      req.name = str(e, "widget");
    } else if (has(e, "node")) {
      req.kind = CustomRequirement::Kind::Node;
      req.name = str(e, "node");
    } else {
      req.kind = CustomRequirement::Kind::Block;
      req.name = str(e, "block");
    }
    req.required = flag(e, "required", false); // default optional (warn); required: true = fail
    if (req.name.empty()) {
      ctx.warn("ari: customs entry declares a custom with no name — ignored");
      continue;
    }
    out.push_back(req);
  }
  return out;
}

// §12 channel lint (A) — the fail-fast, load-time pass over a document's STATIC msg-* channel
// references, gated on the document declaring a `channels:` block. Only literal channel names are
// visible here; a dynamic `(msg-recv (expr))` name is the runtime policy's job (a follow-up).
// Walk a parsed script's value_t tree, collecting the string-literal FIRST arg of every
// (msg-send|msg-recv|msg-pending …) call — the static channel references — in source order.
// The walk keeps its open lists on a heap stack, so any depth the parser accepts is linted.
void collect_channel_refs(const cvc::state_exec::value_t &v, std::vector<std::string> &out) {
  using namespace cvc::state_exec;
  struct open_list {
    const std::vector<value_t> *elems;
    std::size_t next;
  };
  std::vector<open_list> stack;
  auto enter = [&](const value_t &e) {
    const auto *lp = std::get_if<list_ptr>(&e.v);
    if (!lp || !*lp)
      return;
    const std::vector<value_t> &lst = **lp;
    if (!lst.empty()) {
      if (const auto *head = std::get_if<symbol>(&lst[0].v)) {
        if ((head->name == "msg-send" || head->name == "msg-recv" || head->name == "msg-pending" ||
             head->name == "msg-close" || head->name == "msg-stats") &&
            lst.size() >= 2)
          if (std::optional<std::string> s = cvc::state_exec::literal_state_path(lst[1]))
            out.push_back(std::move(*s)); // "chan" or @chan
      }
    }
    stack.push_back({&lst, 0});
  };
  enter(v);
  while (!stack.empty()) {
    open_list &top = stack.back();
    if (top.next == top.elems->size()) {
      stack.pop_back();
      continue;
    }
    enter((*top.elems)[top.next++]); // may push, invalidating top
  }
}
// Collect static channel refs from one script string. Only an s-expr (a program, first non-space
// '(') can hold a msg-* call; a bare event name or empty script has none. A syntactically-invalid
// script is skipped here — its parse error surfaces at run time (run_init / drain), not the lint.
void refs_from_script(const std::string &script, std::vector<std::string> &out) {
  const std::size_t i = script.find_first_not_of(" \t\r\n");
  if (i == std::string::npos || script[i] != '(')
    return;
  try {
    collect_channel_refs(cvc::state_exec::parse(script), out);
  } catch (...) {
  }
}
// Walk the widget tree collecting each widget's action-program (`on:`) channel refs, and each
// mount's on_tick:, in tree order. A loop over a list of the widgets still to visit, not a call a
// level (§6.7).
void refs_from_widget(const Widget &root, std::vector<std::string> &out) {
  std::vector<const Widget *> todo{&root};
  while (!todo.empty()) {
    const Widget *w = todo.back();
    todo.pop_back();
    refs_from_script(w->on, out);
    refs_from_script(w->tick_script, out);
    for (auto c = w->children.rbegin(); c != w->children.rend(); ++c)
      todo.push_back(&*c);
  }
}

// Run the §12 channel lint against a fully-built LoadResult (root + scripts populated). Sets
// r.error on a STRICT violation (fails the load), else appends warnings. A no-op unless the doc
// declared a `channels:` block and lint.channels != Off.
void lint_channels(Ctx &ctx, LoadResult &r) {
  if (!r.has_channels_block)
    return; // no declaration -> enforcement is not active for this document
  if (r.lint.channels == LintConfig::Mode::Off) {
    if (!r.lint.quiet)
      ctx.warn("ari: channel lint is OFF (lint.channels: off) — undeclared channel use is not "
               "checked for this document");
    return;
  }
  const bool warn_only = (r.lint.channels == LintConfig::Mode::Warn);
  if (warn_only && !r.lint.quiet)
    ctx.warn("ari: channel lint is in WARN mode (lint.channels: warn) — undeclared channel use "
             "warns instead of failing the load");
  std::vector<std::string> refs;
  refs_from_script(r.init_script, refs);
  refs_from_script(r.on_tick_script, refs);
  refs_from_script(r.on_key_script, refs);
  refs_from_script(r.on_pointer_script, refs);
  refs_from_script(r.on_signal_script, refs);
  for (const TestSpec &t : r.tests)
    refs_from_script(t.program, refs);
  for (const FunctionDef &f : r.functions)
    refs_from_script(f.source, refs);
  for (const KeyBinding &k : r.keys)
    refs_from_script(k.on, refs);
  refs_from_widget(r.root, refs);
  for (const ChannelDecl &d : r.channels) // IO-1b: each tee: target is a channel the doc sends on
    refs.insert(refs.end(), d.tee.begin(), d.tee.end());
  for (const std::string &ch : refs) {
    if (ch.find('#') != std::string::npos)
      continue; // a '#'-runtime channel (tick/key/pointer/signal) is never linted
    if (cvc::state_exec::is_stdio_name(ch))
      continue; // IO-2: stdin, stdout and stderr are reserved, never declared (ARIADNE.md §8)
    bool declared;
    std::string what;
    if (!ch.empty() && ch.front() == '/') {
      const std::string g = ch.substr(1); // app-root-global escape: must be a DECLARED global
      declared = std::any_of(r.channels.begin(), r.channels.end(),
                             [&](const ChannelDecl &d) { return d.global && d.name == g; });
      what = "app-root-global '/" + g + "'";
    } else {
      declared = std::any_of(r.channels.begin(), r.channels.end(),
                             [&](const ChannelDecl &d) { return d.name == ch; });
      what = "channel '" + ch + "'";
    }
    if (declared)
      continue;
    const std::string msg =
        "ari: undeclared " + what + " is used but not declared in the channels: block";
    if (warn_only) {
      ctx.warn(msg);
    } else { // Strict: fail the load
      r.error = msg;
      return;
    }
  }
}

// A YAML node as JSON text: a map as an object, a sequence as an array, a scalar as a string
// (the readers convert: generated_world_params_from_json reads "7" as 7).
std::string yaml_json(const YAML::Node &n) {
  const auto quote = [](const std::string &s) {
    std::string o = "\"";
    for (const char c : s) {
      if (c == '"' || c == '\\')
        o += '\\', o += c;
      else if (static_cast<unsigned char>(c) < 0x20) {
        char buf[8];
        std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned char>(c));
        o += buf;
      } else
        o += c;
    }
    return o + "\"";
  };
  if (n.IsMap()) {
    std::string o = "{";
    for (const auto &kv : n)
      o += (o.size() > 1 ? "," : "") + quote(kv.first.Scalar()) + ":" + yaml_json(kv.second);
    return o + "}";
  }
  if (n.IsSequence()) {
    std::string o = "[";
    for (const auto &e : n)
      o += (o.size() > 1 ? "," : "") + yaml_json(e);
    return o + "]";
  }
  return n.IsScalar() ? quote(n.Scalar()) : std::string("null");
}

// The data: block (data.h): a map of name -> URI, or name -> { uri, path, as, load }, or a made
// dataset, name -> { generate, params, as, load } (data-generate).
std::vector<DataSpec> parse_data(Ctx &ctx, const YAML::Node &n) {
  std::vector<DataSpec> out;
  if (!n)
    return out;
  if (!n.IsMap()) {
    ctx.warn("ari: data: must be a MAP of name -> URI or { uri, path, as, load } — ignored");
    return out;
  }
  for (const auto &kv : n) {
    DataSpec d;
    if (ctx.cov) // ACV-4 each entry is an element, at its name; ACV-5 its load is realized
      d.origin = cov_parsed(ctx, kv.first, doc_element_kind::data);
    d.name = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
    d.base = ctx.base_dir;
    const YAML::Node e = kv.second;
    if (e.IsScalar()) {
      d.uri = e.Scalar();
    } else if (e.IsMap()) {
      if (const YAML::Node u = e["uri"]; u && u.IsMap()) { // { arg: <name> }: from the command line
        d.uri_arg = str(u, "arg");
        if (d.uri_arg.empty())
          ctx.warn("ari: data." + d.name + ": uri: is a URI or { arg: <name> } — ignored");
      } else {
        d.uri = str(e, "uri");
      }
      d.path = str(e, "path");
      d.as = str(e, "as");
      d.generate = str(e, "generate");
      if (const YAML::Node params = e["params"]; params) {
        if (params.IsMap())
          d.params = yaml_json(params);
        else
          ctx.warn("ari: data." + (kv.first.IsScalar() ? kv.first.Scalar() : std::string()) +
                   ": params: is a MAP — ignored");
      }
      const std::string load = str(e, "load", "eager");
      d.lazy = load == "lazy";
      if (load != "lazy" && load != "eager")
        ctx.warn("ari: data." + d.name + ": load: is eager or lazy, not '" + load +
                 "' — loading it eagerly");
    }
    if (d.name.empty() || d.name.find('.') != std::string::npos) { // one state key
      ctx.warn("ari: data: '" + d.name + "' is not a name (one word, no '.') — ignored");
      continue;
    }
    if (!d.generate.empty()) {
      if (!has_data_generator(*ctx.app, d.generate)) {
        ctx.warn("ari: data." + d.name + ": generate: " + d.generate +
                 " is not a generator this build has — ignored");
        continue;
      }
    } else if (d.uri.empty() && d.uri_arg.empty()) {
      ctx.warn("ari: data." + d.name + " names no uri (or generate:) — ignored");
      continue;
    }
    if (!d.as.empty() && !has_data_decoder(*ctx.app, d.as))
      ctx.warn("ari: data." + d.name + ": as: " + d.as +
               " is not a decoder this build has, so its load will fail");
    out.push_back(std::move(d));
  }
  return out;
}

// §6.7 a load whose parse went past the nesting limit (a widget's or a scene node's) fails: no
// tree, no scenes, and the error where it went past. Not inlined: load_node's frame is under the
// whole parse, and this one's temporaries need not be.
CVC_ARI_NOINLINE void fail_nesting(Ctx &ctx, LoadResult &r) {
  r.root = Widget{};
  r.scene = Scene{};
  r.scenes.clear();
  r.error = ctx.nesting->error;
  r.error_source = ctx.nesting->source;
  r.error_line = ctx.nesting->line;
  r.error_column = ctx.nesting->column;
  r.warnings = std::move(ctx.warnings);
  if (ctx.schema_issues)
    r.schema_issues = *ctx.schema_issues;
}

// A document's scene blocks (a fragment's too, ARIADNE_SHELL.md 4.3): its prototypes:, scene:,
// data:, assets: and scenes:. A node's relative paths and a dataset's URI are relative to the
// document's directory (ctx.base_dir); every scene gets the assets and the datasets.
void parse_scene_blocks(Ctx &ctx, const YAML::Node &doc, Scene &scene, std::vector<Scene> &scenes,
                        std::vector<DataSpec> &data) {
  // prototypes: { <name>: <node> } — scene-node templates a node's use: instantiates, in any
  // scene (expand_use). Kept raw, like units, so each instance fills in its own args.
  if (const YAML::Node ps = doc["prototypes"]; ps && ps.IsMap()) {
    for (const auto &kv : ps) {
      if (kv.first.IsScalar() && kv.second.IsMap())
        ctx.prototypes[kv.first.Scalar()] = kv.second;
      else
        ctx.warn("ari: prototypes: '" + (kv.first.IsScalar() ? kv.first.Scalar() : "?") +
                 "' is not a node — ignored");
    }
  } else if (ps) {
    ctx.warn("ari: prototypes: must be a map of name -> node — ignored");
  }
  // ARIADNE_SHELL.md 4.12 a sandboxed document's nodes are a stranger's (SceneNode::sandbox).
  const std::shared_ptr<const ScopePrincipal> sandbox = ctx.sandbox;
  scene = parse_scene(ctx, doc["scene"]);             // §9: the scene graph, alongside the widgets
  stamp_base_dir(scene.nodes, ctx.base_dir, sandbox); // relative paths in its keys resolve here
  data = parse_data(ctx, doc["data"]);       // the datasets, relative to the document too
  // The scenes' nodes and looks name the entries too (a boat's model, a vehicle's look): their
  // sources made absolute, as the store reads them.
  std::vector<SceneData> scene_data;
  for (const DataSpec &d : data) {
    SceneData e;
    e.name = d.name;
    e.uri = d.uri;
    if (e.uri.find("://") == std::string::npos && std::filesystem::path(e.uri).is_relative() &&
        !d.base.empty())
      e.uri = (std::filesystem::path(d.base) / e.uri).lexically_normal().generic_string();
    e.path = d.path;
    scene_data.push_back(std::move(e));
  }
  scene.data = scene_data;
  // assets: { <id>: { source: ..., fit: ... } } — meshes loaded once, shared by every scene.
  std::vector<SceneAsset> assets;
  if (const YAML::Node as = doc["assets"]; as && as.IsMap()) {
    for (const auto &kv : as) {
      if (!kv.first.IsScalar() || !kv.second.IsMap())
        continue;
      SceneAsset a;
      a.id = kv.first.Scalar();
      a.source = parse_scene_node(ctx, kv.second);
      a.source.id = a.id;
      stamp_base_dir(a.source, ctx.base_dir, sandbox);
      assets.push_back(std::move(a));
    }
  } else if (as) {
    ctx.warn("ari: assets: must be a map of id -> { source, fit } — ignored");
  }
  scene.assets = assets;
  // scenes: [{ scene: <id>, nodes, lights, shadows, background, cameras, ... }] — scenes of
  // their own, each drawn by the viewports that name it (scene: <id>).
  if (const YAML::Node ss = doc["scenes"]; ss && ss.IsSequence()) {
    for (const YAML::Node &s : ss) {
      Scene sc = parse_scene(ctx, s);
      sc.id = str(s, "scene", str(s, "id"));
      if (sc.id.empty()) {
        ctx.warn("ari: a scenes: entry has no `scene:` name — ignored");
        continue;
      }
      stamp_base_dir(sc.nodes, ctx.base_dir, sandbox);
      sc.assets = assets;
      sc.data = scene_data;
      scenes.push_back(std::move(sc));
    }
  } else if (ss) {
    ctx.warn("ari: scenes: must be a list of { scene: <id>, ... } — ignored");
  }
  // The meshes the prototypes' instances share (share_proto_meshes), as assets of every scene.
  for (const auto &[id, part] : ctx.proto_assets) {
    SceneAsset a;
    a.id = id;
    a.source = parse_scene_node(ctx, part);
    a.source.id = id;
    stamp_base_dir(a.source, ctx.base_dir, sandbox);
    scene.assets.push_back(a);
    for (Scene &sc : scenes)
      sc.assets.push_back(a);
  }
}

// Parse an already-loaded YAML node into a LoadResult, applying the meta gate. `base_dir` is
// the document's directory (relative `import:`s resolve against it; empty = cwd for a string);
// `self_path` is its canonical identity, seeded into the import cycle-guard so a library that
// imports back to this document is caught.
// `census`: census_file's coverage, in place of the app's (exec_coverage).
// `suite`: the test suite whose target `doc` is (load_suite), whose functions and tests go in with
// the document's. A `doc` that is a suite itself is load_suite's.
LoadResult load_suite(cvc::app &app, const YAML::Node &doc, const std::string &dir,
                      const std::string &self, bool more, CovLoad *census);
LoadResult load_node(cvc::app &app, const YAML::Node &doc,
                     const std::string &base_dir = std::string(),
                     const std::string &self_path = std::string(), bool more_documents = false,
                     CovLoad *census = nullptr, const Suite *suite = nullptr) {
  if (!suite && is_suite(doc))
    return load_suite(app, doc, base_dir, self_path, more_documents, census);
  LoadResult r;
  Ctx ctx;
  ctx.app = &app;
  CovLoad cov; // ACV-4 what the load records, with coverage on
  if (census) {
    ctx.cov = census;
  } else if (coverage_tables *tables = enable_exec_coverage_from_env(app)) { // ACV-5 env, once
    cov.table = &tables->doc;
    ctx.cov = &cov;
  }
  ctx.base_dir = base_dir;
  ctx.sources = std::make_shared<std::vector<std::string>>(); // §12.5 hot-reload watch list
  ctx.source_stamps = std::make_shared<std::map<std::string, std::int64_t>>();
  ctx.nesting = std::make_shared<Nesting>(); // §6.7 how deep the document's widgets nest
  ctx.source = self_path;
  if (have_jsonschema())
    ctx.schema_issues = std::make_shared<std::vector<SchemaIssue>>();
  if (!self_path.empty()) {
    ctx.imported.insert(self_path);
    note_source(ctx, self_path); // the main document is itself watched
  }
  r.meta = doc.IsMap() ? parse_meta(doc["meta"]) : Meta{};

  // The min_libcvc gate fires FIRST (roadmap §3.1a): a document that needs a
  // newer libcvc fails to load rather than half-rendering against a stale API.
  if (!r.meta.min_libcvc.empty() && !version_at_least(libcvc_version(), r.meta.min_libcvc)) {
    r.error = "ari: document requires libcvc >= " + r.meta.min_libcvc + " but this build is " +
              libcvc_version();
    return r;
  }
  // §14.1 and the schema version it is written to, which this build must have.
  if (std::string refused = schema_version_refusal(r.meta, "the document"); !refused.empty()) {
    r.error = std::move(refused);
    return r;
  }
  // §2.1 one YAML document, and no map repeating a key: what follows reads the first of each.
  warn_more_documents(ctx, more_documents, self_path);
  drop_repeated_keys(ctx, doc, self_path);
  // docs/CLEW.md its clew fields, as the s-expressions everything below reads.
  if (ClewError clew; !read_clew_fields(ctx, doc, self_path, clew)) {
    r.error = "ari: " + clew.text;
    if (clew.line > 0) { // ari validate reports it there
      r.error_source = self_path;
      r.error_line = clew.line;
      r.error_column = clew.column;
    }
    r.warnings = std::move(ctx.warnings);
    return r;
  }
  // docs/ARIADNE.md §13 a test suite's own file, read as the document is: its repeated keys, its
  // clew fields (by its own dsl:), its coverage and, below, its structure.
  if (suite) {
    note_source(ctx, suite->path);
    warn_more_documents(ctx, suite->more, suite->path);
    drop_repeated_keys(ctx, suite->doc, suite->path);
    if (ClewError clew; !read_clew_fields(ctx, suite->doc, suite->path, clew)) {
      r.error = "ari: " + clew.text;
      if (clew.line > 0) {
        r.error_source = suite->path;
        r.error_line = clew.line;
        r.error_column = clew.column;
      }
      r.warnings = std::move(ctx.warnings);
      return r;
    }
  }
  if (ctx.cov) {
    cov_document(ctx, doc, ctx.source, /*library=*/false);
    if (suite)
      cov_document(ctx, suite->doc, suite->path, /*library=*/false);
  }

  // §14 the document's structure, before anything below reads it (so a load that fails further
  // on still says what in it breaks the schema). Its imports, fragments and include: expansions
  // are checked as the parse reaches them.
  check_schema(ctx, doc, schema_root::document, ctx.source, "", doc, YAML::Mark::null_mark(), "");
  if (suite)
    check_schema(ctx, suite->doc, schema_root::document, suite->path, "", suite->doc,
                 YAML::Mark::null_mark(), "");
  if (ctx.schema_issues)
    r.schema_issues = *ctx.schema_issues;

  // Custom-object gate (§ extensibility): a declared `customs:` entry that this build
  // can't satisfy fails the load (required) or warns (optional). Widget/block customs
  // are checked here (their registries are core); NODE customs are checked by
  // cvc::gl::ariadne::verify_scene_customs before realize (that registry is cvcGL).
  const YAML::Node customs_node = doc.IsMap() ? doc["customs"] : YAML::Node();
  if (customs_node.IsDefined() && !customs_node.IsSequence())
    ctx.warn("ari: customs: must be a SEQUENCE of {widget|node|block: name, required?} entries "
             "— this customs block is not a sequence and was ignored, so its declarations "
             "(including any required:) are NOT enforced");
  r.customs = parse_customs(ctx, customs_node);
  r.requirements = parse_requires(ctx, doc.IsMap() ? doc["requires"] : YAML::Node());
  for (const CustomRequirement &req : r.customs) {
    const char *kind = "widget";
    bool present = true;
    if (req.kind == CustomRequirement::Kind::Widget) {
      present = has_widget_type(app, req.name);
    } else if (req.kind == CustomRequirement::Kind::Block) {
      kind = "block";
      present = has_ari_block(app, req.name);
    } else {
      continue; // Node: deferred to verify_scene_customs (cvcGL)
    }
    if (present)
      continue;
    if (req.required && !(ctx.cov && ctx.cov->census)) { // a census walks the document anyway
      r.error = std::string("ari: requires custom ") + kind + " '" + req.name +
                "' which is not registered on this system";
      return r; // fail fast — no tree built (r.ok stays false)
    }
    ctx.warn(std::string("ari: optional custom ") + kind + " '" + req.name +
             "' is not registered — it will render as a placeholder / be skipped");
  }

  // §12 channel scoping: capture the `channels:` declaration + the doc-level `lint:` policy. The
  // loader only PARSES them (like init:/customs:); the enforcement layer (lint pass + runtime
  // policy, PR-C) consumes them. has_channels_block records PRESENCE (even if empty) — the gate
  // that enforcement is active for this document at all.
  if (doc.IsMap()) {
    if (const YAML::Node cn = doc["channels"]) {
      r.has_channels_block = true;
      if (!cn.IsSequence())
        ctx.warn("ari: channels: must be a SEQUENCE of channel names or "
                 "{channel:, shared?, global?} entries — this channels block is not a sequence and "
                 "was ignored");
      r.channels = parse_channels(ctx, cn);
    }
    r.lint = parse_lint(ctx, doc["lint"]);
    if (const YAML::Node an = doc["args"]) {
      r.has_args_block = true;
      std::string err;
      r.args = parse_args(ctx, an, err);
      if (!err.empty()) {
        r.error = std::move(err);
        r.warnings = std::move(ctx.warnings);
        return r; // fail fast — no tree built (r.ok stays false)
      }
    }
  }

  parse_units(ctx, doc); // §12: collect units: templates BEFORE the body (so include: resolves)
  parse_own_functions(ctx, doc, ""); // §6.6, BEFORE the body: a load: grants out of them
  if (suite)
    add_suite_functions(ctx, *suite); // §13 then a test suite's, which win
  parse_document(ctx, doc, r.root);
  if (doc.IsMap() && doc["context_menu"]) // §5.30 over the main view: the document root's
    parse_context_menu(ctx, doc["context_menu"], r.root, "the document's ");
  if (doc.IsMap()) { // ARIADNE_SHELL.md 4.14 its main window, its front key, its own pages
    if (doc["main_window"])
      r.root.main_window = parse_main_window(ctx, doc["main_window"]);
    // docs/roadmap/ARIADNE_THEMES.md 4.1 its look, read by the Runtime when it changes
    if (doc["appearance"])
      r.root.appearance = parse_appearance(ctx, doc["appearance"]);
    // docs/roadmap/ARIADNE_THEMES.md 3.1 (Q15): theme: is a theme document's block, a document
    // that holds only meta: and theme:, which read_ui_theme reads and nothing loads. In any other
    // document the block is ignored. dsl: is no block (a theme has no programs for it, and
    // `ari fmt --to clew` writes it into every document).
    if (doc["theme"])
      for (const auto &kv : doc) {
        const std::string k = kv.first.IsScalar() ? kv.first.Scalar() : std::string();
        if (k != "meta" && k != "theme" && k != "dsl" && k.rfind("x-", 0) != 0) {
          ctx.warn("ari: this document has a " + k +
                   ": block, so it is no theme document (which holds only meta: and theme:): its "
                   "theme: was ignored (docs/roadmap/ARIADNE_THEMES.md 3.1)");
          break;
        }
      }
    if (const YAML::Node fr = doc["front"]) {
      r.root.front = fr.IsScalar() ? fr.Scalar() : std::string();
      if (r.root.front.empty() || r.root.front.front() == '(') {
        ctx.warn("ari: front: needs a state key (front: shell.front) — ignored");
        r.root.front.clear();
      }
    }
    // ... and (4.7, 4.8) alone, its own menus take what it contributes; it shares settings with
    // the documents it loads
    r.root.contributes = parse_contributes(ctx, doc["contributes"], "");
    r.root.shares = parse_shares(ctx, doc["shares"], doc["main_window"], "");
    // ARIADNE_SHELL.md 4.13 (SH16) what it keeps across runs: a state key or a list of them.
    if (const YAML::Node sv = doc["saved"]) {
      r.has_saved_block = true;
      r.saved = parse_saved(ctx, sv);
    }
  }
  // §6.7 a document nested deeper than the loader goes fails: its parse stopped at the first
  // widget past the limit.
  if (ctx.nesting->refused) {
    fail_nesting(ctx, r);
    return r;
  }
  // Its own name, as a mount's is its loaded document's (§5.25): the Runtime mirrors it to
  // ariadne.name, which names the document's own rows in a Processes view.
  r.root.app_name = r.meta.name;
  r.functions = ctx.functions;
  r.root.functions = make_function_scope(ctx.functions);
  if (doc.IsMap()) {
    parse_scene_blocks(ctx, doc, r.scene, r.scenes, r.data);
    // §6.7 a scene nested deeper than the loader goes fails the load too, as a widget tree does.
    if (ctx.nesting->refused) {
      fail_nesting(ctx, r);
      return r;
    }
    // init: a state_exec script the host runs once at load (cvc::ariadne::run_init).
    // The loader only captures the text — it has no app and never runs the DSL.
    const YAML::Node in = doc["init"];
    if (in && in.IsScalar())
      r.init_script = in.Scalar();
    else if (in && !in.IsScalar())
      ctx.warn("ari: init: must be a scalar state_exec script string — ignored");
    // state: (§5.3) the values the host writes under the prefix just before init: runs.
    r.state_seeds = parse_state(ctx, doc["state"]);

    // §7.1/§4.6 document-level resident handlers: scalar state_exec scripts, captured like init:.
    // The host wires each to a Runtime setter: on_tick -> set_tick_program (per frame), on_key ->
    // set_key_program (per keyboard event), on_pointer -> set_pointer_program (per mouse event);
    // events arrive via Runtime::post_input from the host's input source (cvc::gl::SdlInput).
    // on_signal -> set_signal_program (per signal: a terminal's Ctrl-C is SIGINT), fed by
    // Runtime::post_signal.
    const YAML::Node tk = doc["on_tick"];
    if (tk && tk.IsScalar())
      r.on_tick_script = tk.Scalar();
    else if (tk && !tk.IsScalar())
      ctx.warn("ari: on_tick: must be a scalar state_exec script string — ignored");
    const YAML::Node ky = doc["on_key"];
    if (ky && ky.IsScalar())
      r.on_key_script = ky.Scalar();
    else if (ky && !ky.IsScalar())
      ctx.warn("ari: on_key: must be a scalar state_exec script string — ignored");
    const YAML::Node pt = doc["on_pointer"];
    if (pt && pt.IsScalar())
      r.on_pointer_script = pt.Scalar();
    else if (pt && !pt.IsScalar())
      ctx.warn("ari: on_pointer: must be a scalar state_exec script string — ignored");
    const YAML::Node sg = doc["on_signal"];
    if (sg && sg.IsScalar())
      r.on_signal_script = sg.Scalar();
    else if (sg && !sg.IsScalar())
      ctx.warn("ari: on_signal: must be a scalar state_exec script string — ignored");
    r.keys = parse_keys(ctx, doc["keys"]);
    // tests: a map of name -> program that `ari test` runs (the loader only captures them).
    parse_tests(ctx, doc["tests"], r.tests, r.test_inputs);
  }
  if (suite) { // §13 a test suite's tests, after its target's
    add_suite_tests(ctx, *suite, self_path, r.tests, r.test_inputs);
    r.target = self_path;
  }
  // §12 channel lint (A): now that root + all scripts are populated, scan static msg-* refs
  // (only if the doc declared channels:). A strict violation fails the load (r.error set).
  lint_channels(ctx, r);
  if (!r.error.empty()) {
    r.warnings = std::move(ctx.warnings); // keep the warnings gathered before the violation
    if (ctx.schema_issues)
      r.schema_issues = *ctx.schema_issues;
    return r;
  }
  if (r.meta.min_libcvc.empty())
    ctx.warn("ari: no meta.min_libcvc declared — the provenance gate is skipped "
             "(roadmap §3.1a asks every .ari to declare it)");
  if (suite && parse_meta(suite->doc["meta"]).min_libcvc.empty())
    ctx.warn("ari: the test suite declares no meta.min_libcvc — its provenance gate is skipped "
             "(roadmap §3.1a asks every .ari to declare it)");
  r.warnings = std::move(ctx.warnings);
  if (ctx.schema_issues)
    r.schema_issues = std::move(*ctx.schema_issues);
  if (ctx.sources)
    r.sources = std::move(*ctx.sources); // §12.5 the files a host watches for hot-reload
  if (ctx.source_stamps)
    r.source_stamps = std::move(*ctx.source_stamps); // load-time mtimes to seed the poll baseline

  // Custom top-level blocks (register_ari_block): dispatch any non-built-in key with a
  // registered parser. Run AFTER warnings are moved, so a parser may append to
  // r.warnings; copy the parser out from under the lock, then call it unlocked.
  if (doc.IsMap())
    for (const auto &kv : doc) {
      if (!kv.first.IsScalar())
        continue;
      const std::string key = kv.first.Scalar();
      if (is_builtin_block(key))
        continue;
      const AriBlockParser parser = find_ari_block(app, key);
      if (parser)
        parser(to_value(kv.second), r);
      else if (key == "python") {
        // `optional: true`: the document runs without its Python too (an app's console, rule 5 of
        // docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §1), so a host without Python skips the
        // block without a word.
        const bool optional = kv.second.IsMap() && kv.second["optional"] &&
                              kv.second["optional"].IsScalar() &&
                              kv.second["optional"].Scalar() == "true";
        if (!optional)
          r.warnings.push_back("ari: this document's python: block needs a scripting host (arix "
                               "or ariglx); this host has no Python, so it was ignored");
        else if (kv.second["console"] && kv.second["console"].IsScalar() &&
                 kv.second["console"].Scalar() == "true")
          r.optional_functions.insert(r.optional_functions.end(),
                                      {"python-console", "python-console-clear"});
      } else if (key == "wasm")
        r.warnings.push_back("ari: this document's wasm: block needs a scripting host (arix or "
                             "ariglx); this host runs no WebAssembly, so it was ignored");
      else if (key == "server")
        r.warnings.push_back("ari: this document's server: block is for the relay that runs it "
                             "(arisrv --doc); this host ignored it");
      else if (key == "relay")
        r.warnings.push_back("ari: this document's relay: block needs a host that joins a relay "
                             "(ari, arix); this host ignored it");
    }

  r.ok = true;
  return r;
}

// docs/ARIADNE.md §13 the test suite `doc` (its file `self` in `dir`; "" for a string): its gate,
// then, in a test run (or a coverage census of it), its target loaded as itself, with the suite's
// functions and tests (load_node's `suite`). The target resolves against the suite's directory.
LoadResult load_suite(cvc::app &app, const YAML::Node &doc, const std::string &dir,
                      const std::string &self, bool more, CovLoad *census) {
  LoadResult r;
  Suite s;
  s.doc = doc;
  s.path = self;
  s.dir = dir;
  s.target = suite_target(doc);
  s.more = more;
  const std::string name = self.empty() ? std::string("the test suite") : self;
  // Its own gate first, as a document's is (§3), before anything else of it is read.
  const Meta meta = parse_meta(doc["meta"]);
  if (!meta.min_libcvc.empty() && !version_at_least(libcvc_version(), meta.min_libcvc)) {
    r.error = "ari: the test suite requires libcvc >= " + meta.min_libcvc + " but this build is " +
              libcvc_version();
    return r;
  }
  if (std::string refused = schema_version_refusal(meta, "the test suite"); !refused.empty()) {
    r.error = std::move(refused);
    return r;
  }
  if (!test_run(app) && !census) {
    r.error = "ari: " + name + " is a test suite of " +
              (s.target.empty() ? std::string("a document") : s.target) +
              ", which only a test run loads: ari test runs it (docs/ARIADNE.md §13)";
    return r;
  }
  if (s.target.empty()) {
    r.error = "ari: " + name + ": target: names the document the test suite tests, a path or a URI";
    return r;
  }
  const UriResult res = resolve(app, s.target, dir);
  if (!res.ok) {
    r.error =
        "ari: " + name + ": its target '" + s.target + "' could not be resolved: " + res.error;
    return r;
  }
  YAML::Node target;
  bool target_more = false;
  try {
    target = first_document([&] { return YAML::LoadAll(res.content); },
                            [&] { return YAML::Load(res.content); }, target_more);
  } catch (const YAML::Exception &e) {
    r.error = "ari: YAML parse error in '" + res.canonical + "': " + yaml_error_text(e);
    return r;
  }
  if (is_suite(target)) {
    r.error = "ari: " + name + ": its target, " + res.canonical + ", is a test suite too";
    return r;
  }
  // The document's relative URIs resolve where it is, as when it is loaded alone.
  const std::string target_dir = res.canonical.find("://") == std::string::npos
                                     ? std::filesystem::path(res.canonical).parent_path().string()
                                     : std::string();
  return load_node(app, target, target_dir, res.canonical, target_more, census, &s);
}

} // namespace

LoadResult load_string(cvc::app &app, const std::string &yaml) {
  try {
    bool more = false;
    const YAML::Node doc =
        first_document([&] { return YAML::LoadAll(yaml); }, [&] { return YAML::Load(yaml); }, more);
    return load_node(app, doc, std::string(), std::string(), more);
  } catch (const YAML::Exception &e) {
    LoadResult r;
    r.error = std::string("ari: YAML parse error: ") + yaml_error_text(e);
    return r;
  } catch (const std::exception &e) {
    LoadResult r;
    r.error = std::string("ari: load error: ") + e.what();
    return r;
  }
}

LoadResult load_string(cvc::app &app, const std::string &yaml, const std::string &path) {
  if (path.empty())
    return load_string(app, yaml);
  try {
    const std::string self = resolve_file_path(path, std::string());
    const std::string dir = std::filesystem::path(self).parent_path().string();
    bool more = false;
    const YAML::Node doc =
        first_document([&] { return YAML::LoadAll(yaml); }, [&] { return YAML::Load(yaml); }, more);
    return load_node(app, doc, dir, self, more);
  } catch (const YAML::Exception &e) {
    LoadResult r;
    r.error = "ari: YAML parse error in '" + path + "': " + yaml_error_text(e);
    return r;
  } catch (const std::exception &e) {
    LoadResult r;
    r.error = std::string("ari: load error: ") + e.what();
    return r;
  }
}

TestFileKind test_file_kind(const std::string &path) {
  try {
    bool more = false;
    const YAML::Node doc = first_document([&] { return YAML::LoadAllFromFile(path); },
                                          [&] { return YAML::LoadFile(path); }, more);
    if (is_suite(doc))
      return TestFileKind::suite;
    return doc.IsMap() && doc["tests"] ? TestFileKind::document : TestFileKind::none;
  } catch (const YAML::BadFile &) {
    return TestFileKind::none; // not there, or not a file: nothing to run
  } catch (const std::exception &) {
    return TestFileKind::unreadable;
  }
}

MountResult load_mount(cvc::app &app, const MountRequest &req) {
  MountResult r;
  try {
    // As load_node's context, at the directory of the document that holds the slot, and with a
    // fresh mount stack: the fragment is mounted exactly as a static `load:` with `as:` and
    // `args:` would be (expand_load), so its guards, resolver and component paths are the same.
    Ctx ctx;
    ctx.app = &app;
    CovLoad cov; // ACV-4 what the load records, with coverage on
    if (coverage_tables *tables = exec_coverage(app)) {
      cov.table = &tables->doc;
      ctx.cov = &cov;
    }
    ctx.base_dir = req.base_dir;
    ctx.sources = std::make_shared<std::vector<std::string>>();
    ctx.source_stamps = std::make_shared<std::map<std::string, std::int64_t>>();
    ctx.nesting = std::make_shared<Nesting>(); // §6.7 how deep the mount's widgets nest
    if (have_jsonschema())
      ctx.schema_issues = std::make_shared<std::vector<SchemaIssue>>();
    // ARIADNE_SHELL.md 4.5, 4.6 what the entry is granted, bounded by what the slot's document
    // holds, and the argv it passes, in place of a load: site's own keys.
    ctx.held = req.held_by;
    ctx.site_grants = req.grants.get(); // null: the site has no grants:, so the defaults
    ctx.site_argv = req.has_argv ? &req.argv : nullptr;
    ctx.site_is_app = true;
    // ARIADNE_SHELL.md 4.12 who it runs as: a sandboxed one reads only what the sandbox lets it.
    if (!req.principal.empty() && sandboxed_principal(req.principal)) {
      auto who = std::make_shared<ScopePrincipal>();
      who->principal = req.principal;
      who->files_root = req.files_root;
      ctx.sandbox = std::move(who);
    }
    if (!req.parent_principal.empty()) {
      auto up = std::make_shared<ScopePrincipal>();
      up->principal = req.parent_principal;
      up->files_root = req.parent_files_root;
      ctx.mount_parent = std::move(up);
    }
    YAML::Node site(YAML::NodeType::Map);
    site["load"] = req.uri;
    site["as"] = req.as;
    if (!req.args.empty()) {
      YAML::Node args(YAML::NodeType::Map);
      for (const auto &[k, v] : req.args)
        args[k] = v;
      site["args"] = args;
    }
    LoadOutcome outcome;
    Widget wrapper;
    expand_load(ctx, site, wrapper, &outcome);
    r.canonical = outcome.canonical;
    r.has_scene = outcome.has_scene;
    r.tests = std::move(outcome.tests);
    r.test_inputs = std::move(outcome.test_inputs);
    r.warnings = std::move(ctx.warnings);
    if (ctx.schema_issues)
      r.schema_issues = *ctx.schema_issues;
    r.sources = *ctx.sources;
    r.source_stamps = *ctx.source_stamps;
    if (!outcome.error.empty()) {
      r.error = outcome.error;
      return r;
    }
    if (ctx.nesting->refused) { // §6.7 nested deeper than a document may: its parse stopped
      r.error = ctx.nesting->error;
      return r;
    }
    r.wrapper = std::move(wrapper);
    r.ok = true;
  } catch (const std::exception &e) {
    r.ok = false;
    r.error = std::string("ari: load '") + req.uri + "': " + e.what();
  }
  return r;
}

AppInfo read_app_info(cvc::app &app, const std::string &uri, const std::string &base) {
  AppInfo info;
  const UriResult res = resolve(app, uri, base);
  if (!res.ok) {
    info.error = "ari: app-info '" + uri + "': " + res.error;
    return info;
  }
  info.canonical = res.canonical;
  try {
    bool more = false;
    const YAML::Node doc = first_document([&] { return YAML::LoadAll(res.content); },
                                          [&] { return YAML::Load(res.content); }, more);
    info.meta = doc.IsMap() ? parse_meta(doc["meta"]) : Meta{};
  } catch (const std::exception &e) {
    info.error = "ari: app-info '" + uri + "' parse error: " + yaml_error_text(e);
    return info;
  }
  // Its icons' files are the document's: relative to its own directory (a URL's is the URL's).
  std::string dir;
  const Uri u = parse_uri(res.canonical);
  if (u.scheme == "file")
    dir = std::filesystem::path(u.path).parent_path().string();
  for (AppIcon &i : info.meta.icons) {
    if (u.scheme == "file" || i.src.find("://") != std::string::npos) {
      i.src = icon_uri(i.src, dir);
    } else { // a document from another scheme: its icon beside it, the same way
      const std::size_t slash = res.canonical.rfind('/');
      i.src = slash == std::string::npos ? i.src : res.canonical.substr(0, slash + 1) + i.src;
    }
  }
  info.ok = true;
  return info;
}

LoadResult load_file(cvc::app &app, const std::string &path) {
  try {
    // §12: a relative `import:` in this file resolves against the file's directory, and the
    // file's own canonical path seeds the import cycle-guard.
    const std::string self = resolve_file_path(path, std::string());
    const std::string dir = std::filesystem::path(self).parent_path().string();
    bool more = false;
    const YAML::Node doc = first_document([&] { return YAML::LoadAllFromFile(path); },
                                          [&] { return YAML::LoadFile(path); }, more);
    return load_node(app, doc, dir, self, more);
  } catch (const YAML::BadFile &e) {
    LoadResult r;
    r.error = std::string("ari: cannot open '") + path + "': " + e.what();
    return r;
  } catch (const YAML::Exception &e) {
    LoadResult r;
    r.error = std::string("ari: YAML parse error in '") + path + "': " + yaml_error_text(e);
    return r;
  } catch (const std::exception &e) {
    LoadResult r;
    r.error = std::string("ari: load error: ") + e.what();
    return r;
  }
}

namespace {
// §14 validate_*: the document, then each of its own units instantiated with the args it declares
// (a unit is checked where it is included; this checks the ones nothing here includes too), and
// each of its prototypes, a node, likewise (checked where a use: expands it). A string still
// holding a {name} token there is a value only an include site or a use: gives, so not checked.
ValidationResult validate_node(cvc::app &app, const YAML::Node &doc, const std::string &source) {
  ValidationResult v;
#ifdef CVC_ARIADNE_HAVE_JSONSCHEMA
  v.checked = true;
  const auto add = [&](std::vector<SchemaIssue> found, const std::string &context,
                       const YAML::Mark &fallback) {
    for (SchemaIssue &i : found) {
      i.source = source;
      i.context = context;
      if (i.line == 0 && !fallback.is_null()) {
        i.line = fallback.line + 1;
        i.column = fallback.column + 1;
      }
      v.issues.push_back(std::move(i));
    }
  };
  add(schema_issues(app, doc, schema_root::document, doc, allowed_blocks(app, doc), false), "",
      YAML::Mark::null_mark());
  if (doc.IsMap())
    if (const YAML::Node units = doc["units"]; units && units.IsMap()) {
      Ctx ctx; // for instantiate_unit's slot warnings, which a check has no use for
      ctx.app = &app;
      for (const auto &kv : units) {
        if (!kv.first.IsScalar() || !kv.second.IsMap())
          continue;
        const std::string name = kv.first.Scalar();
        const YAML::Node inst = instantiate_unit(ctx, kv.second, YAML::Node(), YAML::Node(), name);
        add(schema_issues(app, inst, schema_root::widget, kv.second, {}, /*skip_tokens=*/true),
            "unit " + name, kv.first.Mark());
      }
    }
  if (doc.IsMap())
    if (const YAML::Node protos = doc["prototypes"]; protos && protos.IsMap())
      for (const auto &kv : protos) {
        if (!kv.first.IsScalar() || !kv.second.IsMap())
          continue;
        std::map<std::string, std::string> args;
        if (const YAML::Node a = kv.second["args"]; a && a.IsMap())
          for (const auto &arg : a)
            if (arg.first.IsScalar() && arg.second.IsScalar())
              args[arg.first.Scalar()] = arg.second.Scalar();
        YAML::Node inst = YAML::Clone(kv.second);
        inst.remove("args"); // the declaration, not a node key
        substitute_node(inst, args);
        add(schema_issues(app, inst, schema_root::node, kv.second, {}, /*skip_tokens=*/true),
            "prototype " + kv.first.Scalar(), kv.first.Mark());
      }
  std::stable_sort(v.issues.begin(), v.issues.end(),
                   [](const SchemaIssue &a, const SchemaIssue &b) {
                     return std::make_pair(a.line, a.column) < std::make_pair(b.line, b.column);
                   });
#else
  (void)app, (void)doc, (void)source;
#endif
  return v;
}
} // namespace

ValidationResult validate_string(cvc::app &app, const std::string &yaml) {
  YAML::Node doc;
  try {
    doc = YAML::Load(yaml);
  } catch (const std::exception &e) {
    ValidationResult v;
    v.error = std::string("ari: YAML parse error: ") + yaml_error_text(e);
    return v;
  }
  return validate_node(app, doc, std::string());
}

ValidationResult validate_file(cvc::app &app, const std::string &path) {
  YAML::Node doc;
  try {
    doc = YAML::LoadFile(path);
  } catch (const YAML::BadFile &e) {
    ValidationResult v;
    v.error = std::string("ari: cannot open '") + path + "': " + e.what();
    return v;
  } catch (const std::exception &e) {
    ValidationResult v;
    v.error = std::string("ari: YAML parse error in '") + path + "': " + yaml_error_text(e);
    return v;
  }
  return validate_node(app, doc, path);
}

bool parse_value(const std::string &text, Value &out, std::string *why) {
  try {
    out = to_value(YAML::Load(text));
    return true;
  } catch (const std::exception &e) {
    if (why)
      *why = e.what();
    return false;
  }
}

bool have_yaml() { return true; }

// ---- ACV-4 the static walk (doc_coverage.h census_file) ---------------------------------------

namespace {

// Each of a file's units: templates and prototypes: entries, instantiated once with the args they
// declare, as an include: or use: with none would: the ones nothing includes are walked too.
// Their imports are read for the includes inside them, as the load does.
void census_templates(cvc::app &app, const YAML::Node &doc, const std::string &dir,
                      const std::string &self, CovLoad &cov) {
  if (!doc.IsMap())
    return;
  Ctx ctx;
  ctx.app = &app;
  ctx.base_dir = dir;
  ctx.source = self;
  ctx.cov = &cov;
  ctx.sources = std::make_shared<std::vector<std::string>>();
  ctx.source_stamps = std::make_shared<std::map<std::string, std::int64_t>>();
  ctx.imported.insert(self);
  parse_units(ctx, doc);
  if (const YAML::Node units = doc["units"]; units && units.IsMap())
    for (const auto &kv : units) {
      if (!kv.first.IsScalar())
        continue;
      const std::string name = kv.first.Scalar();
      ctx.units[name] = kv.second; // its own, a fallback: one too
      ctx.unit_sources[name] = self;
      if (!ctx.expanding.insert(name).second)
        continue;
      ctx.nesting = std::make_shared<Nesting>(); // one too deep stops only itself
      const std::size_t noted = cov.clones.size();
      Widget w;
      parse_widget(ctx, instantiate_unit(ctx, kv.second, YAML::Node(), YAML::Node(), name), w);
      ctx.expanding.erase(name);
      cov.clones.resize(noted);
    }
  if (const YAML::Node ps = doc["prototypes"]; ps && ps.IsMap()) {
    for (const auto &kv : ps)
      if (kv.first.IsScalar() && kv.second.IsMap())
        ctx.prototypes[kv.first.Scalar()] = kv.second;
    std::vector<std::string> names;
    for (const auto &kv : ctx.prototypes)
      names.push_back(kv.first);
    for (const std::string &name : names) {
      YAML::Node site(YAML::NodeType::Map); // made here: it has no position, so is no element
      site["use"] = name;
      ctx.nesting = std::make_shared<Nesting>();
      SceneNode sn;
      parse_scene_node(ctx, site, sn);
    }
  }
}

// Every node of a file's YAML by where it starts, values (sequence items too) and keys apart, each
// with its key path (`root[3].button`, `units.card`).
struct CovIndex {
  using at = std::pair<std::uint32_t, std::uint32_t>;
  std::map<at, std::pair<std::string, YAML::Node>> values, keys;
};
void cov_index(const YAML::Node &n, const std::string &path, CovIndex &ix) {
  const auto at = [](const YAML::Node &x) {
    const YAML::Mark m = x.Mark();
    return CovIndex::at(static_cast<std::uint32_t>(m.line) + 1,
                        static_cast<std::uint32_t>(m.column) + 1);
  };
  if (!n.Mark().is_null())
    ix.values.emplace(at(n), std::make_pair(path, n));
  if (n.IsMap()) {
    for (const auto &kv : n) {
      const std::string key = kv.first.IsScalar() ? kv.first.Scalar() : std::string("?");
      const std::string p = path.empty() ? key : path + "." + key;
      if (!kv.first.Mark().is_null())
        ix.keys.emplace(at(kv.first), std::make_pair(p, kv.second));
      cov_index(kv.second, p, ix);
    }
  } else if (n.IsSequence()) {
    std::size_t i = 0;
    for (const auto &c : n)
      cov_index(c, path + "[" + std::to_string(i++) + "]", ix);
  }
}

} // namespace

doc_census census_file(cvc::app &app, const std::string &path) {
  doc_census out;
  doc_coverage table; // the walk's own: apart from any run's counts
  CovLoad cov;
  cov.table = &table;
  cov.census = true;
  YAML::Node doc;
  try {
    const std::string self = resolve_file_path(path, std::string());
    const std::string dir = std::filesystem::path(self).parent_path().string();
    bool more = false;
    doc = first_document([&] { return YAML::LoadAllFromFile(path); },
                         [&] { return YAML::LoadFile(path); }, more);
    out.file = doc_coverage::normal_file(self);
    load_node(app, doc, dir, self, more, &cov);
    census_templates(app, doc, dir, self, cov);
  } catch (const std::exception &e) {
    out.error = "ari: census of '" + path + "': " + e.what();
    return out;
  }
  CovIndex ix;
  cov_index(doc, std::string(), ix);
  std::size_t forms = 0;
  for (doc_element e : table.elements()) {
    if (e.file != out.file)
      continue;
    e.parsed = 0;
    const bool keyed = e.kind == doc_element_kind::block || e.kind == doc_element_kind::data ||
                       e.kind == doc_element_kind::config;
    const auto &where = keyed ? ix.keys : ix.values;
    if (e.kind == doc_element_kind::function) {
      e.key_path = "functions[" + std::to_string(forms++) + "]";
    } else if (const auto it = where.find({e.line, e.column}); it != where.end()) {
      e.key_path = it->second.first;
    } else {
      out.unplaced.push_back(std::string(to_string(e.kind)) + " " + std::to_string(e.line) + ":" +
                             std::to_string(e.column));
      continue;
    }
    out.elements.push_back(std::move(e));
  }
  for (doc_scalar s : table.scalars()) {
    if (s.file != out.file)
      continue;
    const auto it = ix.values.find({s.line, s.column});
    if (it == ix.values.end() || !it->second.second.IsScalar()) {
      out.unplaced.push_back("scalar " + std::to_string(s.line) + ":" + std::to_string(s.column));
      continue;
    }
    s.parsed = 0;
    s.key_path = it->second.first;
    s.text = it->second.second.Scalar();
    out.scalars.push_back(std::move(s));
  }
  for (doc_coverage::predicate_place p : table.predicate_places()) // ACV-5 its branches
    if (p.file == out.file)
      out.predicates.push_back(std::move(p));
  std::sort(out.elements.begin(), out.elements.end(),
            [](const doc_element &a, const doc_element &b) {
              return std::tie(a.line, a.column, a.kind) < std::tie(b.line, b.column, b.kind);
            });
  std::sort(out.scalars.begin(), out.scalars.end(), [](const doc_scalar &a, const doc_scalar &b) {
    return std::tie(a.line, a.column) < std::tie(b.line, b.column);
  });
  return out;
}

#else // !CVC_ARIADNE_HAVE_YAML — stub: the rest of Ariadne still builds/runs.

namespace {
LoadResult unavailable() {
  LoadResult r;
  r.ok = false;
  r.error = "ari: libcvc was built without yaml-cpp (.ari loading unavailable)";
  return r;
}
} // namespace

LoadResult load_string(cvc::app &, const std::string &) { return unavailable(); }
LoadResult load_string(cvc::app &, const std::string &, const std::string &) {
  return unavailable();
}
LoadResult load_file(cvc::app &, const std::string &) { return unavailable(); }
TestFileKind test_file_kind(const std::string &) { return TestFileKind::unreadable; }
AppInfo read_app_info(cvc::app &, const std::string &, const std::string &) {
  AppInfo info;
  info.error = unavailable().error;
  return info;
}
MountResult load_mount(cvc::app &, const MountRequest &) {
  MountResult r;
  r.error = unavailable().error;
  return r;
}
ValidationResult validate_string(cvc::app &, const std::string &) {
  ValidationResult v;
  v.error = unavailable().error;
  return v;
}
ValidationResult validate_file(cvc::app &, const std::string &) {
  ValidationResult v;
  v.error = unavailable().error;
  return v;
}
bool parse_value(const std::string &, Value &, std::string *why) {
  if (why)
    *why = "libcvc was built without yaml-cpp";
  return false;
}
bool have_yaml() { return false; }
doc_census census_file(cvc::app &, const std::string &path) {
  doc_census out;
  out.error = "ari: census of '" + path + "': " + unavailable().error;
  return out;
}

#endif

} // namespace ariadne
} // namespace cvc
