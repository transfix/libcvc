// The .ari schema (docs/ARIADNE.md §14): the file the library carries, its shape (every built-in
// widget type and top-level block in it, in the validator's subset, no key twice), what
// validate_* and a load find (with where), what they accept, and the shipped documents, which must
// all be valid. Also that the spec (docs/ARIADNE_SPEC.md) gives each top-level block of the schema
// its entry, and that the guide's arena documents load.

#include "temp_path.h"

#include <algorithm>
#include <cvc/ariadne/arena.h> // level_rows_text
#include <cvc/ariadne/arena_spec.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/uri.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef CVC_SCHEMA_TEST_HAVE_JSON
#include <nlohmann/json.hpp>
#endif

using namespace cvc::ariadne;
using cvc_test::TempPath;
namespace fs = std::filesystem;

namespace {

const fs::path kSource = CVC_SCHEMA_TEST_SOURCE_DIR;

std::string read_file(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
  return s;
}

#define SKIP_WITHOUT_VALIDATOR()                                                                   \
  if (!have_yaml() || !have_jsonschema())                                                          \
  GTEST_SKIP() << "libcvc built without yaml-cpp or json-schema-validator"

std::string all_issues(const std::vector<SchemaIssue> &issues) {
  std::string s;
  for (const SchemaIssue &i : issues)
    s += "\n  " + i.text();
  return s;
}

} // namespace

// ---- the schema text --------------------------------------------------------------------------

TEST(AriSchema, TheLibraryCarriesTheSourceFile) {
  const fs::path file = kSource / "src/cvc/ariadne/schema/ari.v1.schema.json";
  ASSERT_TRUE(fs::exists(file)) << file;
  std::string embedded = ari_schema_json();
  embedded.erase(std::remove(embedded.begin(), embedded.end(), '\r'), embedded.end());
  EXPECT_EQ(embedded, read_file(file)) << "rebuild: the embedded schema is stale";
}

#ifdef CVC_SCHEMA_TEST_HAVE_JSON
namespace {
using njson = nlohmann::json;

njson schema() { return njson::parse(ari_schema_json()); }

// Every keyword the validator (json-schema-validator, draft-7 core) does not implement, and the
// keys a $ref may stand beside (draft 7 ignores any other sibling of a $ref).
void check_subset(const njson &s, const std::string &where, std::vector<std::string> &problems) {
  if (s.is_object()) {
    for (const char *k : {"unevaluatedProperties", "unevaluatedItems", "prefixItems",
                          "dependentRequired", "dependentSchemas", "$dynamicRef", "$anchor"})
      if (s.contains(k))
        problems.push_back(where + ": " + k);
    if (s.contains("$ref"))
      for (const auto &kv : s.items())
        if (kv.key() != "$ref" && kv.key() != "description" && kv.key() != "$comment")
          problems.push_back(where + ": '" + kv.key() + "' beside a $ref");
    // The validator reports a value's error under a schema-valued additionalProperties as one
    // message at the map, with no pointer into the value: such a map uses patternProperties.
    if (s.contains("additionalProperties") && !s["additionalProperties"].is_boolean())
      problems.push_back(where + ": additionalProperties with a schema (use patternProperties)");
    for (const auto &kv : s.items())
      check_subset(kv.value(), where + "/" + kv.key(), problems);
  } else if (s.is_array()) {
    for (std::size_t i = 0; i < s.size(); ++i)
      check_subset(s[i], where + "/" + std::to_string(i), problems);
  }
}

// The names a "^(a|b|c)$" pattern alternates.
std::set<std::string> alternatives(const std::string &re) {
  std::set<std::string> out;
  if (re.size() < 4 || re.compare(0, 2, "^(") != 0 || re.compare(re.size() - 2, 2, ")$") != 0)
    return out;
  std::stringstream in(re.substr(2, re.size() - 4));
  for (std::string k; std::getline(in, k, '|');)
    out.insert(k);
  return out;
}

// Where an object in `text` has a key a second time, as a JSON pointer, read as the parser reads
// it: the parser keeps one of the two values and drops the other without a word.
std::vector<std::string> duplicate_keys(const std::string &text) {
  struct Open {
    bool object;
    std::set<std::string> keys; // an object's keys so far
    std::string at;             // the key, or the array index, of the value being read
    std::size_t next = 0;       // an array's next index
  };
  std::vector<Open> open;
  std::vector<std::string> dups;
  const auto item = [&] { // a value starts: in an array, the next item
    if (!open.empty() && !open.back().object)
      open.back().at = std::to_string(open.back().next++);
  };
  using E = njson::parse_event_t;
  (void)njson::parse(text, [&](int, E e, njson &parsed) {
    if (e == E::object_start || e == E::array_start) {
      item();
      open.push_back({e == E::object_start, {}, {}});
    } else if (e == E::object_end || e == E::array_end) {
      open.pop_back();
    } else if (e == E::key) {
      open.back().at = parsed.get<std::string>();
      if (!open.back().keys.insert(open.back().at).second) {
        std::string pointer;
        for (const Open &o : open)
          pointer += "/" + o.at;
        dups.push_back(pointer);
      }
    } else if (e == E::value) {
      item();
    }
    return true;
  });
  return dups;
}
} // namespace

TEST(AriSchema, KeepsToWhatTheValidatorImplements) {
  std::vector<std::string> problems;
  check_subset(schema(), "", problems);
  EXPECT_TRUE(problems.empty()) << ::testing::PrintToString(problems);
}

// No object in the schema has a key twice. A JSON parser keeps the last of the two (nlohmann::json
// and Python's json both do), so what the first said is lost without a word: SH18's contributes:
// was, under SH9's, and a contributed settings page went unchecked.
TEST(AriSchema, HasNoKeyTwice) {
  EXPECT_EQ(duplicate_keys(R"({"a": [1, {"b": 1, "c": [{}], "b": 2}], "d": {"e": 0}, "d": 1})"),
            (std::vector<std::string>{"/a/1/b", "/d"}))
      << "the check misses a key given twice";
  EXPECT_EQ(duplicate_keys(read_file(kSource / "src/cvc/ariadne/schema/ari.v1.schema.json")),
            std::vector<std::string>{});
}

// Every built-in widget type has its schema, in typed_widget, and in short_widget's chain in the
// loader's order (the first type key a widget has is its type); no schema names another type.
TEST(AriSchema, EveryBuiltinWidgetTypeHasItsSchema) {
  const njson s = schema();
  const njson &defs = s["$defs"];
  const std::vector<std::string> types = builtin_widget_types();
  ASSERT_FALSE(types.empty());
  std::set<std::string> typed;
  for (const njson &e : defs["typed_widget"]["allOf"])
    typed.insert(e["if"]["properties"]["type"]["const"].get<std::string>());
  for (const std::string &t : types) {
    EXPECT_TRUE(defs.contains("w_" + t)) << t;
    EXPECT_TRUE(typed.count(t)) << t << " is not in typed_widget";
  }
  std::vector<std::string> chain;
  for (const njson *n = &defs["short_widget"]; n->contains("if") && (*n)["if"].contains("required");
       n = &(*n)["else"]) {
    const std::string key = (*n)["if"]["required"][0].get<std::string>();
    if (key == "type")
      break;
    chain.push_back(key);
  }
  EXPECT_EQ(chain, types)
      << "short_widget's chain is not the loader's order (builtin_widget_types)";
  std::set<std::string> custom;
  for (const njson &e : defs["custom_widget"]["allOf"])
    if (e["if"]["properties"]["type"].contains("const"))
      custom.insert(e["if"]["properties"]["type"]["const"].get<std::string>());
  for (const auto &kv : defs.items())
    if (kv.key().rfind("w_", 0) == 0 && kv.key() != "w_custom")
      EXPECT_TRUE(is_builtin_widget_type(kv.key().substr(2)) || custom.count(kv.key().substr(2)))
          << kv.key() << " is neither a built-in type nor in custom_widget";
}

namespace {
// A dispatch (node_typed, custom_widget): an allOf of {if: type is T, then: <prefix>T} cases, one
// for each type in `entries`, then the open fallback for every other type.
void check_dispatch(const njson &defs, const std::string &dispatch, const std::string &prefix,
                    const std::string &fallback, const std::set<std::string> &entries) {
  const njson &cases = defs[dispatch]["allOf"];
  ASSERT_TRUE(cases.is_array() && !cases.empty()) << dispatch;
  std::set<std::string> typed;
  for (std::size_t i = 0; i + 1 < cases.size(); ++i) {
    const std::string t = cases[i]["if"]["properties"]["type"].value("const", std::string());
    typed.insert(t);
    EXPECT_EQ(cases[i]["then"], (njson{{"$ref", "#/$defs/" + prefix + t}}))
        << dispatch << ": " << t;
  }
  EXPECT_EQ(typed, entries) << dispatch << "'s cases are not the " << prefix << "* entries";
  const njson &last = cases.back();
  EXPECT_EQ(last["then"], (njson{{"$ref", "#/$defs/" + fallback}})) << dispatch;
  std::set<std::string> excluded;
  for (const njson &t : last["if"]["properties"]["type"]["not"]["enum"])
    excluded.insert(t.get<std::string>());
  EXPECT_EQ(excluded, typed) << dispatch << "'s fallback does not leave out exactly its cases";
}
} // namespace

