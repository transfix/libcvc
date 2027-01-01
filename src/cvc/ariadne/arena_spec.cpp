/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A document's `arena:` block, the hand-made levels it names, and the message that carries both to
// a sandboxed application's process (see the header).

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cvc/ariadne/arena_spec.h>
#include <cvc/ariadne/bind.h> // read_or, resolve_bind
#include <cvc/ariadne/data.h> // data_status, DataStore
#include <cvc/core/app.h>
#include <cvc/core/text.h> // parse_number
#include <cvc/state/state.h>
#include <cvc/state/state_exec/types.h>
#include <iterator>
#include <map>
#include <set>
#include <string_view>
#include <system_error>
#include <utility>
#include <variant>

namespace cvc {
namespace ariadne {

namespace se = cvc::state_exec;

namespace {

// ── the block ───────────────────────────────────────────────────────────────────────────────────

// The rules a document may set, by name (docs/ARIADNE_SPEC.md section 8, `arena: rules:`).
struct number_rule {
  const char *name;
  double arena::rules::*field;
};
constexpr number_rule kNumberRules[] = {{"paddle_w", &arena::rules::paddle_w},
                                        {"goalie_scale", &arena::rules::goalie_scale},
                                        {"ball_r", &arena::rules::ball_r},
                                        {"brick_w", &arena::rules::brick_w},
                                        {"brick_h", &arena::rules::brick_h},
                                        {"ball_speed", &arena::rules::ball_speed},
                                        {"ball_min", &arena::rules::ball_min},
                                        {"ball_max", &arena::rules::ball_max},
                                        {"paddle_speed", &arena::rules::paddle_speed},
                                        {"angle_k", &arena::rules::angle_k},
                                        {"min_vy_share", &arena::rules::min_vy_share},
                                        {"autolaunch_s", &arena::rules::autolaunch_s},
                                        {"hold_s", &arena::rules::hold_s},
                                        {"stall_s", &arena::rules::stall_s},
                                        {"unstick_s", &arena::rules::unstick_s},
                                        {"unstick_cos", &arena::rules::unstick_cos},
                                        {"unstick_sin", &arena::rules::unstick_sin},
                                        {"split_cos", &arena::rules::split_cos},
                                        {"split_sin", &arena::rules::split_sin}};
struct count_rule {
  const char *name;
  std::uint32_t arena::rules::*field;
};
constexpr count_rule kCountRules[] = {{"lives", &arena::rules::lives},
                                      {"serve_balls", &arena::rules::serve_balls}};

struct shape_name {
  const char *key;
  std::string arena_draw_spec::*field;
};
constexpr shape_name kShapes[] = {
    {"balls", &arena_draw_spec::balls},   {"paddles", &arena_draw_spec::paddles},
    {"goalie", &arena_draw_spec::goalie}, {"bricks", &arena_draw_spec::bricks},
    {"lanes", &arena_draw_spec::lanes},   {"tags", &arena_draw_spec::tags},
    {"score", &arena_draw_spec::score},   {"lives", &arena_draw_spec::lives},
    {"level", &arena_draw_spec::level},   {"banner", &arena_draw_spec::banner}};

using frame_numbers = arena_draw_spec::frame_numbers;
struct sheet_frame {
  const char *key;
  int frame_numbers::*field;
};
constexpr sheet_frame kFrames[] = {
    {"steel", &frame_numbers::steel},   {"split", &frame_numbers::split},
    {"paddle", &frame_numbers::paddle}, {"flash", &frame_numbers::flash},
    {"goalie", &frame_numbers::goalie}, {"rescue", &frame_numbers::rescue},
    {"ball", &frame_numbers::ball},     {"neutral", &frame_numbers::neutral},
    {"fast", &frame_numbers::fast}};

// Whole numbers past these are nobody's: a count the kernel judges, and a sheet's frame.
constexpr std::uint64_t kMostCount = 1'000'000;
constexpr std::uint64_t kMostFrame = 65'535;
// A text of the block: a name, a state key, a heading or a number.
constexpr std::size_t kMostText = 1024;

// All of `text` as a whole number from 0 to `most`: digits alone, and no more of them than the
// largest has.
bool whole_number(std::string_view text, std::uint64_t most, std::uint64_t &out) {
  constexpr std::size_t kMostDigits = 20; // UINT64_MAX's
  std::uint64_t n = 0;
  const char *const end = text.data() + text.size();
  const auto [at, ec] = std::from_chars(text.data(), end, n);
  if (text.empty() || text.size() > kMostDigits || ec != std::errc() || at != end || n > most)
    return false;
  out = n;
  return true;
}

// A text or a value as a warning shows it, cut short.
std::string in_quotes(const std::string &text) {
  return "'" + cvc::text::truncate_to_width(text, 60, "...") + "'";
}
std::string shown(const Value &v) {
  return v.is_scalar() ? in_quotes(v.scalar) : v.is_seq() ? "a list" : "a map";
}

std::string joined(const std::vector<std::string> &names) {
  std::string out;
  for (const std::string &n : names)
    out += (out.empty() ? "" : ", ") + n;
  return out;
}

// `key` of the map at `at` ("" for the block itself), as a warning names it.
std::string path_in(const std::string &at, const std::string &key) {
  return at.empty() ? key : at + "." + key;
}

// What reading the block found: the first thing that refuses it, the keys it ignores, and the ones
// each of its maps has, by the map's path.
struct findings {
  std::string refused;
  std::vector<std::string> ignored;
  std::map<std::string, std::set<std::string, std::less<>>> keys;