// §14.5 each custom node type the schema has an entry for (n_<type>, a type libcvc bundles) is
// closed over its own keys, the shared ones (node_custom's, by reference and by the one pattern)
// and x-, and lists no shared key as its own; node_typed dispatches each type to its entry and
// every other to node_custom. The custom widget types' entries (w_<type>) likewise in
// custom_widget (EveryWidgetTakesTheSharedKeys checks their shape).
TEST(AriSchema, EveryCustomTypeEntryIsDispatchedToAndTakesTheSharedKeys) {
  const njson s = schema();
  const njson &defs = s["$defs"];
  std::set<std::string> shared;
  for (const auto &kv : defs["node_custom"]["properties"].items())
    shared.insert(kv.key());
  std::set<std::string> nodes, widgets;
  for (const auto &kv : defs.items()) {
    const std::string &k = kv.key();
    if (k.rfind("w_", 0) == 0 && k != "w_custom" && !is_builtin_widget_type(k.substr(2)))
      widgets.insert(k.substr(2));
    if (k.rfind("n_", 0) != 0)
      continue;
    nodes.insert(k.substr(2));
    const njson &n = kv.value();
    EXPECT_EQ(n.value("additionalProperties", true), false) << k << " is not closed";
    EXPECT_EQ(n["allOf"][0], (njson{{"$ref", "#/$defs/node_custom"}})) << k;
    std::set<std::string> names;
    bool ext = false;
    for (const auto &p : n["patternProperties"].items()) {
      if (p.key() == "^x-")
        ext = true;
      else
        names = alternatives(p.key());
    }
    EXPECT_TRUE(ext) << k << " takes no x- keys";
    EXPECT_EQ(names, shared) << k << "'s shared keys are not node_custom's";
    for (const auto &p : n["properties"].items())
      EXPECT_FALSE(shared.count(p.key())) << k << " lists the shared key " << p.key();
  }
  EXPECT_FALSE(nodes.empty());
  check_dispatch(defs, "node_typed", "n_", "node_custom", nodes);
  check_dispatch(defs, "custom_widget", "w_", "w_custom", widgets);
  for (const std::string &t : builtin_scene_node_types())
    EXPECT_FALSE(nodes.count(t)) << t << " is built in";
}

// Each bundled data generator's params (p_<generator>) are closed, with x- keys; data_generate
// holds a dataset's params: to its generator's entry, and leaves any other generator's open.
TEST(AriSchema, EveryGeneratorEntryIsDispatchedTo) {
  const njson s = schema();
  const njson &defs = s["$defs"];
  std::set<std::string> entries, cased;
  for (const auto &kv : defs.items()) {
    if (kv.key().rfind("p_", 0) != 0)
      continue;
    entries.insert(kv.key().substr(2));
    EXPECT_EQ(kv.value().value("additionalProperties", true), false) << kv.key();
    EXPECT_TRUE(kv.value()["patternProperties"].contains("^x-")) << kv.key();
  }
  const njson &cases = defs["data_generate"]["allOf"];
  ASSERT_GE(cases.size(), 2u);
  for (std::size_t i = 0; i + 1 < cases.size(); ++i) {
    const std::string g = cases[i]["if"]["properties"]["generate"].value("const", std::string());
    cased.insert(g);
    EXPECT_EQ(cases[i]["if"]["required"], njson::array({"generate"})) << g;
    EXPECT_EQ(cases[i]["then"]["properties"]["params"], (njson{{"$ref", "#/$defs/p_" + g}})) << g;
  }
  EXPECT_EQ(cased, entries);
  std::set<std::string> excluded;
  for (const njson &g : cases.back()["if"]["properties"]["generate"]["not"]["enum"])
    excluded.insert(g.get<std::string>());
  EXPECT_EQ(excluded, entries);
  for (const char *g : {"generated_world", "bricks_levels", "sdf", "mesh"})
    EXPECT_EQ(entries.count(g), 1u) << g;
}

// The built-in node types (builtin_scene_node_types) are the ones the schema's node takes to
// node_builtin.
TEST(AriSchema, TheBuiltinNodeTypesAreTheSchemas) {
  const njson s = schema();
  std::set<std::string> in_schema;
  for (const njson &t : s["$defs"]["node"]["if"]["anyOf"][1]["properties"]["type"]["enum"])
    in_schema.insert(t.get<std::string>());
  const std::vector<std::string> builtin = builtin_scene_node_types();
  EXPECT_EQ(in_schema, std::set<std::string>(builtin.begin(), builtin.end()));
}

// Each widget type's schema is closed over its own keys, the shared ones (widget_common) and x-.
TEST(AriSchema, EveryWidgetTakesTheSharedKeys) {
  const njson s = schema();
  const njson &defs = s["$defs"];
  std::set<std::string> common;
  for (const auto &kv : defs["widget_common"]["properties"].items())
    common.insert(kv.key());
  for (const auto &kv : defs.items()) {
    const bool widget = kv.key().rfind("w_", 0) == 0 && kv.key() != "w_custom";
    if (!widget && kv.key() != "include_site" && kv.key() != "load_site")
      continue;
    const njson &w = kv.value();
    EXPECT_EQ(w.value("additionalProperties", true), false) << kv.key() << " is not closed";
    std::set<std::string> shared;
    bool ext = false;
    for (const auto &p : w["patternProperties"].items()) {
      if (p.key() == "^x-")
        ext = true;
      else
        shared = alternatives(p.key());
    }
    EXPECT_TRUE(ext) << kv.key() << " takes no x- keys";
    EXPECT_EQ(shared, common) << kv.key() << "'s shared keys are not widget_common's";
  }
}

TEST(AriSchema, EveryBuiltinBlockIsInTheSchema) {
  const njson s = schema();
  const njson &doc = s["$defs"]["document"]["properties"];
  for (const std::string &b : builtin_ari_blocks())
    EXPECT_TRUE(doc.contains(b)) << b;
}

// The schema is the spec's structural half (docs/ARIADNE_SPEC.md §1): the spec's §8 gives each
// top-level key the schema allows one entry, a "#### `key:`" heading, and no other key one.
TEST(AriSpec, EveryTopLevelBlockHasItsEntry) {
  const njson s = schema();
  std::set<std::string> keys;
  for (const auto &kv : s["$defs"]["document"]["properties"].items())
    keys.insert(kv.key());
  ASSERT_FALSE(keys.empty());
  const std::string spec = read_file(kSource / "docs" / "ARIADNE_SPEC.md");
  const auto from = spec.find("\n## 8. ");
  ASSERT_NE(from, std::string::npos) << "docs/ARIADNE_SPEC.md has no §8";
  const auto to = spec.find("\n## 9. ", from);
  std::istringstream in(spec.substr(from, to == std::string::npos ? std::string::npos : to - from));
  std::multiset<std::string> entries;
  for (std::string line; std::getline(in, line);)
    if (line.rfind("#### `", 0) == 0 && line.size() > 8 &&
        line.compare(line.size() - 2, 2, ":`") == 0)
      entries.insert(line.substr(6, line.size() - 8));
  for (const std::string &k : keys)
    EXPECT_EQ(entries.count(k), 1u) << "ARIADNE_SPEC.md §8 needs one entry for " << k << ":";
  for (const std::string &e : entries)
    EXPECT_TRUE(keys.count(e)) << "ARIADNE_SPEC.md §8 has an entry for " << e
                               << ":, which is not a top-level key of the schema";
}

namespace {
// The entries (`#### \`<name>\``, the name as written) of ARIADNE_SPEC.md from the heading line
// that starts `from` to the one that starts `to`.
std::multiset<std::string> spec_entries(const std::string &from, const std::string &to) {
  const std::string spec = read_file(kSource / "docs" / "ARIADNE_SPEC.md");
  const auto a = spec.find("\n" + from);
  const auto b = a == std::string::npos ? a : spec.find("\n" + to, a + 1);
  EXPECT_NE(a, std::string::npos) << "docs/ARIADNE_SPEC.md has no " << from;
  EXPECT_NE(b, std::string::npos) << "docs/ARIADNE_SPEC.md has no " << to;
  std::multiset<std::string> out;
  if (a == std::string::npos || b == std::string::npos)
    return out;
  std::istringstream in(spec.substr(a, b - a));
  for (std::string line; std::getline(in, line);)
    if (line.rfind("#### `", 0) == 0 && line.size() > 7 && line.back() == '`')
      out.insert(line.substr(6, line.size() - 7));
  return out;
}

void expect_entries(const std::multiset<std::string> &entries, const std::set<std::string> &want,
                    const std::string &where) {
  for (const std::string &w : want)
    EXPECT_EQ(entries.count(w), 1u)
        << "ARIADNE_SPEC.md " << where << " needs one entry `" << w << "`";
  for (const std::string &e : entries)
    EXPECT_TRUE(want.count(e)) << "ARIADNE_SPEC.md " << where << " has an entry `" << e
                               << "`, which the schema has no entry for";
}
} // namespace

// §9.5 and §9.6 give each scene node type the schema has an entry for its entry, `type: <name>`:
// the built-in ones (builtin_scene_node_types) and the ones libcvc bundles (n_<type>).
TEST(AriSpec, EveryNodeTypeHasItsEntry) {
  const njson s = schema();
  std::set<std::string> want;
  for (const std::string &t : builtin_scene_node_types())
    want.insert("type: " + t);
  for (const auto &kv : s["$defs"].items())
    if (kv.key().rfind("n_", 0) == 0)
      want.insert("type: " + kv.key().substr(2));
  expect_entries(spec_entries("### 9.5 ", "### 9.7 "), want, "§9.5-9.6");
}

// §10.3 and §10.4 give each widget type the schema has an entry for its entry: a built-in type as
// its type key (`button:`), a custom type libcvc bundles as `type: <name>` (w_<type>).
TEST(AriSpec, EveryWidgetTypeHasItsEntry) {
  const njson s = schema();
  std::set<std::string> want;
  for (const std::string &t : builtin_widget_types())
    want.insert(t + ":");
  for (const auto &kv : s["$defs"].items())
    if (kv.key().rfind("w_", 0) == 0 && kv.key() != "w_custom" &&
        !is_builtin_widget_type(kv.key().substr(2)))
      want.insert("type: " + kv.key().substr(2));
  expect_entries(spec_entries("### 10.3 ", "### 10.5 "), want, "§10.3-10.4");
}

namespace {
// Every key of the closed map `def` and of the maps in it, and, in `yaml`, the map with each of
// them given and nothing after it, which stands for its default.
void arena_keys(const njson &def, const std::string &indent, std::set<std::string> &keys,
                std::string &yaml) {
  EXPECT_EQ(def.value("additionalProperties", true), false) << yaml;
  for (const auto &kv : def["properties"].items()) {
    keys.insert(kv.key());
    yaml += indent + kv.key() + ":\n";
    if (kv.value().contains("properties"))
      arena_keys(kv.value(), indent + "  ", keys, yaml);
  }
}
} // namespace

// Every key of an arena: block is in the spec's entry for it, and is one the loader reads.
TEST(AriSpec, EveryKeyOfAnArenaIsInItsEntryAndReadByTheLoader) {
  const njson s = schema();
  std::set<std::string> keys;
  std::string yaml = "arena:\n";
  arena_keys(s["$defs"]["arena"], "  ", keys, yaml);
  // The block's own, a rule, a shape and a frame: each level of the block is walked.
  for (const char *k : {"kind", "autolaunch_s", "banner", "cracked"})
    EXPECT_TRUE(keys.count(k)) << k;
  const std::string spec = read_file(kSource / "docs" / "ARIADNE_SPEC.md");
  const auto from = spec.find("\n#### `arena:`");
  ASSERT_NE(from, std::string::npos);
  const std::string entry = spec.substr(from, spec.find("\n## 9. ", from) - from);
  for (const std::string &k : keys)
    EXPECT_TRUE(entry.find("`" + k + "`") != std::string::npos ||
                entry.find("`" + k + ":") != std::string::npos ||
                entry.find("`{" + k + ":") != std::string::npos)
        << "ARIADNE_SPEC.md's `arena:` does not name " << k;

  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  const LoadResult r = load_string(app, yaml);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(r.root.arena, nullptr) << yaml;
  for (const std::string &w : r.warnings)
    EXPECT_EQ(w.find("ari: arena"), std::string::npos) << w;
}

// The defaults the schema prints for the rules are ones an author may write: rounded as they are.
TEST(AriSpec, TheDefaultsPrintedForAnArenasRulesAreTaken) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const njson s = schema();
  std::set<std::string> printed;
  std::string yaml = "arena:\n  rules:\n";
  for (const auto &kv : s["$defs"]["arena"]["properties"]["rules"]["properties"].items()) {
    const std::string text = kv.value()["description"];
    const std::string before = "(default ";
    const auto at = text.find(before);
    if (at == std::string::npos)
      continue;
    const auto from = at + before.size();
    const auto to = text.find_first_not_of("0123456789.", from);
    ASSERT_NE(to, std::string::npos) << text;
    ASSERT_GT(to, from) << text;
    yaml += "    " + kv.key() + ": " + text.substr(from, to - from) + "\n";
    printed.insert(kv.key());
  }
  for (const char *k : {"unstick_cos", "unstick_sin", "split_cos", "split_sin", "unstick_s"})
    EXPECT_TRUE(printed.count(k)) << k;
  cvc::app app;
  const LoadResult r = load_string(app, yaml);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(r.root.arena, nullptr) << yaml << ::testing::PrintToString(r.warnings);
}
#endif // CVC_SCHEMA_TEST_HAVE_JSON

// The guide's arena documents (docs/ARIADNE.md §5.34) load as they are printed: the whole one with
// no warning and with every shape that its game writes, and the hand-made level as one that the
// kernel takes.
TEST(AriGuide, ItsArenaDocumentsLoad) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const std::string guide = read_file(kSource / "docs" / "ARIADNE.md");
  const auto from = guide.find("\n### 5.34 ");
  ASSERT_NE(from, std::string::npos) << "docs/ARIADNE.md has no §5.34";
  std::istringstream in(guide.substr(from, guide.find("\n## 6. ", from) - from));
  std::vector<std::string> docs;
  bool inside = false;
  for (std::string line; std::getline(in, line);) {
    if (line == "```yaml")
      docs.emplace_back();
    else if (inside && line != "```")
      docs.back() += line + "\n";
    inside = line == "```yaml" || (inside && line != "```");
  }
  ASSERT_EQ(docs.size(), 2u);

  cvc::app app;
  const LoadResult whole = load_string(app, docs[0]);
  ASSERT_TRUE(whole.ok) << whole.error;
  EXPECT_TRUE(whole.warnings.empty()) << ::testing::PrintToString(whole.warnings);
  ASSERT_NE(whole.root.arena, nullptr);
  EXPECT_EQ(whole.root.arena->draw.bind, "game");
  EXPECT_EQ(whole.root.arena->game.rules.goalie_scale, 1.5);
  // The canvas warns of a shape without a kind, which one that only the game writes has not.
  std::set<std::string> seeded;
  for (const auto &[key, value] : whole.state_seeds)
    seeded.insert(key);
  const arena_draw_spec &d = whole.root.arena->draw;
  std::vector<std::string> shapes = {d.balls, d.paddles, d.goalie, d.bricks,
                                     d.score, d.lives,   d.level,  d.banner};
  for (const std::string &four : {d.lanes, d.tags})
    for (int n = 1; n <= 4 && !four.empty(); ++n)
      shapes.push_back(four + std::to_string(n));
  shapes.erase(std::remove(shapes.begin(), shapes.end(), std::string()), shapes.end());
  EXPECT_FALSE(shapes.empty());
  for (const std::string &name : shapes)
    EXPECT_TRUE(seeded.count("game.shapes." + name + ".kind")) << name;

  const LoadResult own = load_string(app, docs[1]);
  ASSERT_TRUE(own.ok) << own.error;
  ASSERT_NE(own.root.arena, nullptr);
  for (const auto &[key, value] : own.state_seeds)
    cvc::state::instance(app)(key).value(value);
  std::vector<arena::level> levels;
  std::string why;
  ASSERT_EQ(read_arena_levels(app, "", *own.root.arena, levels, &why), arena_levels::ready) << why;
  ASSERT_EQ(levels.size(), 1u);
  EXPECT_EQ(arena::level_rows_text(levels[0]),
            "............\n..11111111..\n..12222221..\n..12*22*21..\n"
            "..12222221..\n..11111111..\n..##....##..\n............");
}

// ---- what a check finds -----------------------------------------------------------------------