  static std::string said(const std::string &at, const std::string &what) {
    return (at.empty() ? "arena: " : "arena." + at + ": ") + what;
  }
  void refuse(const std::string &at, const std::string &why) {
    if (refused.empty())
      refused = said(at, why);
  }
  void ignore(const std::string &at, const std::string &why) {
    ignored.push_back(said(at, why + " — ignored"));
  }
};

// One map of the block, `at` its own key ("" for the block itself). A key with nothing after it
// reads as if it were not there; one of the wrong kind refuses the block.
class section {
public:
  section(const Value *map, std::string at, findings &found)
      : _map(map), _at(std::move(at)), _found(found) {}

  // The map under `key`, empty when there is none.
  section under(const std::string &key) const {
    const Value *v = given(key);
    if (v && !v->is_map()) {
      _found.refuse(path(key), shown(*v) + " is not a map");
      v = nullptr;
    }
    return section(v, path(key), _found);
  }
  // The value under `key`. A text too long for one of the block's refuses it.
  const Value *at(const std::string &key) const {
    const Value *v = _map ? _map->find(key) : nullptr;
    if (!v || !v->is_scalar() || v->scalar.size() <= kMostText)
      return v;
    _found.refuse(path(key),
                  "holds a text of more than " + std::to_string(kMostText) + " characters");
    return nullptr;
  }
  const Value *given(const std::string &key) const {
    const Value *v = at(key);
    return v && !(v->is_scalar() && v->scalar.empty()) ? v : nullptr;
  }
  void text(const std::string &key, std::string &into) const {
    const Value *v = given(key);
    if (v && v->is_scalar())
      into = v->scalar;
    else if (v)
      _found.refuse(path(key), shown(*v) + " is not a text");
  }
  // A text that may be written as nothing at all, to say none.
  void name(const std::string &key, std::string &into) const {
    const Value *v = at(key);
    if (v && v->is_scalar())
      into = v->scalar;
    else if (v)
      _found.refuse(path(key), shown(*v) + " is not a name");
  }
  void number(const std::string &key, double &into) const {
    const Value *v = given(key);
    if (v && !(v->is_scalar() && cvc::text::parse_number(v->scalar, into)))
      _found.refuse(path(key), shown(*v) + " is not a number");
  }
  template <class T> void whole(const std::string &key, std::uint64_t most, T &into) const {
    if (const Value *v = given(key))
      whole(key, *v, most, into);
  }
  // The same for one value under `key`: an item of its list.
  template <class T>
  void whole(const std::string &key, const Value &v, std::uint64_t most, T &into) const {
    std::uint64_t n = 0;
    if (v.is_scalar() && whole_number(v.scalar, most, n))
      into = static_cast<T>(n);
    else
      _found.refuse(path(key),
                    shown(v) + " is not a whole number from 0 to " + std::to_string(most));
  }
  // A list of exactly `n` of them.
  void wholes(const std::string &key, std::uint64_t most, int *into, std::size_t n) const {
    const Value *v = given(key);
    if (!v)
      return;
    if (!v->is_seq() || v->items.size() != n) {
      _found.refuse(path(key), "wants a list of " + std::to_string(n) + " whole numbers");
      return;
    }
    for (std::size_t i = 0; i < n; ++i)
      whole(key, v->items[i], most, into[i]);
  }
  // The keys it has are `known`: warns of every other one.
  void only(const std::vector<std::string_view> &known) const {
    _found.keys[_at].insert(known.begin(), known.end());
    if (_map)
      for (const Value::Entry &e : _map->entries)
        if (e.first.rfind("x-", 0) != 0 && // a comment, as everywhere in the format
            std::find(known.begin(), known.end(), e.first) == known.end())
          _found.ignore(_at, "has no key " + in_quotes(e.first));
  }
  std::string path(const std::string &key) const { return path_in(_at, key); }

private:
  const Value *_map;
  std::string _at;
  findings &_found;
};

// `key` names state of the document's own: in its scope, and none of what the runtime keeps there,
// which a sandboxed application's process may not write (mount_write_gate.h).
void own_key(findings &found, const std::string &at, const std::string &key) {
  if (key.empty())
    return;
  // As the state tree reads it: " /x" and "./x" are "/x", which is absolute.
  const std::string plain = cvc::state::normalize_path(key);
  if (!plain.empty() && plain.front() == '/') {
    found.refuse(at, in_quotes(key) + " is outside the document's scope");
    return;
  }
  const std::string top = plain.substr(0, plain.find(cvc::state::SEPARATOR));
  if (top.empty())
    found.refuse(at, in_quotes(key) + " is not a state key");
  else if (top == "ariadne" || top == "tree" || top == "args" || top == "argv")
    found.refuse(at, in_quotes(key) + " is the runtime's own (" + top + ")");
}

// `name` is one of what this build runs.
void one_of(findings &found, const std::string &at, const char *what, const std::string &name,
            const std::vector<std::string> &names) {
  if (std::find(names.begin(), names.end(), name) == names.end())
    found.refuse(at, std::string("no arena ") + what + " " + in_quotes(name) +
                         " (this build runs " + joined(names) + ")");
}

void read_levels(const section &levels, findings &found, arena_spec &spec) {
  std::string generator(arena::kGeneratorName);
  levels.text("generator", generator);
  one_of(found, "levels.generator", "level generator", generator,
         {std::string(arena::kGeneratorName)});
  levels.whole("seed", UINT64_MAX, spec.game.rules.seed);
  levels.text("rows", spec.levels_key);
  own_key(found, "levels.rows", spec.levels_key);
  // With hand-made levels the seed still picks the bricks' tones.
  if (!spec.levels_key.empty() && levels.given("generator"))
    found.ignore("levels.generator", "rows: names the levels");
  levels.only({"generator", "seed", "rows"});
}

// A turn's cosine and sine, as a person writes them: to a few decimals. The kernel wants them of
// unit length, so a pair within 1e-3 of that is scaled to it; one the kernel takes (its unit_pair)
// stays as written.
void read_turn(findings &found, const std::string &cosine, const std::string &sine, double &c,
               double &s) {
  const double squares = std::fma(c, c, s * s); // the same bits on every platform
  const double length = std::sqrt(squares);
  if (!(c > 0.0) || !(s >= 0.0) || !(std::fabs(length - 1.0) <= 1e-3)) {
    found.refuse("rules." + cosine,
                 "with " + sine +
                     ", wants the cosine (above 0) and the sine (0 or more) of one "
                     "angle, to about three decimals");
    return;
  }
  if (std::fabs(squares - 1.0) <= 1e-12)
    return;
  c /= length;
  s /= length;
}

void read_rules(const section &rules, findings &found, arena::rules &into) {
  std::vector<std::string_view> known;
  for (const number_rule &r : kNumberRules) {
    rules.number(r.name, into.*r.field);
    known.push_back(r.name);
  }
  for (const count_rule &r : kCountRules) {
    rules.whole(r.name, kMostCount, into.*r.field);
    known.push_back(r.name);
  }
  rules.only(known);
  // One of a pair written alone goes with the other's default.
  read_turn(found, "unstick_cos", "unstick_sin", into.unstick_cos, into.unstick_sin);
  read_turn(found, "split_cos", "split_sin", into.split_cos, into.split_sin);
  // To the kernel 0 is one tick, not the "never" that autolaunch_s: 0 is.
  if (!(into.unstick_s > 0.0))
    found.refuse("rules.unstick_s", "must be above 0");
}

// `bots:` a list of seats, or one.
void read_bots(const section &top, findings &found, arena::rules &into) {
  const Value *v = top.given("bots");
  if (!v)
    return;
  if (v->is_seq() && v->items.size() > static_cast<std::size_t>(arena::kSeats)) {
    found.refuse("bots", "names more than 4 seats");
    return;
  }
  const std::vector<Value> seats = v->is_seq() ? v->items : std::vector<Value>{*v};
  for (const Value &s : seats) {
    std::uint64_t n = 0;
    if (s.is_scalar() && whole_number(s.scalar, arena::kSeats, n) && n >= 1)
      into.bots = static_cast<std::uint8_t>(into.bots | (1u << (n - 1)));
    else
      found.refuse("bots", shown(s) + " is not a seat (1 to 4)");
  }
}

void read_draw(const section &draw, findings &found, arena_draw_spec &into) {
  draw.text("bind", into.bind);
  own_key(found, "draw.bind", into.bind);
  draw.only({"bind", "shapes", "frames"});

  const section shapes = draw.under("shapes");
  std::vector<std::string_view> known;
  for (const shape_name &s : kShapes) {
    shapes.name(s.key, into.*s.field);
    known.push_back(s.key);
  }
  shapes.only(known);

  const section frames = draw.under("frames");
  frames.wholes("brick", kMostFrame, into.frames.brick, std::size(into.frames.brick));
  frames.wholes("cracked", kMostFrame, into.frames.cracked, std::size(into.frames.cracked));
  known = {"brick", "cracked"};
  for (const sheet_frame &f : kFrames) {
    frames.whole(f.key, kMostFrame, into.frames.*f.field);
    known.push_back(f.key);
  }
  frames.only(known);
}

void read_block(const Value &block, findings &found, arena_spec &spec) {
  if (!block.is_map()) {
    found.refuse("", "is not a map");
    return;
  }
  const section top(&block, "", found);
  top.text("kind", spec.game.kernel);
  top.text("plant", spec.game.plant);
  one_of(found, "kind", "kernel", spec.game.kernel, arena_world::kernels());
  one_of(found, "plant", "plant", spec.game.plant, arena_world::plants());
  if (!found.refused.empty())
    return; // the rest is for a kernel this build has not

  arena::rules &rules = spec.game.rules;
  top.whole("hz", kMostCount, rules.hz);
  top.whole("seats", kMostCount, rules.seats);
  std::string start = "play";
  top.text("start", start);
  if (start != "play" && start != "attract")
    found.refuse("start", in_quotes(start) + " is neither play nor attract");
  spec.attract = start == "attract";
  read_levels(top.under("levels"), found, spec);
  read_rules(top.under("rules"), found, rules);
  read_bots(top, found, rules);
  const section controls = top.under("controls");
  controls.text("group", spec.group);
  controls.only({"group"});
  read_draw(top.under("draw"), found, spec.draw);
  top.only(
      {"kind", "plant", "hz", "seats", "start", "levels", "rules", "bots", "controls", "draw"});
  if (!found.refused.empty())
    return;

  // The rest is the kernel's to judge, on a copy: arena_world::make builds the spec's.
  arena::rules built = rules;
  std::string why;
  if (arena::build_rules(built, &why))
    return;
  // It names the key first. Three of them are the block's own, not rules: `rules:`.
  const std::string key = why.substr(0, why.find(':'));
  if (key == "hz" || key == "seats" || key == "bots")
    found.refuse(key, why.substr(std::min(key.size() + 2, why.size())));
  else
    found.refuse("rules", why);
}

// `v`, at `at` in a block that was read and not refused, with the keys its maps have alone, each
// once: the first, which is the one that was read. What is left is short whatever the document
// wrote beside it.
Value own_keys(const Value &v, const std::string &at, const findings &found) {
  const auto own = found.keys.find(at);
  if (!v.is_map() || own == found.keys.end())
    return v;
  Value out;
  out.kind = Value::Kind::Map;
  for (const Value::Entry &e : v.entries)
    if (own->second.count(e.first) != 0 && !out.find(e.first))
      out.entries.push_back({e.first, own_keys(e.second, path_in(at, e.first), found)});
  return out;
}

// ── the levels ──────────────────────────────────────────────────────────────────────────────────

constexpr const char *kLevelsAt = "levels.rows"; // the key every reason names
constexpr std::size_t kMostLevels = 1000;

// A list's place, as a state node's name spells it: digits, no leading zero.
bool place_of(const std::string &name, std::uint64_t &out) {
  return (name == "0" || (!name.empty() && name.front() != '0')) &&
         whole_number(name, kMostCount, out);
}

// The numbered children of `node`, in number order.
std::vector<std::uint64_t> places_in(cvc::state &node) {
  std::vector<std::uint64_t> out;
  for (const std::string &name : node.childNames())
    if (std::uint64_t n = 0; place_of(name, n))
      out.push_back(n);
  std::sort(out.begin(), out.end());
  return out;
}

std::string trimmed(std::string_view s) {
  constexpr std::string_view kSpace = " \t\r\n";
  const std::size_t first = s.find_first_not_of(kSpace);
  if (first == std::string_view::npos)
    return std::string();
  return std::string(s.substr(first, s.find_last_not_of(kSpace) - first + 1));
}

// One text of a level, a row or all of them with their commas: 8 rows of 12 cells, and spaces.
constexpr std::size_t kMostRowsText = 1024;

enum class rows_read { waiting, whole, too_long };

// The rows node `at` holds: a text of them, or a list, which is whole once the node's own value is
// their number (a JSON array's is written last). Too long: no level's, whatever is still to come,
// and `out` stays short.
rows_read rows_at(cvc::state &at, std::vector<std::string> &out) {
  out.clear();
  const std::string value = at.value();
  if (value.size() > kMostRowsText)
    return rows_read::too_long;
  if (trimmed(value).empty())
    return rows_read::waiting;
  std::uint64_t count = 0;
  if (!whole_number(value, kMostCount, count)) {
    for (std::size_t from = 0;;) {
      if (out.size() == static_cast<std::size_t>(arena::kRows))
        return rows_read::too_long;
      const std::size_t comma = value.find(',', from);
      out.push_back(trimmed(std::string_view(value).substr(from, comma - from)));
      if (comma == std::string::npos)
        return rows_read::whole;
      from = comma + 1;
    }
  }
  if (count > static_cast<std::uint64_t>(arena::kRows))
    return rows_read::too_long;
  for (std::uint64_t i = 0; i < count; ++i) {
    const cvc::state::state_ptr row = at.findThroughLinksShared(std::to_string(i));
    if (!row) // not there yet, or numbered otherwise
      return rows_read::waiting;
    const std::string text = row->value();
    if (text.size() > kMostRowsText)
      return rows_read::too_long;
    out.push_back(trimmed(text));
  }
  if (at.findThroughLinksShared(std::to_string(count)))
    return rows_read::waiting; // more are there than it says: its count is still to come
  return rows_read::whole;
}

// Every level under node `at`, `key` its name for a reason. `settled`: nobody writes there any
// more, so what is missing stays missing.
arena_levels levels_at(cvc::state &at, const std::string &key, bool settled,
                       std::vector<arena::level> &out, std::string *why) {
  const auto refuse = [&](const std::string &what) {
    if (why)
      *why = findings::said(kLevelsAt, what);
    return arena_levels::refused;
  };
  const auto missing = [&](const std::string &what) {
    return settled ? refuse(what) : arena_levels::waiting;
  };
  // Too many are too many whether or not all are whole: a list that waits is read every frame.
  const std::vector<std::uint64_t> numbered = places_in(at);
  if (numbered.size() > kMostLevels)
    return refuse(key + " holds " + std::to_string(numbered.size()) + " levels, more than " +
                  std::to_string(kMostLevels));
  std::vector<std::uint64_t> places;
  for (const std::uint64_t n : numbered)
    if (at.findThroughLinksShared(std::to_string(n) + ".rows"))
      places.push_back(n);
  if (places.empty())
    return missing(key + " holds no levels (" + key + ".1.rows and on)");
  if (places.front() > 1 || places.back() - places.front() + 1 != places.size())
    return missing(key + ": its levels are not numbered from 1, or from 0, without a gap");
  // A list says how many it has: a JSON array's count, written last.
  if (std::uint64_t count = 0; whole_number(at.value(), kMostCount, count) && count > places.size())
    return missing(key + " holds " + std::to_string(places.size()) + " levels of " +
                   std::to_string(count));

  // Every level's rows first, so that nothing is parsed while one of them is missing.
  std::vector<std::vector<std::string>> rows(places.size());
  for (std::size_t i = 0; i < places.size(); ++i) {
    const std::string name = std::to_string(places[i]) + ".rows";
    const cvc::state::state_ptr node = at.findThroughLinksShared(name);
    const rows_read read = node ? rows_at(*node, rows[i]) : rows_read::waiting;
    if (read == rows_read::too_long)
      return refuse(key + "." + name + " holds more than " + std::to_string(arena::kRows) +
                    " rows of " + std::to_string(arena::kCols) + ", or a text of more than " +
                    std::to_string(kMostRowsText) + " characters");
    if (read == rows_read::waiting)
      return missing(key + "." + name + " is not whole");
  }
  std::vector<arena::level> levels(places.size());
  for (std::size_t i = 0; i < places.size(); ++i) {
    std::string reason;
    if (!arena::parse_level_rows({rows[i].begin(), rows[i].end()}, levels[i], &reason))
      return refuse(key + "." + std::to_string(places[i]) + ": " + reason);
  }
  out = std::move(levels);
  return arena_levels::ready;
}

// ── the message ─────────────────────────────────────────────────────────────────────────────────

se::value_t to_message(const Value &v) {
  if (v.is_scalar())
    return se::value_t(v.scalar);
  if (v.is_seq()) {
    std::vector<se::value_t> items;
    items.reserve(v.items.size());
    for (const Value &i : v.items)
      items.push_back(to_message(i));
    return se::make_list(std::move(items));
  }
  std::vector<std::pair<std::string, se::value_t>> entries;
  entries.reserve(v.entries.size());
  for (const Value::Entry &e : v.entries)
    entries.emplace_back(e.first, to_message(e.second));
  return se::make_dict(std::move(entries));
}

bool from_message(const se::value_t &m, Value &out) {
  if (const auto *s = std::get_if<std::string>(&m.v)) {
    out.scalar = *s;
    return true;
  }
  if (const auto *l = std::get_if<se::list_ptr>(&m.v); l && *l) {
    out.kind = Value::Kind::Sequence;
    for (const se::value_t &e : **l) {
      out.items.emplace_back();
      if (!from_message(e, out.items.back()))
        return false;
    }
    return true;
  }
  if (const auto *d = std::get_if<se::dict_ptr>(&m.v); d && *d) {
    out.kind = Value::Kind::Map;
    for (const auto &[key, e] : **d) {
      out.entries.emplace_back(key, Value());
      if (!from_message(e, out.entries.back().second))
        return false;
    }
    return true;
  }
  return false;
}

const se::value_t *field(const se::value_t &message, std::string_view key) {
  if (const auto *d = std::get_if<se::dict_ptr>(&message.v); d && *d)
    for (const auto &[k, v] : **d)
      if (k == key)
        return &v;
  return nullptr;
}

const std::string *text_field(const se::value_t &message, std::string_view key) {
  const se::value_t *v = field(message, key);
  return v ? std::get_if<std::string>(&v->v) : nullptr;
}

se::value_t rows_message(const arena::level &level) {
  const std::string text = arena::level_rows_text(level);
  std::vector<se::value_t> rows;
  for (std::size_t from = 0; from < text.size(); from += arena::kCols + 1)
    rows.push_back(se::value_t(text.substr(from, arena::kCols)));
  return se::make_list(std::move(rows));
}

bool level_from_message(const se::value_t &m, arena::level &out, std::string &why) {
  const auto *l = std::get_if<se::list_ptr>(&m.v);
  if (!l || !*l) {
    why = "is not a list of rows";
    return false;
  }
  std::vector<std::string_view> rows;
  for (const se::value_t &row : **l) {
    const auto *s = std::get_if<std::string>(&row.v);
    if (!s) {
      why = "has a row that is not text";
      return false;
    }
    rows.push_back(*s);
  }
  return arena::parse_level_rows(rows, out, &why);
}

} // namespace

bool parse_arena_spec(const Value &block, arena_spec &out, std::vector<std::string> &warnings) {
  findings found;
  arena_spec spec;
  read_block(block, found, spec);
  if (!found.refused.empty()) {
    warnings.push_back(std::move(found.refused));
    return false;
  }
  warnings.insert(warnings.end(), found.ignored.begin(), found.ignored.end());
  spec.block = own_keys(block, "", found);
  out = std::move(spec);
  return true;
}

arena_levels read_arena_levels(cvc::app &app, const std::string &scope, const arena_spec &spec,
                               std::vector<arena::level> &out, std::string *why) {
  out.clear();
  if (spec.levels_key.empty())
    return arena_levels::none;
  const std::string key = cvc::state::normalize_path(spec.levels_key);
  // Under data.<name> a worker writes while this reads: nothing counts before its status, which it
  // writes last.
  std::string dataset;
  if (key.starts_with("data."))
    dataset = resolve_bind(scope, key.substr(0, key.find(cvc::state::SEPARATOR, 5)));
  if (!dataset.empty()) {
    const std::string status = data_status(app, dataset);
    if (status == "error") {
      if (why)
        *why =
            findings::said(kLevelsAt, key + ": its dataset failed: " +
                                          read_or<std::string>(app, dataset + ".error", "error"));
      return arena_levels::refused;
    }
    if (status != "ready") {
      DataStore::of(app)->touch(dataset); // a lazy dataset loads now
      return arena_levels::waiting;
    }
  }
  const cvc::state::state_ptr at =
      cvc::state::instance(app).findThroughLinksShared(resolve_bind(scope, key));
  std::string reason;
  arena_levels found = arena_levels::waiting;
  if (at) {
    found = levels_at(*at, key, !dataset.empty(), out, &reason);
  } else if (!dataset.empty()) {
    found = arena_levels::refused;
    reason = findings::said(kLevelsAt, key + " is not in its dataset");
  }
  // Loading again meanwhile: what was read may be of two loads.
  if (!dataset.empty() && data_status(app, dataset) != "ready") {
    out.clear();
    return arena_levels::waiting;
  }
  if (found == arena_levels::refused && why)
    *why = std::move(reason);
  return found;
}

se::value_t arena_message(const std::string &scope, const Value *block,
                          const std::vector<arena::level> &levels) {
  std::vector<std::pair<std::string, se::value_t>> message;
  message.emplace_back("k", se::value_t("arena"));
  message.emplace_back("scope", se::value_t(scope));
  if (block) {
    message.emplace_back("block", to_message(*block));
    std::vector<se::value_t> rows;
    rows.reserve(levels.size());
    for (const arena::level &level : levels)
      rows.push_back(rows_message(level));
    message.emplace_back("levels", se::make_list(std::move(rows)));
  }
  return se::make_dict(std::move(message));
}

bool read_arena_message(const se::value_t &message, arena_order &out, std::string *why) {
  const auto refuse = [&](const std::string &reason) {
    if (why)
      *why = reason;
    return false;
  };
  const std::string *kind = text_field(message, "k");
  if (!kind || *kind != "arena")
    return refuse("not an arena message");
  arena_order order;
  const std::string *scope = text_field(message, "scope");
  if (!scope || scope->empty())
    return refuse("an arena message without a scope");
  order.scope = *scope;
  if (const se::value_t *block = field(message, "block"); block && !block->is_nil()) {
    order.play = true;
    if (!from_message(*block, order.block))
      return refuse("an arena message whose block holds more than text, lists and maps");
    if (const se::value_t *levels = field(message, "levels"); levels && !levels->is_nil()) {
      const auto *l = std::get_if<se::list_ptr>(&levels->v);
      if (!l || !*l)
        return refuse("an arena message whose levels are not a list");
      for (const se::value_t &m : **l) {
        std::string reason;
        order.levels.emplace_back();
        if (!level_from_message(m, order.levels.back(), reason))
          return refuse("an arena message whose level " + std::to_string(order.levels.size()) +
                        " is refused: " + reason);
      }
    }
  }
  out = std::move(order);
  return true;
}

} // namespace ariadne
} // namespace cvc