namespace {
struct Mistake {
  const char *what, *doc, *pointer, *message;
  int line, column; // 0: not checked
};

const Mistake kMistakes[] = {
    {"a tee of more than 8", "channels:\n  - {channel: out, tee: [a, b, c, d, e, f, g, h, i]}\n",
     "/channels/0/tee", "too many items", 0, 0},
    {"a misspelt key",
     "windows:\n  - window: W\n    children:\n      - slider_int: N\n        bnd: n\n",
     "/windows/0/children/0", "unknown key 'bnd'", 5, 9},
    {"a misspelt type", "windows:\n  - window: W\n    children:\n      - slider_itn: N\n",
     "/windows/0/children/0", "unknown key 'slider_itn'", 4, 9},
    {"a misspelt block", "widnows:\n  - window: W\n", "", "unknown key 'widnows'", 1, 1},
    {"a misspelt key in a map's entry", "keys:\n  next:\n    lable: Next\n    key: N\n",
     "/keys/next", "unknown key 'lable'", 3, 5},
    {"a dataset with neither a uri nor a generator", "data:\n  neither: {as: bytes}\n",
     "/data/neither", "is not any of the forms this key takes", 2, 12},
    {"two types in one widget",
     "windows:\n  - window: W\n    children:\n      - button: Go\n        text: x\n",
     "/windows/0/children/0", "unknown key 'button'", 4, 9},
    {"text for a number",
     "windows:\n  - window: W\n    children:\n      - slider_int: N\n        lo: abc\n",
     "/windows/0/children/0/lo", "'abc' is the wrong type here", 5, 13},
    {"a value not in the list",
     "windows:\n  - window: W\n    children:\n      - slider_int: N\n        commit: relase\n",
     "/windows/0/children/0/commit", "'relase' is not one of the values this key takes", 5, 17},
    {"a missing min_libcvc", "meta: {name: x}\n", "/meta", "missing key 'min_libcvc'", 1, 7},
    {"a list for a map", "windows: {a: 1}\n", "/windows", "a map is the wrong type here", 1, 10},
    {"a map for a script", "init: {a: 1}\n", "/init", "a map is the wrong type here", 1, 7},
    {"a misspelt node key",
     "scene:\n  nodes:\n    - node: a\n      transform: {positon: [1, 2, 3]}\n",
     "/scene/nodes/0/transform", "unknown key 'positon'", 4, 19},
    {"a short vector", "scene:\n  nodes:\n    - node: a\n      transform: {position: [1, 2]}\n",
     "/scene/nodes/0/transform/position", "a list ", 0, 0},
    {"one bad field of a map form",
     "scene:\n  nodes:\n    - node: a\n      body: {motion: dynamik}\n",
     "/scene/nodes/0/body/motion", "'dynamik' is not one of the values", 4, 22},
    {"not a colour",
     "windows:\n  - window: W\n    children:\n      - text: T\n        color: reddish\n",
     "/windows/0/children/0/color", "'reddish' is not any of the forms this key takes", 5, 16},
    {"an unknown transfer function key",
     "scene:\n  nodes:\n    - node: v\n      type: volren\n      volren:\n        "
     "transfer_function: {colour: []}\n",
     "/scene/nodes/0/volren/transfer_function", "unknown key 'colour'", 6, 29},
    {"a colour picker's fmt not in the list",
     "windows:\n  - window: W\n    children:\n      - color: C\n        bind: c\n        "
     "fmt: cmyk\n",
     "/windows/0/children/0/fmt", "'cmyk' is not one of the values this key takes", 6, 14},
    {"a bell that is neither a flag nor always", "notifications: sometimes\n", "/notifications",
     "'sometimes' is not any of the forms this key takes", 1, 16},
    {"a list for the state: map", "state: [a, b]\n", "/state", "a list is the wrong type here", 1,
     8},
    {"a map in a state: list", "state:\n  a: [1, {b: 2}]\n", "/state/a/1",
     "a map is the wrong type here", 2, 10},
    {"a misspelt key in a table's column",
     "windows:\n  - window: W\n    children:\n      - type: table\n        columns:\n          "
     "- {label: a, wdth: 9}\n",
     "/windows/0/children/0/columns/0", "unknown key 'wdth'", 0, 0},
    {"a table's cells: that is neither a list nor {bind}",
     "windows:\n  - window: W\n    children:\n      - type: table\n        cells: 3\n",
     "/windows/0/children/0/cells", "is not any of the forms this key takes", 5, 16},
    {"a table's cells: map that is not {bind}",
     "windows:\n  - window: W\n    children:\n      - type: table\n        cells: {text: a}\n",
     "/windows/0/children/0/cells", "unknown key 'text'", 5, 17},
    {"a table's columns: map that is not {bind}",
     "windows:\n  - window: W\n    children:\n      - type: table\n        columns: {bnd: c}\n",
     "/windows/0/children/0/columns", "unknown key 'bnd'", 5, 19},
    // §14.5 the custom types libcvc bundles have their entries
    {"a misspelt key on a bundled node type",
     "scene:\n  nodes:\n    - node: w\n      type: water\n      swell_heigth: 2\n",
     "/scene/nodes/0", "unknown key 'swell_heigth'", 5, 7},
    {"a bundled node type's value not in the list",
     "scene:\n  nodes:\n    - node: b\n      type: boat\n      preset: canoe\n",
     "/scene/nodes/0/preset", "'canoe' is not one of the values this key takes", 5, 15},
    {"a bundled node type's parameter past its range",
     "scene:\n  nodes:\n    - node: m\n      type: molecule\n      atom_scale: 5\n",
     "/scene/nodes/0/atom_scale", "'5' exceeds maximum of 2.0", 5, 19},
    {"a misspelt key on a bundled widget type",
     "windows:\n  - window: W\n    children:\n      - type: viewport\n        heigth: 200\n",
     "/windows/0/children/0", "unknown key 'heigth'", 5, 9},
    {"a misspelt param of a bundled generator",
     "data:\n  head:\n    generate: sdf\n    params:\n      mesh: stanford.bunny\n      dimm: 64\n",
     "/data/head/params", "unknown key 'dimm'", 6, 7},
    {"a misspelt param of the arena's level generator",
     "data:\n  walls:\n    generate: bricks_levels\n    params:\n      cuont: 2\n",
     "/data/walls/params", "unknown key 'cuont'", 5, 7},
    {"a generator's params without the one it needs",
     "data:\n  head:\n    generate: mesh\n    params:\n      triangles: 100\n", "/data/head/params",
     "missing key 'mesh'", 0, 0},
    // the world: block (world_rules.h): the room's policy and each controller's own
    {"a misspelt key in a controller's own policy",
     "world:\n  controllers:\n    walker@2:\n      policy: {max_sped: 3}\n",
     "/world/controllers/walker@2/policy", "unknown key 'max_sped'", 4, 16},
    {"an energy key that is not a number",
     "world:\n  avatars:\n    policy:\n      energy: {reserve_max: lots}\n",
     "/world/avatars/policy/energy/reserve_max", "'lots' is the wrong type here", 0, 0},
    {"a controller's empty: not in the list",
     "world:\n  controllers:\n    humanoid@1:\n      policy: {energy: {empty: sleep}}\n",
     "/world/controllers/humanoid@1/policy/energy/empty", "'sleep' is not one of the values", 0, 0},
    // arena: (ARIADNE_SPEC.md 8.6)
    {"a misspelt rule of an arena", "arena:\n  kind: bricks@1\n  rules: {livs: 3}\n",
     "/arena/rules", "unknown key 'livs'", 3, 11},
    {"a text for an arena's number", "arena:\n  rules: {lives: many}\n", "/arena/rules/lives",
     "'many' is the wrong type here", 2, 18},
    // §10.2 a tooltip's options
    {"a misspelt key in a tooltip's options",
     "windows:\n  - window: W\n    children:\n      - button: Go\n        tooltip: {text: Hi, "
     "colour: red}\n",
     "/windows/0/children/0/tooltip", "unknown key 'colour'", 0, 0},
    {"a tooltip's width more than the screen",
     "windows:\n  - window: W\n    children:\n      - button: Go\n        tooltip: {text: Hi, "
     "max_width: 140%}\n",
     "/windows/0/children/0/tooltip/max_width", "is not any of the forms", 0, 0},
    // ... its font: in a widget font:'s forms ($defs/font)
    {"a tooltip font's style that is not one",
     "windows:\n  - window: W\n    children:\n      - button: Go\n        tooltip: {text: Hi, "
     "font: {style: oblique}}\n",
     "/windows/0/children/0/tooltip/font/style", "'oblique' is not one of the values", 0, 0},
    {"a tooltip font's weight that is no weight",
     "windows:\n  - window: W\n    children:\n      - button: Go\n        tooltip: {text: Hi, "
     "font: {weight: heavy}}\n",
     "/windows/0/children/0/tooltip/font/weight", "is not any of the forms", 0, 0},
    // contributes: (ARIADNE_SHELL.md 4.7, 4.14): a settings page is checked as one, a menu's
    // entry is a list of items
    {"a misspelt key in a contributed settings page",
     "contributes:\n  settings:\n    - page: P\n      childern: []\n", "/contributes/settings/0",
     "unknown key 'childern'", 4, 7},
    {"a contributed menu that is not a list of items",
     "contributes:\n  menus:\n    File: {menu_item: Go}\n", "/contributes/menus/File",
     "a map is the wrong type here", 3, 11},
};

const char *const kValid[] = {
    // IO-1b: a channel's tee:
    "channels:\n  - {channel: out, tee: [log, /bus]}\n  - {channel: log, capacity: 64KiB, full: "
    "drop}\n  - {channel: bus, global: true}\n",
    // §10.2 a tooltip with its options
    "windows:\n  - window: W\n    children:\n      - button: Go\n        tooltip:\n          "
    "text: Hello\n          width: 320\n          max_width: 40%\n          max_height: 200\n"
    "          font: {family: Inter, size: 18, weight: 600}\n          color: '#ffffff'\n"
    "          background: [0.1, 0.1, 0.2]\n          border: none\n          padding: [8, 4]\n"
    "          image: {src: pic, bind: pic_key, status: pic_status}\n          x-note: hi\n",
    "windows:\n  - window: W\n    children:\n      - button: Go\n        tooltip: {text: (a), "
    "image: 'https://example.com/a.png', border: {bind: edge}, padding: 6}\n",
    // ... its font: as a widget's: a family's name, a percent, a weight by name, a style
    "windows:\n  - window: W\n    children:\n      - button: Go\n        tooltip: {text: a, font: "
    "mono}\n      - button: Bold\n        tooltip: {text: b, font: {family: Liberation Sans, "
    "size: '125%', weight: bold, style: italic}}\n      - button: Plain\n        tooltip: {text: "
    "c, font: {size: 13, weight: normal, style: normal}}\n",
    // a world: block with a controller's own policy, ~ giving a key back to the room
    "world:\n  avatars:\n    archetypes:\n      g1: {body: {mass: 35}, controllers: [humanoid@1]}\n"
    "    policy: {max_speed: 4, energy: {run_cost: 0.4, empty: rest}}\n  controllers:\n"
    "    humanoid@1:\n      kernel: humanoid\n      params: {max_vx: 1.0}\n      policy: "
    "{max_speed: ~, energy: {reserve_max: 500000, power_rest: 0, empty: stop}}\n",
    // x- keys are anyone's, anywhere
    "windows:\n  - window: W\n    x-layout-note: hi\n    children:\n      - slider_int: N\n        "
    "bind: n\n        x-note: hi\nx-tooling: {a: 1}\n",
    // the own keys of a custom widget or node type the schema has no entry for are theirs
    "windows:\n  - window: W\n    children:\n      - type: gauge\n        gauge: 0.8\n        "
    "needle: red\n",
    "scene:\n  nodes:\n    - node: f\n      type: hedge_rows\n      count: 30\n",
    // a type key that is another type's field (a progress's caption), or no label at all
    "windows:\n  - window: W\n    children:\n      - progress: P\n        bind: p\n        "
    "overlay: '50%'\n",
    "root:\n  - menubar:\n    collapse: never\n    items:\n      - menu: File\n",
    // a tf_editor's colour nodes, a radio's colour list, flags in every spelling
    "windows:\n  - window: W\n    children:\n      - tf_editor: TF\n        bind: tf\n        "
    "color: [[0, 0, 0, 0]]\n",
    "windows:\n  - window: W\n    children:\n      - radio: R\n        bind: r\n        options: "
    "[a, b]\n        color: 'c4;c5'\n",
    "windows:\n  - window: W\n    children:\n      - checkbox: C\n        bind: c\n        def: "
    "Yes\n        autofocus: off\n",
    // a document that is a list of widgets, and an anonymous group
    "- text: hi\n- separator\n",
    "windows:\n  - window: W\n    children:\n      - children:\n          - text: a\n",
    // the hosts' blocks in their short forms: a guest's path, a relay's URL, a bare server: and
    // world:
    "requires: [wasm]\nwasm: guest.wat\nroot:\n  - text: hi\n",
    "relay: grpc://localhost:50051\nroot:\n  - text: hi\n",
    // proc.run (ARIADNE_STDIO.md 5.10): asked for with its programs, granted with a list
    "requires:\n  - {name: proc.run, programs: [\"git status --short\", convert]}\n"
    "root:\n  - load: tool.ari\n    grants: [{proc.run: [git]}, extend.tray]\n",
    "server:\nworld:\nroot:\n  - text: hi\n",
    "wasm: {module: guest.wat, export: [echo]}\nrelay: {url: grpc://localhost:50051}\n"
    "server: {}\nworld: {}\n",
    // a relay: block that draws the room's entities (relay_session.h, entities:)
    "relay: {room: ops, subscribe: [svc], optional: yes, entities: true}\n",
    // keys the loader took after the schema was written: a bell shown always, a tray icon's
    // picture, a colour picker's hex field, a loaded application's name, the world's lag
    "notifications: always\nmenubar:\n  - tray_icon: T\n    icon: https://example.com/t.png\n"
    "    auth: secret\n",
    "windows:\n  - window: W\n    children:\n      - color: C\n        bind: c\n        fmt: "
    "hex\n",
    "root:\n  - load: cvc://components/conference.ari\n    as: site\n    name: (state-get "
    "\"site_name\")\n",
    "scene:\n  clock: {hz: 60, max_lag: 0.5}\n",
    // a table: its columns (a map, or a label alone), cells, rows, sort bind and on:, resizable
    // and borders; and its short form
    "windows:\n  - window: W\n    children:\n      - type: table\n        id: results\n"
    "        bind: search.sort\n        on: (state-set \"req.search\" \"1\")\n"
    "        rows: (state-get \"search.count\")\n        resizable: true\n"
    "        borders: { show: inner }\n        columns:\n          - { label: \"\", width: 64 }\n"
    "          - { label: name, width: 232, sort: name }\n"
    "          - { label: size, width: \"20%\" }\n          - plain\n        cells:\n"
    "          - type: button\n            label: Open\n"
    "            on: (state-set \"nav.open\" \"{i}\")\n          - text: \"\"\n"
    "            bind: search.res.packages.{i}.name\n          - text: x\n          - text: y\n",
    "root:\n  - table: T\n    rows: 3\n    columns: [a, b]\n    cells: [{text: \"{i}\"}, {text: "
    "b}]\n",
    // ... its columns and cells from state
    "windows:\n  - window: W\n    children:\n      - type: table\n        id: runs\n"
    "        rows: runs.rows\n        columns: {bind: runs.columns}\n"
    "        cells: {bind: runs.cells}\n        select: single\n        row_key: runs.keys.{i}\n",
    // state: (§5.3): nested and dotted keys, an app-root one, a list, nothing, a flag
    "state:\n  run: {crop: 600, paused: 0, name: x}\n  view.camera: follow\n  /app.theme: dark\n"
    "  pos: [1, 2, 3]\n  empty:\n  ready: true\n",
    // arena: (ARIADNE_SPEC.md 8.6): a seed past what a double holds, one bot, shapes left out, and
    // hand-made levels; and the levels its generator makes, as a dataset
    "arena:\n  kind: bricks@1\n  plant: kinematic\n  hz: 60\n  seats: 4\n  start: attract\n"
    "  levels: {generator: bricks_levels@1, seed: 18446744073709551615}\n"
    "  rules: {lives: 3, ball_speed: 11, autolaunch_s: 0}\n  bots: 1\n"
    "  controls: {group: Wall}\n  draw:\n    bind: game\n"
    "    shapes: {score: points, banner: \"\", tags: ~}\n"
    "    frames: {brick: [0, 1, 2, 3, 4, 5], cracked: [6, 7], fast: 8}\n",
    "arena: {bots: [1, 2], levels: {rows: data.walls}}\n"
    "data:\n  walls: {generate: bricks_levels, params: {seed: 7, first: 1, count: 3}}\n",
    // contributes: (ARIADNE_SHELL.md 4.7, 4.14): settings pages of both kinds (SH18), menus by
    // title and by id, a right-click menu by id (SH9)
    "contributes:\n  settings:\n    - {page: Lab, root: settings, search: true}\n"
    "    - page: Racer\n      section: main_window\n      children:\n        - checkbox: HUD\n"
    "          bind: settings.hud\n  menus:\n    File:\n      - {menu_item: Export, on: (export)}\n"
    "      - separator\n    help:\n      - {menu_item: Guide, on: (guide), section: a, order: 2}\n"
    "  context_menus:\n    scene:\n      - {menu_item: Smooth, on: (smooth)}\n  x-note: hi\n",
};
} // namespace

TEST(AriSchema, FindsEachMistakeWhereItIs) {
  SKIP_WITHOUT_VALIDATOR();
  cvc::app app;
  for (const Mistake &m : kMistakes) {
    const ValidationResult v = validate_string(app, m.doc);
    ASSERT_TRUE(v.checked) << m.what << ": " << v.error;
    const auto hit = std::find_if(v.issues.begin(), v.issues.end(), [&](const SchemaIssue &i) {
      return i.pointer == m.pointer && i.message.find(m.message) != std::string::npos;
    });
    ASSERT_NE(hit, v.issues.end()) << m.what << ": expected " << m.pointer << ": " << m.message
                                   << ", found" << all_issues(v.issues);
    if (m.line) {
      EXPECT_EQ(hit->line, m.line) << m.what;
      EXPECT_EQ(hit->column, m.column) << m.what;
    }
    // A load says the same, as a warning.
    const LoadResult r = load_string(app, m.doc);
    EXPECT_TRUE(
        std::any_of(r.warnings.begin(), r.warnings.end(),
                    [&](const std::string &w) { return w == "ari: schema: " + hit->text(); }))
        << m.what << ": the load does not warn " << hit->text();
  }
}

TEST(AriSchema, AcceptsWhatTheLoaderTakes) {
  SKIP_WITHOUT_VALIDATOR();
  cvc::app app;
  for (const char *doc : kValid) {
    const ValidationResult v = validate_string(app, doc);
    EXPECT_TRUE(v.ok()) << doc << all_issues(v.issues);
  }
}

TEST(AriSchema, ABadYamlIsAnError) {
  cvc::app app;
  const ValidationResult v = validate_string(app, "windows: [\n");
  EXPECT_FALSE(v.ok());
  if (have_yaml()) {
    EXPECT_FALSE(v.checked);
    EXPECT_NE(v.error.find("YAML"), std::string::npos) << v.error;
  }
}

// A top-level block is the schema's, one the app registered, or one the document declares.
TEST(AriSchema, ARegisteredOrDeclaredBlockIsAllowed) {
  SKIP_WITHOUT_VALIDATOR();
  cvc::app app;
  const std::string doc = "mood: {name: midnight}\nwindows: []\n";
  EXPECT_FALSE(validate_string(app, doc).ok()) << "an unknown block";
  register_ari_block(app, "mood", [](const Value &, LoadResult &) {});
  const ValidationResult registered = validate_string(app, doc);
  EXPECT_TRUE(registered.ok()) << all_issues(registered.issues);
  cvc::app other; // registered on `app` only
  EXPECT_FALSE(validate_string(other, doc).ok());
  const ValidationResult declared =
      validate_string(other, "customs:\n  - block: mood\nmood: {name: midnight}\n");
  EXPECT_TRUE(declared.ok()) << all_issues(declared.issues);
}

namespace {
// The one issue `v` has, or a failure.
SchemaIssue only_issue(const ValidationResult &v) {
  EXPECT_TRUE(v.checked) << v.error;
  EXPECT_EQ(v.issues.size(), 1u) << all_issues(v.issues);
  return v.issues.empty() ? SchemaIssue() : v.issues[0];
}
} // namespace

// §14.1 meta: schema: is the schema version a document is written to: 1, or none, loads; one this
// build does not have refuses the load, a load:ed fragment's too, and is a schema issue.
TEST(AriSchema, ASchemaVersionThisBuildLacksIsRefused) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  ASSERT_EQ(kAriSchemaVersion, 1);
  cvc::app app;
  const LoadResult one = load_string(app, "meta: {min_libcvc: 0.0.0, schema: 1}\nwindows: []\n");
  EXPECT_TRUE(one.ok) << one.error;
  EXPECT_EQ(one.meta.schema, "1");
  const LoadResult two = load_string(app, "meta: {min_libcvc: 0.0.0, schema: 2}\nwindows: []\n");
  EXPECT_FALSE(two.ok);
  EXPECT_NE(two.error.find("schema version 2 but this build has version 1"), std::string::npos)
      << two.error;
  if (have_jsonschema()) {
    const SchemaIssue i =
        only_issue(validate_string(app, "meta: {min_libcvc: 0.0.0, schema: 2}\nwindows: []\n"));
    EXPECT_EQ(i.pointer, "/meta/schema");
    EXPECT_EQ(i.message, "'2' is not one of the values this key takes");
  }
  const TempPath dir("ari_schema_test_version");
  fs::create_directories(dir);
  std::ofstream(dir / "frag.ari") << "meta: {min_libcvc: 0.0.0, schema: 2}\n"
                                     "windows:\n  - window: F\n";
  std::ofstream(dir / "main.ari") << "meta: {min_libcvc: 0.0.0}\n"
                                     "windows:\n  - window: Main\n    children:\n"
                                     "      - load: frag.ari\n";
  const LoadResult r = load_file(app, (dir / "main.ari").string());
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(std::any_of(r.warnings.begin(), r.warnings.end(), [](const std::string &w) {
    return w.find("schema version 2") != std::string::npos;
  })) << ::testing::PrintToString(r.warnings);
  fs::remove_all(dir);
}

// A prototype is checked as a node: by validate_* with the args it declares, and where a use:
// expands it, with its args filled in, once for each set of args, its problems placed in the
// prototype. A value only an instance's args make wrong is found at its use:'s expansion.
TEST(AriSchema, PrototypesAreCheckedAsNodes) {
  SKIP_WITHOUT_VALIDATOR();
  cvc::app app;
  const std::string misspelt = R"(prototypes:
  lamp:
    args: {h: "2"}
    transform: {positon: [0, 0, "{h}"]}
scene:
  nodes:
    - node: a
      use: lamp
    - node: b
      use: lamp
    - node: c
      use: lamp
      args: {h: "3"}
)";
  const SchemaIssue declared = only_issue(validate_string(app, misspelt));
  EXPECT_EQ(declared.context, "prototype lamp");
  EXPECT_EQ(declared.pointer, "/transform");
  EXPECT_EQ(declared.message, "unknown key 'positon'");
  EXPECT_EQ(declared.line, 4);
  const LoadResult r = load_string(app, misspelt);
  ASSERT_EQ(r.schema_issues.size(), 1u)
      << "once, though three nodes use it" << all_issues(r.schema_issues);
  EXPECT_EQ(r.schema_issues[0].context, "use lamp");
  EXPECT_EQ(r.schema_issues[0].message, "unknown key 'positon'");
  EXPECT_EQ(r.schema_issues[0].line, 4);

  const std::string by_args = R"(prototypes:
  lamp:
    args: {shadow: "false"}
    casts_shadow: "{shadow}"
scene:
  nodes:
    - node: a
      use: lamp
      args: {shadow: maybe}
)";
  const ValidationResult v = validate_string(app, by_args);
  EXPECT_TRUE(v.ok()) << "with the args it declares it is a node" << all_issues(v.issues);
  const LoadResult maybe = load_string(app, by_args);
  ASSERT_TRUE(maybe.ok) << maybe.error;
  ASSERT_EQ(maybe.schema_issues.size(), 1u) << all_issues(maybe.schema_issues);
  EXPECT_EQ(maybe.schema_issues[0].context, "use lamp");
  EXPECT_EQ(maybe.schema_issues[0].pointer, "/casts_shadow");
  EXPECT_EQ(maybe.schema_issues[0].message, "'maybe' is not any of the forms this key takes");
  EXPECT_EQ(maybe.schema_issues[0].line, 4);
}

// ---- §14.5 custom types' schemas ----------------------------------------------------------------

namespace {
using CustomKind = CustomSchemaKind;

std::string gauge_node(const std::string &own) {
  return "scene:\n  nodes:\n    - node: g\n      type: gauge3d\n      transform: {position: [0, 0, "
         "1]}\n      " +
         own + "\n";
}
std::string gauge_widget(const std::string &own) {
  return "windows:\n  - window: W\n    children:\n      - type: gauge\n        title: Fuel\n"
         "        " +
         own + "\n";
}

} // namespace

// A custom node type's own keys are open until the app registers their schema; then a misspelt
// key or a wrong value is found where it is, the shared keys (transform:) still pass, and an app
// that did not register it goes on taking anything. The registration comes after a check, so the
// app's compiled schema is rebuilt.
TEST(AriSchema, ACustomNodeTypesSchemaChecksItsKeys) {
  SKIP_WITHOUT_VALIDATOR();
  cvc::app host, plain;
  const std::string good = gauge_node("radius: 2"), typo = gauge_node("radiuss: 2"),
                    wrong = gauge_node("radius: big");
  EXPECT_TRUE(validate_string(host, typo).ok()) << "no schema yet: the type's keys are open";
  EXPECT_EQ(register_custom_schema(host, CustomKind::Node, "gauge3d",
                                   R"({"properties": {"radius": {"type": "number"}}})"),
            "");
  EXPECT_TRUE(has_custom_schema(host, CustomKind::Node, "gauge3d"));
  EXPECT_FALSE(has_custom_schema(plain, CustomKind::Node, "gauge3d"));
  EXPECT_FALSE(has_custom_schema(host, CustomKind::Widget, "gauge3d"));
  const ValidationResult ok = validate_string(host, good);
  EXPECT_TRUE(ok.ok()) << all_issues(ok.issues);
  const SchemaIssue misspelt = only_issue(validate_string(host, typo));
  EXPECT_EQ(misspelt.pointer, "/scene/nodes/0");
  EXPECT_EQ(misspelt.message, "unknown key 'radiuss'");
  EXPECT_EQ(misspelt.line, 6);
  EXPECT_EQ(misspelt.column, 7);
  const SchemaIssue mistyped = only_issue(validate_string(host, wrong));
  EXPECT_EQ(mistyped.pointer, "/scene/nodes/0/radius");
  EXPECT_EQ(mistyped.message, "'big' is the wrong type here");
  // A load says so too, as a warning.
  const LoadResult r = load_string(host, typo);
  ASSERT_EQ(r.schema_issues.size(), 1u) << all_issues(r.schema_issues);
  EXPECT_EQ(r.schema_issues[0].message, "unknown key 'radiuss'");
  EXPECT_TRUE(validate_string(plain, typo).ok()) << "another app's check is its own";
}

// A custom widget type the same, with a widget's shared keys (title:); and its schema checks an
// include: expansion too, which is checked as a widget.
TEST(AriSchema, ACustomWidgetTypesSchemaChecksItsKeys) {
  SKIP_WITHOUT_VALIDATOR();
  cvc::app host, plain;
  EXPECT_EQ(register_custom_schema(host, CustomKind::Widget, "gauge",
                                   R"({"properties": {"value": {"type": "number"},
                                       "bind": {"$ref": "#/$defs/string"}}})"),
            "");
  const ValidationResult ok = validate_string(host, gauge_widget("value: 0.5"));
  EXPECT_TRUE(ok.ok()) << all_issues(ok.issues);
  const SchemaIssue misspelt = only_issue(validate_string(host, gauge_widget("vaule: 0.5")));
  EXPECT_EQ(misspelt.pointer, "/windows/0/children/0");
  EXPECT_EQ(misspelt.message, "unknown key 'vaule'");
  EXPECT_EQ(misspelt.line, 6);
  EXPECT_TRUE(validate_string(plain, gauge_widget("vaule: 0.5")).ok());
  const std::string included = "units:\n  fuel:\n    type: gauge\n    vaule: 0.5\n"
                               "windows:\n  - window: W\n    children:\n      - include: fuel\n";
  const LoadResult r = load_string(host, included);
  ASSERT_EQ(r.schema_issues.size(), 1u) << all_issues(r.schema_issues);
  EXPECT_EQ(r.schema_issues[0].context, "include fuel");
  EXPECT_EQ(r.schema_issues[0].message, "unknown key 'vaule'");
}

// A custom block's schema is the whole block's, used as it is; without one a registered block
// takes anything.
TEST(AriSchema, ACustomBlocksSchemaChecksIt) {
  SKIP_WITHOUT_VALIDATOR();
  cvc::app app;
  register_ari_block(app, "telemetry", [](const Value &, LoadResult &) {});
  EXPECT_TRUE(validate_string(app, "telemetry: {rat: 1}\n").ok());
  const std::string telemetry = R"({
    "type": "object",
    "properties": {"rate": {"type": "number"}},
    "patternProperties": {"^x-": true},
    "additionalProperties": false
  })";
  EXPECT_EQ(register_custom_schema(app, CustomKind::Block, "telemetry", telemetry), "");
  EXPECT_TRUE(validate_string(app, "telemetry: {rate: 10, x-note: hi}\n").ok());
  EXPECT_EQ(only_issue(validate_string(app, "telemetry: {rat: 1}\n")).message, "unknown key 'rat'");
  EXPECT_EQ(only_issue(validate_string(app, "telemetry: {rate: fast}\n")).message,
            "'fast' is the wrong type here");
}

// A data generator's params: open until the app registers their schema, then closed, for that
// generator's datasets only.
TEST(AriSchema, ACustomGeneratorsSchemaChecksItsParams) {
  SKIP_WITHOUT_VALIDATOR();
  cvc::app host, plain;
  const auto doc = [](const std::string &params) {
    return "data:\n  field:\n    generate: noise\n    params: {" + params + "}\n";
  };
  EXPECT_TRUE(validate_string(host, doc("octavs: 3")).ok()) << "no schema yet: open";
  EXPECT_EQ(register_custom_schema(host, CustomKind::Generator, "noise",
                                   R"({"properties": {"octaves": {"type": "integer"}}})"),
            "");
  const ValidationResult ok = validate_string(host, doc("octaves: 3"));
  EXPECT_TRUE(ok.ok()) << all_issues(ok.issues);
  const SchemaIssue misspelt = only_issue(validate_string(host, doc("octavs: 3")));
  EXPECT_EQ(misspelt.pointer, "/data/field/params");
  EXPECT_EQ(misspelt.message, "unknown key 'octavs'");
  EXPECT_EQ(only_issue(validate_string(host, doc("octaves: many"))).message,
            "'many' is the wrong type here");
  EXPECT_TRUE(validate_string(plain, doc("octavs: 3")).ok()) << "another app's check is its own";
  const ValidationResult other =
      validate_string(host, "data:\n  f:\n    generate: perlin\n    params: {octavs: 3}\n");
  EXPECT_TRUE(other.ok()) << "another generator's params stay open" << all_issues(other.issues);
}

// What register_custom_schema refuses, and that a refusal registers nothing.
TEST(AriSchema, ACustomSchemaThatCannotBeUsedIsRefused) {
  cvc::app app;
  const std::string fine = R"({"properties": {}})";
  EXPECT_NE(register_custom_schema(app, CustomKind::Widget, "button", fine), "")
      << "a built-in widget";
  EXPECT_NE(register_custom_schema(app, CustomKind::Node, "geometry", fine), "")
      << "a built-in node";
  EXPECT_NE(register_custom_schema(app, CustomKind::Block, "windows", fine), "")
      << "a built-in block";
  EXPECT_NE(register_custom_schema(app, CustomKind::Node, "", fine), "") << "no name";
  EXPECT_NE(register_custom_schema(app, CustomKind::Node, "a/b", fine), "") << "not a name";
  EXPECT_FALSE(has_custom_schema(app, CustomKind::Widget, "button"));
  EXPECT_FALSE(has_custom_schema(app, CustomKind::Node, "geometry"));
  if (have_jsonschema()) {
    EXPECT_NE(register_custom_schema(app, CustomKind::Node, "gauge3d", "{"), "") << "not JSON";
    EXPECT_NE(register_custom_schema(app, CustomKind::Node, "gauge3d", "[1]"), "")
        << "not an object";
    EXPECT_NE(register_custom_schema(app, CustomKind::Node, "gauge3d", R"({"properties": 3})"), "");
    EXPECT_FALSE(has_custom_schema(app, CustomKind::Node, "gauge3d"));
  }
  EXPECT_EQ(register_custom_schema(app, CustomKind::Node, "gauge-3d.v2", fine), "");
}

// ari_schema_json(app) is the schema the app checks with: the .ari schema itself until it
// registers a custom schema, then with the entry merged in, dispatched to like a bundled one.
TEST(AriSchema, TheAppsSchemaHasItsCustomEntries) {
  cvc::app app;
  EXPECT_EQ(ari_schema_json(app), ari_schema_json());
  ASSERT_EQ(register_custom_schema(app, CustomKind::Node, "gauge3d",
                                   R"({"properties": {"radius": {"type": "number"}}})"),
            "");
  if (!have_jsonschema()) {
    EXPECT_EQ(ari_schema_json(app), ari_schema_json()) << "nothing to merge with";
    return;
  }
  const std::string merged = ari_schema_json(app);
  EXPECT_NE(merged.find("\"n_gauge3d\""), std::string::npos);
  EXPECT_NE(merged.find("\"const\": \"gauge3d\""), std::string::npos) << "node_typed's case";
  EXPECT_EQ(ari_schema_json().find("\"n_gauge3d\""), std::string::npos);
}

// A unit is checked with the args it declares; a token only an include site fills is not a value.
TEST(AriSchema, UnitsAreCheckedWithTheirDeclaredArgs) {
  SKIP_WITHOUT_VALIDATOR();
  cvc::app app;
  const ValidationResult v = validate_string(app, R"(
units:
  panel:
    args: {n: "5"}
    window: Panel
    children:
      - slider_int: S
        bind: s
        lo: "{n}"
        hi: "{m}"
        bnd: x
)");
  ASSERT_TRUE(v.checked) << v.error;
  ASSERT_EQ(v.issues.size(), 1u) << all_issues(v.issues);
  EXPECT_EQ(v.issues[0].context, "unit panel");
  EXPECT_EQ(v.issues[0].pointer, "/children/0");
  EXPECT_EQ(v.issues[0].message, "unknown key 'bnd'");
  EXPECT_EQ(v.issues[0].line, 11) << "the template's line";
}

// A load checks what it reaches: an include: expansion (placed in its unit), an import:ed library
// and a load: fragment (in their own files).
TEST(AriSchema, ALoadChecksExpansionsLibrariesAndFragments) {
  SKIP_WITHOUT_VALIDATOR();
  const TempPath dir("ari_schema_test_load");
  fs::create_directories(dir);
  {
    std::ofstream(dir / "lib.ari")
        << "units:\n  card:\n    text: Card\n    colr: red\nsurplus: 1\n";
    std::ofstream(dir / "frag.ari") << "windows:\n  - window: F\n    closeable: false\n";
    std::ofstream(dir / "main.ari") << "meta: {min_libcvc: 0.0.0}\n"
                                       "import: lib.ari\n"
                                       "windows:\n"
                                       "  - window: Main\n"
                                       "    children:\n"
                                       "      - include: card\n"
                                       "      - include: card\n"
                                       "      - load: frag.ari\n";
  }
  cvc::app app;
  const LoadResult r = load_file(app, (dir / "main.ari").string());
  ASSERT_TRUE(r.ok) << r.error;
  const auto find = [&](const std::string &file, const std::string &message) {
    return std::find_if(r.schema_issues.begin(), r.schema_issues.end(), [&](const SchemaIssue &i) {
      return fs::path(i.source).filename() == file && i.message == message;
    });
  };
  const auto lib = find("lib.ari", "unknown key 'surplus'");
  EXPECT_NE(lib, r.schema_issues.end()) << all_issues(r.schema_issues);
  const auto card = find("lib.ari", "unknown key 'colr'");
  ASSERT_NE(card, r.schema_issues.end()) << all_issues(r.schema_issues);
  EXPECT_EQ(card->context, "include card");
  EXPECT_EQ(card->line, 4) << "the unit's own line, in the library";
  EXPECT_EQ(std::count_if(r.schema_issues.begin(), r.schema_issues.end(),
                          [&](const SchemaIssue &i) { return i.message == "unknown key 'colr'"; }),
            1)
      << "included twice, its template's problem is reported once";
  const auto frag = find("frag.ari", "unknown key 'closeable'");
  ASSERT_NE(frag, r.schema_issues.end()) << all_issues(r.schema_issues);
  EXPECT_EQ(frag->pointer, "/windows/0");
  EXPECT_EQ(frag->line, 3);
  fs::remove_all(dir);
}

// Each app compiles and keeps its own validators (cvc::app slots, no process-wide state): apps
// made in either order, and checking at once on threads, find what their own documents hold.
TEST(AriSchema, SeveralAppsCheckApart) {
  SKIP_WITHOUT_VALIDATOR();
  const std::string good = "windows:\n  - window: W\n";
  const std::string bad = "windows:\n  - window: W\n    closeable: false\n";
  for (int order = 0; order < 2; ++order) {
    cvc::app first, second;
    cvc::app &a = order ? second : first, &b = order ? first : second;
    EXPECT_TRUE(validate_string(a, good).ok());
    EXPECT_FALSE(validate_string(b, bad).ok());
  }
  int failures = 0;
  std::vector<std::thread> threads;
  std::vector<int> wrong(4, 0);
  for (int t = 0; t < 4; ++t)
    threads.emplace_back([&, t] {
      cvc::app app;
      for (int i = 0; i < 10; ++i) {
        const bool want_ok = (t + i) % 2 == 0;
        if (validate_string(app, want_ok ? good : bad).ok() != want_ok)
          ++wrong[t];
      }
    });
  for (std::thread &t : threads)
    t.join();
  for (int w : wrong)
    failures += w;
  EXPECT_EQ(failures, 0);
}

// A window's groups written inline, `groups` of them around a text with an unknown key: 6 + 2 *
// groups levels of YAML (the document, windows:, the window, its children:, each group and its
// children:, then the text and its values).
std::string groups_doc(std::size_t groups) {
  std::string doc = "windows:\n  - window: W\n    children: ";
  for (std::size_t i = 0; i < groups; ++i)
    doc += "[{type: group, children: ";
  doc += "[{text: deepest, bnd: x}]";
  for (std::size_t i = 0; i < groups; ++i)
    doc += "}]";
  return doc + "\n";
}

// docs/ARIADNE.md §6.7: the check goes kMaxSchemaDepth levels of YAML deep. A document that deep is
// checked; one deeper is not, and its one issue, at its first value past the limit, says so (a
// load warns it, as any issue, and goes on).
TEST(AriSchema, TheCheckGoesAtMostkMaxSchemaDepthLevels) {
  SKIP_WITHOUT_VALIDATOR();
  ASSERT_EQ(kMaxSchemaDepth % 2, 0u);
  const std::size_t groups = (kMaxSchemaDepth - 6) / 2;
  cvc::app app;
  const ValidationResult checked = validate_string(app, groups_doc(groups));
  ASSERT_TRUE(checked.checked) << checked.error;
  ASSERT_EQ(checked.issues.size(), 1u) << all_issues(checked.issues);
  EXPECT_EQ(checked.issues[0].message, "unknown key 'bnd'");

  const std::string doc = groups_doc(groups + 1);
  const ValidationResult v = validate_string(app, doc);
  ASSERT_TRUE(v.checked) << v.error;
  EXPECT_FALSE(v.ok());
  ASSERT_EQ(v.issues.size(), 1u) << all_issues(v.issues);
  const SchemaIssue &i = v.issues[0];
  std::string pointer = "/windows/0/children/0";
  for (std::size_t g = 0; g <= groups; ++g)
    pointer += "/children/0";
  EXPECT_EQ(i.pointer, pointer) << "the text, a level past the limit";
  EXPECT_EQ(i.line, 3);
  EXPECT_EQ(i.column, 1 + static_cast<int>(doc.substr(doc.find("    children:")).find("{text:")));
  EXPECT_EQ(i.message, "nested more than " + std::to_string(kMaxSchemaDepth) +
                           " levels of YAML deep, the most the schema check goes "
                           "(docs/ARIADNE.md §6.7): this document is not checked");
  const LoadResult r = load_string(app, doc);
  ASSERT_TRUE(r.ok) << r.error;
  ASSERT_EQ(r.schema_issues.size(), 1u) << all_issues(r.schema_issues);
  EXPECT_TRUE(std::any_of(r.warnings.begin(), r.warnings.end(),
                          [&](const std::string &w) { return w == "ari: schema: " + i.text(); }));
}

TEST(AriSchema, WithoutTheValidatorNothingIsChecked) {
  if (have_jsonschema())
    GTEST_SKIP() << "this build has the validator";
  cvc::app app;
  EXPECT_FALSE(validate_string(app, "windows: []\n").checked);
  EXPECT_TRUE(load_string(app, "widnows: []\n").schema_issues.empty());
}

// ---- the shipped documents --------------------------------------------------------------------

// Every .ari in the tree (examples, components, tests' documents) is valid, its includes, imports
// and fragments too, as a load reaches them. A document under a directory named `invalid` is a
// deliberate mistake (ari validate's own test) and is left out.
TEST(AriSchema, EveryShippedDocumentIsValid) {
  SKIP_WITHOUT_VALIDATOR();
  cvc::app app;
  register_cvc_uri_handler(app, {(kSource / "src/cvc/ariadne").string()});
  std::vector<fs::path> docs;
  for (const char *top : {"examples", "src", "bindings"})
    for (const fs::directory_entry &e : fs::recursive_directory_iterator(kSource / top)) {
      const fs::path &p = e.path();
      if (!e.is_regular_file() || p.extension() != ".ari")
        continue;
      if (std::any_of(p.begin(), p.end(), [](const fs::path &part) { return part == "invalid"; }))
        continue;
      docs.push_back(p);
    }
  ASSERT_GT(docs.size(), 100u) << "the walk found too few documents under " << kSource;
  std::string failures;
  for (const fs::path &p : docs) {
    const ValidationResult v = validate_file(app, p.string());
    if (!v.error.empty())
      failures += "\n" + v.error;
    std::vector<SchemaIssue> issues = v.issues;
    const LoadResult r = load_file(app, p.string());
    issues.insert(issues.end(), r.schema_issues.begin(), r.schema_issues.end());
    for (const SchemaIssue &i : issues)
      failures += "\n" + fs::relative(p, kSource).generic_string() + ": " + i.text();
  }
  EXPECT_TRUE(failures.empty()) << docs.size() << " documents; not valid:" << failures;
}
